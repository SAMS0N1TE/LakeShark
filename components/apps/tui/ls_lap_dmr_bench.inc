/* SPDX-License-Identifier: GPL-3.0-or-later
 * Foreground simplex voice. A held mic and a confirmed TTS clip share
 * the radio lease, slot scheduler, status handle and cancellation. */
#if defined(ESP_PLATFORM) && CONFIG_LS_TDP4_UNIVERSAL
#include "../../../app-sdk/include/lap_p25.h"
#ifdef M_LN2
#undef M_LN2 /* mbelib supplies its own value */
#endif
#include "../../lakeshark/board/ls_dmr_worker.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/idf_additions.h"
enum { DMR_BENCH_FORMAT=61, DMR_CLIP_MAX=10*LAP_AUDIO_RATE };
_Static_assert(DMR_CLIP_MAX<=STAR_DMR_QUEUE*320,"short DMR queue");
extern int ls_lap_dmr_prompt(const char *,const char *);
static struct {
    lap_dmr_bench_t request;
    unsigned epoch;
    uint64_t expires;
} dmr_prompts[LS_LAP_CONTEXTS];
typedef struct {
    lap_dmr_bench_t b;
    unsigned slot,epoch;
    int h,length,mic,gain;
    atomic_uint refreshed_ms;
    atomic_bool release,producer_done,stop,primed;
    uint32_t tuned;
    unsigned lost,late_ms;
    uint64_t deadline,began;
    unsigned why;            /* the producer's own reason for stopping */
    star_dmr_voice_t voice;
    int16_t pcm[];
} dmr_job_t;

extern int ls_lap_dmr_mic_read(unsigned,unsigned,int,int16_t *,int,unsigned *);
/* Published only while the TX handle owns the physical slot. Control calls
 * use the IO lock. Neither task borrows a pointer into card memory. */
static dmr_job_t *dmr_active[LS_LAP_CONTEXTS];

static bool dmr_permit(void *context,uint32_t hz)
{
    dmr_job_t *j=context;
    uint64_t now=now_us();
    if(j->mic) {
        /* The hold is a dead man's switch, not a frame clock: a drawing
           loop that misses a few frames under the transmitter's own load
           must not end the call. Three quarters of a second still stops
           it long before the thirty second limit. */
        bool releasing=atomic_load(&j->release);
        unsigned age=(unsigned)(now/1000)-atomic_load(&j->refreshed_ms);
        if(age>(releasing?1000u:750u) && age<0x80000000u) return false;
    }
    return hz==j->tuned && now<j->deadline &&
           atomic_load(&ls_lap_av_epochs[j->slot])==j->epoch &&
           !atomic_load(&p4_tx_slots[j->slot].cancel);
}
static void dmr_done(dmr_job_t *j,int e)
{
    lk();
    if(p4_tx_slots[j->slot].id==j->h) {
        lap_io_status_t *s=&p4_tx_slots[j->slot].status;
        if(p4_tx_slots[j->slot].cancel) e=LAP_IO_ECANCELLED;
        s->error=e;
        s->state=e==LAP_IO_ECANCELLED?LAP_IO_CANCELLED:e?LAP_IO_FAILED:LAP_IO_DONE;
    }
    dmr_active[j->slot]=NULL;
    atomic_store(&p4_physical_tx_slots[j->slot],false);
    ul();
    free(j);
}
/* Capture and encode outside the display loop and the timed SPI task.
 * Prefill two voice bursts, then let the producer follow the 16 kHz mic.
 * Release stops capture. The consumer sends the last superframe and LC. */
static void dmr_encode_mic(void *context)
{
    dmr_job_t *j=context;
    int16_t pcm[320];
    unsigned lost=0,seen=0;
    bool first=true;
    while(!atomic_load(&j->stop) && !star_dmr_voice_fault(&j->voice)) {
        if(!dmr_permit(j,j->tuned)) {
            j->why=STAR_DMR_CANCELLED;
            star_dmr_voice_abort(&j->voice,STAR_DMR_CANCELLED);
            break;
        }
        if(atomic_load(&j->release)) {
            if(!star_dmr_voice_finish(&j->voice))
                star_dmr_voice_abort(&j->voice,STAR_DMR_CODEC);
            break;
        }
        int n=ls_lap_dmr_mic_read(j->slot,j->epoch,j->mic,pcm,320,&lost);
        if(atomic_load(&j->release)) continue; /* close may race the last read */
        if(n<0) {
            j->why=STAR_DMR_UNDERRUN;
            star_dmr_voice_abort(&j->voice,STAR_DMR_UNDERRUN);
            break;
        }
        /* What went missing while the receiver closed was before the call. */
        if(first) {seen=lost;first=false;}
        if(lost!=seen) {
            j->lost+=lost-seen;
            if(!star_dmr_voice_gap(&j->voice,lost-seen)) {
                j->why=STAR_DMR_CODEC;
                star_dmr_voice_abort(&j->voice,STAR_DMR_CODEC);
                break;
            }
            seen=lost;
        }
        if(!n) {vTaskDelay(1);continue;}
        if(j->gain!=100) for(int i=0;i<n;i++) {
            int sample=pcm[i]*j->gain/100;
            pcm[i]=sample>32767?32767:sample< -32768?-32768:sample;
        }
        if(star_dmr_voice_write(&j->voice,pcm,n)!=n) {
            j->why=STAR_DMR_CODEC;
            star_dmr_voice_abort(&j->voice,STAR_DMR_CODEC);
            break;
        }
        if(j->voice.encoded>=6) atomic_store(&j->primed,true);
    }
    atomic_store(&j->producer_done,true);
    vTaskDeleteWithCaps(NULL);
}
/* The LR can have less than 24 KiB of contiguous internal RAM after
 * I/Q reception. Use the same external stack allocation as LR capture.
 * These workers use the normal SPI API and never run in an ISR. */
static BaseType_t dmr_worker(TaskFunction_t task,const char *name,unsigned stack,
                             dmr_job_t *j,unsigned priority)
{
    return xTaskCreatePinnedToCoreWithCaps(task,name,stack,j,priority,NULL,1,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
static void dmr_bench_task(void *context)
{
    dmr_job_t *j=context;
    const lap_dmr_bench_t *b=&j->b;
    star_dmr_voice_cfg_t cfg={
        .channel={STAR_DMR_MOBILE,1,b->cc},
        .call={b->source,b->destination,b->individual},
        .pcm_rate=LAP_AUDIO_RATE,.launch_delay_us=b->delay_us,.live=j->mic!=0
    };
    int e=LAP_IO_EIO;
    bool held=false,producer=false;
    if(!star_dmr_voice_init(&j->voice,&cfg)) goto done;
    if(j->mic) {
        if(dmr_worker(dmr_encode_mic,"dmr_mic",24576,j,9)!=pdPASS) {
            e=LAP_RX_ENOMEM;
            goto done;
        }
        producer=true;
        uint64_t ready_by=now_us()+1500000;
        while(!atomic_load(&j->primed)) {
            if(atomic_load(&j->producer_done) || now_us()>=ready_by || !dmr_permit(j,j->tuned)) goto done;
            vTaskDelay(1);
        }
    } else {
        for(int i=0;i<j->length;i+=320) {
            int n=j->length-i>320?320:j->length-i;
            if(!dmr_permit(j,j->tuned) || star_dmr_voice_write(&j->voice,j->pcm+i,n)!=n) goto done;
            if(i%3200==0) vTaskDelay(1);
        }
        if(!star_dmr_voice_finish(&j->voice)) goto done;
    }
    e=LAP_RX_EBUSY;
    if(ls_field_owned() || ls_lora_scanning() || lr_spec_center() || !dmr_permit(j,j->tuned)) goto done;
    ls_mesh_radio_hold(true);
    held=true;
    for(int i=0;i<200 && !ls_mesh_radio_held() && dmr_permit(j,j->tuned);i++) vTaskDelay(1);
    if(!ls_mesh_radio_held() || !dmr_permit(j,j->tuned) ||
       ls_field_owned() || ls_lora_scanning() || lr_spec_center()) goto done;
    lk();
    if(p4_tx_slots[j->slot].id==j->h) p4_tx_slots[j->slot].status.state=LAP_IO_RUNNING;
    ul();
    /* Let UI and decoder tasks run during the scheduler's tick waits,
     * without preempting the last microseconds of a timed SPI launch. */
    UBaseType_t priority=uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL,configMAX_PRIORITIES-2);
    e=nfm_tx_error(ls_dmr_voice_run_power(&j->voice,j->tuned,b->dbm,dmr_permit,j));
    vTaskPrioritySet(NULL,priority);
done:
    if(held) ls_mesh_radio_hold(false);
    if(producer) {
        atomic_store(&j->stop,true);
        while(!atomic_load(&j->producer_done)) vTaskDelay(1);
    }
    if(e || j->mic)
        ESP_LOG_LEVEL(e?ESP_LOG_WARN:ESP_LOG_INFO,"dmr",
                      "%s call %s %d: fault %u, why %u, %u bursts, %u frames, %u filled, %u samples lost, hold %u ms, %u ms",
                      j->mic?"mic":"speech",e?"ended":"sent",e,(unsigned)star_dmr_voice_fault(&j->voice),j->why,
                      j->voice.bursts,j->voice.encoded,j->voice.padded,j->lost,j->late_ms,
                      (unsigned)((now_us()-j->began)/1000));
    dmr_done(j,e);
    vTaskDeleteWithCaps(NULL);
}
static int dmr_start(const lap_dmr_bench_t *,unsigned,unsigned,int,int);
int ls_lap_dmr_bench(int op,const lap_dmr_bench_t *b)
{
    if(!speech_owner()) return LAP_RX_EACCES;
    if(!lap_dmr_bench_valid(b)) return LAP_RX_EINVAL;
    unsigned slot=ls_lap_context_index(),epoch=atomic_load(&ls_lap_av_epoch);
    if(op==LAP_DMR_BENCH_ASK || op==LAP_DMR_TTS_TAP) {
        if(b->dialog) return LAP_RX_EINVAL;
        int count=ls_lap_clip_block(b->clip,0,NULL,0);
        if(count<0) return count;
        if(!count || count>DMR_CLIP_MAX) return LAP_RX_EINVAL;
        if(op==LAP_DMR_TTS_TAP) {
            const bool armed=tap_open();
            if(!armed && (lap_ui_overlay() || !ls_lap_take_speech_tap())) return LAP_RX_EACCES;
            tap_permit.until=0;
            lk();
            dmr_prompts[slot].request=*b;
            dmr_prompts[slot].request.dialog=-1;
            dmr_prompts[slot].epoch=epoch;
            dmr_prompts[slot].expires=now_us()+1000000;
            ul();
            return 1;
        }
        char line[48],target[32];
        snprintf(line,sizeof line,"LOAD ONLY  %u.%05u MHz %ddBm",
                 (unsigned)(b->hz/1000000),(unsigned)(b->hz%1000000/10),(int)b->dbm);
        snprintf(target,sizeof target,"CC%d %s %u",(int)b->cc,b->individual?"ID":"TG",(unsigned)b->destination);
        int id=ls_lap_dmr_prompt(line,target);
        if(id<=0) return id;
        lk();
        dmr_prompts[slot].request=*b;
        dmr_prompts[slot].request.dialog=id;
        dmr_prompts[slot].epoch=epoch;
        dmr_prompts[slot].expires=now_us()+30000000;
        ul();
        return id;
    }
    if(op!=LAP_DMR_BENCH_SEND) return LAP_RX_EACCES;
    if(b->dialog==-1) {
        /* RX closes asynchronously. Wait for its lease, then consume the
         * exact clip, route and epoch once when the TX worker has started.
         * Anything busy for a moment leaves the request for the next poll. */
        if(lap_ui_overlay()) return LAP_RX_EACCES;
        bool busy=ls_lap_rx_socket_busy();
        lk();
        bool valid=epoch==dmr_prompts[slot].epoch && now_us()<dmr_prompts[slot].expires &&
                   !memcmp(b,&dmr_prompts[slot].request,sizeof *b);
        ul();
        if(!valid) return LAP_RX_EACCES;
        if(busy) return 0;
        const int h=dmr_start(b,slot,epoch,0,100);
        if(h==LAP_RX_EBUSY || h==LAP_IO_EBUSY) return 0;
        lk();
        dmr_prompts[slot].request.dialog=0;
        ul();
        return h;
    }
    if(b->dialog<=0) return LAP_RX_EACCES;
    lk();
    bool matches=epoch==dmr_prompts[slot].epoch &&
                 !memcmp(b,&dmr_prompts[slot].request,sizeof *b);
    ul();
    if(!matches) return LAP_RX_EACCES;
    int consent=ls_lap_nfm_consent(0,0,b->dialog);
    if(!consent) return 0;
    lk();
    matches=epoch==dmr_prompts[slot].epoch && now_us()<dmr_prompts[slot].expires &&
            !memcmp(b,&dmr_prompts[slot].request,sizeof *b);
    if(matches) dmr_prompts[slot].request.dialog=0;
    ul();
    if(consent!=1 || !matches) return LAP_RX_EACCES;
    return dmr_start(b,slot,epoch,0,100);
}

int ls_lap_dmr_ptt(int op,const lap_dmr_ptt_t *p)
{
    if(!speech_owner()) return LAP_RX_EACCES;
    if(!lap_dmr_ptt_valid(p)) return LAP_RX_EINVAL;
    unsigned slot=ls_lap_context_index(),epoch=atomic_load(&ls_lap_av_epoch);
    if(op!=LAP_DMR_PTT_FINISH) {
        lap_touch_t touch;
        if(!lap_touch(&touch) || !touch.down) return LAP_RX_EACCES;
    }
    if(op==LAP_DMR_PTT_BEGIN) {
        if(p->tx) return LAP_RX_EINVAL;
        int e=ls_lap_dmr_mic_read(slot,epoch,p->mic,NULL,0,NULL);
        if(e<0 && e!=LAP_IO_EBUSY) ESP_LOGW("dmr","microphone refused: %d",e);
        if(e<0) return e==LAP_IO_EBUSY?LAP_RX_EBUSY:e;
        return dmr_start(&p->config,slot,epoch,p->mic,p->gain);
    }
    if(op!=LAP_DMR_PTT_HOLD && op!=LAP_DMR_PTT_FINISH) return LAP_RX_EINVAL;
    lk();
    dmr_job_t *j=dmr_active[slot];
    int rc=LAP_IO_ECLOSED;
    if(j && j->mic==p->mic && j->h==p->tx && j->gain==p->gain &&
       j->epoch==epoch && !atomic_load(&j->release) && dmr_permit(j,j->tuned) &&
       !memcmp(&p->config,&j->b,sizeof j->b)) {
        const unsigned ms=(unsigned)(now_us()/1000),gap=ms-atomic_load(&j->refreshed_ms);
        if(gap>j->late_ms) j->late_ms=gap;
        atomic_store(&j->refreshed_ms,ms);
        if(op==LAP_DMR_PTT_FINISH) atomic_store(&j->release,true);
        rc=1;
    }
    ul();
    return rc;
}

static int dmr_start(const lap_dmr_bench_t *b,unsigned slot,unsigned epoch,int mic,int gain)
{
    lap_radio_info_t r;
    if(ls_lap_radio_snapshot(b->radio,&r)<0 || !r.present || ls_lap_radio_b(&r) ||
       (r.kind!=LAP_RADIO_KIND_LR2021 && r.kind!=LAP_RADIO_KIND_SX1262)) return LAP_RX_ENODEV;
    if(b->hz<r.min_hz || b->hz>r.max_hz) return LAP_RX_ERANGE;
    if(ls_lap_rx_socket_busy()) return LAP_RX_EBUSY;
    int n=mic?0:ls_lap_clip_block(b->clip,0,NULL,0);
    if(n==LAP_IO_EBUSY) return n;
    if(!mic && (n<=0 || n>DMR_CLIP_MAX)) return LAP_RX_EINVAL;
    dmr_job_t *j=heap_caps_malloc(sizeof *j+n*sizeof(int16_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!j) return LAP_RX_ENOMEM;
    if(!mic) {
        const int got=ls_lap_clip_block(b->clip,0,j->pcm,n);
        if(got!=n) {free(j);return got==LAP_IO_EBUSY?got:LAP_IO_ECLOSED;}
    }
    j->lost=j->late_ms=0;
    j->length=n;j->b=*b;j->slot=slot;j->epoch=epoch;
    j->tuned=r.kind==LAP_RADIO_KIND_LR2021?ls_lap_lr_tx_hz(b->hz,settings_get_lr_fcorr_ppb()):b->hz;
    j->mic=mic;j->gain=gain;
    j->deadline=now_us()+(mic?STAR_DMR_TX_LIMIT_US+1500000u:15000000u);
    j->began=now_us();j->why=STAR_DMR_OK;
    atomic_init(&j->refreshed_ms,(unsigned)(now_us()/1000));
    atomic_init(&j->release,false);
    atomic_init(&j->producer_done,false);
    atomic_init(&j->stop,false);
    atomic_init(&j->primed,false);
    lk();
    if(nfm.id || burst_busy_locked(b->radio) || p4_rx.id || p4_w.opened || p4_w.tx_id ||
       atomic_load(&p4_physical_tx) || p4_tx.status.state==LAP_IO_QUEUED ||
       p4_tx.status.state==LAP_IO_RUNNING || !ls_lap_resource_claim(LS_LAP_LEASE_PACKET,true)) {
        ul();free(j);return LAP_RX_EBUSY;
    }
    int h=j->h=p4_tx.id=handle();
    p4_tx.radio=b->radio;p4_tx.format=DMR_BENCH_FORMAT;p4_tx.cancel=false;
    p4_tx.status=status_init();
    dmr_active[slot]=j;
    atomic_store(&p4_physical_tx,true);
    ul();
    if(dmr_worker(dmr_bench_task,"dmr_voice",mic?8192:24576,j,12)!=pdPASS) {
        dmr_done(j,LAP_RX_ENOMEM);
        return LAP_RX_ENOMEM;
    }
    return h;
}
#endif
