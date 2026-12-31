/* SPDX-License-Identifier: GPL-3.0-only
 * Talk: a two-way radio in seven modes. FM, P25 and DMR over
 * I/Q from the LR2021 or the SX1262, digital voice over FLRC, GFSK, LoRa and LS-SL,
 * and a USB receiver as a second pair of ears. */
#include <lakeshark_app.h>
#include "lap_nfm.h"
#include "lap_p25.h"
#include "star_rx.h"
#include <lakeshark_ui.h>
#include "lap_listen.h"
#include "lap_wave.h"
#include "lap_held.h"
#include "lap_canvas_keys.h"
#include "lap_frs.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ATTR(c) LAP_ATTR((c) | LAP_BRIGHT, LAP_BLACK)
enum { BLOCK=2048 };
static bool lr_board;
#include "station.h"
#include "ear.h"
static ear_t main_ear;
static int16_t iq[2*BLOCK],sound[AUDIO];
static lap_listen_t radio;
static lap_held_t history[PLANS+2];
#define air (history[L.vfo[bank]?PLANS+bank:L.plan[bank]])
static lap_wave_t voice;
static lap_mark_t marks[128];
static int power,fault,hint;
static bool seen,passing,scanning,locked,checking_tx,occupied;
static uint32_t last_data,dwell,quiet,hint_at,quiet_samples;
static unsigned gaps;
static const char *status="Starting",*notice;
static uint32_t notice_at;
static bool editing,invalid,previewing;
static char entry[10];
/* The decoder's own numbers. A gap clears them; the last call stays on show. */
static bool p25_started,p25_fault,dmr_ready;
static lap_p25_stats_t digi,last_burst;
static char block_log[32],last_blocks[32],call_name[20];
static uint32_t p25_at,call_at;
static lap_dmr_bench_t bench;
/* The transmitter. mic is the microphone, or -1 while a clip is sent. */
static struct {
    bool blocked,live,clip,automatic,dmr_live,dmr_limit,ending;
    int mic,tx,radio,fill,tone;
    int16_t x0,y0,samples[256];
    uint8_t bits[1600];
    unsigned queued;
    uint32_t hz,start,last,air_at,release,held,blocks;
    unsigned lost,peak;
    star_tx_t mod;
} ptt;
static void note(const char *msg) { notice=msg;notice_at=lap_millis(); }

static int signal_row(void) { return L.vfo[bank]?0:L.ch[bank]-1; }
static lap_radio_info_t hw[LAP_RADIOS_MAX];
static bool listen_only;    /* no radio on this board that can send */
static int onboard(void) {
    listen_only=false;
    const int n=lap_radio_list(hw,LAP_RADIOS_MAX);
    for(int i=0;i<n;i++) if(hw[i].present && (hw[i].kind==LAP_RADIO_KIND_LR2021 || hw[i].kind==LAP_RADIO_KIND_SX1262)) {
        lr_board=hw[i].kind==LAP_RADIO_KIND_LR2021;
        return i;
    }
    listen_only=true;
    return -1;
}
static int tx_delay(void) { return st.delay<0?(lr_board?500:0):st.delay; }
static int find_usb(void) {
    const int n=lap_radio_list(hw,LAP_RADIOS_MAX);
    for(int i=0;i<n;i++) if(hw[i].present && (hw[i].kind==LAP_RADIO_KIND_RTL || hw[i].kind==LAP_RADIO_KIND_HACKRF)) return i;
    return -1;
}
#include "clean.h"
#include "instruments.h"
#include "speaker.h"
#include "seal.h"
#include "link.h"
static void route_main(void);
static void tune(int ch,bool manual);
#include "watch.h"
#include "digital.h"

static uint32_t rx_center(void) { return checking_tx?tx_hz():rx_hz(); }
static void reset_signal(void) {
    silence();
    if(p25_started) lap_p25(LAP_P25_STOP,NULL,0);
    p25_started=p25_fault=dmr_ready=false;
    memset(&digi,0,sizeof digi);
    memset(block_log,0,sizeof block_log);
    last_burst.ldu=last_burst.nid=last_burst.unit=0;
    quiet_samples=0;occupied=false;
    lap_held_put(&air,0,lap_millis());
    reset_plot();
    hint=0;dwell=quiet=0;
    locked=false;
    ear_reset(&main_ear);
    prime=LAP_AUDIO_RATE/25;
    power=-120;
    seen=passing=false;
}
static void input_break(void) {
    const lap_p25_stats_t previous=digi.ldu?digi:last_burst;
    if(digi.ldu) memcpy(last_blocks,block_log,sizeof last_blocks);
    reset_signal();
    if(digital) last_burst=previous;
}
/* Pick who hears line A: the packet session, the USB receiver or the onboard
   radio's own receiver. Only one of them may hold the onboard radio. */
static void close_rx(void) {
    const bool on=radio.on;
    lap_listen_off(&radio);
    radio.on=on;
    reset_signal();
}
static void route_main(void) {
    const bool on=radio.on;
    link_close();
    lap_listen_off(&radio);
    reset_signal();
    fault=0;last_data=lap_millis();
    radio.on=on;
    radio.hz=rx_center();
    radio.tried=false;
    status=on?"Tuning":"Paused";
}
static void retune(bool manual) {
    if(manual) scanning=false;
    station_changed();
    if(linked) {route_main();return;}
    reset_signal();
    last_data=lap_millis();
    if(main_usb()) {status="Tuning";return;}
    const bool on=radio.on;
    if(!lap_listen_tune(&radio,rx_center()) && on) {
        lap_listen_off(&radio);
        lap_listen_on(&radio);
    }
    if(on) status="Tuning";
}
static void tune(int ch,bool manual) {
    lap_held_put(&air,0,lap_millis());
    L.vfo[bank]=0;L.ch[bank]=ch;
    retune(manual);
}
static void select_line(int which) {
    if(bank==which) return;
    lap_held_put(&air,0,lap_millis());
    bank=which;
    retune(true);
}
static void fail_rx(int e) {
    scanning=false;
    lap_listen_off(&radio);
    reset_signal();
    fault=e;
    status=e==LAP_RX_EBUSY?"Radio busy":e==LAP_RX_EACCES?"Allow the radio":"Radio stopped";
}
/* One block of channel I/Q for line A, from either receiver. */
static void feed(const int16_t *x,int n,unsigned rate,uint32_t now) {
    last_data=now;seen=true;
    put_iq(x,n,rate);
    if(digital) {
        digital_block(x,n,rate);
        sample_level((int)main_ear.quality,n,rate);
        digital_scan(n,rate);
        return;
    }
    const int code=L.tone[bank];
    if(!main_ear.passing) nr_start(false,code);
    const int got=ear_fm(&main_ear,x,n,rate,level,checking_tx?0:code,sound);
    power=(int)star_rx_power_db(&main_ear.rx);
    sample_level((int)main_ear.quality,n,rate);
    occupied=main_ear.signal || main_ear.hang;
    if(occupied) quiet_samples=0;
    else if(quiet_samples<rate*3) quiet_samples+=n;
    if(checking_tx) {status=occupied?"Channel busy":"Checking channel";return;}
    const bool signal=main_ear.hot>=2;
    lap_held_put(&air,signal?1u<<signal_row():0,now);
    if(signal && main_ear.heard) {hint=main_ear.heard;hint_at=now;}
    if(hint && now-hint_at>5000) hint=0;
    if(scanning) {
        dwell+=n;
        if(signal) {locked=true;quiet=0;} else quiet+=n;
        if((!locked && dwell>=rate/10) || (locked && quiet>=rate*3/2)) {
            tune(L.ch[bank]%plans[L.plan[bank]].count+1,false);return;
        }
    }
    passing=main_ear.passing;
    if(got) {
        char name[20];
        const uint32_t hz=rx_hz();
        if(L.vfo[bank]) snprintf(name,sizeof name,"%u.%04u",(unsigned)(hz/1000000),(unsigned)(hz%1000000/100));
        else snprintf(name,sizeof name,"CH %02d",L.ch[bank]);
        if(st.nr) nr_process(sound,got,(float)power,true);
        speak(FROM_MAIN,name,sound,got);
    }
    status=passing?"Receiving":main_ear.hang?"Other tone":"Listening";
}
static void pump(void) {
    const uint32_t now=lap_millis();
    if(!radio.on) {status=fault?status:"Paused";return;}
    if(ptt.mic) return;
    if(linked) {link_pump(now);return;}
    if(listen_only && !ears.present) {status="Plug in an RTL-SDR";return;}
    if(!main_usb()) {
        if(!lap_listen_step(&radio)) {
            if(seen) input_break();
            status=lap_listen_word(&radio);
            if(!radio.h) last_data=now;
            else if(now-last_data>3000) fail_rx(LAP_RX_EIO);
            return;
        }
        if(now-last_data>3000) {fail_rx(LAP_RX_EIO);return;}
        const unsigned rate=radio.cfg.rate_hz;
        for(int i=0;i<12;i++) {
            lap_iq_meta_t m={0};
            const int n=lap_rx_read(radio.h,iq,rate==STAR_IQ_RATE?BLOCK:512,&m);
            if(n<0) {fail_rx(n);return;}
            if(!n) break;
            if(m.rate_hz!=rate) {fail_rx(LAP_RX_ERANGE);return;}
            if(m.center_hz!=rx_center()) continue;
            if(m.flags&(LAP_IQ_GAP|LAP_IQ_RETUNED)) {
                if(!(m.flags&LAP_IQ_RETUNED)) gaps++;
                if(m.flags&LAP_IQ_RETUNED) reset_signal();
                else if(!digital) star_rx_init(&main_ear.rx);
            }
            feed(iq,n,rate,now);
            if(lap_millis()-now>=22) break;
        }
    } else if(!ears.h) status="Opening RTL";
    if(digital) digital_audio(now);
    if(seen && now-last_data>600) {input_break();status="Waiting for the radio";}
}
static void reset_ptt(void);
static void init_panel(void);
static void enter(void) {
    lr_board=true;
    onboard();
    station_load();
    secret_load();
    memset(&ptt,0,sizeof ptt);
    memset(&ears,0,sizeof ears);ears.open=-1;
    memset(&wire,0,sizeof wire);
    for(int i=0;i<PLANS+2;i++) lap_held_clear(&history[i]);
    lap_wave_init(&voice,marks,128,LAP_AUDIO_RATE);
    voice.ring=true;
    init_display();
    reset_ptt();
    init_panel();
    mix_error=0;scanning=checking_tx=editing=invalid=previewing=replaying=false;
    fault=0;gaps=skipped=0;entry[0]=0;notice=NULL;
    audible=true;tape_at=tape_from=0;talking=-1;
    lap_listen_init(&radio,rx_hz(),STAR_IQ_RATE);
    radio.flags|=LAP_LISTEN_HANDHELD;
    ears.present=find_usb()>=0;
    reset_signal();
    last_data=lap_millis();
    status="Starting";
}
#include "ptt.h"
#include "panel.h"

/* An army handheld: whip, channel knob, grille, star and the key on its side. */
LAP_ICON_PX("........7...........", "........7...........", "........7...........",
            "........7...........", "........77..33......", "........77..33......",
            "......aaaaaaaaaa....", "......2222222222....", "......2222222222....",
            ".....32888888882....", ".....32222222222....", ".....32888888882....",
            "......2222222222....", "......2222f22222....", "......22fffff222....",
            "......222fff2222....", "......222f2f2222....", "......2222222222....");

LAP_APP(.id="walkie", .name="TALK", .sub="Voice radio, seven modes", .version="0.11.0",
        .author="LakeShark", .flags=LAP_CAP_RADIO_RX|LAP_CAP_RADIO_TX|LAP_CAP_MIC, .icon=LAP_ICON_TOWER,
        .color=LAP_CYAN, .enter=enter, .leave=leave, .draw=draw, .key=key, .touch=touch);
