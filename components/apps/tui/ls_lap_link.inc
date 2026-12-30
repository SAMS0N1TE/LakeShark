/* SPDX-License-Identifier: GPL-3.0-or-later
 * Voice packets on the LoRa socket for the foreground walkie app. One task
 * owns the radio from OPEN to CLOSE: it sends what is queued back to back and
 * listens the rest of the time. Uses the packet lease, transmit protection and
 * app epoch of the other transmitters. */
#if defined(ESP_PLATFORM) && CONFIG_LS_TDP4_UNIVERSAL
#include "../../../app-sdk/include/lap_p25.h"
#include "esp_heap_caps.h"
enum { LINK_TX=8, LINK_RX=16 };
typedef struct {
    lap_link_config_t c;
    int h,error;
    unsigned slot,epoch;
    atomic_bool stop;
    atomic_uint tx_w,tx_r,rx_w,rx_r,sent,received,dropped;
    atomic_int state;
    atomic_bool sending;
    bool tapped;
    uint64_t held_until;            /* the last frame may follow the finger by this much */
    lap_link_frame_t tx[LINK_TX],rx[LINK_RX];
} link_job_t;
static link_job_t *link_active;      /* the IO lock guards the pointer */
static bool link_busy(void) { return link_active!=NULL; }
static bool link_live(const link_job_t *j)
{
    return !atomic_load(&j->stop) && atomic_load(&ls_lap_av_epochs[j->slot])==j->epoch;
}
static esp_err_t link_tune(const lap_link_config_t *c,uint32_t hz)
{
    if(c->kind==LAP_LINK_LORA) {
        ls_lora_cfg_t l;
        ls_lora_cfg_default(&l);
        l.freq_hz=hz;l.sf=c->sf;l.bw_hz=c->bandwidth;l.cr=c->cr;l.power_dbm=c->dbm;
        l.preamble=8;l.sync_word=0x12;l.crc_on=true;l.invert_iq=false;l.implicit_rx_bytes=0;
        l.cal_min_mhz=(uint16_t)(hz/1000000u);l.cal_max_mhz=(uint16_t)(hz/1000000u+1);
        const esp_err_t e=ls_lora_configure(&l);
        return e==ESP_OK?ls_lora_receive():e;
    }
    const bool flrc=c->kind==LAP_LINK_FLRC;
    ls_fsk_cfg_t f={0};
    f.freq_hz=hz;
    f.bitrate=flrc?250000:c->bitrate;                /* FLRC takes its own code */
    f.deviation_hz=flrc?62500:c->deviation;
    f.bandwidth_hz=ls_lora_fsk_bw_snap(flrc?400000:c->bandwidth);
    f.sync_word=0x5C93A6E1u;f.sync_bits=32;f.preamble_bits=32;
    f.payload_bytes=c->bytes;f.power_dbm=c->dbm;
    f.flrc=flrc?c->flrc:0;f.flrc_cr=flrc?c->flrc_cr:0;
    return ls_lora_fsk_begin(&f);
}
static void link_task(void *context)
{
    link_job_t *j=context;
    const bool lora=j->c.kind==LAP_LINK_LORA;
    int err=LAP_RX_EBUSY;
    ls_mesh_radio_hold(true);
    for(int i=0;i<300 && !ls_mesh_radio_held() && link_live(j);i++) vTaskDelay(1);
    if(ls_mesh_radio_held() && link_live(j) && !ls_field_owned() && !ls_lora_scanning() && !lr_spec_center()) {
        uint32_t hz=j->c.hz;
        if(ls_lora_fitted()==LS_LORA_CHIP_LR20XX) hz=ls_lap_lr_tx_hz(hz,settings_get_lr_fcorr_ppb());
        esp_err_t e=link_tune(&j->c,hz);
        err=e==ESP_OK?0:nfm_tx_error(e);
        if(!err) atomic_store(&j->state,LAP_IO_RUNNING);
        uint64_t started=0;
        while(!err && link_live(j)) {
            const unsigned r=atomic_load(&j->tx_r);
            if(atomic_load(&j->sending)) {
                if(ls_lora_send_done()) {
                    atomic_store(&j->sending,false);
                    atomic_fetch_add(&j->sent,1);
                    if(r==atomic_load(&j->tx_w)) (void)(lora?ls_lora_receive():ls_lora_fsk_receive());
                } else if(now_us()-started>1500000) err=LAP_IO_ETIMEOUT;
            }
            if(!atomic_load(&j->sending) && r!=atomic_load(&j->tx_w)) {
                const lap_link_frame_t *f=&j->tx[r%LINK_TX];
                e=lora?ls_lora_send(f->data,f->bytes):ls_lora_fsk_send(f->data,f->bytes);
                atomic_store(&j->tx_r,r+1);
                if(e==ESP_OK) { atomic_store(&j->sending,true);started=now_us(); }
                else { atomic_fetch_add(&j->dropped,1);(void)(lora?ls_lora_receive():ls_lora_fsk_receive()); }
            }
            if(!atomic_load(&j->sending)) {
                const unsigned w=atomic_load(&j->rx_w);
                lap_link_frame_t *f=&j->rx[w%LINK_RX];
                float rssi=-128,snr=127;
                const int n=lora?ls_lora_poll(f->data,255,&rssi,&snr):ls_lora_fsk_poll(f->data,255,&rssi);
                if(n>0) {
                    f->bytes=n;f->rssi=(int16_t)rssi;f->snr=(int16_t)snr;
                    if(w-atomic_load(&j->rx_r)<LINK_RX-1) { atomic_store(&j->rx_w,w+1);atomic_fetch_add(&j->received,1); }
                    else atomic_fetch_add(&j->dropped,1);
                    continue;
                }
            }
            vTaskDelay(1);
        }
        for(int i=0;i<300 && atomic_load(&j->sending) && !ls_lora_send_done();i++) vTaskDelay(1);
        if(lora) (void)ls_lora_park(); else (void)ls_lora_fsk_end();
    }
    ls_mesh_radio_hold(false);
    j->error=err;
    atomic_store(&j->state,err?LAP_IO_FAILED:LAP_IO_DONE);
    /* The handle stays readable until the app closes it or goes away. */
    while(link_live(j)) vTaskDelay(pdMS_TO_TICKS(20));
    lk();
    link_active=NULL;
    atomic_store(&p4_physical_tx_slots[j->slot],false);
    ul();
    heap_caps_free(j);
    vTaskDelete(NULL);
}
int ls_lap_link(int op,void *buf)
{
    if(!speech_owner()) return LAP_RX_EACCES;
    if(op==LAP_LINK_OPEN) {
        lap_link_config_t c;
        memcpy(&c,buf,sizeof c);
        lap_radio_info_t r;
        if(ls_lap_radio_snapshot(c.radio,&r)<0 || !r.present || ls_lap_radio_b(&r) ||
           (r.kind!=LAP_RADIO_KIND_LR2021 && r.kind!=LAP_RADIO_KIND_SX1262)) return LAP_RX_ENODEV;
        if(c.hz<r.min_hz || c.hz>r.max_hz || c.hz>960000000u) return LAP_RX_ERANGE;
        if(c.kind>LAP_LINK_FLRC || c.dbm<-9 || c.dbm>22 || (c.kind!=LAP_LINK_LORA && c.bytes<16)) return LAP_RX_EINVAL;
        /* An SX1262 does FLRC in software, at 260 kbps only. */
        if(c.kind==LAP_LINK_FLRC && r.kind!=LAP_RADIO_KIND_LR2021 && c.flrc!=LS_LORA_FLRC_260) return LAP_RX_EUNSUPPORTED;
        if(ls_lap_rx_socket_busy()) return LAP_RX_EBUSY;
        link_job_t *j=heap_caps_calloc(1,sizeof *j,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!j) return LAP_RX_ENOMEM;
        j->c=c;j->slot=ls_lap_context_index();j->epoch=atomic_load(&ls_lap_av_epoch);
        atomic_store(&j->state,LAP_IO_QUEUED);
        lk();
        if(link_active || nfm.id || burst_busy_locked(c.radio) || p4_rx.id || p4_w.opened || p4_w.tx_id ||
           atomic_load(&p4_physical_tx) || !ls_lap_resource_claim(LS_LAP_LEASE_PACKET,true)) {
            ul();heap_caps_free(j);return LAP_RX_EBUSY;
        }
        link_active=j;
        const int h=j->h=handle();
        atomic_store(&p4_physical_tx,true);
        ul();
        if(xTaskCreatePinnedToCore(link_task,"lap_link",5120,j,12,NULL,1)!=pdPASS) {
            lk();link_active=NULL;atomic_store(&p4_physical_tx,false);ul();
            heap_caps_free(j);
            return LAP_RX_ENOMEM;
        }
        return h;
    }
    lk();
    link_job_t *j=link_active;
    int32_t h;
    memcpy(&h,buf,sizeof h);
    if(!j || j->h!=h || j->slot!=ls_lap_context_index() || atomic_load(&j->stop)) { ul();return LAP_IO_ECLOSED; }
    int rc=1;
    if(op==LAP_LINK_CLOSE) atomic_store(&j->stop,true);
    else if(op==LAP_LINK_STATUS) {
        lap_link_status_t s={.h=h,.state=j->error?j->error:atomic_load(&j->state),.sent=atomic_load(&j->sent),
            .received=atomic_load(&j->received),.dropped=atomic_load(&j->dropped),
            .queued=(uint8_t)(atomic_load(&j->tx_w)-atomic_load(&j->tx_r)),.sending=atomic_load(&j->sending)};
        memcpy(buf,&s,sizeof s);
    } else if(op==LAP_LINK_READ) {
        const unsigned r=atomic_load(&j->rx_r);
        if(r==atomic_load(&j->rx_w)) rc=0;
        else {
            memcpy(buf,&j->rx[r%LINK_RX],sizeof(lap_link_frame_t));
            memcpy(buf,&h,sizeof h);
            rc=j->rx[r%LINK_RX].bytes;
            atomic_store(&j->rx_r,r+1);
        }
    } else {
        lap_link_frame_t *f=buf;
        lap_touch_t touch;
        const unsigned w=atomic_load(&j->tx_w);
        ul();
        const bool down=lap_touch(&touch) && touch.down;
        if(!down && !j->tapped && tap_open()) { j->tapped=true;tap_permit.until=0; }
        if(down) j->held_until=now_us()+500000;
        if(!down && !j->tapped && !(f->last && now_us()<j->held_until)) return LAP_RX_EACCES;
        if(f->bytes<1 || f->bytes>255 || (j->c.kind!=LAP_LINK_LORA && f->bytes!=j->c.bytes)) return LAP_RX_EINVAL;
        if(w-atomic_load(&j->tx_r)>=LINK_TX-1) return LAP_RX_EAGAIN;
        memcpy(&j->tx[w%LINK_TX],f,sizeof *f);
        if(f->last) j->tapped=false;          /* last frame of a tapped over */
        atomic_store(&j->tx_w,w+1);
        return 1;
    }
    ul();
    return rc;
}
#else
int ls_lap_link(int op,void *buf) { (void)op;(void)buf;return LAP_RX_EUNSUPPORTED; }
#endif
