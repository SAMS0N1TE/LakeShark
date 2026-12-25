/* Soundtracks of PC studio channels (tv_music_sei.inc). av_submit takes the
 * packets out of each group as it arrives; this task decodes them on core 0
 * below the radio and the picture tasks, straight to 16 kHz, so one group
 * gives one 1600-sample block for the sound scheduler (tv_sync.inc), the
 * same as a station's own sound. Nothing runs for channels without it. */
#include "tv_music_sei.inc"
#include "tv_opus.h"
#define MUSIC_Q 8
typedef struct {
    unsigned epoch;
    uint16_t stamp;
    uint8_t b[MUSIC_BYTES];
} music_unit;
static music_unit *music_q;
static unsigned music_head,music_tail;
static TaskHandle_t music_task;
/* Ends with the AVC tasks (av_quit, tv_lab_release): its stack is internal RAM. */
static bool music_gone;
static unsigned music_units,music_bad,music_over,music_us,music_us_max,music_stack,music_saved;
static EXT_RAM_BSS_ATTR int16_t music_pcm[MUSIC_PACKETS*320];
static void music_heard(void);   /* tv_receiver_mux.inc */
static void music_loop(void *unused)
{
    OpusDecoder *dec=NULL;
    unsigned session=~0u;
    uint16_t expected=0;
    for(;;){
        const unsigned tail=__atomic_load_n(&music_tail,__ATOMIC_RELAXED);
        if(tail==__atomic_load_n(&music_head,__ATOMIC_ACQUIRE)){
            if(__atomic_load_n(&av_quit,__ATOMIC_ACQUIRE)){
                if(dec)opus_decoder_destroy(dec);
                __atomic_store_n(&music_gone,true,__ATOMIC_RELEASE);
                vTaskDelete(NULL);
            }
            ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(500));
            continue;
        }
        const music_unit *m=music_q+tail%MUSIC_Q;
        if(m->epoch==__atomic_load_n(&av_epoch,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&av_quit,__ATOMIC_ACQUIRE)){
            if(!dec){
                int err=0;
                dec=opus_decoder_create(16000,1,&err);
            }
            int bad=0;
            const int64_t t0=esp_timer_get_time();
            if(dec){
                /* The scheduler fills a lost group's slot (sync_conceal).
                   Up to three lost groups the decoder runs its own loss
                   concealment over them, so the next packet carries on
                   from where the sound would be; a longer break or a new
                   channel starts it afresh. */
                const int lost=(int16_t)(m->stamp-expected);
                if(m->epoch==session&&lost>0&&lost<=300&&lost%100==0){
                    for(int f=0;f<lost/20;f++)opus_decode(dec,NULL,0,music_pcm,320,0);
                }else if(m->epoch!=session||lost)opus_decoder_ctl(dec,OPUS_RESET_STATE);
                for(int i=0;i<MUSIC_PACKETS;i++){
                    int16_t *at=music_pcm+320*i;
                    if(opus_decode(dec,m->b+MUSIC_PACKET*i,MUSIC_PACKET,at,320,0)!=320){
                        memset(at,0,320*sizeof *at);bad++;
                    }
                }
            }else bad=MUSIC_PACKETS;
            session=m->epoch;expected=m->stamp+100;
            const unsigned us=esp_timer_get_time()-t0;
            /* tv_lab_release holds the lock while it waits for this task to
               end, so the block is dropped once it has asked. */
            bool held=false;
            while(!(held=tv_try_gate())&&!__atomic_load_n(&av_quit,__ATOMIC_ACQUIRE))vTaskDelay(1);
            if(!held){__atomic_store_n(&music_tail,tail+1,__ATOMIC_RELEASE);continue;}
            music_us=us;if(us>music_us_max)music_us_max=us;
            music_bad+=bad;
            if(bad<MUSIC_PACKETS&&m->epoch==__atomic_load_n(&av_epoch,__ATOMIC_ACQUIRE)){
                /* A block the station sent as its own sound keeps it. */
                timed_audio *a=sync_entry(m->stamp,false);
                if(!a||!a->n)a=sync_entry(m->stamp,true);
                if(a&&!a->n){
                    memcpy(a->pcm,music_pcm,sizeof music_pcm);
                    a->n=MUSIC_PACKETS*320;
                    for(int i=0;i<a->n;i++)level_sample(music_pcm[i],16000);
                    music_heard();
                    music_units++;
                }
            }
            /* Play it now if its slot is due: the UI task (core 1, near full
               while TV runs) is not the only one that feeds the speaker. */
            sync_service();
            music_stack=uxTaskGetStackHighWaterMark(NULL);
            tv_ungate();
        }
        __atomic_store_n(&music_tail,tail+1,__ATOMIC_RELEASE);
    }
}
/* From av_submit, under the TV lock: a group's packets for the task. */
static void music_push(unsigned epoch,uint16_t stamp,const uint8_t b[MUSIC_BYTES])
{
    if(!music_q)music_q=ls_mem_plain(heap_caps_calloc(MUSIC_Q,sizeof(music_unit),MALLOC_CAP_SPIRAM));
    if(!music_q)return;
    if(__atomic_exchange_n(&music_gone,false,__ATOMIC_ACQ_REL))music_task=NULL;
    /* Above the picture colour task (3): a group decoded behind it came out
       after its 220 ms slot and was filled over (25 a minute on CH 03). It
       takes 14 ms of the core each 100 ms; the radio (8) stays above. */
    if(!music_task&&xTaskCreatePinnedToCore(music_loop,"tvmusic",6144,NULL,4,&music_task,0)!=pdPASS){
        music_task=NULL;return;
    }
    const unsigned h=__atomic_load_n(&music_head,__ATOMIC_RELAXED);
    if(h-__atomic_load_n(&music_tail,__ATOMIC_ACQUIRE)>=MUSIC_Q){music_over++;return;}
    music_unit *m=music_q+h%MUSIC_Q;
    m->epoch=epoch;m->stamp=stamp;memcpy(m->b,b,MUSIC_BYTES);
    __atomic_store_n(&music_head,h+1,__ATOMIC_RELEASE);
    xTaskNotifyGive(music_task);
}
/* av_submit: a studio channel's group loses its SEI here (the decoder
   would skip it anyway) and its sound goes to the task. */
static void music_from(av_unit *u)
{
    if(u->size<8)return;
    const unsigned first=u->p[2]+(u->p[3]<<8);
    if(first<MUSIC_AT||8+first>u->size)return;
    uint8_t b[MUSIC_BYTES];
    const unsigned cut=music_take(u->p+8,first,b);
    if(!cut)return;
    u->size=8+music_cut(u->p+8,u->size-8,cut);
    u->p[2]=(first-cut)&255;u->p[3]=(first-cut)>>8;
    memset(u->p+u->size,0,64);
    music_push(u->epoch,u->stamp,b);
}
/* A group the parity could not repair still carries its soundtrack when
   the fragments holding the first picture's SEI came in whole (it sits in
   the first 240 bytes, fragments 0 and 1): play it rather than fill the
   slot. Only received fragments count; nothing was repaired into them. */
static void music_salvage(void)
{
    if((tv_part!=7&&tv_part!=8)||!tv_n||tv_seen[0]!=1||tv_bits[0]!=3||(tv_period!=100&&tv_period!=125))return;
    unsigned have=0;
    for(int i=0;i<tv_n&&tv_seen[i]==1;i++)have+=(unsigned)tv_stride;
    if(have<8+MUSIC_AT)return;
    unsigned first=tv_bits[2]+(tv_bits[3]<<8);
    if(first>have-8)first=have-8;
    uint8_t b[MUSIC_BYTES];
    if(!music_take(tv_bits+8,first,b))return;
    music_push(av_epoch,tv_stamp,b);
    music_saved++;
}
static void music_status(void)
{
    printf("TVLAB music %u %u %u %u %u %u %d %u\n",music_units,music_bad,music_over,music_us,music_us_max,
        music_stack,music_task!=NULL,music_saved);
}
