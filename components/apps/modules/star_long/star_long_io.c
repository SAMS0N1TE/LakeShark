/* SPDX-License-Identifier: GPL-3.0-only
 * A long range voice session on the board. One task owns the radio from open
 * to close: it listens, hopping along once a call is found, and sends the
 * slots of our own speech at their exact times. A second does the modem and
 * the codec on the other core. */
#include "star_long_link.h"
#include "star_long_clock.h"
#include "../../../lakeshark/board/ls_hop_radio.h"
#include "../../../lakeshark/board/ls_lora.h"
#include "../../../lakeshark/board/ls_lora_lr20xx.h"
#include "../../../lakeshark/board/ls_lora_priv.h"
#include "../../../lakeshark/board/ls_sx_slope.h"
#include "../../tui/ls_lap_radio.h"
#include "../../tui/ls_field.h"
#include "ls_mesh.h"
#include "lr_iq_spectrum.h"
#include "settings.h"
#include "../../../../app-sdk/include/lakeshark_app.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include <string.h>
bool ls_lap_long_live(void);
void ls_lap_long_done(void);
enum { LONG_LIMIT_US=32500000, SILENT_MS=1200 };
static const char *const TAG="longvoice";
static slk_t *s;
static atomic_bool working,open_;
static atomic_uint load;
static unsigned talks;
static struct {
    hop_clock_t clock; int channel;
    int32_t sum[2][3],comb[2][3]; int phase;
    esp_err_t err;
} rx;
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time()/1000); }
static bool live(void) { return ls_lap_long_live(); }

/* 125000 pairs a second to 31250: a third order CIC. The call is 5 kHz wide,
   what folds onto it is 42 dB down. */
static void take(const int16_t *x,unsigned pairs) {
    unsigned to=atomic_load(&s->iq_w);
    for(unsigned i=0;i<pairs;i++) {
        for(int a=0;a<2;a++) {
            int32_t *n=rx.sum[a];
            n[0]=(int32_t)((uint32_t)n[0]+(uint32_t)(x?x[2*i+a]:0));
            n[1]=(int32_t)((uint32_t)n[1]+(uint32_t)n[0]);n[2]=(int32_t)((uint32_t)n[2]+(uint32_t)n[1]);
        }
        if((rx.phase=(rx.phase+1)&3)) continue;
        int16_t *o=s->iq+2*(to++%SLK_IQ);
        for(int a=0;a<2;a++) {
            uint32_t v=(uint32_t)rx.sum[a][2];
            for(int k=0;k<3;k++) {const uint32_t old=(uint32_t)rx.comb[a][k];rx.comb[a][k]=(int32_t)v;v-=old;}
            const int y=(int32_t)v>>5;
            o[a]=(int16_t)(y>32767?32767:y<-32767?-32767:y);
        }
    }
    atomic_store(&s->iq_w,to);
}
static bool lr_sink(void *context,const uint8_t *data,size_t bytes,uint64_t first) {
    (void)context;(void)first;
    const int64_t now=esp_timer_get_time();
    hop_clock_samples(&rx.clock,now,bytes/4);
    take((const int16_t *)data,bytes/4);
    const int want=slk_channel(s,atomic_load(&s->iq_w));
    if(want!=rx.channel) {
        rx.err=lr20xx_stream_live_tune(sl_band_hz(&s->band,want));
        if(rx.err!=ESP_OK) return false;
        rx.channel=want;
        const int64_t moved=esp_timer_get_time();
        take(NULL,hop_clock_moved(&rx.clock,moved));
        if(!s->plan[atomic_load(&s->plan_seq)&1].on) hop_clock_rest(&rx.clock,moved);
    }
    return live() && !atomic_load(&s->talk);
}
static uint32_t sx_want(void *context,uint64_t pairs) {
    (void)context;
    return sl_band_hz(&s->band,slk_channel(s,pairs+rx.clock.n));
}
/* Until somebody talks here, the app leaves or the radio fails: 1 when it
   failed at once. */
static int listen_lr(void) {
    ls_lora_cfg_t c;
    ls_lora_cfg_default(&c);
    c.freq_hz=sl_band_hz(&s->band,s->band.home);c.sf=7;c.bw_hz=31250;c.invert_iq=false;
    esp_err_t e=ls_lora_configure(&c);
    if(e==ESP_OK) e=lr20xx_set_agc_gain(0);
    if(e==ESP_OK) e=ls_lora_receive();
    if(e!=ESP_OK) return 1;
    lr20xx_stream_result_t r;
    memset(rx.sum,0,sizeof rx.sum);memset(rx.comb,0,sizeof rx.comb);rx.phase=0;
    rx.channel=s->band.home;rx.err=ESP_OK;
    const int64_t began=esp_timer_get_time();
    hop_clock_start(&rx.clock,125000,began);
    /* The capture outranks everything on its core, as in lr_wf_session.c. */
    vTaskPrioritySet(NULL,configMAX_PRIORITIES-1);
    e=lr20xx_stream_source2_hopping(lr_sink,NULL,&r);
    vTaskPrioritySet(NULL,12);
    if(rx.err!=ESP_OK) e=rx.err;
    if(!live() || atomic_load(&s->talk)) return 0;
    ESP_LOGW(TAG,"receiver stopped: %s, %u overflows",esp_err_to_name(e),(unsigned)r.overflows);
    return esp_timer_get_time()-began>2000000?0:1;
}
static int listen_sx(void) {
    static int16_t part[2*256];
    rx.clock.n=atomic_load(&s->iq_w);                    /* the driver counts from its own start */
    ls_sx_voice_hop(sx_want,NULL);
    const int64_t began=esp_timer_get_time();
    if(ls_sx_voice_open(sl_band_hz(&s->band,s->band.home))!=ESP_OK) {ls_sx_voice_hop(NULL,NULL);return 1;}
    int n=0;
    while(live() && !atomic_load(&s->talk)) {
        bool gap;
        n=ls_sx_voice_read(part,256,&gap);
        if(n<0) break;
        if(!n) {vTaskDelay(2);continue;}
        const unsigned at=atomic_load(&s->iq_w);
        for(int i=0;i<n;i++) {s->iq[2*((at+i)%SLK_IQ)]=part[2*i];s->iq[2*((at+i)%SLK_IQ)+1]=part[2*i+1];}
        atomic_store(&s->iq_w,at+n);
    }
    ls_sx_voice_close();
    ls_sx_voice_hop(NULL,NULL);
    return n>=0 || esp_timer_get_time()-began>2000000?0:1;
}
static int talk(void) {
    bool locked=false;
    for(int i=0;i<200 && !(locked=ls_lora_hw_try_lock()) && live();i++) vTaskDelay(1);
    if(!locked) return LAP_RX_EBUSY;
    esp_err_t e=ls_hop_tx_begin(s->tx_hz[s->band.home],(int)s->c.dbm);
    int rc=e==ESP_OK?0:LAP_IO_EIO,worst=0;
    int64_t zero=0,fed=esp_timer_get_time();
    while(!rc) {
        const unsigned r=atomic_load(&s->hop_r);
        const int64_t now=esp_timer_get_time();
        if(!live()) break;
        const uint32_t pushed=atomic_load(&s->pushed_ms);
        if(!atomic_load(&s->finish) && (int32_t)(now_ms()-pushed)>SILENT_MS) {rc=LAP_IO_ETIMEOUT;break;}
        if(zero && now-zero>LONG_LIMIT_US) break;
        if(r==atomic_load(&s->hop_w)) {
            if(atomic_load(&s->hop_end) && r==atomic_load(&s->hop_w)) break;
            if(now-fed>3000000) {rc=LAP_IO_ETIMEOUT;break;}
            vTaskDelay(1);continue;
        }
        const slk_hop_t *h=&s->hop[r%SLK_HOPS];
        fed=now;
        if(!zero) zero=now+8000;            /* room to load the first one */
        const int64_t launch=zero+(int64_t)(h->slot*SL_SLOT_US);
        if(launch-now>70000) {vTaskDelay(1);continue;}
        const int channel=h->channel;
        int late=0;
        e=ls_hop_tx_send(s->tx_hz[channel],h->bits,launch,&late);
        atomic_store(&s->hop_r,r+1);
        if(e==ESP_OK || e==ESP_ERR_TIMEOUT) slk_trail(s,channel,e==ESP_OK?3:0);
        if(e==ESP_ERR_TIMEOUT) atomic_fetch_add(&s->late,1);
        else if(e!=ESP_OK) rc=LAP_IO_EIO;
        else {
            atomic_fetch_add(&s->sent,1);
            if(late>worst) {worst=late;atomic_store(&s->late_us,late);}
        }
    }
    (void)ls_hop_tx_end();
    ls_lora_hw_unlock();
    return rc;
}
static void radio_task(void *unused) {
    (void)unused;
    int err=LAP_RX_EBUSY,bad=0;
    ls_mesh_radio_hold(true);
    for(int i=0;i<300 && !ls_mesh_radio_held() && live();i++) vTaskDelay(1);
    while(!atomic_load(&s->worker) && live()) vTaskDelay(1);
    if(atomic_load(&s->worker)<0) err=LAP_RX_ENOMEM;
    else if(ls_mesh_radio_held() && live() && !ls_field_owned() && !ls_lora_scanning() && !lr_spec_center()) {
        const bool lr=ls_lora_fitted()==LS_LORA_CHIP_LR20XX;
        ls_lora_cfg_t saved;
        const ls_lora_cfg_t *was=ls_lora_cfg();
        if(was) saved=*was; else ls_lora_cfg_default(&saved);
        for(int k=0;k<SL_CHANNELS;k++) {
            const uint32_t hz=sl_band_hz(&s->band,k);
            s->tx_hz[k]=lr?(uint32_t)ls_lap_lr_tx_hz(hz,settings_get_lr_fcorr_ppb()):hz;
            s->trim[k]=ls_hop_tx_trim(s->tx_hz[k]);
        }
        err=0;
        atomic_store(&s->state,LAP_IO_RUNNING);
        while(live() && err>=0) {
            if(atomic_load(&s->talk)) {
                err=talk();
                if(err<0) ESP_LOGW(TAG,"transmission ended: %d",err);
                err=0;
                if(!atomic_load(&s->finish)) atomic_store(&s->cut,true);
                atomic_store(&s->talk,0);
                continue;
            }
            if(atomic_load(&s->encoding)) {vTaskDelay(1);continue;}
            bad=(lr?listen_lr():listen_sx())?bad+1:0;
            if(bad>8) err=LAP_IO_EIO;
            else if(bad && live() && !atomic_load(&s->talk)) vTaskDelay(pdMS_TO_TICKS(50));
        }
        (void)ls_lora_configure(&saved);
        (void)ls_lora_park();
    }
    ls_mesh_radio_hold(false);
    s->error=err;
    atomic_store(&s->state,err<0?LAP_IO_FAILED:LAP_IO_DONE);
    while(live()) vTaskDelay(pdMS_TO_TICKS(20));         /* readable until the app closes it */
    atomic_store(&s->quit,true);
    while(atomic_load(&working)) vTaskDelay(1);
    heap_caps_free(s);s=NULL;
    atomic_store(&open_,false);
    ls_lap_long_done();
    vTaskDelete(NULL);
}
static void nap(void) { vTaskDelay(2); }
static void voice_task(void *unused) {
    (void)unused;
    const bool ready=slk_worker_open(s);
    unsigned served=0;
    atomic_store(&s->worker,ready?1:-1);
    while(!ready && !atomic_load(&s->quit)) nap();
    int64_t from=esp_timer_get_time(),busy=0;
    while(!atomic_load(&s->quit)) {
        /* asked, not talk: one that failed at once still has to be let go. */
        const unsigned mine=atomic_load(&s->asked);
        if(mine!=served) {
            slk_send(s,mine,nap);
            while(atomic_load(&s->talk)==mine && !atomic_load(&s->quit)) nap();
            slk_receive_reset(s);
            served=mine;
            atomic_store(&s->encoding,false);
            from=esp_timer_get_time();busy=0;
            continue;
        }
        const int64_t t=esp_timer_get_time();
        const bool worked=slk_receive(s);
        const int64_t end=esp_timer_get_time();
        busy+=end-t;
        if(end-from>=1000000) {
            atomic_store(&load,(unsigned)(busy*100/(end-from)));
            from=end;busy=0;
        }
        if(!worked) vTaskDelay(2);
        else if((atomic_load(&s->iq_w)-atomic_load(&s->iq_r))<512) vTaskDelay(1);
    }
    slk_worker_close();
    memset(&s->c.key,0,sizeof s->c.key);
    atomic_store(&working,false);
    vTaskDeleteWithCaps(NULL);
}
int star_long_io(int op,void *buf,int n) {
    if(op==LAP_LONG_OPEN) {
        if(atomic_exchange(&open_,true)) return LAP_RX_EBUSY;
        s=heap_caps_calloc(1,sizeof *s,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!s) {atomic_store(&open_,false);return LAP_RX_ENOMEM;}
        memcpy(&s->c,buf,sizeof s->c);
        s->band=(sl_band_t){s->c.base,s->c.spacing,s->c.home};
        atomic_store(&s->state,LAP_IO_QUEUED);
        atomic_store(&working,true);
        if(xTaskCreatePinnedToCoreWithCaps(voice_task,"star_long",32768,NULL,5,NULL,1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS) {
            atomic_store(&working,false);heap_caps_free(s);s=NULL;atomic_store(&open_,false);return LAP_RX_ENOMEM;
        }
        if(xTaskCreatePinnedToCore(radio_task,"star_hop",5120,NULL,12,NULL,0)!=pdPASS) {
            atomic_store(&s->quit,true);
            while(atomic_load(&working)) vTaskDelay(1);
            heap_caps_free(s);s=NULL;atomic_store(&open_,false);return LAP_RX_ENOMEM;
        }
        return 1;
    }
    if(!s) return LAP_IO_ECLOSED;
    if(op==LAP_LONG_STATUS) {
        lap_long_status_t t;
        for(;;) {
            const unsigned seq=atomic_load(&s->stat_seq);
            t=s->stat;
            if(!(seq&1) && seq==atomic_load(&s->stat_seq)) break;
            vTaskDelay(1);
        }
        t.state=s->error?s->error:atomic_load(&s->state);
        t.sending=atomic_load(&s->talk)!=0;
        if(t.sending) t.receiving=0;
        t.sent=atomic_load(&s->sent);t.late=atomic_load(&s->late);t.late_us=(int16_t)atomic_load(&s->late_us);
        t.load=(uint8_t)atomic_load(&load);
        t.run=atomic_load(&s->run);t.out=atomic_load(&s->outward);t.hops=atomic_load(&s->hops);
        for(int k=0;k<32;k++) t.trail[k]=atomic_load(&s->trail[k]);
        memcpy(buf,&t,sizeof t);
        return 1;
    }
    if(op==LAP_LONG_PULL) {
        const unsigned r=atomic_load(&s->out_r);
        unsigned have=atomic_load(&s->out_w)-r;
        have=have>(unsigned)n?(unsigned)n:have;
        for(unsigned i=0;i<have;i++) ((int16_t *)buf)[i]=s->out[(r+i)%SLK_OUT];
        atomic_store(&s->out_r,r+have);
        return (int)have;
    }
    if(op==LAP_LONG_PLACE) {
        if(atomic_load(&s->talk) || atomic_load(&s->encoding)) return LAP_RX_EAGAIN;
        const lap_long_place_t *p=buf;
        if(p->on && (p->lat_e6<-90000000 || p->lat_e6>90000000 || p->lon_e6<-180000000 || p->lon_e6>180000000)) return LAP_RX_EINVAL;
        memcpy(&s->place,p,sizeof s->place);
        return 1;
    }
    if(op!=LAP_LONG_TALK) return LAP_IO_EINVAL;
    const int state=atomic_load(&s->state);
    if(state!=LAP_IO_RUNNING) return s->error?s->error:LAP_RX_EAGAIN;
    atomic_store(&s->pushed_ms,now_ms());
    if(!n) {atomic_store(&s->finish,true);atomic_store(&s->cut,false);return 1;}
    if(atomic_load(&s->cut)) return LAP_IO_ETIMEOUT;
    if(!atomic_load(&s->talk) || atomic_load(&s->finish)) {
        /* A new transmission once the last has let go of the queues. */
        if(atomic_load(&s->talk) || atomic_load(&s->encoding)) return 0;
        atomic_store(&s->mic_r,atomic_load(&s->mic_w));atomic_store(&s->hop_r,atomic_load(&s->hop_w));
        atomic_store(&s->finish,false);atomic_store(&s->hop_end,false);
        atomic_store(&s->sent,0);atomic_store(&s->late,0);atomic_store(&s->late_us,0);
        atomic_store(&s->encoding,true);
        esp_fill_random(s->draw,16);
        {const int64_t t=esp_timer_get_time();memcpy(s->draw+16,&t,8);}
        if(!++talks) ++talks;
        atomic_store(&s->talk,talks);
        atomic_store(&s->asked,talks);                   /* after talk: the worker looks at both */
        lr20xx_stream_live_cancel();
    }
    const unsigned at=atomic_load(&s->mic_w);
    if(at-atomic_load(&s->mic_r)+(unsigned)n>SLK_MIC) return 0;
    for(int i=0;i<n;i++) s->mic[(at+i)%SLK_MIC]=((const int16_t *)buf)[i];
    atomic_store(&s->mic_w,at+n);
    return n;
}
