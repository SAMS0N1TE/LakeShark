/* Single foreground NFM stream. Existing TX handle, packet lease, grants,
 * airtime ledger and cancellation. The audio and SD jobs share lap_io so
 * neither pumping an LR FIFO nor pacing the SX can block that worker. */
#include "../../../app-sdk/include/lap_nfm.h"
#if defined(ESP_PLATFORM) && CONFIG_LS_TDP4_UNIVERSAL
#include "ls_lora.h"
#include "ls_lora_priv.h"
#include "ls_deviation_tx.h"
#include "ls_lap_service.h"
#include "ls_lap_net_audio.h"
#include "ls_mesh.h"
#include "ls_field.h"
#include "lr_iq_spectrum.h"
#include "settings.h"
enum { NFM_FORMAT=60, NFM_Q=2048, NFM_START=800 };
static struct {
    int id,slot,dbm;
    uint32_t hz;
    unsigned read,write;
    uint64_t last,deadline;
    bool started,lr,automatic,draining,tapped;
} nfm;
/* All access to the mailbox uses the radio IO mutex. Even a late exit
   from the physical task cannot publish into the next app's handle. */
static bool nfm_alive(void)
{
    unsigned i=nfm.slot;
    uint64_t now=now_us();
    return nfm.id && p4_tx_slots[i].id==nfm.id && !p4_tx_slots[i].cancel &&
           now<nfm.deadline && (nfm.draining || now-nfm.last<150000);
}
static int nfm_take(uint8_t *dst,int count,bool *done)
{
    lk();
    if(!nfm_alive()) {ul();return -1;}
    unsigned i=nfm.slot;
    if(count>(int)(nfm.write-nfm.read)) count=nfm.write-nfm.read;
    for(int j=0;j<count;j++) dst[j]=p4_tx_slots[i].data[(nfm.read++)&(NFM_Q-1)];
    p4_tx_slots[i].status.queued=nfm.write-nfm.read;
    if(done) *done=nfm.draining && nfm.write==nfm.read;
    ul();
    return count;
}
static void nfm_keyed(void)
{
    lk();
    if(nfm_alive()) p4_tx_slots[nfm.slot].status.state=LAP_IO_RUNNING;
    ul();
}
static void nfm_finish_locked(int e)
{
    unsigned slot=nfm.slot;
    if(p4_tx_slots[slot].id==nfm.id) {
        lap_io_status_t *st=&p4_tx_slots[slot].status;
        if(p4_tx_slots[slot].cancel) e=LAP_IO_ECANCELLED;
        st->error=e;
        st->state=e==LAP_IO_ECANCELLED?LAP_IO_CANCELLED:e?LAP_IO_FAILED:LAP_IO_DONE;
        st->queued=0;
    }
    atomic_store(&p4_physical_tx_slots[slot],false);
    nfm.id=0;
}
static int nfm_tx_error(esp_err_t e)
{
    if(e==ESP_ERR_TIMEOUT) return LAP_IO_ETIMEOUT;
    if(e==ESP_ERR_NOT_SUPPORTED) return LAP_RX_EUNSUPPORTED;
    return e==ESP_OK?0:LAP_IO_EIO;
}
static int nfm_run(uint32_t hz)
{
    uint8_t packet[255];
    esp_err_t e=ls_deviation_tx_start(hz,nfm.dbm);
    if(e!=ESP_OK) return nfm_tx_error(e);
    for(;;) {
        bool done=false;
        int n=nfm_take(packet,sizeof packet,&done);
        if(n<0) {
            ls_deviation_tx_abort();
            return LAP_IO_ETIMEOUT;
        }
        if(n) {
            e=ls_deviation_tx_feed(packet,n);
            if(e!=ESP_OK) {
                ls_deviation_tx_abort();
                return nfm_tx_error(e);
            }
            nfm_keyed();
        }
        if(done) {
            if(nfm_take(NULL,0,NULL)<0) {
                ls_deviation_tx_abort();
                return LAP_IO_ETIMEOUT;
            }
            e=ls_deviation_tx_end();
            if(e!=ESP_OK) ls_deviation_tx_abort();
            return nfm_tx_error(e);
        }
        if(!n) vTaskDelay(1);
    }
}
static void nfm_task(void *unused)
{
    (void)unused;
    int err=LAP_RX_EBUSY;
    bool hold=false;
    if(!ls_field_owned() && !ls_lora_scanning() && !lr_spec_center()) {
        ls_mesh_radio_hold(true);
        hold=true;
        for(int i=0;i<200 && !ls_mesh_radio_held() && nfm_take(NULL,0,NULL)>=0;i++) vTaskDelay(1);
        if(ls_mesh_radio_held() && nfm_take(NULL,0,NULL)>=0 && ls_lora_hw_try_lock()) {
            /* Keep the socket locked while the deviation driver owns TX. */
            uint32_t hz=nfm.lr?ls_lap_lr_tx_hz(nfm.hz,settings_get_lr_fcorr_ppb()):nfm.hz;
            if(ls_lora_chip()==(nfm.lr?LS_LORA_CHIP_LR20XX:LS_LORA_CHIP_SX126X) &&
               nfm_take(NULL,0,NULL)>=0) {
                err=ls_tx_protect(LS_TX_SOCKET,nfm.dbm,false,LAP_NFM_LIMIT_MS*1000u,now_us());
                if(!err) err=nfm_run(hz);
            }
            ls_lora_hw_unlock();
        }
    }
    if(hold) ls_mesh_radio_hold(false);
    lk();
    if(!err && !nfm_alive()) err=LAP_IO_ETIMEOUT;
    nfm_finish_locked(err);
    ul();
    vTaskDelete(NULL);
}
static bool nfm_service(void)
{
    lk();
    bool active=nfm.id && nfm.slot==ls_lap_context_index();
    bool start=false;
    if(active && !nfm.started) {
        if(!nfm_alive()) nfm_finish_locked(LAP_IO_ETIMEOUT);
        else if(nfm.write>=NFM_START) {
            start=nfm.started=true;
            atomic_store(&p4_physical_tx,true);
        }
    }
    ul();
    if(start && xTaskCreatePinnedToCore(nfm_task,"lap_nfm",6144,NULL,12,NULL,1)!=pdPASS) {
        lk();nfm_finish_locked(LAP_IO_EBUSY);ul();
    }
    return active;
}
static int nfm_append(int radio,int h,uint32_t hz,const uint8_t *data,int bytes,bool automatic);
static bool speech_owner(void);
/* A tap or a key press opens one transmission. The hold is the finger. */
static struct { unsigned epoch,slot; uint64_t until; } tap_permit;
static bool tap_open(void)
{
    return speech_owner() && tap_permit.slot==ls_lap_context_index() &&
           tap_permit.epoch==atomic_load(&ls_lap_av_epoch) && now_us()<tap_permit.until;
}
int lap_nfm_write(int radio,int h,uint32_t hz,const uint8_t *data,int bytes)
{
    if(grant(LAP_CAP_RADIO_TX) || grant(LAP_CAP_MIC)) return LAP_RX_EACCES;
    lap_touch_t touch;
    if(ls_lap_service_on() && !ls_lap_service_shown()) return LAP_RX_EACCES;
    lk();
    /* A held transmission has a second after the finger lifts to send its
       ending: the last words, a tail of the tone, a digital terminator. */
    static uint64_t held_until;
    const bool ours=h && h==nfm.id;
    if(lap_touch(&touch) && touch.down) held_until=now_us()+1000000ULL;
    const bool tapped=ours && (nfm.tapped || now_us()<held_until);
    if(tapped && !bytes && nfm_alive()) {nfm.draining=true;ul();return h;}
    ul();
    const bool tap=!h && tap_open();
    if(!tapped && !tap && (!lap_touch(&touch) || !touch.down)) return LAP_RX_EACCES;
    if(bytes<1 || bytes>1024 || !ptr(data,bytes)) return LAP_RX_EINVAL;
    const int rc=nfm_append(radio,h,hz,data,bytes,false);
    if(tap && rc>0) {
        tap_permit.until=0;
        lk();if(nfm.id==rc) nfm.tapped=true;ul();
    }
    return rc;
}
static int nfm_append(int radio,int h,uint32_t hz,const uint8_t *data,int bytes,bool automatic)
{
    if(radio<0) return LAP_RX_EINVAL;
    const int power=radio>>17;
    int dbm=power?power-40:(radio & LAP_NFM_LR_0DBM)?0:LAP_NFM_DBM;
    radio &= 0xffff;
    if(dbm<LAP_NFM_DBM || dbm>22) return LAP_RX_EINVAL;
    lap_radio_info_t r;
    if(!h) {
        if(ls_lap_radio_snapshot(radio,&r)<0 || !r.present || ls_lap_radio_b(&r) ||
           (r.kind!=LAP_RADIO_KIND_LR2021 && r.kind!=LAP_RADIO_KIND_SX1262)) return LAP_RX_ENODEV;
        if(hz<r.min_hz || hz>r.max_hz || hz>960000000u) return LAP_RX_ERANGE;
        /* Match the packet receiver's ownership rule. A USB SDR runs
           independently. Never take TX away from a socket I/Q session. */
        if(ls_lap_rx_socket_busy()) return LAP_RX_EBUSY;
    }
    lk();
    if(!h) {
        if(nfm.id || burst_busy_locked(radio) || p4_rx.id || p4_w.opened || p4_w.tx_id ||
           atomic_load(&p4_physical_tx) || p4_tx.status.state==LAP_IO_QUEUED ||
           p4_tx.status.state==LAP_IO_RUNNING || !ls_lap_resource_claim(LS_LAP_LEASE_PACKET,true)) {
            ul();return LAP_RX_EBUSY;
        }
        h=p4_tx.id=handle();
        p4_tx.radio=radio;p4_tx.format=NFM_FORMAT;p4_tx.cancel=false;
        p4_tx.status=status_init();
        memset(&nfm,0,sizeof nfm);
        nfm.dbm=dbm;
        nfm.automatic=automatic;
        nfm.id=h;nfm.slot=ls_lap_context_index();nfm.hz=hz;
        nfm.lr=r.kind==LAP_RADIO_KIND_LR2021;
        nfm.last=now_us();nfm.deadline=nfm.last+(automatic?12000u:LAP_NFM_LIMIT_MS)*1000u;
    }
    if(h!=nfm.id || dbm!=nfm.dbm || automatic!=nfm.automatic || !valid(h,p4_tx.id) || hz!=nfm.hz || radio!=p4_tx.radio || !nfm_alive()) {
        ul();return LAP_IO_ECLOSED;
    }
    if(nfm.write-nfm.read+bytes>NFM_Q) {ul();return LAP_RX_EAGAIN;}
    for(int j=0;j<bytes;j++) p4_tx.data[(nfm.write++)&(NFM_Q-1)]=data[j];
    p4_tx.status.queued=nfm.write-nfm.read;
    nfm.last=now_us();
    ul();
    return h;
}
/* One opt-in, foreground, bounded TTS send path. The caller never
   supplies bits or PCM. Use the very same encoder as held PTT. */
#include "../../../app-sdk/include/lakeshark_ui.h"
#include "../../../app-sdk/apps/walkie/star_tx.c"
extern bool ls_lap_take_speech_tap(void);
extern int ls_lap_nfm_consent(uint32_t,int,int);
extern int ls_lap_clip_block(int,int,int16_t *,int);
static struct {
    unsigned epoch,slot;
    int radio,tone,prompt;
    bool once;
    uint32_t hz;
    uint64_t until;
} permit;
static LS_LAP_POOL struct {
    star_tx_t mod;
    int16_t pcm[256];
    uint8_t bits[200];
    int h,clip,position,length;
} spoken;
/* Deliberately survive app reload and re-arming. */
static uint64_t recent_auto[3];
static bool speech_owner(void) {
    return !strcmp(p4_app_id,"walkie") && !ls_lap_service_on() &&
           !grant(LAP_CAP_RADIO_TX) && !grant(LAP_CAP_MIC);
}
static bool same_destination(int radio,uint32_t hz,int tone) {
    return permit.slot==ls_lap_context_index() && permit.epoch==atomic_load(&ls_lap_av_epoch) &&
           permit.radio==radio && permit.hz==hz && permit.tone==tone;
}
int lap_nfm_arm(int radio,uint32_t hz,int tone,int dialog) {
    if(!speech_owner()) return LAP_RX_EACCES;
    if(radio<0) {
        permit.until=0;permit.prompt=0;
        if(spoken.h>0 && spoken.h==p4_tx.id) lap_tx_cancel(spoken.h);
        spoken.h=0;
        return 0;
    }
    if(dialog<=0) {
        if(!hz || tone<0 || tone>(int)STAR_CTCSS_TONES || (spoken.h>0 && spoken.h==p4_tx.id && (p4_tx.status.state==LAP_IO_RUNNING || p4_tx.status.state==LAP_IO_QUEUED)))
            return LAP_RX_EINVAL;
        permit.until=0;
        permit.epoch=atomic_load(&ls_lap_av_epoch);
        permit.slot=ls_lap_context_index();
        permit.radio=radio;permit.hz=hz;permit.tone=tone;
        permit.once=dialog<0;
        if(dialog==LAP_NFM_TAP) {
            permit.prompt=0;
            if(lap_ui_overlay() || !ls_lap_take_speech_tap()) return LAP_RX_EACCES;
            permit.until=now_us()+45000000ULL;
            tap_permit.epoch=permit.epoch;tap_permit.slot=permit.slot;tap_permit.until=permit.until;
            return LAP_NFM_TAPPED;
        }
        return permit.prompt=ls_lap_nfm_consent(hz,tone,dialog);
    }
    if(dialog<1 || dialog!=permit.prompt || !same_destination(radio,hz,tone)) return LAP_RX_EACCES;
    int rc=ls_lap_nfm_consent(hz,tone,dialog);
    if(rc) permit.prompt=0;
    /* Recurring consent belongs to this foreground app epoch and route.
       A single shot retains the short window, below the retry cooldown. */
    if(rc==1) permit.until=permit.once?now_us()+45000000ULL:UINT64_MAX;
    return rc;
}
int lap_nfm_auto(int radio,int h,uint32_t hz,int tone,int clip) {
    uint64_t now=now_us();
    if(!speech_owner() || !same_destination(radio,hz,tone) || now>=permit.until ||
       clip<=0 || lap_ui_overlay()) return LAP_RX_EACCES;
    if(!h) {
        if((recent_auto[0] && now-recent_auto[0]<(uint64_t)LAP_NFM_PAUSE_MS*1000) ||
           (recent_auto[2] && now-recent_auto[2]<600000000ULL)) return LAP_RX_EACCES;
        lk();bool occupied=nfm.id!=0;ul();
        if(occupied) return LAP_RX_EBUSY;
        int len=ls_lap_clip_block(clip,0,NULL,0);
        if(len<=0 || len>160000) return LAP_RX_EINVAL;
        spoken.clip=clip;spoken.length=len;spoken.position=tone?-12800:-4096;
        star_tx_init(&spoken.mod,tone);
        star_tx_set_gain(&spoken.mod,1.f);
    } else {
        if(h!=spoken.h || clip!=spoken.clip) return LAP_IO_ECLOSED;
        lk();
        bool live=h==nfm.id && nfm.automatic && nfm_alive();
        bool done=h==p4_tx.id && p4_tx.status.state==LAP_IO_DONE;
        bool draining=spoken.position>=spoken.length+5120;
        if(live && draining) nfm.draining=true;
        bool full=nfm.write-nfm.read+200>NFM_Q;
        ul();
        if(done) return LAP_NFM_COMPLETE;
        if(!live) return LAP_IO_ECLOSED;
        if(full || draining) return LAP_RX_EAGAIN;
    }
    memset(spoken.pcm,0,sizeof spoken.pcm);
    if(spoken.position>=0 && spoken.position<spoken.length) {
        int count=ls_lap_clip_block(clip,spoken.position,spoken.pcm,256);
        if(count==LAP_IO_EBUSY) return LAP_RX_EAGAIN;
        if(count<=0) return LAP_IO_ECLOSED;
    }
    if(star_tx_push(&spoken.mod,spoken.pcm,256)!=256 ||
       star_tx_pull(&spoken.mod,spoken.bits,200)!=200) return LAP_IO_EIO;
    int rc=nfm_append(radio,h,hz,spoken.bits,200,true);
    if(rc>0) {
        if(!h) {
            recent_auto[2]=recent_auto[1];recent_auto[1]=recent_auto[0];recent_auto[0]=now;
            spoken.h=rc;
        }
        spoken.position+=256;
    }
    return rc;
}
#else
int lap_nfm_arm(int r,uint32_t f,int t,int d) {
    (void)r;(void)f;(void)t;(void)d;return LAP_RX_EUNSUPPORTED;
}
int lap_nfm_auto(int r,int h,uint32_t f,int t,int c) {
    (void)r;(void)h;(void)f;(void)t;(void)c;return LAP_RX_EUNSUPPORTED;
}
int lap_nfm_write(int radio,int h,uint32_t hz,const uint8_t *data,int bytes)
{
    (void)radio;(void)h;(void)hz;(void)data;(void)bytes;
    return LAP_RX_EUNSUPPORTED;
}
#endif
