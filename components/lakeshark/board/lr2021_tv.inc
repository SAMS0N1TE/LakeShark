/* LAKE TV receiver, the firmware half (tv_rx.h): one FLRC session, receive
   only, continuous RX. The station is a T-Beam 1W2 running its own node
   firmware; this end tunes, keeps sync and queues every good packet. The
   reassembly, repair and decode (tv_decode.c) and the screen (scr_tv.c) are
   the "tv" firmware module, read through tv_lab.h. Built only where
   LS_HAS_LAKE_TV is set. */
#include "../core/ls_mem_plain.h"
#include "esp_rom_crc.h"
#include "driver/jpeg_decode.h"
#include "driver/jpeg_encode.h"
#include "driver/ppa.h"
#include "tv_rx.h"
#define TV_SYNC_WORD  0x5ac3e19du   /* the station's FLRC sync word */
#define TV_POWER_DBM  (-9)          /* the session's PA setting; nothing is sent */
#define TV_FIFO_CHUNK 48            /* RX FIFO bytes per SPI transaction at the fast clock */
volatile bool tv_running;
static volatile bool tv_quit;
static ls_fsk_cfg_t tv_cfg;
static unsigned tv_count,tv_bad,tv_first,tv_last,tv_fault,tv_retunes;
static int tv_peak;
static int64_t tv_sum,tv_t0,tv_t1;
static uint32_t tv_epoch, tv_band_packets, tv_band_start, tv_band_last;
tv_lab_config_t tv_knobs={.lock_timeout_ms=1600,.use_parity=true,.conceal=1,
    .jitter_ms=150,.volume=60,.mute_on_loss=true};
/* The packet ring: this task produces, the module's tv_service consumes. */
struct tv_pkt *tvq;
unsigned tv_head,tv_tail,tv_drop;
volatile bool tv_screen;
/* A nonblocking hint for automatic SD maintenance. No calls into the
 * receiver gate while the card or a filesystem mutex might be held. */
bool tv_playout_busy(void){return tv_screen;}
bool ls_tv_running(void){return tv_running;}
static void tv_post(uint8_t *p,unsigned len,int db)
{
    if(!tv_screen||!tvq)return;
    unsigned h=__atomic_load_n(&tv_head,__ATOMIC_RELAXED);
    if(h-__atomic_load_n(&tv_tail,__ATOMIC_ACQUIRE)>=TVQ){tv_drop++;return;}
    memcpy(tvq[h%TVQ].b,p,len);tvq[h%TVQ].db=db;tvq[h%TVQ].received=esp_timer_get_time();
    __atomic_store_n(&tv_head,h+1,__ATOMIC_RELEASE);
}
#include "tv_scan.inc"
#include "tv_air.h"
/* Keep the FLRC session's setup. After each RxDone the FIFO must be
   drained before another sync. Don't wait for a console-mode state check. */
static uint32_t tv_home_low=915000000u,tv_home_high=2445000000u;
static unsigned sync_short,sync_long,sync_spi,sync_idle,sync_gap,sync_outages;
/* The RX FIFO moved to 1000 bytes at 0x804400 (datasheet 5.3.3; the I/Q
   capture does the same). Five packets fit, so a late look costs nothing
   until about 5 ms behind: whole packets are read oldest first and the FIFO
   is not cleared between them. The ROM's own FIFO is a 232-byte ring, which
   holds one packet and a corner of the next, so a read that came late there
   lost both (about 3% each of bad, short and long). CalibFE reuses that RAM,
   so it is set again after every fsk_begin. */
#define TV_FIFO_BASE 0x804400u
#define TV_FIFO_SIZE 1000u
static bool tv_big,tv_pending;
static unsigned tv_backlog_max,tv_multi,tv_overflows,tv_resyncs,tv_big_fail;
static uint32_t tv_service_max;
/* Why packets go missing. A packet the chip delivered is good or damaged, and
   a damaged one either starts right (bits lost on the air), starts a few bits
   wrong (the same) or holds LSTV further in (the FIFO read lost its place).
   What is in none of them was never recognised on the air. One packet in 32
   gives its level, frequency offset and gain step, good and damaged apart;
   and a channel gone quiet for 40 ms gives the level without the station. */
static struct { unsigned n;int64_t rssi,sync,hz,gain; } tv_seen[2],tv_look;
static unsigned tv_bad_crc,tv_bad_near,tv_bad_slip,tv_quiet_n;
static int64_t tv_quiet_sum;
static int tv_quiet_max;
static tv_air_look_t tv_air_look;
static tv_lab_air_t tv_air;
static void tv_damaged(const uint8_t *b)
{
    uint32_t start;memcpy(&start,b,4);
    if(!memcmp(b,"LSTV",4)){tv_bad_crc++;return;}
    if(__builtin_popcount(start^0x5654534cu)<=6){tv_bad_near++;return;}
    for(int i=1;i+4<=TV_WIRE;i++)if(!memcmp(b+i,"LSTV",4)){tv_bad_slip++;return;}
}
static void tv_sync_rx(void)
{
    lr20xx_clear_irq(LR20XX_IRQ_ALL);
    lr20xx_clear_rx_fifo();
    lr20xx_set_rx(0xffffff);
    tv_pending=false;
    tv_resyncs++;
}
/* -> whether the 1000-byte FIFO is in place; if not, the ROM's is put back. */
static bool tv_fifo_big(void)
{
    uint32_t base0=0,size0=0,base=0,size=0;
    esp_err_t e=lr20xx_set_standby(false);
    if(e==ESP_OK)e=lr20xx_read_reg32(0xF30028u,&base0);
    if(e==ESP_OK)e=lr20xx_read_reg32(0xF30030u,&size0);
    if(e==ESP_OK)e=lr20xx_write_reg32(0xF30028u,TV_FIFO_BASE);
    if(e==ESP_OK)e=lr20xx_write_reg32(0xF30030u,TV_FIFO_SIZE);
    if(e==ESP_OK)e=lr20xx_read_reg32(0xF30028u,&base);
    if(e==ESP_OK)e=lr20xx_read_reg32(0xF30030u,&size);
    /* ROM 1.24 reads the base back as a RAM offset, dropping bit 23. */
    const bool ok=e==ESP_OK&&(base==TV_FIFO_BASE||base==(TV_FIFO_BASE&0xFFFFu))&&size==TV_FIFO_SIZE;
    if(!ok){
        tv_big_fail++;
        if(base0&&size0){(void)lr20xx_write_reg32(0xF30028u,base0);(void)lr20xx_write_reg32(0xF30030u,size0);}
    }
    tv_sync_rx();
    return ok;
}
/* The ROM's FIFO: one packet per RxDone, drained before the next sync. */
static int tv_poll_small(uint8_t *buf,float *r)
{
    lr20xx_status_t st;
    if(lr20xx_get_status(&st)!=ESP_OK){sync_spi++;return -1;}
    if(!(st.irq&LR20XX_IRQ_RX_DONE))return 0;
    const int n=TV_WIRE;
    uint16_t level=0;
    if(lr20xx_get_rx_fifo_level(&level)!=ESP_OK){
        sync_spi++;tv_sync_rx();return -1;
    }
    if(level<n){
        sync_short++;
        tv_sync_rx();return -1;
    }
    if(lr20xx_read_rx_fifo(buf,n)!=ESP_OK){tv_sync_rx();return -1;}
    lr20xx_flrc_pkt_status_t info;
    if(lr20xx_get_flrc_packet_status(&info)==ESP_OK)*r=info.rssi_avg_dbm;
    if(level>n)sync_long++;
    if(level!=n)tv_sync_rx();
    else lr20xx_clear_irq(LR20XX_IRQ_ALL);
    return n;
}
/* The 1000-byte FIFO: after an RxDone, every whole packet in it, one a call,
   until less than a packet is left (the next one still arriving). */
static int tv_poll(uint8_t *buf,float *r)
{
    if(!tv_big)return tv_poll_small(buf,r);
    const int n=TV_WIRE;
    const int64_t t0=esp_timer_get_time();
    if(!tv_pending){
        lr20xx_status_t st;
        if(lr20xx_get_status(&st)!=ESP_OK){sync_spi++;return -1;}
        if(!(st.irq&LR20XX_IRQ_RX_DONE))return 0;
        lr20xx_clear_irq(LR20XX_IRQ_ALL);
        tv_pending=true;
    }
    uint16_t level=0;
    if(lr20xx_get_rx_fifo_level(&level)!=ESP_OK){sync_spi++;tv_sync_rx();return -1;}
    if(level<n){tv_pending=false;return 0;}
    /* Full: it stopped part way into a packet, so the stride is lost. */
    if(level>=TV_FIFO_SIZE){tv_overflows++;sync_long++;tv_sync_rx();return -1;}
    const unsigned k=level/n;
    if(k>tv_backlog_max)tv_backlog_max=k;
    if(k>1)tv_multi++;
    if(lr20xx_read_rx_fifo(buf,n)!=ESP_OK){tv_sync_rx();return -1;}
    /* Signal strength on every 32nd packet (each one while scanning): the
       status is the newest packet's, close enough for the meter. */
    static float rssi=-200;
    static unsigned every;
    if(tv_scan.active||!(every++&31)||rssi<=-199){
        lr20xx_flrc_pkt_status_t info;
        uint32_t gain=0;
        if(lr20xx_get_flrc_packet_status(&info)==ESP_OK){
            rssi=info.rssi_avg_dbm;
            if(k==1&&lr20xx_read_reg32(0xF30154u,&gain)==ESP_OK){
                tv_look.n=1;tv_look.rssi=(int)(rssi*2);tv_look.sync=(int)(info.rssi_sync_dbm*2);
                tv_look.hz=info.freq_offset_hz;tv_look.gain=gain>>20&15;
            }
        }
    }
    *r=rssi;
    const uint32_t us=(uint32_t)(esp_timer_get_time()-t0);
    if(us>tv_service_max)tv_service_max=us;
    return n;
}
void tv_rx_wake_report(void)
{
    printf("TVLAB fifo %d %u %u %u %u %u %u\n",tv_big,tv_backlog_max,tv_multi,tv_overflows,tv_resyncs,
           tv_big_fail,(unsigned)tv_service_max);
    /* TVLAB loss crc near slip, then good and damaged: looks, level and sync
       level in half dB, offset in Hz, gain step in tenths; quiet: looks, mean, max. */
    printf("TVLAB loss %u %u %u",tv_bad_crc,tv_bad_near,tv_bad_slip);
    for(int i=0;i<2;i++){
        const int n=tv_seen[i].n?(int)tv_seen[i].n:1;
        printf(" | %u %d %d %d %d",tv_seen[i].n,(int)(tv_seen[i].rssi/n),(int)(tv_seen[i].sync/n),
               (int)(tv_seen[i].hz/n),(int)(tv_seen[i].gain*10/n));
    }
    printf(" | %u %d %d\n",tv_quiet_n,(int)(tv_quiet_sum/(tv_quiet_n?(int)tv_quiet_n:1)),tv_quiet_max);
}
/* The fast capture clock for the session, and the FIFO read size with it.
   The bus stays locked to the receiver until tv_clock_off. */
static bool tv_clock_on(bool first)
{
    if(!ls_lora_hw_lock_wait())return false;
    ls_lora_hw_session(true);
    if(first){
        ls_lora_hw_capture_set_dma(false);
        ls_lora_hw_capture_set_hz(26666666);
    }
    s_rx_chunk=TV_FIFO_CHUNK;
    return ls_lora_hw_capture_fast(true)==ESP_OK;
}
static void tv_clock_off(void)
{
    if(!ls_lora_hw_locked_by_me())return;
    ls_lora_hw_capture_fast(false);
    s_rx_chunk=0;
    ls_lora_hw_session(false);
    ls_lora_hw_unlock();
}
/* While TV plays the board is TV's: Time Machine's worker sleeps and the
   search for a BLE head stops (a connected head stays). Both come back when
   the task ends. Weak: builds without them still link. */
#pragma weak ls_tm_quiet
#pragma weak ble_link_quiet
void ls_tm_quiet(bool on);
void ble_link_quiet(bool on);
static void tv_quiet(bool on)
{
    if(ls_tm_quiet)ls_tm_quiet(on);
    if(ble_link_quiet)ble_link_quiet(on);
}
static void tv_ring(void *arg)
{
    uint8_t buf[TV_WIRE+8];
    int64_t yield=esp_timer_get_time(),last=yield,valid=yield,heard=yield,packet=yield;
    ls_lora_set_burst_mode(true);
    tv_quiet(true);
    tv_backlog_max=tv_multi=tv_overflows=tv_resyncs=tv_big_fail=0;tv_service_max=0;
    if(!tv_clock_on(true))tv_quit=true;
    else tv_big=tv_fifo_big();
    while(!tv_quit){
        float r=-200;
        int n=tv_poll(buf,&r);
        int64_t now=esp_timer_get_time();
        if(n<0)tv_fault++;
        if(n>0){last=packet=now;tv_air_drop(&tv_air_look);}
        if(now-last>40000){
            float quiet;
            if(lr20xx_get_rssi_inst(&quiet)==ESP_OK){
                const int v=(int)(quiet*2);
                if(!tv_quiet_n++||v>tv_quiet_max)tv_quiet_max=v;
                tv_quiet_sum+=v;
                if(!tv_scan.active)tv_air_read(&tv_air_look,&tv_air,now,packet,v,tv_bad);
            }
            sync_idle++;tv_sync_rx();last=now;
        }
        if(n>=12){
            uint32_t seq,crc;
            memcpy(&seq,buf+4,4);memcpy(&crc,buf+n-4,4);
            if(r*2>tv_peak)tv_peak=(int)(r*2);
            const bool damaged=memcmp(buf,"LSTV",4)||crc!=esp_rom_crc32_le(0,buf,n-4);
            if(tv_look.n){
                tv_seen[damaged].n++;tv_seen[damaged].rssi+=tv_look.rssi;tv_seen[damaged].sync+=tv_look.sync;
                tv_seen[damaged].hz+=tv_look.hz;tv_seen[damaged].gain+=tv_look.gain;tv_look.n=0;
            }
            if(damaged){
                tv_bad++;tv_damaged(buf);
                /* In the big FIFO a damaged packet still takes its 192 bytes:
                   only a wrong start means the stride is lost. */
                if(!tv_big||memcmp(buf,"LSTV",4))tv_sync_rx();
            }
            else{
                if(!tv_count){tv_first=seq;tv_t0=now;}
                else if(seq>tv_last+1&&seq-tv_last<100000){
                    unsigned gap=seq-tv_last-1;
                    if(gap>sync_gap)sync_gap=gap;
                    if(gap>=8)sync_outages++;
                }
                if(!tv_band_packets)tv_band_start=seq;
                tv_band_packets++;tv_band_last=seq;
                heard=valid=now;tv_last=seq;tv_t1=now;tv_count++;
                int v=(int)(r*2);
                tv_sum+=v;
                if(tv_scan.active)scan_packet(buf,n,r,now);else tv_post(buf,n,v);
                if(v>tv_peak)tv_peak=v;
            }
        }
        /* The FIFO can stick empty after an overrun. Recreate the
           receive-only session if a short re-arm did not recover sync. */
        bool advance=tv_scan.active&&(now>=tv_scan.until||now>=tv_scan.deadline);
        if((advance||(!tv_scan.active&&now-valid>320000))&&!tv_quit){
            tv_clock_off();
            ls_lora_set_burst_mode(false);
            ls_lora_fsk_end();
            tv_retunes++;
            if(advance)scan_step(now);
            /* The module writes the knobs from the UI task. */
            else if(__atomic_load_n(&tv_knobs.search_on_loss,__ATOMIC_RELAXED)&&
                    now-heard>1000LL*__atomic_load_n(&tv_knobs.lock_timeout_ms,__ATOMIC_RELAXED)){
                heard=now;tv_air_drop(&tv_air_look);
                tv_cfg.freq_hz=tv_cfg.freq_hz<1000000000u?tv_home_high:tv_home_low;
                tv_band_packets=tv_band_start=tv_band_last=0;
                tv_epoch++;
            }
            while(!tv_quit&&ls_lora_fsk_begin(&tv_cfg)!=ESP_OK){
                if(tv_scan.active){scan_step(esp_timer_get_time());continue;}
                vTaskDelay(pdMS_TO_TICKS(150));
            }
            if(tv_quit){ls_lora_fsk_end();tv_quiet(false);tv_running=false;vTaskDelete(NULL);return;}
            ls_lora_set_burst_mode(true);
            if(!tv_clock_on(false))tv_quit=true;
            else tv_big=tv_fifo_big();
            valid=esp_timer_get_time();
            if(tv_scan.active)tv_scan.until=valid+42000;
        }
        /* Let IDLE and the USB console run in frame gaps. With the big FIFO
           the task drains what is there and sleeps a tick when it is empty. */
        if(tv_big?(n==0||now-yield>75000):
           ((n>0&&now>yield)||now-yield>75000||(now-last>3300&&now-yield>1800))){
            vTaskDelay(1);yield=now;
        }
    }
    tv_clock_off();
    ls_lora_set_burst_mode(false);
    ls_lora_fsk_end();
    tv_quiet(false);
    tv_running=false;
    vTaskDelete(NULL);
}
/* Tune the receiver and start its task. `high` is the 2.4 GHz band; the
   other band's home is where search-on-loss looks. The module calls this
   under its TV gate, with its own buffers ready and tv_screen set. */
esp_err_t tv_rx_begin(uint32_t hz,bool high)
{
    if(tv_running)return ESP_ERR_INVALID_STATE;
    if(!tvq)tvq=ls_mem_plain(heap_caps_calloc(TVQ,sizeof(*tvq),MALLOC_CAP_SPIRAM));
    if(!tvq)return ESP_ERR_NO_MEM;
    tv_cfg=(ls_fsk_cfg_t){.freq_hz=hz,.sync_word=TV_SYNC_WORD,.sync_bits=32,
        .payload_bytes=TV_WIRE,.preamble_bits=32,.power_dbm=TV_POWER_DBM,.flrc=2,.flrc_cr=2};
    tv_home_low=high?915000000u:hz;
    tv_home_high=high?hz:2445000000u;
    sync_short=sync_long=sync_spi=sync_idle=sync_gap=sync_outages=0;
    tv_epoch=tv_band_packets=tv_band_start=tv_band_last=0;
    tv_retunes=0;tv_head=tv_tail=tv_drop=0;
    tv_quit=false;
    tv_sum=tv_t0=tv_t1=0;
    tv_count=tv_first=tv_last=tv_bad=tv_fault=0;tv_peak=-400;
    memset(tv_seen,0,sizeof(tv_seen));tv_look.n=0;
    tv_bad_crc=tv_bad_near=tv_bad_slip=tv_quiet_n=0;tv_quiet_sum=0;tv_quiet_max=0;
    memset(&tv_air,0,sizeof(tv_air));tv_air_drop(&tv_air_look);
    esp_err_t e=ls_lora_fsk_begin(&tv_cfg);
    if(e)return e;
    tv_running=true;
    if(xTaskCreatePinnedToCore(tv_ring,"tvrx",6144,NULL,8,NULL,0)!=pdPASS){
        tv_running=false;ls_lora_fsk_end();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
esp_err_t tv_rx_end(void)
{
    tv_quit=true;tv_scan.active=false;
    int64_t deadline=esp_timer_get_time()+2000000;
    while(tv_running){
        if(esp_timer_get_time()>=deadline)return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    return ESP_OK;
}
void tv_rx_counts(tv_rx_counts_t *o)
{
    *o=(tv_rx_counts_t){.freq_hz=tv_cfg.freq_hz,.rate_bps=ls_lora_flrc_kbps(tv_cfg.flrc)*1000u,
        .retunes=tv_retunes,.epoch=tv_epoch,.band_packets=tv_band_packets,.band_start=tv_band_start,
        .band_last=tv_band_last,.count=tv_count,.first=tv_first,.last=tv_last,.bad=tv_bad,
        .fault=tv_fault,.peak=tv_peak,.sum=tv_sum,.span_us=tv_t1-tv_t0,.sync_short=sync_short,
        .sync_long=sync_long,.sync_spi=sync_spi,.sync_idle=sync_idle,.sync_gap=sync_gap,
        .sync_outages=sync_outages,.air=tv_air};
}
/* Engine set-up stays here: the drivers own DMA channels and interrupts. */
void *tv_hw_jpeg(void)
{
    static jpeg_decoder_handle_t h;
    jpeg_decode_engine_cfg_t e={.timeout_ms=60};
    if(!h&&jpeg_new_decoder_engine(&e,&h)!=ESP_OK)h=NULL;
    return h;
}
void *tv_hw_ppa(void)
{
    static ppa_client_handle_t c;
    ppa_client_config_t cfg={.oper_type=PPA_OPERATION_SRM};
    if(!c&&ppa_register_client(&cfg,&c)!=ESP_OK)c=NULL;
    return c;
}
esp_err_t tv_hw_jpeg_encode(const void *fmt,const uint8_t *in,uint32_t in_size,
                            uint8_t *out,uint32_t out_cap,uint32_t *out_size)
{
    jpeg_encode_engine_cfg_t cfg={.timeout_ms=100};
    jpeg_encoder_handle_t enc=NULL;
    esp_err_t err=jpeg_new_encoder_engine(&cfg,&enc);
    if(err==ESP_OK){
        err=jpeg_encoder_process(enc,fmt,in,in_size,out,out_cap,out_size);
        jpeg_del_encoder_engine(enc);
    }
    return err;
}
