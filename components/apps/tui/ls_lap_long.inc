/* SPDX-License-Identifier: GPL-3.0-or-later
 * The gate of the long range voice session: who may open it, and the finger
 * or tap behind every transmission. The session itself is the module
 * longvoice (modules/star_long). */
#if defined(ESP_PLATFORM) && CONFIG_LS_TDP4_UNIVERSAL && !CONFIG_LS_APP_MODULES_SMALL
#include "ls_mod.h"
static struct { atomic_int h; atomic_bool stop; unsigned slot,epoch; bool tapped,talking; uint64_t held_until; } long_;
bool ls_lap_long_live(void)
{
    return !atomic_load(&long_.stop) && atomic_load(&ls_lap_av_epochs[long_.slot])==long_.epoch;
}
/* The session's last act: the radio is free again. */
void ls_lap_long_done(void)
{
    lk();
    atomic_store(&p4_physical_tx_slots[long_.slot],false);
    atomic_store(&long_.h,0);
    ul();
}
int ls_lap_long(int op,void *buf,int n)
{
    if(!speech_owner()) return LAP_RX_EACCES;
    extern int star_long_io(int,void *,int);
    int (*io)(int,void *,int)=LS_MOD_FN("longvoice",star_long_io,op==LAP_LONG_OPEN);
    if(!io) return LAP_IO_ENOTSUP;
    if(op==LAP_LONG_OPEN) {
        const lap_long_config_t *c=buf;
        lap_radio_info_t r;
        if(ls_lap_radio_snapshot(c->radio,&r)<0 || !r.present || ls_lap_radio_b(&r) ||
           (r.kind!=LAP_RADIO_KIND_LR2021 && r.kind!=LAP_RADIO_KIND_SX1262)) return LAP_RX_ENODEV;
        if(c->spacing<16000 || c->spacing>1000000 || c->base<r.min_hz || c->base<150100000u ||
           c->base>959900000u-48*c->spacing || c->base+48*c->spacing>r.max_hz) return LAP_RX_ERANGE;
        if(c->home>48 || c->dbm<-9 || c->dbm>22 || !c->id || c->id>0xffffff) return LAP_RX_EINVAL;
        if(ls_lap_rx_socket_busy()) return LAP_RX_EBUSY;
        lk();
        if(atomic_load(&long_.h) || link_active || nfm.id || burst_busy_locked(c->radio) || p4_rx.id || p4_w.opened ||
           p4_w.tx_id || atomic_load(&p4_physical_tx) || !ls_lap_resource_claim(LS_LAP_LEASE_PACKET,true)) {
            ul();return LAP_RX_EBUSY;
        }
        long_.slot=ls_lap_context_index();long_.epoch=atomic_load(&ls_lap_av_epoch);
        long_.tapped=long_.talking=false;long_.held_until=0;
        atomic_store(&long_.stop,false);
        const int h=handle();
        atomic_store(&long_.h,h);
        atomic_store(&p4_physical_tx,true);
        ul();
        const int rc=io(op,buf,n);
        if(rc<0) {ls_lap_long_done();return rc;}
        return h;
    }
    if(!atomic_load(&long_.h) || long_.slot!=ls_lap_context_index() || !ls_lap_long_live()) return LAP_IO_ECLOSED;
    if(op==LAP_LONG_CLOSE) {atomic_store(&long_.stop,true);return 1;}
    if(op==LAP_LONG_TALK) {
        lap_touch_t touch;
        if(grant(LAP_CAP_RADIO_TX) || grant(LAP_CAP_MIC)) return LAP_RX_EACCES;
        const bool down=lap_touch(&touch) && touch.down;
        if(down) long_.held_until=now_us()+500000;
        if(!n) {long_.tapped=false;return io(op,buf,0);}
        if(!down && !long_.tapped && tap_open()) {long_.tapped=true;tap_permit.until=0;}
        if(!down && !long_.tapped && now_us()>=long_.held_until) return LAP_RX_EACCES;
    }
    return io(op,buf,n);
}
#endif
