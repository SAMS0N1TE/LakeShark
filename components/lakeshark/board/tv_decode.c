/* LAKE TV receiver, the module half (the "tv" firmware module with scr_tv.c,
   components/apps/modules/modules.json): from the packet ring on, repair,
   reassembly, the JPEG and H.264 pictures, pacing, sound, services and text,
   record and replay, SNAP, and the `lora tv` verbs. The radio session and
   the receive task are the firmware's (lr2021_tv.inc, tv_rx.h); so are the
   JPEG and PPA engines, which it asks for through tv_hw_*().

   With CONFIG_LS_APP_MODULES off this file is compiled into the firmware as
   it is, and tinyh264 is linked from its archive. */
#include "ls_board.h"
#include "../core/ls_mem_plain.h"
#if LS_HAS_LAKE_TV && defined(ESP_PLATFORM)
#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lora.h"
#include "ls_tmach.h"
#include "settings.h"
#include "core/ls_time.h"
#include <time.h>
#include "tv_rx.h"
#if LS_TV_RX_USB
#include "w16_tv.h"
#endif

static esp_err_t tv_begin(uint32_t hz, bool high);
/* Where a recording says it was made. */
static uint32_t tv_rec_freq(void)
{
    tv_rx_counts_t rx;
    tv_rx_counts(&rx);
    return rx.freq_hz;
}

/* What a picture with rotation takes, and some over. */
#define TV_PSRAM_WANT (9u<<20)
#include "tv_video.inc"

/* The receiver's buffers and state, then the firmware's receive task. */
static esp_err_t tv_begin(uint32_t hz,bool high)
{
    if(tv_running)return ESP_ERR_INVALID_STATE;
    /* No FLRC part: say so before the picture buffers are taken. */
#if LS_TV_RX_USB
    if(!ls_w16_present())return ESP_ERR_NOT_FOUND;
#else
    if(!(ls_lora_caps()&LS_LORA_CAP_FLRC))return ESP_ERR_NOT_SUPPORTED;
#endif
    /* TIME MACHINE keeps a receiver's last minute of I/Q (4.5 MB) for a
       minute after it stops. The picture needs that room now. */
    if(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)<TV_PSRAM_WANT) {
        extern size_t ls_psram_make_room(size_t bytes) __attribute__((weak));   /* asks MAP and the globe first */
        if(ls_psram_make_room)ls_psram_make_room(TV_PSRAM_WANT);
        else ls_tm_give_back(500);
    }
    if(!tv_alloc())return ESP_ERR_NO_MEM;
    tv_id=-1;tv_n=0;tv_first_ms=tv_lastms=tv_mask=0;sound_id=-1;
    sound_last_n=sound_last_crc=sound_rms=sound_n=sound_crc=sound_loops=sound_blocks=0;
    tv_stride=TV_WIRE-24;
    memset(tv_sorts,0,sizeof(tv_sorts));
    tv_packets=tv_missed=tv_full=tv_half=tv_lost=tv_fixed=tv_decerr=0;
    tv_incomplete=tv_audio_ms=0;
    meter_clear(esp_timer_get_time()/1000);
    tv_services_reset();
    tv_rs_groups=tv_rs_fixed=tv_rs_failed=tv_rs_multi=tv_rs_peak=tv_rs_xor_fail=0;
    tv_has_key=false;tv_keyframes=tv_deltas=tv_wait_key=tv_tile_count=tv_compressed=0;
    tv_screen=true;
    esp_err_t e=tv_rx_begin(hz,high);
    if(e)tv_screen=false;
    return e;
}

#include "tv_api.inc"
#include "tv_snapshot.inc"
#include "tv_rec_api.inc"

/* `lora tv ...`: what the receiver measures, for the bench. Integers only:
   the console task's stack is small. */
int tv_console(int argc,char **argv)
{
    const char *sub=argc>=3?argv[2]:"stats";
    if(!strcmp(sub,"start")){
        const bool high=argc>=4&&!strcmp(argv[3],"2445");
        const uint32_t hz=argc>=5?(uint32_t)strtoul(argv[4],NULL,10)*1000u:0;
        esp_err_t e=tv_lab_start(high?TV_LAB_2445:TV_LAB_915,hz);
        printf("TVLAB start %s\n",esp_err_to_name(e));
        return e!=ESP_OK;
    }
    if(!strcmp(sub,"stop")){printf("TVLAB stop %s\n",esp_err_to_name(tv_lab_stop()));return 0;}
    tv_rx_counts_t rx;
    tv_rx_counts(&rx);
    if(!strcmp(sub,"stats")){
        tv_stats();
        printf("TVLAB rx %d %u %u %u %u %u %d %lld %lld\n",tv_running,rx.count,rx.first,rx.last,
               rx.bad,rx.fault,rx.peak,rx.sum,rx.span_us);
        return 0;
    }
    if(!strcmp(sub,"link")){
        printf("TVLAB link %u %u %u %u %u %u %u %u %u %u\n",(unsigned)rx.freq_hz,
               rx.count,rx.bad,rx.sync_short,rx.sync_long,rx.sync_spi,rx.sync_idle,(unsigned)rx.retunes,
               rx.sync_gap,rx.sync_outages);
        tv_rx_wake_report();
        return 0;
    }
    if(!strcmp(sub,"sync")){sync_report();return 0;}
    if(!strcmp(sub,"panel")){
        if(argc==4)panel_reset();
        panel_report();return 0;
    }
    if(!strcmp(sub,"record")){
        int e=argc==4?tv_lab_record(atoi(argv[3])!=0):0;rec_report(e);return 0;
    }
    if(argc==4&&!strcmp(sub,"replay")){
        const char *p=argv[3];
        if(!strcmp(p,"last"))p=ts.path;
        else if(!strcmp(p,"stop"))p=NULL;
        rec_report(tv_lab_play(p));return 0;
    }
    if(!strcmp(sub,"snap")){
        char path[96];int64_t t=esp_timer_get_time();
        int err=tv_lab_snap(path,sizeof(path));
        printf("TVLAB snap %d %lld %s\n",err,esp_timer_get_time()-t,path);
        return 0;
    }
    if(!strcmp(sub,"config")){
        tv_lab_config_t c;tv_lab_config_get(&c);
        if(argc==11){
            c.search_on_loss=atoi(argv[3]);c.lock_timeout_ms=atoi(argv[4]);
            c.use_parity=atoi(argv[5]);c.conceal=atoi(argv[6]);c.jitter_ms=atoi(argv[7]);
            c.mute_on_loss=atoi(argv[8]);c.volume=atoi(argv[9]);c.half_res=atoi(argv[10]);
            printf("TVLAB set %d\n",tv_lab_config_set(&c));tv_lab_config_get(&c);
        }
        printf("TVLAB config %d %u %d %u %u %d %u %d %u %u\n",c.search_on_loss,c.lock_timeout_ms,
            c.use_parity,c.conceal,c.jitter_ms,c.mute_on_loss,c.volume,c.half_res,
            frames[front].width,frames[front].height);
        return 0;
    }
    if(!strcmp(sub,"jitter")){
        tv_gate();
        if(argc==4&&atoi(argv[3])>=0&&atoi(argv[3])<=500){pace_ms=atoi(argv[3]);pace_clear();}
        pace_report();tv_ungate();return 0;
    }
    if(!strcmp(sub,"services")){
        /* Keep the 16-service snapshot off the console stack, including
           during commands which do not need the lineup. */
        tv_lab_channel_t *c=ls_mem_plain(heap_caps_malloc(16*sizeof(*c),MALLOC_CAP_SPIRAM));
        if(!c)return 1;
        int n=tv_lab_lineup(c,16);
        for(int i=0;i<n;i++)printf("TVLAB svc %u %d %s | %s | %s | %u/%u %u%%\n",
            c[i].number,c[i].kind,c[i].name,c[i].now,c[i].next,(unsigned)c[i].now_elapsed_s,(unsigned)c[i].now_length_s,c[i].share_pct);
        free(c);
        uint16_t pages[100];n=tv_lab_text_index(pages,100);
        printf("TVLAB pages %d",n);for(int i=0;i<n;i++)printf(" %u",pages[i]);printf("\n");
        uint8_t levels[12];tv_lab_levels(levels,12);
        printf("TVLAB levels");for(int i=0;i<12;i++)printf(" %u",levels[i]);printf("\n");return 0;
    }
    if(argc==4&&!strcmp(sub,"channel")){printf("TVLAB choose %d\n",tv_lab_channel(atoi(argv[3])));return 0;}
    if(!strcmp(sub,"scan")){printf("TVLAB scan %d\n",tv_lab_scan_start());return 0;}
    if(!strcmp(sub,"found")){
        int done,total;uint32_t hz;bool busy=tv_lab_scan_busy(&hz,&done,&total);
        printf("TVLAB scan %d %d %d %u\n",busy,done,total,(unsigned)hz);
        tv_lab_found_t f[16];int n=tv_lab_scan_found(f,16);
        for(int i=0;i<n;i++){
            int db=-(int)(f[i].rssi_dbm*10.f);
            printf("TVLAB found %u -%d.%d %s %u\n",(unsigned)f[i].freq_hz,db/10,db%10,f[i].station,f[i].channels);
        }
        return 0;
    }
    printf("lora tv [stats|start [915|2445] [kHz]|stop|link|sync|panel [reset]|record [0|1]|"
           "replay last|stop|<path>|snap|config|jitter [ms]|services|channel <n>|scan|found]\n");
    return 1;
}
#endif
