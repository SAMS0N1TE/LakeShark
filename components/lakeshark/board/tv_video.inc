/* One producer on the radio core (the firmware's receive task fills the
 * ring, tv_rx.h), one consumer in the TUI. */
#include "driver/jpeg_decode.h"
#include "../core/ls_mem_plain.h"
#include "esp_heap_caps.h"
#include "tv_frames.inc"
static jpeg_decoder_handle_t tv_jpeg;
static uint8_t *tv_bits,*tv_rgb;
static size_t tv_cap,tv_out;
static unsigned tv_first_ms;
static int tv_id=-1,tv_part,tv_n,tv_g,tv_size,tv_stride,tv_width;
#include "tv_erasure.h"
static bool tv_cauchy;
static unsigned tv_rs_groups,tv_rs_fixed,tv_rs_failed,tv_rs_multi,tv_rs_peak,tv_rs_xor_fail;
static uint8_t tv_seen[256];
static unsigned tv_fixed,tv_lost,tv_decerr,tv_full,tv_half,tv_mask,tv_dec_us;
static int tv_h,tv_m,tv_s,tv_heat,tv_db;
static uint32_t tv_packets,tv_missed,tv_num,tv_lastms;
static uint32_t tv_sorts[TV_SORTS];
#include "tv_tiles.inc"
static int tv_dec(void)
{
    jpeg_decode_picture_info_t info;
    if(jpeg_decoder_get_info(tv_bits,tv_size,&info)!=ESP_OK)return -1;
    if(!((info.width==576&&info.height==160)||(info.width==288&&info.height==80)))return -2;
    const jpeg_decode_cfg_t cfg={.output_format=JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order=JPEG_DEC_RGB_ELEMENT_ORDER_BGR,.conv_std=JPEG_YUV_RGB_CONV_STD_BT601};
    uint32_t used=0;
    int e=jpeg_decoder_process(tv_jpeg,&cfg,tv_bits,tv_size,tv_rgb,tv_out,&used);
    if(e||used<info.width*info.height*2)return -3;
    tv_width=info.width;
    uint16_t *src=(uint16_t *)tv_rgb;
    frame_stage(tv_id,tv_part,info.width,info.height,src);
    return 0;
}
#include "audio_out.h"
/* Independent PCM blocks, even when the speaker is muted. A completed
   programme loop gets an end-to-end CRC for comparison to the master. */
static uint32_t sound_n,sound_crc,sound_last_crc,sound_last_n,sound_loops,sound_rms,sound_blocks;
static int sound_id=-1;
static uint32_t tv_incomplete,tv_audio_ms;
static float tv_pps,tv_loss_pct,tv_fps;
/* Keep a moving 2000 ms interval for all three instruments. Account
 * packet gaps at the first packet proving a sequence was missed. */
typedef struct {uint16_t n,gap;} meter_bin;
static meter_bin *meter_bins;
static uint32_t meter_zero,meter_at_ms,meter_slot,meter_rx,meter_lost;
static void meter_clear(uint32_t ms)
{
    meter_zero=meter_at_ms=ms;
    meter_slot=meter_rx=meter_lost=0;
    tv_pps=tv_loss_pct=tv_fps=0;
    if(meter_bins)memset(meter_bins,0,sizeof(*meter_bins)*2000);
}
static void meter_advance(uint32_t ms)
{
    if(ms-meter_at_ms>=2000){
        meter_clear(ms);meter_zero=ms-2000;return;
    }
    for(;meter_at_ms!=ms;meter_at_ms++){
        meter_slot=(meter_slot+1)%2000;
        meter_bin *b=meter_bins+meter_slot;
        meter_rx-=b->n;meter_lost-=b->gap;
        *b=(meter_bin){0};
    }
}
static void tv_meter(void)
{
    if(!meter_bins)return;
    uint32_t now=esp_timer_get_time()/1000,dt=now-meter_zero;
    meter_advance(now);
    if(dt<1)return;
    if(dt>2000)dt=2000;
    tv_pps=meter_rx*1000.f/dt;
    tv_loss_pct=meter_rx+meter_lost?meter_lost*100.f/(meter_rx+meter_lost):0;
    tv_fps=last_two_seconds(now)*1000.f/dt;
}
#include "tv_tape.inc"
static void tv_gate(void);
static void tv_ungate(void);
static bool tv_try_gate(void);
#include "tv_sync.inc"
#include "tv_av.inc"
/* Pixel-art track. Expand the received changes into a private canvas,
 * then crop the 576x348 source to the same aperture as the JPEG shows. */
static bool pixel_sync;
static uint8_t pixel_next;
static uint16_t *pixel_canvas;
static int pixel_update(void)
{
    if(tv_size<5||!tv_period)return -1;
    bool music=tv_bits[3]=='S'||tv_bits[3]=='s';
    int first=5;
    if(music){
        if(tv_size<7)return -1;
        first=7+tv_bits[6]*8;
        if(first>tv_size)return -1;
    }
    if((tv_size-first)%5)return -1;
    if(!pixel_canvas)pixel_canvas=ls_mem_plain(heap_caps_calloc(96*58,2,MALLOC_CAP_SPIRAM));
    if(!pixel_canvas)return -1;
    if(tv_bits[3]=='K'||tv_bits[3]=='S')memset(pixel_canvas,0,96*58*2);
    else if((tv_bits[3]!='D'&&tv_bits[3]!='s')||!pixel_sync||pixel_next!=tv_bits[4]){
        pixel_sync=false;return -1;
    }
    pixel_sync=false;
    for(int i=first;i<tv_size;i+=5){
        unsigned at=tv_bits[i]+256*tv_bits[i+1],len=tv_bits[i+2];
        if(!len||at+len>96*58)return -1;
        uint16_t c=tv_bits[i+3]+256*tv_bits[i+4];
        for(unsigned k=0;k<len;k++)pixel_canvas[at+k]=c;
    }
    pixel_next=tv_bits[4]+1;pixel_sync=true;
    uint16_t *pic=(uint16_t*)tv_rgb;
    for(int y=0;y<320;y++){
        uint16_t *dst=pic+y*576;
        if(y&&(y+22)%6)memcpy(dst,dst-576,1152);
        else for(int x=0;x<96;x++){
            uint16_t c=pixel_canvas[(y+22)/6*96+x];
            for(int j=0;j<6;j++)*dst++=c;
        }
    }
    tv_width=576;
    frame_stage(tv_id,0,576,160,pic);
    frame_stage(tv_id,1,576,160,pic+576*160);
    if(music&&score_render(tv_bits+5,first-5))sync_target(tv_stamp,pace_ms?pace_due:esp_timer_get_time());
    return 1;
}
#include "tv_receiver_mux.inc"
#include "tv_timeshift.inc"
static void tv_audio(void)
{
    if(tv_size>2000||tv_size<100)return;
    audio_begin();
    sound_crc=esp_rom_crc32_le(sound_crc,tv_bits,tv_size);
    sound_n+=tv_size;
    static int16_t last;
    int16_t samples[320];
    unsigned power=0;
    for(int a=0;a<tv_size;a+=160){
        int n=tv_size-a>160?160:tv_size-a;
        for(int i=0;i<n;i++){
            int x=(int)tv_bits[a+i]-128;
            power+=x*x;
            int16_t y=x*180;level_sample(y,8000);
            samples[2*i]=(last+y)/2;
            samples[2*i+1]=last=y;
        }
        sound_output(samples,2*n,a==0);
    }
    sound_rms=sqrtf((float)power/tv_size)*180;
    if(!tv_silent&&!audio_is_muted())audio_out_play_now();
}
/* On a missing delta the last good composite is still readable. In
 * strict mode require a new key. Diagnostics mark stale tiles instead. */
static void tv_damage(void)
{
    tv_lost++;
    if(tv_part!=3||!tv_has_key||!tv_canvas)return;
    if(tv_knobs.conceal==0){tv_has_key=false;return;}
    if(tv_knobs.conceal!=2)return;
    unsigned w=tv_width,h=w==576?320:160,cols=w/16;
    if(w!=576&&w!=288)return;
    uint16_t *tmp=(uint16_t *)tv_rgb;
    memcpy(tmp,tv_canvas,w*h*2);
    for(unsigned i=0;i<cols*(h/16);i++){
        if(tv_seen[0]&&!(tv_bits[6+i/8]&(1u<<(i%8))))continue;
        for(unsigned j=0;j<16;j++){
            unsigned at=((i/cols)*16+j)*w+(i%cols)*16;
            tmp[at+j]=tmp[at+15-j]=0xf81f;
        }
    }
    frame_stage(tv_id,0,w,h/2,tmp);
    frame_stage(tv_id,1,w,h/2,tmp+w*h/2);
}
static void tv_flush_part(void)
{
    if(!tv_n)return;
    int d=tv_stride;
    if(tv_cauchy){
        int missing=0;
        for(int i=0;i<tv_n;i++)missing+=!tv_seen[i];
        tv_rs_groups++;
        if(missing){
            if(!tv_knobs.use_parity){music_salvage();tv_damage();return;}
            /* Count the same erasures against the old XOR lanes. */
            for(int k=0;k<tv_g;k++){
                int lost=!tv_seen[tv_n+k];
                for(int i=k;i<tv_n;i+=tv_g)lost+=!tv_seen[i];
                if(lost>1){tv_rs_xor_fail++;break;}
            }
            int64_t start=esp_timer_get_time();
            int n=tv_rs_recover(tv_bits,tv_seen,tv_n,tv_g,d);
            uint32_t dt=esp_timer_get_time()-start;
            if(dt>tv_rs_peak)tv_rs_peak=dt;
            if(n<0){tv_rs_failed++;music_salvage();tv_damage();return;}
            tv_rs_multi+=n>1;tv_rs_fixed+=n;tv_fixed+=n;
        }
    }else for(int k=0;k<tv_g;k++){
        int erased=-1;
        for(int i=k;i<tv_n;i+=tv_g)if(!tv_seen[i]){
            if(erased>=0){music_salvage();tv_damage();return;}
            erased=i;
        }
        if(erased<0)continue;
        if(!tv_knobs.use_parity||!tv_seen[tv_n+k]){music_salvage();tv_damage();return;}
        uint8_t *dst=tv_bits+d*erased;
        memcpy(dst,tv_bits+d*(tv_n+k),d);
        for(int i=k;i<tv_n;i+=tv_g)if(i!=erased)
            for(int j=0;j<d;j++)dst[j]^=tv_bits[i*d+j];
        tv_seen[erased]=2;tv_fixed++;
    }
    int64_t t=esp_timer_get_time();
    if(tv_part==8||tv_part==7){
        if(score_av()&&av_submit())tv_mask=3;
        else tv_damage();
        return;
    }
    if(tv_part==2){tv_audio();return;}
    if(tv_part==4){tv_ima();return;}
    int decoded=tv_part==3?(tv_size>=5&&!memcmp(tv_bits,"P06",3)?
        pixel_update():tv_update_tiles()):tv_dec();
    if(decoded<0)tv_decerr++;
    else if(decoded==2)return;
    else if(decoded==1){
        if(!tv_full)tv_first_ms=esp_timer_get_time()/1000;
        tv_mask=3;tv_half+=2;tv_full++;
    }
    else{tv_half++;tv_mask|=1u<<tv_part;if(tv_mask==3){if(!tv_full)tv_first_ms=esp_timer_get_time()/1000;tv_full++;}}
    tv_dec_us=esp_timer_get_time()-t;
}
static void tv_finish(void)
{
    tv_flush_part();
    tape_mark_part();
}
static void tv_accept(struct tv_pkt *pkt)
{
    const uint8_t *p=pkt->b;
    uint32_t seq;memcpy(&seq,p+4,4);
    int id=p[8]+256*p[9],part=p[10]&15,idx=p[11],size=p[12]+256*p[13],n=p[14],g=p[15],d=tv_stride;
    if(!n||n+g>255||idx>=n+g||size<1||size>n*d||(n+g)*d>tv_cap)return;
    unsigned gap=tv_packets&&seq>tv_num&&seq-tv_num<100000?seq-tv_num-1:0;
    tv_missed+=gap;
    meter_advance(esp_timer_get_time()/1000);
    meter_bin *bin=meter_bins+meter_slot;
    bin->n++;meter_rx++;
    if(gap>65535-bin->gap)gap=65535-bin->gap;
    meter_lost+=gap;bin->gap+=gap;
    tv_packets++;tv_num=seq;tv_db=pkt->db;
    tv_lastms=(uint32_t)(esp_timer_get_time()/1000);
    tv_heat=p[19];
    unsigned slot=p[10]>>4;
    if(!slot&&svc_slots==16)slot=16;
    tv_sorts[part==5||part==6?TV_SORT_GUIDE:slot&&slot!=selected+1u?TV_SORT_OTHER:idx>=n?TV_SORT_REPAIR:
             part==2||part==4||(slot&&services[selected].kind==TV_KIND_RADIO)?TV_SORT_SOUND:TV_SORT_PICTURE]++;
    if(slot){
        if(d!=168||slot>TV_LAB_MAX_CHANNELS)return;
        if(part==6){read_table(p+20);return;}
        if(slot!=selected+1)return;
        if(part==5){read_text(p+20);return;}

    }else{
        tv_h=p[16];tv_m=p[17];tv_s=p[18];
    }
    bool cauchy=part>=9&&part<=12;
    if(cauchy){
        const uint8_t kind[4]={8,7,4,3};
        if(!slot||n>TV_RS_N||g>TV_RS_G||d!=168)return;
        part=kind[part-9];
    }
    if((part>4&&part!=8&&part!=7)||!g)return;
    if(tv_id!=id||tv_part!=part){
        tv_finish();
        if(id!=tv_id){
            if(tv_id>=0&&(!slot||services[selected].kind==TV_KIND_VIDEO)){
                if(tv_mask!=3){tv_incomplete++;tape_push(false);}
                if(id>tv_id+1){
                    tv_incomplete+=id-tv_id-1;
                    for(int j=1;j<id-tv_id&&j<=TV_LAB_TAPE_ROWS;j++)tape_push(false);
                }
            }
            tv_mask=0;
        }
        if(!slot&&svc_slots==16)slot=16;
    if(slot){tv_stamp=p[16]+256*p[17];tv_period=p[18];}
        tv_id=id;tv_part=part;tv_n=n;tv_g=g;tv_size=size;tv_cauchy=cauchy;
        memset(tv_seen,0,sizeof(tv_seen));
    }
    if(n!=tv_n||g!=tv_g||size!=tv_size||cauchy!=tv_cauchy)return;
    memcpy(tv_bits+idx*d,p+20,d);tv_seen[idx]=1;
    if(idx==n+g-1){tv_finish();tv_n=0;}
}
/* The most the JPEG engine ever writes: a 576x320 picture, or a sheet of 720
   tiles, 256x720. Both are the same size. */
#define TV_RGB_BYTES (576*320*2)
_Static_assert(256*16*((576/16*(320/16)+15)/16)*2<=TV_RGB_BYTES,"a sheet of all tiles fits");
static bool tv_alloc(void)
{
    if(!meter_bins)meter_bins=ls_mem_plain(heap_caps_calloc(2000,sizeof(*meter_bins),MALLOC_CAP_SPIRAM));
    if(!meter_bins)return false;
    jpeg_decode_memory_alloc_cfg_t m={.buffer_direction=JPEG_DEC_ALLOC_INPUT_BUFFER};
    if(!tv_bits)tv_bits=jpeg_alloc_decoder_mem(65536,&m,&tv_cap);
    m.buffer_direction=JPEG_DEC_ALLOC_OUTPUT_BUFFER;
    if(!tv_rgb)tv_rgb=jpeg_alloc_decoder_mem(TV_RGB_BYTES,&m,&tv_out);
    if(!tv_jpeg)tv_jpeg=tv_hw_jpeg();
    if(!tv_jpeg||!tv_bits||!tv_rgb)return false;
    /* Last: the slots take what is left. */
    return frame_buffers();
}

/* Service and mode transitions are serialized. The receiver only feeds the
 * TUI (frame slots below): it never draws to the panel itself. */
static bool tv_pumping;
static void tv_gate(void)
{
    while(__atomic_test_and_set(&tv_pumping,__ATOMIC_ACQUIRE))vTaskDelay(1);
}
static void tv_ungate(void){__atomic_clear(&tv_pumping,__ATOMIC_RELEASE);}
static bool tv_try_gate(void){return !__atomic_test_and_set(&tv_pumping,__ATOMIC_ACQUIRE);}
bool tv_service(void)
{
    if(!tv_screen)return false;
    tv_gate();
    if(!tv_screen){tv_ungate();return false;}
    bool replay=tv_lab_playing();
    if(replay)rec_pump();
    for(int j=0;j<TVQ;j++){
        unsigned t=__atomic_load_n(&tv_tail,__ATOMIC_RELAXED);
        if(t==__atomic_load_n(&tv_head,__ATOMIC_ACQUIRE))break;
        if(!replay){
            if(ts.writer)rec_feed(tvq+t%TVQ);
            tv_accept(tvq+t%TVQ);
        }
        __atomic_store_n(&tv_tail,t+1,__ATOMIC_RELEASE);
    }
    sync_service();
    sound_fill();
    tv_meter();
    tv_ungate();
    return true;
}
static void tv_stats(void)
{
    /* Units are hundredths of packets/s, thousandths of one percent
       and hundredths of displayed fps. Avoid dtoa on the serial task. */
    tv_gate();
    tv_meter();
    unsigned received=meter_rx,miss=meter_lost,rate=tv_pps*100+.5f,raw=tv_loss_pct*1000+.5f;
    unsigned displayed=tv_fps*100+.5f,when=meter_at_ms,submitted=panel_total;
    tv_ungate();
    printf("TVLAB last2 %u %u %u %u %u %u %u %u\n",received,miss,rate,raw,displayed,
        when,submitted,(unsigned)uxTaskGetStackHighWaterMark(NULL));
    printf("TVLAB mux %u %u %u %u %u %u %u\n",svc_slots,services[selected].number,
        tv_stamp,tv_period,mux_gps,(unsigned)tv_repaired,(unsigned)tv_history.serial);
    av_status();
    printf("TVLAB tiles %u %u %u %u %u\n",tv_keyframes,tv_deltas,tv_wait_key,tv_tile_count,tv_compressed);
    tv_rx_counts_t rx;tv_rx_counts(&rx);
    printf("TVLAB band %u %u %u %u %u %u\n",(unsigned)(rx.freq_hz/1000000u),
        (unsigned)rx.epoch,(unsigned)rx.band_packets,(unsigned)rx.band_start,(unsigned)rx.band_last,(unsigned)tv_lastms);
    printf("TVLAB repair %u %u %u %u %u %u\n",tv_rs_groups,tv_rs_fixed,tv_rs_failed,
        tv_rs_multi,tv_rs_peak,tv_rs_xor_fail);
    printf("TVLAB retunes %u first_ms %u\n",(unsigned)rx.retunes,tv_first_ms);
    printf("TVLAB sound %lu %lu %lu %08lx %lu %d\n",(unsigned long)sound_blocks,(unsigned long)sound_loops,
        (unsigned long)sound_last_n,(unsigned long)sound_last_crc,(unsigned long)sound_rms,audio_is_muted());
    printf("TVLAB video %d %d %d %u %u %u %u %u %u %u %u %u %u %d %d %u %d %d %d\n",
        tv_screen,0,0,(unsigned)tv_packets,(unsigned)tv_missed,tv_fixed,tv_full,tv_half,tv_lost,tv_decerr,
        tv_dec_us,tv_drop,(unsigned)tv_num,tv_db,tv_width,(unsigned)(esp_timer_get_time()/1000),tv_heat,tv_id,tv_part);
}
