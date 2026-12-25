/* The radio runs on core 0. On core 1 the TUI drains the packet
 * queue, then the lower-priority AVC worker decodes without the TV lock. */
#include "driver/ppa.h"
#include "../core/ls_mem_plain.h"
#include "../tinyh264/h264bsd_decoder.h"
#include "tv_h264.h"
static ppa_client_handle_t av_ppa;
static bool av_small=true;
static bool av_turn_on=true;
static unsigned av_turn_us,av_turn_count,av_turn_fail;
extern int ls_tui_native_turn(void);
static bool av_buffers(void)
{
    if(!av_ppa)av_ppa=tv_hw_ppa();   /* the firmware registers the client */
    return av_ppa!=NULL;
}
static esp_err_t av_scale(uint8_t *pic,unsigned w,unsigned h,unsigned visible,uint16_t *av_rgb)
{
    if(!w||!h||w>576||h>320||!pic||!visible||visible>h)return ESP_ERR_INVALID_SIZE;
    /* DMA reads the decoded planes in place. Preserve their actual
       padded height for chroma offsets. */
    ppa_srm_oper_config_t cfg={
        .in={.buffer=pic,.pic_w=w,.pic_h=h,.block_w=w,.block_h=visible,
             .srm_cm=PPA_SRM_COLOR_MODE_YUV420,.yuv_range=PPA_COLOR_RANGE_LIMIT,
             .yuv_std=PPA_COLOR_CONV_STD_RGB_YUV_BT601},
        .out={.buffer=av_rgb,.buffer_size=576*324*2,.pic_w=av_small?384:576,.pic_h=av_small?216:324,
              .srm_cm=PPA_SRM_COLOR_MODE_RGB565},
        .scale_x=av_small?1.f:1.5f,.scale_y=av_small?1.f:1.5f,.mode=PPA_TRANS_MODE_BLOCKING
    };
    return ppa_do_scale_rotate_mirror(av_ppa,&cfg);
}

/* tinyh264 produces I420. PPA consumes pairs of packed rows with one
 * shared chroma byte for each pair of luma samples. Select the order
 * with an offscreen colour probe, independent of programme material. */
static uint8_t *av_yuv;
static int av_order=-1,av_diff;
static unsigned av_elapsed,av_pack_time,av_ppa_time,av_count;
static inline __attribute__((always_inline)) void av_pair(uint8_t *d,uint8_t c,uint8_t a,uint8_t b,int pos)
{
    if(pos==0){d[0]=c;d[1]=a;d[2]=b;}
    else if(pos==1){d[0]=a;d[1]=c;d[2]=b;}
    else{d[0]=a;d[1]=b;d[2]=c;}
}
static void __attribute__((optimize("O3"))) av_interleave(uint8_t *dst,const uint8_t *src,int order)
{
    const uint8_t *u=src+384*224,*v=u+192*112;
    if(order>=3){const uint8_t *t=v;v=u;u=t;}
    int pos=order%3;
    if(pos==0){
        /* Eight Y + four U (or V) bytes make exactly three aligned words. */
        for(unsigned row=0;row<216;row++){
            const uint32_t *y=(const uint32_t *)(src+384*row);
            const uint32_t *uv=(const uint32_t *)(((row&1)?v:u)+192*(row/2));
            uint32_t *p=(uint32_t *)(dst+576*row);
            for(unsigned k=0;k<48;k++){
                uint32_t c=*uv++,a=*y++,b=*y++;
                *p++=(c&255)|((a&65535)<<8)|((c&0xff00)<<16);
                *p++=(a>>16)|(c&0xff0000)|(b<<24);
                *p++=((b>>8)&255)|((c>>16)&0xff00)|(b&0xffff0000);
            }
        }
        return;
    }
    for(int j=0;j<108;j++){
        for(int x=0;x<192;x++){
            av_pair(dst,u[x],src[0],src[1],pos);
            av_pair(dst+576,v[x],src[384],src[385],pos);
            dst+=3;src+=2;
        }
        dst+=576;src+=384;u+=192;v+=192;
    }
}
static esp_err_t av_convert(uint8_t *src,uint16_t *out)
{
    if(!av_buffers())return ESP_ERR_NO_MEM;
    if(!av_yuv)av_yuv=ls_mem_plain(heap_caps_aligned_alloc(128,384*224*3/2,MALLOC_CAP_SPIRAM));
    if(!av_yuv)return ESP_ERR_NO_MEM;
    if(av_order<0){
        bool small=av_small;av_small=false;
        int best=999999;
        for(int i=0;i<6;i++){
            for(int y=0;y<216;y++)for(int x=0;x<192;x++){
                int y0=x<96?81:41, u=x<96?90:240,v=x<96?240:110;
                av_pair(av_yuv+576*y+x*3,((y&1)^(i/3))?v:u,y0,y0,i%3);
            }
            esp_err_t e=av_scale(av_yuv,384,224,216,out);
            if(e)return e;
            int err=0;
            for(int j=0;j<8;j++){
                unsigned r=out[576*20+j],b=out[576*20+500+j];
                err+=(31-(r>>11))+((r>>5)&63)+(r&31)+(b>>11)+((b>>5)&63)+(31-(b&31));
            }
            if(err<best){best=err;av_order=i;}
        }
        av_diff=best;av_small=small;
    }
    int64_t t0=esp_timer_get_time();
    av_interleave(av_yuv,src,av_order);
    int64_t t1=esp_timer_get_time();
    esp_err_t err=av_scale(av_yuv,384,224,216,out);
    av_pack_time+=t1-t0;av_ppa_time+=esp_timer_get_time()-t1;
    return err;
}

#define AV_Q 10
#define AV_BYTES 16384
typedef struct {
    unsigned epoch,size,period;
    uint16_t stamp;
    int logo;
    uint8_t p[AV_BYTES+64];
} av_unit;
static av_unit *av_q;
static TaskHandle_t av_task;
/* tv_lab_release asks both AVC tasks to end once their queues are empty:
   their 17 KB of stacks are internal RAM. av_submit starts them again. */
static bool av_quit,av_task_gone,av_output_gone;
static unsigned av_head,av_tail,av_epoch;
static unsigned av_over,av_wait,av_error,av_latest,av_queued,av_peak,av_keys;
#include "tv_music.inc"
static void av_reset(void)
{
    __atomic_add_fetch(&av_epoch,1,__ATOMIC_RELEASE);
    av_turn_us=av_turn_count=av_turn_fail=0;
    av_count=av_elapsed=av_pack_time=av_ppa_time=0;
    av_over=av_wait=av_error=av_latest=av_queued=av_peak=av_keys=0;
    music_units=music_bad=music_over=music_us=music_us_max=0;
}
static void av_status(void)
{
    printf("TVLAB rotate %u %u %u %d\n",av_turn_count,av_turn_us,av_turn_fail,ls_tui_native_turn());
    printf("TVLAB convert %d %d %u %u %u %u\n",av_order,av_diff,av_count,av_elapsed,av_pack_time,av_ppa_time);
    printf("TVLAB avc %u %u %u %u %u %u %u %u\n",av_queued,av_keys,av_wait,av_over,
        av_error,av_latest,av_peak,(unsigned)(av_head-av_tail));
    music_status();
}
/* No missed reference may enter the decoded stream. Until the next
 * independent picture keep showing the last intact image. */
static int av_decode(void *hd,uint8_t *src,unsigned bytes,uint8_t **out)
{
    /* Dimensions are updated on SPS changes, not on every P frame. */
    static u32 w,h;
    u32 left=bytes;
    int stalls=0;
    while(left){
        uint8_t *pic=NULL;
        u32 prev=left;
        u32 status=h264bsdDecode(hd,src+bytes-left,&left,&pic,&w,&h);
        if(status>=H264BSD_ERROR)return status;
        if(left>prev||(left==prev&&++stalls>3))return 10;
        if(left<prev)stalls=0;
        if(status==H264BSD_PIC_RDY&&pic){
            if(w!=384||h!=224)return 10000+w*1000+h;
            *out=pic;
        }
    }
    return *out?0:12;
}
/* Keep CPU1 decoding during colour conversion. CPU0 runs the lower
 * priority stage during the receive slack following complete packets. */
#define AV_STAGE 5
typedef struct {
    uint8_t pic[384*224*3/2];
    int64_t due,start;
    uint32_t epoch;
    int logo;
    uint16_t stamp;
    unsigned phase;
} av_stage;
static unsigned av_producer,av_consumer;
static av_stage *av_images;
static TaskHandle_t av_output;
static int av_rotate(int slot)
{
    int turn=ls_tui_native_turn();
    if(!av_turn_on||!turn)return 0;
    int64_t mark=esp_timer_get_time();
    if(!frames[slot].turned)frames[slot].turned=ls_mem_plain(heap_caps_aligned_alloc(128,576*324*2,MALLOC_CAP_SPIRAM));
    if(!frames[slot].turned){av_turn_fail++;return 0;}
    ppa_srm_oper_config_t cfg={
        .in={.buffer=av_yuv,.pic_w=384,.pic_h=224,.block_w=384,.block_h=216,
             .srm_cm=PPA_SRM_COLOR_MODE_YUV420,.yuv_range=PPA_COLOR_RANGE_LIMIT,
             .yuv_std=PPA_COLOR_CONV_STD_RGB_YUV_BT601},
        .out={.buffer=frames[slot].turned,.buffer_size=576*324*2,.pic_w=324,.pic_h=576,
              .srm_cm=PPA_SRM_COLOR_MODE_RGB565},
        .scale_x=1.5f,.scale_y=1.5f,
        .rotation_angle=turn>0?PPA_SRM_ROTATION_ANGLE_90:PPA_SRM_ROTATION_ANGLE_270,
        .mode=PPA_TRANS_MODE_BLOCKING
    };
    if(ppa_do_scale_rotate_mirror(av_ppa,&cfg)!=ESP_OK){av_turn_fail++;return 0;}
    av_turn_count++;av_turn_us+=esp_timer_get_time()-mark;
    return turn;
}
static int av_publish(av_stage *img)
{
    int rc=0;
    int slot=10;
    for(int retry=0;retry<75;retry++){
        if(img->epoch!=__atomic_load_n(&av_epoch,__ATOMIC_ACQUIRE))return 0;
        portENTER_CRITICAL(&frame_lock);
        for(slot=0;slot<10;slot++){
            if(!slot_idle(slot))continue;
            frames[slot].writing=true;break;
        }
        portEXIT_CRITICAL(&frame_lock);
        if(slot<10)break;
        vTaskDelay(1);
    }
    if(slot==10){av_over++;return 0;}
    uint16_t *out=frames[slot].pixels;
    if(av_convert(img->pic,out)!=ESP_OK)rc=13;
    frames[slot].turn=rc?0:av_rotate(slot);
    if(!rc&&img->logo>=0){
        stamp_logo(out,av_small?384:576,av_small?216:324,0,img->logo);
        if(frames[slot].turn)stamp_logo(frames[slot].turned,576,324,frames[slot].turn,img->logo);
    }
    tv_gate();
    if(!rc&&av_epoch==img->epoch&&tv_screen&&!img->phase)sync_target(img->stamp,img->due);
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&frame_lock);
    frames[slot].writing=false;
    if(!rc&&av_epoch==img->epoch&&tv_screen){
        if(!tv_full)tv_first_ms=now/1000;
        tv_width=av_small?384:576;tv_full++;tv_half+=2;
        tv_dec_us=now-img->start;av_elapsed+=tv_dec_us;av_count++;
        if(tv_dec_us>av_peak)av_peak=tv_dec_us;
        mark_interval(&arrival,now);
        if(img->due<now-5000)pace_late++;
        frames[slot].width=tv_width;frames[slot].height=av_small?216:324;
        frames[slot].stamp=img->stamp;frames[slot].phase=img->phase;
        frames[slot].due=img->due;frames[slot].pending=true;
    }
    portEXIT_CRITICAL(&frame_lock);
    tv_ungate();
    return rc;
}
static void av_convert_loop(void *arg)
{
    for(;;){
        unsigned r=__atomic_load_n(&av_consumer,__ATOMIC_RELAXED);
        if(r==__atomic_load_n(&av_producer,__ATOMIC_ACQUIRE)){
            if(__atomic_load_n(&av_quit,__ATOMIC_ACQUIRE)){
                __atomic_store_n(&av_output_gone,true,__ATOMIC_RELEASE);
                vTaskDelete(NULL);
            }
            ulTaskNotifyTake(pdTRUE,portMAX_DELAY);continue;
        }
        av_stage *img=av_images+r%AV_STAGE;
        int rc=av_publish(img);
        if(rc){
            tv_gate();
            if(av_epoch==img->epoch){av_error++;av_latest=rc;tv_decerr++;}
            tv_ungate();
        }
        __atomic_store_n(&av_consumer,r+1,__ATOMIC_RELEASE);
    }
}
static int av_picture(void *hd,av_unit *u,uint8_t *src,int bytes,int64_t due,int offset)
{
    int64_t start=esp_timer_get_time();
    uint8_t *pic=NULL;
    int rc=av_decode(hd,src,bytes,&pic);
    if(rc)return rc;
    unsigned w=__atomic_load_n(&av_producer,__ATOMIC_RELAXED);
    /* The sound can be SND_AHEAD_US in front, longer than the pictures that
       fit decoded: wait for room rather than drop every second one. The
       compressed units behind hold a second more, and once those run short
       (they carry the sound too) the picture is the one to go. */
    while(w-__atomic_load_n(&av_consumer,__ATOMIC_ACQUIRE)>=AV_STAGE){
        if(u->epoch!=__atomic_load_n(&av_epoch,__ATOMIC_ACQUIRE))return 0;
        if(__atomic_load_n(&av_quit,__ATOMIC_ACQUIRE)||
           __atomic_load_n(&av_head,__ATOMIC_ACQUIRE)-__atomic_load_n(&av_tail,__ATOMIC_RELAXED)>=AV_Q-1){
            av_over++;return 0;
        }
        vTaskDelay(1);
    }
    av_stage *img=av_images+w%AV_STAGE;
    img->start=start;img->due=due;img->epoch=u->epoch;
    img->stamp=u->stamp;img->phase=(1000*u->period*offset+1)/3;
    img->logo=u->logo;
    if(u->logo>0){
        unsigned i=((u->logo-1)*3+offset)*5/12;
        img->logo=i<24?i:23;
    }
    memcpy(img->pic,pic,sizeof(img->pic));
    __atomic_store_n(&av_producer,w+1,__ATOMIC_RELEASE);
    xTaskNotifyGive(av_output);
    return 0;
}
static void av_loop(void *unused)
{
    void *hd=NULL;
    bool synced=false;
    unsigned session=0;
    uint16_t expected=0;
    int64_t due=0;
    for(;;){
        unsigned tail=__atomic_load_n(&av_tail,__ATOMIC_RELAXED);
        if(tail==__atomic_load_n(&av_head,__ATOMIC_ACQUIRE)){
            if(hd&&(session!=__atomic_load_n(&av_epoch,__ATOMIC_ACQUIRE)||
                    __atomic_load_n(&av_quit,__ATOMIC_ACQUIRE))){
                h264bsdShutdown(hd);h264bsdFree(hd);hd=NULL;
            }
            if(__atomic_load_n(&av_quit,__ATOMIC_ACQUIRE)){
                __atomic_store_n(&av_task_gone,true,__ATOMIC_RELEASE);
                vTaskDelete(NULL);
            }
            ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(500));continue;
        }
        av_unit *u=av_q+tail%AV_Q;
        if(u->epoch==__atomic_load_n(&av_epoch,__ATOMIC_ACQUIRE)){
            if(u->epoch!=session){
                if(hd){h264bsdShutdown(hd);h264bsdFree(hd);hd=NULL;}
                session=u->epoch;synced=false;due=0;
            }
            bool key=u->p[1]&1;
            int64_t now=esp_timer_get_time();
            if(u->stamp!=expected){synced=false;due=0;}
            expected=u->stamp+u->period;
            if(!key&&!synced)av_wait++;
            else{
                if(key)av_keys++;
                if(!hd)hd=h264bsdAlloc();
                /* Pictures follow the sound's clock while sound runs, a late
                   one going out at once (the display shows the newest due);
                   without sound they keep their own pace from when decoding
                   starts. */
                const int64_t heard=sync_heard_at(u->stamp);
                if(heard>now-1000000&&heard<now+1000000)due=heard;
                else if(!due||due<now-50000||due>now+1000*(pace_ms+165))
                    due=now+1000*pace_ms;
                int rc=hd?0:14;
                unsigned pos=8;
                for(int i=0;i<3&&!rc;i++){
                    unsigned n=u->p[2+2*i]+(u->p[3+2*i]<<8);
                    if(!n||pos+n>u->size){rc=15;break;}
                    rc=av_picture(hd,u,u->p+pos,n,due+(1000*u->period*i+1)/3,i);
                    pos+=n;
                    if(u->epoch!=__atomic_load_n(&av_epoch,__ATOMIC_ACQUIRE))break;
                }
                due+=1000*u->period;synced=!rc;
                if(rc){
                    if(hd){h264bsdShutdown(hd);h264bsdFree(hd);hd=NULL;}
                    tv_gate();
                    if(av_epoch==session){av_error++;av_latest=rc;tv_decerr++;}
                    tv_ungate();
                }
            }
        }
        __atomic_store_n(&av_tail,tail+1,__ATOMIC_RELEASE);
        vTaskDelay(1);
    }
}
static bool av_submit(void)
{
    if(tv_size<12||tv_size>AV_BYTES||tv_bits[0]!=3||(tv_period!=100&&tv_period!=125))return false;
    if(!av_q)av_q=ls_mem_plain(heap_caps_calloc(AV_Q,sizeof(av_unit),MALLOC_CAP_SPIRAM));
    if(!av_q)return false;
    if(!av_images)av_images=ls_mem_plain(heap_caps_malloc(AV_STAGE*sizeof(av_stage),MALLOC_CAP_SPIRAM));
    if(!av_images)return false;
    /* A task that ended after tv_lab_release gave up waiting is started again. */
    if(__atomic_exchange_n(&av_output_gone,false,__ATOMIC_ACQ_REL))av_output=NULL;
    if(__atomic_exchange_n(&av_task_gone,false,__ATOMIC_ACQ_REL))av_task=NULL;
    if(!av_output&&xTaskCreatePinnedToCore(av_convert_loop,"tvcolor",5120,NULL,3,&av_output,0)!=pdPASS)return false;
    /* Either core: the UI keeps core 1 near full while TV plays, and the
       radio task no longer spins on core 0 (1000-byte FIFO). */
    if(!av_task&&xTaskCreatePinnedToCore(av_loop,"tvavc",12288,NULL,3,&av_task,tskNO_AFFINITY)!=pdPASS)return false;
    unsigned h=__atomic_load_n(&av_head,__ATOMIC_RELAXED);
    if(h-__atomic_load_n(&av_tail,__ATOMIC_ACQUIRE)>=AV_Q){av_over++;return false;}
    av_unit *u=av_q+h%AV_Q;
    u->logo=!station_logo?-1:tv_part==7?1+((tv_bits[1]&127)>>1):0;
    u->epoch=av_epoch;u->stamp=tv_stamp;u->size=tv_size;u->period=tv_period;
    memcpy(u->p,tv_bits,tv_size);memset(u->p+tv_size,0,64);
    music_from(u);
    av_queued++;
    __atomic_store_n(&av_head,h+1,__ATOMIC_RELEASE);
    xTaskNotifyGive(av_task);
    return true;
}
