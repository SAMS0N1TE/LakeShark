#include "rec_scope.h"
#include "esp_timer.h"
#include "rec_watch.h"
#include "ls_mesh.h"
#include "subghz_file.h"
#include "esp_timer.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
static rec_watch_status_t state;
static int32_t sim_pulses[REC_WATCH_SLOTS][512];
static rec_source_t source;
/* LSSIM_SUBGHZ_SRC=lora or cc1101 starts READ on that receiver, so a shot of
   something only one of them has (LEARN on the LoRa chip) needs no picker
   walk. Read once; the tests never set it. */
static bool source_read;
rec_source_t rec_watch_source(void)
{
    if(!source_read) {
        source_read=true;
        const char *e=getenv("LSSIM_SUBGHZ_SRC");
        if(e && !strcmp(e,"lora"))source=REC_SOURCE_SX1262;
        else if(e && !strcmp(e,"cc1101"))source=REC_SOURCE_CC1101;
    }
    return source;
}
bool rec_watch_select_source(rec_source_t next){if(state.enabled)return false;source_read=true;source=next;return true;}
static uint32_t frequency=433920000;
static int threshold=0,gap=30,minimum_edges=6;
static uint32_t min_pulse=40,max_span=8000000;
int rec_get_thresh(void){return threshold;}
void rec_set_thresh(int n){threshold=n;}
int rec_get_gap_ms(void){return gap;}
void rec_set_gap_ms(int n){gap=n;}
uint32_t rec_get_min_pulse(void){return min_pulse;}
void rec_set_min_pulse(uint32_t n){min_pulse=n;}
uint32_t rec_get_max_span(void){return max_span;}
void rec_set_max_span(uint32_t n){max_span=n;}
int rec_get_min_edges(void){return minimum_edges;}
void rec_set_min_edges(int n){minimum_edges=n;}
static int sim_mod;static uint32_t sim_bw;
int rec_get_mod(void){return sim_mod;}
void rec_set_mod(int m){sim_mod=m==1?1:0;}
void rec_set_bw(uint32_t hz){sim_bw=hz;}
uint32_t rec_get_bw(void){return sim_bw;}
uint32_t rec_get_freq(void){return frequency;}
bool rec_set_freq(uint32_t hz){if(state.enabled)return false;frequency=hz;return true;}
const char *rec_end_reason_name(int reason){return reason==1?"gap":"limit";}
void rec_watch_sim_hits(int n);
/* What is on the air, as the runtime would publish it: a test seeds it. */
static rec_air_t sim_air[2];
static uint32_t sim_air_seq;
bool rec_watch_air(bool tx,rec_air_t *out)
{
    const rec_air_t *v=&sim_air[tx?1:0];
    if(v->kind==REC_AIR_NONE)return false;
    if(out)*out=*v;
    return true;
}
void rec_watch_sim_air(const rec_air_t *v)
{
    sim_air[v->tx?1:0]=*v;
    sim_air[v->tx?1:0].seq=++sim_air_seq;
}
/* Drive the existing AIR source on the simulator clock. The packet is
   the CC1101 fixture frame used by the screen tests. Raw uses the recorded
   edges that the fixture selected for replay. */
static void sim_air_frame(bool tx,bool packet,int index,int dbm)
{
    static rec_air_t v;
    memset(&v,0,sizeof(v));
    v.tx=tx;v.dbm=(int8_t)dbm;v.start_us=esp_timer_get_time();
    v.freq_hz=state.event[index].frequency;
    v.repeat=v.repeats=1;
    if(packet) {
        static const uint8_t body[]={0x04,0x04,0x00,0x01,0xD0,0x71};
        v.kind=REC_AIR_PACKET;v.freq_hz=433794342;
        v.baud=2400;v.dev_hz=20000;v.pre_bits=32;v.sync_bits=32;v.sync=0xD391D391;
        v.crc=true;v.length_byte=true;v.nbytes=sizeof(body);
        memcpy(v.bytes,body,sizeof(body));
        v.dur_us=(32u+32u+8u*sizeof(body))*1000000u/2400u;
    } else {
        v.kind=state.event[index].deviation_hz?REC_AIR_FSK:REC_AIR_OOK;
        v.nedges=(uint16_t)state.event[index].edges;
        v.pulses=v.nedges;
        v.shortest_us=UINT32_MAX;
        for(unsigned i=0;i<v.nedges;i++) {
            const int32_t edge=sim_pulses[index][i];
            const uint32_t width=(uint32_t)(edge<0?-edge:edge);
            v.edge[i]=edge;v.dur_us+=width;
            if(width<v.shortest_us)v.shortest_us=width;
            if(width>v.longest_us)v.longest_us=width;
        }
        if(tx && v.kind==REC_AIR_OOK)rec_air_ook24_repeats(&v,v.edge,v.nedges);
    }
    if(tx)v.active_us=v.dur_us;
    else v.start_us=0;
    rec_watch_sim_air(&v);
}

/* LSSIM_SUBGHZ_PRESSES: the presses of one made-up remote, oldest first, 4 minutes
   apart. rolling: 32 of 66 bits are new with each; buttons: a 24-bit code whose last
   four differ; same: one code, heard again later; two: rolling, and the second and
   fourth press are another remote's. */
static void sim_presses(const char *how)
{
    static const uint32_t HOP[5]={0x5C1E93A7,0xE20D7B48,0x19F6C35D,0xA4B8026E,0x6D73F1C9};
    static const uint8_t KEY[4]={1,2,4,8};
    const bool two=!strcmp(how,"two"),rolling=two || !strcmp(how,"rolling");
    state.count=rolling?5:!strcmp(how,"buttons")?4:1;
    for(int i=0;i<state.count;i++) {
        int32_t *p=sim_pulses[i];
        int n=0;
        for(int f=0;f<3;f++) {
            if(rolling) {
                for(int k=0;k<23;k++)p[n++]=k&1?-400:400;
                p[n++]=-4000;
                for(int k=0;k<66;k++) {
                    const bool one=k<32?HOP[i]>>k&1:k<64?(two && i&1?0xD6A83F12u:0x2914C5B7u)>>(k-32)&1:true;
                    p[n++]=one?400:800;p[n++]=one?-800:-400;
                }
                p[n-1]=-15600;
            } else {
                for(int k=23;k>=0;k--) {
                    const bool one=(0xA53C10u|KEY[i])>>k&1;
                    p[n++]=one?1050:350;p[n++]=one?-350:-1050;
                }
                p[n++]=350;p[n++]=-10850;
            }
        }
        memcpy(state.preview[i],p,sizeof(state.preview[i]));
        state.event[i]=(rec_watch_event_t){.id=(uint32_t)i+1,.frequency=433920000,.count=rolling?1:3,.edges=(uint16_t)n,
            .span_us=(uint32_t)subghz_span_us(p,n),.first_ms=1000u+i*240000u,.last_ms=state.count==1?700000:1200u+i*240000u,
            .order=(uint32_t)i+1,.peak=-61-i,.first_boot=state.boot_id,.last_boot=state.boot_id};
        rec_decode_ook24(p,n,&state.decoded[i]);
    }
}
bool rec_watch_start(void)
{
    state.ready=true;
    strcpy(state.storage,"SIMULATED archive; 2 files, < 520 KiB");
    state.count=3;
    for(int i=0;i<3;i++)state.event[i]=(rec_watch_event_t){.id=i+1,.frequency=433920000,.count=20+i,.edges=24,.span_us=9600};
    /* LSSIM_SUBGHZ_FILL: every capture slot used and a long detection
       list, for the lists that have to scroll. */
    if(getenv("LSSIM_SUBGHZ_FILL")) {
        state.count=REC_WATCH_SLOTS;
        for(int i=3;i<REC_WATCH_SLOTS;i++)
            state.event[i]=(rec_watch_event_t){.id=i+1,.frequency=433000000+i*25000,.count=1+i,.edges=24,.span_us=9600,.order=(uint32_t)i};
        rec_watch_sim_hits(32);
    }
    for(int i=0;i<state.count;i++)for(int j=0;j<24;j++)
        sim_pulses[i][j]=state.preview[i][j]=(j%2?-1:1)*(j%3?300:600);
    int32_t pulse[100];
    for(int frame=0;frame<2;frame++) {
        int base=frame*50;pulse[base]=300;pulse[base+1]=-9300;
        for(int bit=0;bit<24;bit++) {
            bool one=(0xA53C19>>(23-bit))&1;
            pulse[base+2+bit*2]=one?900:300;pulse[base+3+bit*2]=one?-300:-900;
        }
    }
    state.event[0].edges=100;state.event[0].span_us=76800;
    /* One of the three from the SX1262, with the modulation it was heard
       with. The archive really does hold a mix - the source is per capture,
       not per session - and without one here nothing that depends on a
       capture being replayable or exportable as FSK was reachable at all. */
    state.event[2].source=REC_SOURCE_SX1262;
    state.event[2].bitrate=2400;
    state.event[2].deviation_hz=18500;
    if(getenv("LSSIM_SUBGHZ_CARD")) {
        rec_watch_event_t *e=&state.event[2];
        e->edges=61;e->bitrate=4800;e->deviation_hz=20000;e->peak=-78;
        for(int j=0;j<e->edges;j++) {
            const int us=j%11==0?1250:j%5==0?416:208;
            sim_pulses[2][j]=(j%2?-1:1)*us;
        }
        e->span_us=(uint32_t)subghz_span_us(sim_pulses[2],e->edges);
        memcpy(state.preview[2],sim_pulses[2],sizeof(state.preview[2]));
    }
    if(getenv("LSSIM_SUBGHZ_PRESSES")) {sim_presses(getenv("LSSIM_SUBGHZ_PRESSES"));return true;}
    memcpy(sim_pulses[0],pulse,sizeof(pulse));
    memcpy(state.preview[0],pulse,sizeof(state.preview[0]));
    rec_decode_ook24(pulse,100,&state.decoded[0]);
    const char *air=getenv("LSSIM_SUBGHZ_AIR");
    if(air && !strcmp(air,"rx"))sim_air_frame(false,true,0,0);
    return true;
}
/* When capture i was last heard: in this boot or an earlier one, at ms since
   that boot - for the lists that say "4 min ago" or "earlier boot". */
void rec_watch_sim_event_heard(int i,bool this_boot,uint64_t ms)
{
    if(i<0 || i>=state.count)return;
    state.event[i].last_boot=this_boot?state.boot_id:state.boot_id+1;
    state.event[i].last_ms=ms;
}
static bool sim_loading,sim_refuse_off;
/* A stop the runtime refuses: the worker not ready or a request in flight. */
void rec_watch_sim_refuse_off(bool refuse){sim_refuse_off=refuse;}
bool rec_watch_enable(bool on){if(on && sim_loading)return false;if(!on && sim_refuse_off)return false;state.enabled=on;return true;}
bool rec_watch_enabled(void){return state.enabled;}
/* The bench has no radio to refuse a session, so nothing ever went wrong
   and the reason is always empty. */
const char *rec_watch_error(void){return "";}
/* LSSIM_WATCH_LENT=1 draws a WATCH that has lent the LoRa chip. */
bool rec_watch_scan_busy(void);
bool rec_watch_learn_busy(void);
void rec_watch_scan_stop(void);
bool rec_watch_lent(void){const char *e=getenv("LSSIM_WATCH_LENT");return e && *e=='1';}
/* As the runtime: a sweep or LEARN ends with the screen. */
void rec_watch_screen_left(void){if(rec_watch_scan_busy() || rec_watch_learn_busy())rec_watch_scan_stop();}
void rec_watch_screen_front(bool on){(void)on;}
/* No radio on the bench, so a replay goes nowhere - but it refuses under a
   running watch exactly as the real one does, which is the only outcome the
   screen has to say anything about. The power is kept so a test can check
   that the screen sent what the operator picked rather than a constant. */
static int sim_replay_dbm = -128;
static int64_t sim_air_end;
static const char *sim_air_result;

static void sim_air_send(int index,int dbm)
{
    const char *air=getenv("LSSIM_SUBGHZ_AIR");
    if(!air || !strcmp(air,"rx"))return;
    if(!strcmp(air,"failure")) {
        sim_air_result="Replay timed out; check radio connection";
        sim_air_end=esp_timer_get_time()+20000;
        return;
    }
    sim_air_frame(true,!strcmp(air,"packet"),index,dbm);
    sim_air_result="Sent simulator capture";
    sim_air_end=sim_air[1].start_us+sim_air[1].dur_us;
}
int  rec_watch_sim_replay_dbm(void){return sim_replay_dbm;}
bool rec_watch_request_replay(uint32_t id,int dbm)
{
    if(state.enabled)return false;
    sim_replay_dbm=dbm;
    if(id>0 && id<=(uint32_t)state.count)sim_air_send((int)id-1,dbm);
    return true;
}
/* The FSK settings are plain state, so the bench keeps them for real - the
   screen reads them back to draw the setup list. */
static rec_fsk_mod_t sim_fsk={4800,25000,0x2DD42DD4u,32,59};
void rec_watch_fsk_get(rec_fsk_mod_t *out){if(out)*out=sim_fsk;}
static bool sim_lr_fsk;
bool rec_watch_lr_fsk(void){return sim_lr_fsk;}
/* Refused under a running WATCH, as the runtime does. */
bool rec_watch_set_lr_fsk(bool fsk){if(state.enabled)return false;sim_lr_fsk=fsk;return true;}
static bool sim_lr_raw;
static bool sim_replay_clean;
void rec_watch_set_replay_clean(bool clean) { sim_replay_clean = clean; }
bool rec_watch_replay_clean(void) { return sim_replay_clean; }
bool rec_watch_lr_raw(void){return sim_lr_raw;}
bool rec_watch_stop_nowait(void){return rec_watch_enable(false);}
bool rec_watch_retune_nowait(uint32_t hz)
{
    if(!rec_watch_enabled() || !rec_watch_enable(false))return false;
    const bool ok=rec_set_freq(hz);
    return rec_watch_enable(true) && ok;
}
/* The sim stops at once: nothing is ever still stopping. */
bool rec_watch_stopping(void){return false;}
bool rec_watch_set_lr_raw(bool raw){if(state.enabled)return false;sim_lr_raw=raw;return true;}
/* No radio to sweep, but the sweep is a state machine as far as the screen
   is concerned - busy or not, with or without findings - and every control
   that acts on a running sweep was unreachable from the bench while this
   returned a flag that never changed. So it keeps the state instead: a
   request starts it, a stop ends it, and it leaves two findings behind for
   whatever wants to tune to one.

   The frequencies are inside the range asked for, because that is the one
   property a caller can check without knowing what the bench made up. */
static bool sim_sweeping;
static int  sim_found;
static rec_scan_bin_t sim_bin[REC_SCAN_BINS];
static bool sim_learning,sim_learn_pending;
static bool sim_learned;
bool rec_watch_request_scan(uint32_t lo,uint32_t hi,uint32_t secs,int bins)
{
    (void)secs;(void)bins;
    if(state.enabled || sim_sweeping || sim_learning)return false;
    if(hi<=lo)return false;
    sim_sweeping=true;
    sim_found=2;
    sim_bin[0].hz=lo+(hi-lo)/4;   sim_bin[0].dbm=-72.0f; sim_bin[0].floor=-120.0f;
    sim_bin[1].hz=lo+(hi-lo)*3/4; sim_bin[1].dbm=-88.0f; sim_bin[1].floor=-120.0f;
    return true;
}
bool rec_watch_scan_busy(void){return sim_sweeping;}
/* A learn reports through the same two as a sweep, as the runtime's does. */
int rec_watch_scan_progress(void){return sim_learning?40:sim_sweeping?50:0;}
const char *rec_watch_scan_stage(void){return sim_learning?"Trying 2400 baud":sim_sweeping?"Sweeping":"";}
/* A fixed picture while sweeping - noise, one strong carrier and one weak
   one - so the analyser's columns, gate and peak marker can be looked at. */
static float sim_strong_dbm=-74.0f;
void rec_watch_sim_strong(float dbm){sim_strong_dbm=dbm;}
/* WATCH's receiver still coming up: not ready, and WATCH refused. */
void rec_watch_sim_ready(bool ready){state.ready=ready;sim_loading=!ready;}
int rec_watch_scan_live(rec_scan_bin_t *o,int m)
{
    if(!sim_sweeping||!o)return 0;
    int n=m<32?m:32;
    for(int i=0;i<n;i++){
        float d=-112.0f+(float)((i*7)%5);
        if(i==9)d=sim_strong_dbm;
        if(i==10)d=-96.0f;
        if(i==23)d=-88.0f;
        o[i].hz=433050000u+(uint32_t)i*54000u;
        o[i].dbm=d;
        o[i].hold=d+(i==9?4.0f:2.0f);
        o[i].floor=-120.0f;
    }
    return n;
}
float rec_watch_scan_live_floor(void){return -120.0f;}
float rec_watch_scan_live_spread(void){return 0.0f;}
int rec_watch_scan_hits(void){return sim_found;}
/* A LEARN asked to stop still owns the radio until the worker returns;
   lingering keeps it running past STOP until rec_watch_sim_result. */
static bool sim_learn_lingers,sim_rewatch;
static void sim_learn_ended(void){if(sim_rewatch){sim_rewatch=false;state.enabled=true;}}
void rec_watch_scan_stop(void){
    if(sim_sweeping){sim_sweeping=false;state.scan_generation++;strcpy(state.scan_result,"Scan stopped");}
    if(sim_learning && !sim_learn_lingers){sim_learning=false;sim_learned=false;state.learn_generation++;strcpy(state.learn_result,"Learn stopped");sim_learn_ended();}
}
bool rec_watch_learn_rewatch(void){if(!sim_learning)return false;sim_rewatch=true;return true;}
void rec_watch_sim_learn_lingers(bool on){sim_learn_lingers=on;}
static rec_scan_on_hit_t sim_on_hit=REC_SCAN_ON_HIT_BUZZ;
void rec_watch_scan_on_hit(rec_scan_on_hit_t m){sim_on_hit=m;}
rec_scan_on_hit_t rec_watch_scan_on_hit_get(void){return sim_on_hit;}
static uint32_t sim_last_hit;
uint32_t rec_watch_scan_last_hit(void){return sim_last_hit;}
static float sim_gate=REC_SCAN_DETECT_DB;
float rec_watch_scan_threshold(void){return sim_gate;}
void rec_watch_scan_set_threshold(float db){sim_gate=db;}
void rec_watch_scan_preview_threshold(float db){sim_gate=db;}
int rec_watch_scan_events(void){return sim_found;}
bool rec_watch_scan_catch(uint32_t hz){(void)hz;if(!sim_sweeping)return false;sim_sweeping=false;return true;}
/* -1 for "no sweep has run", which is what the screen tests to decide
   whether to offer the findings at all - distinct from a sweep that ran and
   found nothing. */
int rec_watch_scan_result(rec_scan_bin_t *out,int max)
{
    if(!sim_found)return -1;
    int n=sim_found<max?sim_found:max;
    if(out)for(int i=0;i<n;i++)out[i]=sim_bin[i];
    return out?n:sim_found;
}
float rec_watch_scan_floor(void){return -120.0f;}
/* Nothing on the air to learn from, so the bench answers with a fixed
   reading once it has been asked - the screen's job is to lay it out and
   say how sure it is, and neither can be checked against a function that
   never returns anything. */
bool rec_watch_request_learn(uint32_t secs)
{(void)secs;if(state.enabled || sim_sweeping || sim_learning)return false;sim_learned=true;sim_rewatch=false;if(sim_learn_pending || getenv("LSSIM_LEARN_BUSY")){sim_learning=true;return true;}state.learn_generation++;strcpy(state.learn_result,"Learn: 2400 baud, sync D391D391, 76% confident");return true;}
bool rec_watch_learn_busy(void){return sim_learning;}
bool rec_watch_learn_result(rec_learn_t *out)
{
    if(!sim_learned)return false;
    if(out) {
        memset(out,0,sizeof(*out));
        out->bitrate=2400;
        out->deviation_hz=18500;
        out->sync_word=0xD391D391u;
        out->confidence=76;
        snprintf(out->note,sizeof(out->note),"valley between two tones");
    }
    return true;
}
bool rec_watch_learn_apply(void)
{
    if(!sim_learned || state.enabled)return false;
    sim_fsk.bitrate=2400;sim_fsk.deviation_hz=18500;sim_fsk.sync_word=0xD391D391u;
    return true;
}
bool rec_watch_fsk_set(const rec_fsk_mod_t *in){if(!in)return false;sim_fsk=*in;return true;}
bool rec_watch_request_export(uint32_t id)
{if(!id)return false;strcpy(state.export_status,"SIMULATED export; no SD write");return true;}
/* READ's live trace while WATCH is on: a quiet band with a remote pressed
   every 1.2 s (300 ms of on/off keying), on the simulator's clock. */
static void sim_scope(void)
{
    static int64_t at;
    const int64_t now=esp_timer_get_time();
    /* LSSIM_SUBGHZ_LIVE: the level is there with nothing listening, as
       RECORD RAW's monitor and an SDR that only streams give it. */
    if(!state.enabled && !getenv("LSSIM_SUBGHZ_LIVE")){at=now;return;}
    if (getenv("LSSIM_SUBGHZ_ARRIVAL") && !state.received) {
        state.received++;
        state.event[0].last_ms=(uint64_t)now/1000;
        state.event[0].last_boot=state.boot_id;
    }
    if(now-at>2000000)at=now-2000000;
    rec_scope_set_dbm(true);
    while(now-at>=4000) {
        at+=4000;
        const int64_t ms=at/1000;
        /* six 36 ms frames with 12 ms gaps, fading and coming back */
        const int64_t in=ms%1200;
        const bool on=in<288 && (in%48)<36;
        const float jitter=(float)((ms*7919)%9)-4.0f;
        const float fade=on?(float)((in/48)%3)*-6.0f:0.0f;
        rec_scope_level(on?-40.0f+fade+jitter:-86.0f+jitter*0.5f,4000);
    }
}
void rec_watch_snapshot(rec_watch_status_t *out){sim_scope();if(out)*out=state;}
void rec_watch_snapshot_all(rec_watch_status_t *out){rec_watch_snapshot(out);}
int rec_watch_pulses(uint32_t id,int32_t *out)
{
    for(int i=0;i<state.count;i++)if(state.event[i].id==id) {
        const int n=state.event[i].edges;
        memcpy(out,sim_pulses[i],(size_t)n*sizeof(*out));
        return n;
    }
    return 0;
}
bool rec_watch_request_pin(uint32_t id,bool pin)
{for(int i=0;i<state.count;i++)if(state.event[i].id==id){state.event[i].pinned=pin;return true;}return false;}
bool rec_watch_alert_target(const char *peer)
{if(!peer)return false;strncpy(state.peer,peer,16);state.peer[16]=0;state.alerts=peer[0]!=0;return true;}

/* Standalone watch fixtures have no finger; lssim has its own (lssim_input.c).
   Not weak: a weak definition is not found across objects by the MinGW linker. */
#ifndef LSSIM_HAS_INPUT_FINGER
/* One scripted finger, for a control that follows a drag: down at (sc,sr),
   now at (c,r). */
static bool sim_held;
static int sim_sc,sim_sr,sim_c,sim_r;
void rec_watch_sim_finger(bool down,int sc,int sr,int c,int r)
{sim_held=down;sim_sc=sc;sim_sr=sr;sim_c=c;sim_r=r;}
bool ls_tui_touch_held(int *sc,int *sr,int *c,int *r)
{
    if(!sim_held)return false;
    if(sc)*sc=sim_sc;
    if(sr)*sr=sim_sr;
    if(c)*c=sim_c;
    if(r)*r=sim_r;
    return true;
}
bool ls_tui_touch_px(int *x,int *y,int *x0,int *y0,int64_t *since)
{(void)x;(void)y;(void)x0;(void)y0;(void)since;return false;}
bool ls_tui_touch_input_held(int *sc,int *sr,int *c,int *r)
{return ls_tui_touch_held(sc,sr,c,r);}
bool ls_tui_touch_input_px(int *x,int *y,int *x0,int *y0,int64_t *since)
{return ls_tui_touch_px(x,y,x0,y0,since);}
void ls_tui_touch_client(int col,int row,int x,int y,bool down)
{(void)col;(void)row;(void)x;(void)y;(void)down;}
void ls_tui_touch_client_clear(void) {}
unsigned ls_tui_touch_pair(int xy[4]) { (void)xy; return 0; }
void ls_tui_touch_claim(void) {}
void ls_tui_touch_tray(bool enabled) { (void)enabled; }
void ls_tui_touch_changed(void) {}
bool ls_tui_touch_blocked(void) { return false; }
int ls_tui_touch_velocity(void) { return 0; }
int ls_tui_touch_excursion(void) { return 0; }
bool ls_tui_touch_tap_px(int *x0, int *y0, int *x, int *y)
{
    (void)x0; (void)y0; (void)x; (void)y;
    return false;
}
void ls_tui_touch_limit(int row) { (void)row; }
uint32_t ls_tui_touch_drags(int *a,int *b,int *c,int *d)
{(void)a;(void)b;(void)c;(void)d;return 0;}
void ls_tui_pointer_set(int col,int row) {(void)col;(void)row;}
bool ls_tui_pointer_cell(int *col,int *row) {(void)col;(void)row;return false;}
void ls_tui_input_now(uint8_t mods,uint8_t clicks) {(void)mods;(void)clicks;}
uint8_t ls_tui_input_mods(void) {return 0;}
uint8_t ls_tui_input_clicks(void) {return 0;}
#endif

static bool file_replay_busy;
static char file_replay_result[112];
static int file_replay_count, file_replay_dbm;
bool rec_watch_request_replay_file(const char *path,int dbm)
{
    if(!path || !path[0] || file_replay_busy || state.enabled)return false;
    file_replay_busy=true;file_replay_count++;file_replay_dbm=dbm;
    sim_air_send(0,dbm);
    snprintf(file_replay_result,sizeof(file_replay_result),"Replay queued");return true;
}
void rec_watch_set_expander(rec_expand_fn fn) {(void)fn;}
bool rec_watch_replay_status(char *out,size_t len)
{
    if(sim_air_end && esp_timer_get_time()>=sim_air_end) {
        file_replay_busy=false;
        sim_air_end=0;
        snprintf(file_replay_result,sizeof(file_replay_result),"%s",sim_air_result);
    }
    if(out && len)snprintf(out,len,"%s",file_replay_result);
    return file_replay_busy || sim_air_end!=0;
}
void rec_watch_sim_file_done(const char *result)
{file_replay_busy=false;snprintf(file_replay_result,sizeof(file_replay_result),"%s",result);}
int rec_watch_sim_file_count(void){return file_replay_count;}
int rec_watch_sim_file_dbm(void){return file_replay_dbm;}

void rec_watch_sim_hits(int n)
{
    if(n<0)n=0;if(n>REC_SCAN_BINS)n=REC_SCAN_BINS;
    sim_found=n;
    for(int i=0;i<n;i++) {
        sim_bin[i].hz=433000000u+(uint32_t)i*10000u;
        sim_bin[i].dbm=-60.0f-i;sim_bin[i].seen=1;
    }
}
void rec_watch_sim_learn_pending(bool pending){sim_learn_pending=pending;}
/* ON DETECTION LISTEN, as the runtime does it: the sweep stops on its first
   hit, the receiver is tuned there, and WATCH starts when READ's radio is
   the one that swept. */
void rec_watch_sim_catch(uint32_t hz)
{
    sim_last_hit=hz;frequency=hz;sim_sweeping=false;
    state.scan_generation++;
    snprintf(state.scan_result,sizeof(state.scan_result),"Caught %.4f MHz - receiver started",hz/1e6);
    if(source==REC_SOURCE_SX1262)state.enabled=true;
}
/* A learn result that names a rate is one that found something; any other
   is a learn that ended with nothing to apply, as the runtime's does. */
void rec_watch_sim_result(bool learn,const char *result)
{
    if(learn){sim_learning=false;sim_learned=strstr(result,"baud")!=NULL;state.learn_generation++;snprintf(state.learn_result,sizeof(state.learn_result),"%s",result);sim_learn_ended();}
    else {sim_sweeping=false;state.scan_generation++;snprintf(state.scan_result,sizeof(state.scan_result),"%s",result);}
}

/* An LR2021 I/Q recording as the screen sees it: busy until it is stopped or
   the bench says it finished, then a result line. */
static bool sim_iq_busy;
static char sim_iq_result[112];
static bool sim_iq_refuse;
bool rec_watch_iq_record(uint32_t hz){(void)hz;if(state.enabled || sim_iq_busy || sim_iq_refuse)return false;sim_iq_busy=true;sim_iq_result[0]=0;return true;}
void rec_watch_sim_iq_refuse(bool on){sim_iq_refuse=on;}
void rec_watch_iq_stop(void){if(sim_iq_busy){sim_iq_busy=false;snprintf(sim_iq_result,sizeof(sim_iq_result),"I/Q stopped");}}
bool rec_watch_iq_status(char *out,size_t len){if(out && len)snprintf(out,len,"%s",sim_iq_result);return sim_iq_busy;}
void rec_watch_sim_iq_done(const char *result){sim_iq_busy=false;snprintf(sim_iq_result,sizeof(sim_iq_result),"%s",result);}
bool rec_watch_iq_packet(char *out,size_t len){if(out && len)out[0]=0;return false;}

bool rec_watch_request_export_to(uint32_t id,const char *name,const char *dir)
{
    char path[200];
    if(!id || !name || !dir)return false;
    snprintf(path,sizeof(path),"%s/%s.sub",dir,name);
    FILE *f=fopen(path,"w");
    if(!f){strcpy(state.export_status,"Export refused: no such folder");return true;}
    fputs("Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\nPreset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n"
          "RAW_Data: 400 -1200 1200 -400 400 -1200 1200 -400 400 -1200 1200 -6000\n",f);
    fclose(f);
    strcpy(state.export_status,"Saved");return true;
}
bool rec_watch_request_named_export(uint32_t id,const char *name)
{(void)name;return rec_watch_request_export(id);}
