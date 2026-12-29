/* SPDX-License-Identifier: GPL-3.0-only
 * LakeShark StarLight, LR2021 I/Q or SX1262 NFM16. The owner controls board volume.
 * Held voice and confirmed speech share one foreground TX switch.
 */
#include <lakeshark_app.h>
#include "lap_nfm.h"
#include "lap_p25.h"
static bool digital,dmr,dmr_ready,p25_started,p25_fault,unit_edited;
static lap_p25_config_t dmr_group={.nac=LAP_DMR_ANY_CC|LAP_DMR_ANY_SLOT};
static lap_p25_config_t group={0x293,1,1001};
static lap_p25_stats_t digi;
static char block_log[32];
/* A gap always tears down the decoder. Keep the last numbers solely for
 * the panel until another voice unit arrives or the operator retunes. */
static lap_p25_stats_t last_burst;
static char last_blocks[32];
static unsigned p25_at,buffer_at;
static bool buffering;
static int id_dialog,id_field;
#include "star_rx.h"
#include <lakeshark_ui.h>
#include "lap_tabs.h"
#include "lap_listen.h"
#include "lap_wave.h"
#include "lap_held.h"
#include "lap_frs.h"
#include <stdio.h>
#include <string.h>

#define ATTR(c) LAP_ATTR((c) | LAP_BRIGHT, LAP_BLACK)
enum { BLOCK = 2048, AUDIO = 272 };
static star_rx_t rx;
static star_squelch_t gate;
static int16_t iq[2*BLOCK], out[AUDIO];
static lap_listen_t radio;
/* Keep a preset cursor for each bank while its VFO is in use. */
static lap_held_t history[4];
static uint32_t vfo[2];
static unsigned step_index[2];
static const struct { unsigned hz; const char *label; } steps[]={
    {25000,"25"},{12500,"12.5"},{10000,"10"},{6250,"6.25"},{5000,"5"},{2500,"2.5"},
    {20000,"20"},{50000,"50"}
};
static bool frs[2];
#define air (history[vfo[bank]?2+bank:frs[bank]])
static lap_wave_t voice;
static lap_mark_t marks[128];
static int channel, code, level, heard, power, fault;
static int first, pressed;
static const char *notice;
static uint32_t digit_at, press_at, notice_at;
static int bank, standby, standby_code, line_y, line_h;
static int channels(void) { return frs[bank]?22:16; }
static uint32_t memory_hz(int i,int ch) {
    if(vfo[i]) return vfo[i];
    return frs[i]?lap_frs_hz(ch):star_channel_hz(ch);
}
static uint32_t station(int ch) { return memory_hz(bank,ch); }
static int signal_row(void) { return vfo[bank]?0:channel-1; }
static bool editing, invalid;
static char entry[10];
static unsigned gaps, skipped, hang, attack;
static bool audible, passing, seen, previewing;
static uint32_t last_data;
static const char *status;
static bool scanning, locked;
static int hot, hint;
static uint32_t dwell, quiet, hint_at;

enum { LINK_AUTO, NATIVE, HYBRID, DUPLEX, MONITOR };
static int link_mode;
static bool lr_voice,voice_0dbm;
static lap_dmr_bench_t bench;
static bool rtl, together, suppress, checking_tx, occupied;
static uint32_t quiet_samples;
static uint32_t probe_at, tail_at;
static uint32_t tx_hz(void) {
    if(link_mode!=DUPLEX) return station(channel);
    return memory_hz(1-bank,standby);
}
enum { USB_RATE=2*STAR_IQ_RATE, OFFSET=USB_RATE/4 };
static uint32_t rx_center(void) { return (checking_tx?tx_hz():station(channel))+(rtl?OFFSET:0); }
/* Shift the wanted channel away from the USB receiver's DC spur. Rotate
   by +Fs/4 then low-pass and halve in place. Phase spans USB read boundaries. */
static struct { int z[2][4]; unsigned phase; } mixer;
static int downsample(int n) {
    int count=0;
    for(int j=0;j<n;j++) {
        int a=iq[2*j], b=iq[2*j+1];
        unsigned p=mixer.phase++ & 3;
        int x[2]={p==0?a:p==1?-b:p==2?-a:b,p==0?b:p==1?a:p==2?-b:-a};
        for(int k=0;k<2;k++) {
            int *z=mixer.z[k];
            if(p&1) {
                int v=(x[k]+4*z[0]+6*z[1]+4*z[2]+z[3])/16;
                iq[2*count+k]=(int16_t)(v>32767?32767:v);
            }
            z[3]=z[2]; z[2]=z[1]; z[1]=z[0]; z[0]=x[k];
        }
        count+=p&1;
    }
    return count;
}
#include "clean.h"
#include "instruments.h"

/* The live speaker ring is nonblocking. Keep unsent voice for up to 128 ms. */
/* App level, independent of the owner's hardware volume. Scale a
 * scratch copy, since lap_voice_play may accept only part of a block. */
static unsigned audio_level=100,mic_level=100;
static int play_local(const int16_t *x,int n) {
    static int16_t scaled[2048];
    if(audio_level==100)return lap_voice_play(x,n);
    if(n>2048)n=2048;
    for(int i=0;i<n;i++)scaled[i]=(int)x[i]*(int)audio_level/100;
    return lap_voice_play(scaled,n);
}
static int16_t speaker[2048];
static unsigned pending_audio;
static bool primed;
static int mix_error;
static void speaker_flush(void) {
    if(!pending_audio || !audible || !passing) return;
    /* Keep the DAC fed across uneven UI frames. Start each open
       squelch with 40 ms of actual audio, discarding it on mute. */
    if(!primed && pending_audio<LAP_AUDIO_RATE/25) return;
    int n=play_local(speaker,pending_audio);
    if(n<0) {
        mix_error=n;
        return;
    }
    if(n) {
        primed=true;
        pending_audio-=n;
        if(pending_audio) memmove(speaker,speaker+n,pending_audio*sizeof(*speaker));
        mix_error=0;
    }
}
static void silence(void) {
    primed=false;
    pending_audio=0;
    attack = hang = 0;
    passing = false;
}

static void reset_signal(void) {
    silence();
    if(p25_started) lap_p25(LAP_P25_STOP,NULL,0);
    p25_started=p25_fault=buffering=dmr_ready=false;
    memset(&digi,0,sizeof digi);
    memset(block_log,0,sizeof block_log);
    last_burst.ldu=0;
    quiet_samples=0;occupied=false;
    memset(&mixer,0,sizeof mixer);
    lap_held_put(&air,0,lap_millis());
    reset_plot();
    lap_wave_init(&voice,marks,128,LAP_AUDIO_RATE);
    voice.ring=true;
    hot = hint = 0;
    dwell = quiet = 0;
    locked = false;
    star_rx_init(&rx);
    star_squelch_init(&gate);
    heard = 0;
    power = -120;
    seen = passing = false;
}

static void input_break(void) {
    lap_p25_stats_t previous=digi.ldu?digi:last_burst;
    if(digital && digi.ldu)memcpy(last_blocks,block_log,sizeof last_blocks);
    reset_signal();
    if(digital)last_burst=previous;
}
static void close_rx(void) {
    lap_listen_off(&radio);
    reset_signal();
}

/* Ask the SDK for current indices. USB hotplug can reorder the list. */
static int find_frontend(bool usb,uint32_t hz) {
    static lap_radio_info_t list[LAP_RADIOS_MAX];
    int n=lap_radio_list(list,LAP_RADIOS_MAX);
    for(int i=0;i<n;i++) {
        const lap_radio_info_t *r=&list[i];
        if(!r->present || r->busy || hz<r->min_hz || hz>r->max_hz) continue;
        if(usb?(r->kind==LAP_RADIO_KIND_RTL && (r->features&LAP_RXF_IQ)):
             (r->kind==LAP_RADIO_KIND_LR2021 || r->kind==LAP_RADIO_KIND_SX1262)) return i;
    }
    return -1;
}
static void route(bool usb) {
    bool on=radio.on;
    close_rx();
    radio.gain=LAP_GAIN_AUTO;
    rtl=usb;
    radio.hz=rx_center();
    radio.rate=usb?USB_RATE:STAR_IQ_RATE;
    radio.flags=usb?0:LAP_LISTEN_HANDHELD;
    strcpy(radio.want,usb?"RTL-SDR":"");
    fault=0;
    last_data=probe_at=lap_millis();
    if(on) lap_listen_on(&radio);
    status=on?"Tuning":"Paused";
}
static void probe(void) {
#ifndef WALKIE_SIM
    bool usb=link_mode!=NATIVE && find_frontend(true,station(channel)+OFFSET)>=0;
    if(usb!=rtl) route(usb);
#endif
    probe_at=lap_millis();
}
static void reset_ptt(void);
static void enter(void) {
    reset_ptt();
    digital=dmr=false;id_dialog=0;
    dmr_group=(lap_p25_config_t){.nac=LAP_DMR_ANY_CC|LAP_DMR_ANY_SLOT};
    unit_edited=false;group=(lap_p25_config_t){0x293,1,1001};
    static lap_radio_info_t hw[LAP_RADIOS_MAX];
    int count=lap_radio_list(hw,LAP_RADIOS_MAX);
    lr_voice=voice_0dbm=false;
    for(int j=0;j<count;j++) if(hw[j].present) {
        if(hw[j].kind==LAP_RADIO_KIND_SX1262) group.unit=1002;
        if(hw[j].kind==LAP_RADIO_KIND_LR2021) lr_voice=true;
    }
    if(lr_voice)bench.delay_us=500;
    link_mode=NATIVE;
    rtl=together=suppress=checking_tx=false;
    init_display();
    mix_error=0;
    scanning = false;
    for(int i=0;i<4;i++) lap_held_clear(&history[i]);
    vfo[0]=vfo[1]=0;
    step_index[0]=step_index[1]=0;
    frs[0]=false; frs[1]=true;
    fault = code = 0;
    first=pressed=-1;notice=NULL;
    channel = 7;
    bank = standby_code = line_h = 0;
    standby = 1;
    editing=invalid=false; entry[0]=0;
    level = 3;
    gaps = skipped = 0;
    audible = true;
    lap_listen_init(&radio,station(channel),STAR_IQ_RATE);
#ifdef WALKIE_SIM
    strcpy(radio.want,"SIM");
#else
    radio.flags |= LAP_LISTEN_HANDHELD;
#endif
    last_data=lap_millis();
    probe();
    status = "Finding radio";
    reset_signal();
}

static void fail_rx(int e) {
    scanning = false;
    if(rtl) { route(false); return; }
    close_rx();
    fault = e;
    status = e == LAP_RX_EBUSY ? "Radio busy" :
             e == LAP_RX_EACCES ? "RX denied" :
             e == LAP_RX_ERANGE ? "Check rate" : "RX stopped";
}

static void retune(int ch, bool manual) {
    if (manual) scanning=false;
    channel=ch;
    reset_signal();
    bool was_on=radio.on;
    if (!lap_listen_tune(&radio,rx_center()) && was_on) {
        lap_listen_off(&radio);
        lap_listen_on(&radio);
    }
    last_data=lap_millis();
    if (radio.on) status="Tuning";
}

static void tune(int ch,bool manual) {
    lap_held_put(&air,0,lap_millis());
    vfo[bank]=0;
    retune(ch,manual);
}

/* One front end. Only the selected memory owns the receiver. */
static void select_line(int which) {
    if (bank==which) return;
    int next=standby, tone=standby_code;
    standby=channel;
    standby_code=code;
    lap_held_put(&air,0,lap_millis());
    bank=which;
    code=tone;
    retune(next,true);
}

static void play_voice(int samples) {
    if (audible && !suppress && !previewing && passing && samples) {
        /* Fade up over 4 ms after the gate opens to avoid a click. */
        for (int j=0; j<samples && attack<64; ++j)
            out[j]=(int16_t)((int)out[j]*(int)++attack/64);
        if(pending_audio+samples>2048) speaker_flush();
        if(pending_audio+samples>2048) {
            unsigned drop=pending_audio+samples-2048;
            pending_audio-=drop;skipped+=drop;
            memmove(speaker,speaker+drop,pending_audio*sizeof(*speaker));
        }
        memcpy(speaker+pending_audio,out,samples*sizeof(*out));
        pending_audio+=samples;
    }
}
#include "digital.h"
/* An I/Q bias can make idle noise look like a centered carrier. Compare
 * energy after removing the mean with first-difference energy. For white
 * noise the latter is twice the former. Adjacent FM samples are correlated.
 * Limit this check to weak, unqualified blocks with a measurable noise floor. */
static bool idle_iq(const int16_t *samples,int pairs) {
    if(pairs<1024)return false;
    float si=0,sq=0,power_sum=0,diff=0;
    for(int j=0;j<pairs;j++) {
        float x=samples[2*j],y=samples[2*j+1];
        si+=x;sq+=y;
        power_sum+=x*x+y*y;
        if(j) {
            float dx=x-samples[2*j-2],dy=y-samples[2*j-1];
            diff+=dx*dx+dy*dy;
        }
    }
    float bias=(si*si+sq*sq)/pairs,variation=power_sum-bias;
    return variation>4.f*pairs && variation>.06f*bias && diff>1.87f*variation;
}
static void pump(void) {
    if (!radio.on) return;
    uint32_t now=lap_millis();
    if(!together && !rtl && now-probe_at>=5000) probe();
    if(suppress && !together && now-tail_at>=320) suppress=false;
    if (!lap_listen_step(&radio)) {
        /* Closing the old session is asynchronous. Give lap_listen time
           to retry EBUSY rather than bouncing back to the old device. */
        if(rtl && (now-last_data>3000 || (!radio.h && (seen || together)))) {
            route(false);return;
        }
        if (seen) input_break();
        status=lap_listen_word(&radio);
        if (!radio.h && !rtl) last_data=now;
        else if (now-last_data>3000) fail_rx(LAP_RX_EIO);
        return;
    }
    if (now - last_data > 3000) { fail_rx(LAP_RX_EIO); return; }

    const bool sx=radio.cfg.flags==LAP_RX_NFM16;
    /* The permission dialog can finish after enter() first lists radios. */
    if(!lr_voice) {
        for(int j=0;j<radio.n;j++)
            if(radio.radios[j].present && radio.radios[j].kind==LAP_RADIO_KIND_LR2021)
                {lr_voice=true;bench.delay_us=500;}
    }
    if(!unit_edited && group.unit==1001) {
        for(int j=0;j<radio.n;j++)if(radio.radios[j].kind==LAP_RADIO_KIND_SX1262)group.unit=1002;
    }
    const unsigned rate=sx?LAP_NFM_RATE:STAR_IQ_RATE;
    /* Bound the resampled audio to AUDIO for either source. */
    for (int i=0; i<10; ++i) {
        lap_iq_meta_t m = {0};
        int n = lap_rx_read(radio.h, iq, sx?240:BLOCK, &m);
        if (n < 0) { fail_rx(n); return; }
        if (!n) break;
        if (m.rate_hz != (rtl?USB_RATE:rate)) { fail_rx(LAP_RX_ERANGE); return; }
        if (m.center_hz != rx_center()) continue;
        if (m.flags & (LAP_IQ_GAP | LAP_IQ_RETUNED)) {
            if ((m.flags & LAP_IQ_GAP) && !(m.flags & LAP_IQ_RETUNED)) ++gaps;
            if(m.flags&LAP_IQ_RETUNED)reset_signal();
            else {
                /* Retain only completed level buckets on a brief same-channel break.
                   Audio and decoder state must never span missing samples. */
                unsigned history_count=seen && !digital && now-last_data<=250u ? levels : 0;
                input_break();
                mark_level_gap(history_count);
            }
        }
        if(rtl && !(n=downsample(n))) continue;
        last_data = now;
        seen = true;
        if(digital) {
            p25_rx_block(sx,n,rate);
            if(lap_millis()-now>=18)break;
            continue;
        }
        int samples;
        float db;
        bool centered;
        if (sx) {
            /* The worker may still be draining the previous P25 filter. */
            if(iq[1]%5==-1)continue;
            int sum=0, open=0;
            for(int j=0;j<n;j++) {
                int v=iq[2*j+1];
                open+=LAP_NFM_OPEN(v);
                sum+=v<0?-v:v;
                iq[j]=iq[2*j];
            }
            samples=(int)star_rx_process_fm(&rx,iq,n,out,AUDIO);
            db=-sum/(10.f*n);
            centered=open*2>=n && (!level || db>=-127+3*level);
        } else {
            samples=(int)star_rx_process(&rx, iq, n, out, AUDIO);
            db=star_rx_power_db(&rx);
            int threshold = 72 + 2 * level;
            centered=db > -100 && rx.measured && rx.centered*100 >= (unsigned)threshold*rx.measured &&
                     (!level || rx.excursions*20 <= rx.measured);
            if(centered && level && !occupied && !rtl && db < -45.f && idle_iq(iq,n))
                centered=false;
        }
        power = (int)db;
        sample_level(power,n,rate);
        heard = star_rx_ctcss_heard(&rx);
        if (centered) {
            if (hot < 3) ++hot;
        } else hot = 0;
        /* A station already talking on arrival would become the learned
           floor. Require two centred blocks before accepting that case. */
        bool energy = sx ? centered : star_squelch_update(&gate, db, level, now);
        /* Do not let one noisy IQ block reopen the speaker after PTT.
           The SX discriminator already qualifies each hardware sample. */
        bool signal = hot >= 2 || (energy && centered && level>0 && (sx || occupied));
        /* Bridge brief fades for up to 40 ms. Never bridge a retune or
           a mismatch with the selected tone. Count samples, not UI ticks. */
        if (signal) hang=rate/25;
        else hang = hang>(unsigned)n ? hang-n : 0;
        bool carrier = signal || hang || (!level && !scanning);
        occupied=signal || hang;
        if(occupied) quiet_samples=0;
        else if(quiet_samples<rate*3) quiet_samples+=n;
        if(checking_tx) {
            status=occupied?"TX channel busy":"Checking TX channel";
            if(lap_millis()-now>=18) break;
            continue;
        }
        lap_held_put(&air,signal ? 1u<<signal_row() : 0,now);
        if (signal) {
            if (heard) { hint = heard; hint_at = now; }
        }
        if (hint && now-hint_at>3000) hint=0;
        if (scanning) {
            dwell += n;
            if (signal) { locked=true; quiet=0; }
            else quiet += n;
            if ((!locked && dwell >= rate/10) || (locked && quiet >= rate)) {
                tune(channel%channels()+1,false);
                return;
            }
        }
        bool pass = carrier && (!code || code == heard);
        if(pass) {
            if(!passing) nr_start(sx,code);
            nr_process(out,samples,db,centered);
            measure_voice(out,samples,!passing);
        }
        if (!pass && passing) {
            silence();
            /* Never admit a new LR carrier on a previous call's tone.
               A quiet noise block can otherwise momentarily re-open RX
               before the half-second CTCSS detector has decayed. */
            if(!sx && !carrier && code) {
                star_rx_init(&rx);
                heard=hot=0;
            }
        }
        passing = pass;
        /* Preserve time on the trace, but never draw audio behind a closed gate. */
        if (!pass) memset(out,0,(size_t)samples*sizeof(*out));
        lap_wave_put(&voice,out,samples);
        put_pcm(out,samples);
        status = passing ? "Receiving" : carrier ? "Tone blocked" : "Listening";
        play_voice(samples);
        if (lap_millis() - now >= 18) break;
    }
    if(digital && p25_started) p25_audio(now);
    /* Allow the SX worker time to deliver buffered P25 samples. */
    unsigned stale_ms=digital && sx?600u:250u;
    if (seen && now - last_data > stale_ms) { input_break(); status = "Waiting for RF"; }
    speaker_flush();
}


#include "panel.h"

LAP_APP(.id="walkie", .name="StarLight", .sub="FM, P25 + DMR voice", .version="0.8.6",
        .author="LakeShark", .flags=LAP_CAP_RADIO_RX|LAP_CAP_RADIO_TX|LAP_CAP_MIC, .icon=LAP_ICON_TOWER,
        .color=LAP_CYAN, .enter=enter, .leave=leave, .draw=draw, .key=key, .touch=touch);
