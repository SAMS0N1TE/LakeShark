/* SPDX-License-Identifier: GPL-3.0-only
 * One transmitter for every mode. TX is held for the microphone. TTS sends the
 * ready message with one tap. Both end the same way: what was said goes out,
 * the mode's own ending follows, then the receiver comes back. */
static bool tx_lock;
static uint32_t wanted;                  /* a tap that waits for its clip */
static bool auto_step(uint32_t now);
static void auto_off(void);
#include "speech.h"
static lap_dmr_ptt_t dmr_ptt;
#define DMR_CLIP_SAMPLES (10*LAP_AUDIO_RATE)
static int16_t *encoded;                 /* a whole P25 clip, coded ahead */
static unsigned coded,coded_out,coded_room,submitted;
static int heard;                        /* how much of the clip is on the air */
static bool coded_all,finishing,closing;
static unsigned link_sent;

static void ptt_end(const char *reason,bool resume) {
    if(st.mode==LONG && ptt.mic && !closing) link_close();   /* off the air now */
    bench.dialog=0;
    if(encoded) free(encoded);
    encoded=NULL;coded=coded_out=coded_room=0;heard=0;coded_all=finishing=closing=false;
    link_waiting=false;
    if(st.mode==P25 || st.mode==LORA) lap_p25(LAP_P25_STOP,NULL,0);
    if(ptt.tx>0) lap_tx_cancel(ptt.tx);
    if(ptt.mic>0) lap_mic_close(ptt.mic);
    ptt.mic=ptt.tx=ptt.fill=0;
    ptt.automatic=ptt.live=ptt.dmr_live=ptt.ending=false;
    ptt.blocked=true;
    ptt.release=lap_millis();
    wanted=0;
    if(linked) {
        wire.active=false;
        if(resume && wire.h>0) link_codec();
    } else {
        reset_signal();
        if(resume) {
            last_data=ptt.release;
            if(main_usb()) radio.on=true;
            else {radio.hz=rx_hz();lap_listen_on(&radio);}
            status="Returning to RX";
        }
    }
    if(resume) note(reason);
}
static void leave(void) {
    auto_off();
    stop_preview();
    if(say.dialog>0) lap_dialog_cancel(say.dialog);
    memset(&say,0,sizeof say);
    if(ptt.mic) ptt_end("",false);
    watch_close();
    link_close();
    close_rx();
    if(station_dirty) lap_settings_set("station",&st,sizeof st);
    if(tape) free(tape);
    tape=NULL;tape_at=tape_from=0;
}
static const char *ptt_reason(int e) {
    if(e==LAP_IO_EACCES || e==LAP_RX_EACCES) return ptt.automatic?"TX blocked, check limits":"Allow radio and mic";
    if(e==LAP_RX_ENOMEM) return "Not enough memory";
    if(e==LAP_RX_EBUSY || e==LAP_IO_EBUSY) return "Radio busy";
    if(e==LAP_RX_ERANGE) return "Out of band";
    if(e==LAP_IO_ETIMEOUT || e==LAP_IO_ECLOSED) return "TX stopped";
    if(e==LAP_RX_EUNSUPPORTED || e==LAP_IO_ENOTSUP || e==LAP_RX_EINVAL) return "Firmware update needed";
    return "TX failed";
}
enum { WAIT, BLOCK_READY, SOURCE_DONE, SOURCE_FAILED };
/* The next 256 samples to send, from the microphone or the clip. */
static int source(uint32_t now,bool scale) {
    static unsigned gap;
    if(!ptt.blocks && !ptt.fill && !ptt.queued) gap=0;
    while(ptt.fill<256) {
        if(gap>=256 && !ptt.fill) {
            memset(ptt.samples,0,sizeof ptt.samples);
            gap-=256;ptt.fill=256;break;
        }
        lap_operation_t op={0};
        const int n=ptt.clip?say_samples(ptt.samples+ptt.fill,256-ptt.fill):
                    lap_mic_read(ptt.mic,ptt.samples+ptt.fill,256-ptt.fill,&op);
        if(op.error) {ptt_end(op.error==LAP_IO_EBUSY?"Mic busy":"Mic error",true);return SOURCE_FAILED;}
        if(op.size && op.dropped!=ptt.lost) {
            /* What the codec lost while the receiver closed does not matter.
               Later losses are filled, so the stream keeps its lead. */
            const unsigned missed=op.dropped-ptt.lost;
            ptt.lost=op.dropped;
            if(ptt.live) gap+=missed>8000?8000:missed;
        }
        if(ptt.clip && !n) {
            if(!ptt.fill) return SOURCE_DONE;
            memset(ptt.samples+ptt.fill,0,(256-ptt.fill)*sizeof *ptt.samples);
            ptt.fill=256;break;
        }
        if(n==LAP_IO_EAGAIN || n==LAP_IO_EBUSY || !n) {
            if(now-ptt.last>1200) {ptt_end(ptt.clip?"Speech stalled":"Mic stalled",true);return SOURCE_FAILED;}
            return WAIT;
        }
        if(n<0) {ptt_end(ptt.clip?"Speech unavailable":"Mic stopped",true);return SOURCE_FAILED;}
        ptt.fill+=n;
    }
    ptt.last=now;
    ptt.peak=0;
    for(int k=0;k<256;k++) {
        int v=ptt.samples[k];
        if(scale && !ptt.clip && mic_level!=100) {
            v=v*(int)mic_level/100;
            ptt.samples[k]=v>32767?32767:v< -32768?-32768:v;
        }
        if(v<0) v=-v;
        if((unsigned)v>ptt.peak) ptt.peak=v>32767?32767:v;
    }
    lap_wave_put(&voice,ptt.samples,256);
    put_pcm(ptt.samples,256);
    return BLOCK_READY;
}
/* The end of a transmission: the microphone closes, the rest still goes out. */
static void ending(uint32_t now) {
    if(ptt.mic>0) lap_mic_close(ptt.mic);
    ptt.mic=-1;ptt.ending=true;ptt.release=now;
}
static bool write_bits(uint32_t now,bool *again) {
    *again=false;
    const int h=ptt.automatic?lap_nfm_auto(ptt.radio,ptt.tx,ptt.hz,ptt.tone,say.handle):
                              lap_nfm_write(ptt.radio,ptt.tx,ptt.hz,ptt.bits,200);
    if(ptt.automatic && h==LAP_NFM_COMPLETE) {ptt_end("Sent",true);return false;}
    if(h==LAP_RX_EAGAIN || (h==LAP_RX_EBUSY && !ptt.tx && now-ptt.start<900)) {ptt.last=now;*again=true;return true;}
    if(h<=0) {ptt_end(ptt_reason(h),true);return false;}
    ptt.tx=h;ptt.blocks++;ptt.last=now;
    return true;
}
/* False once the hardware has finished or failed. */
static bool on_air(uint32_t now) {
    if(!ptt.tx) return true;
    lap_io_status_t s={0};
    const int e=lap_tx_status(ptt.tx,&s);
    if(!e && s.state==LAP_IO_DONE) {ptt.tx=0;ptt_end("Sent",true);return false;}
    if(e<0 || (s.state!=LAP_IO_RUNNING && s.state!=LAP_IO_QUEUED)) {
        ptt_end(ptt.ending?"Sent":ptt_reason(e<0?e:s.error),true);return false;
    }
    if(!ptt.live && s.state==LAP_IO_RUNNING) {ptt.live=true;ptt.air_at=now;}
    return true;
}
static void drain(uint32_t now) {
    if(!closing) {
        closing=lap_nfm_write(ptt.radio,ptt.tx,ptt.hz,NULL,0)>0;
        if(!closing) {ptt_end("Sent",true);return;}
    }
    if(now-ptt.release>4000) ptt_end("Sent",true);
}
static void fm_feed(uint32_t now) {
    for(int i=0;i<18;i++) {
        if(ptt.ending) {drain(now);return;}
        if(!ptt.automatic && ptt.queued<(ptt.tx?200u:sizeof ptt.bits)) {
            const int r=source(now,false);
            if(r==SOURCE_DONE) {ending(now);continue;}
            if(r!=BLOCK_READY) return;
            if(star_tx_push(&ptt.mod,ptt.samples,256)!=256 ||
               star_tx_pull(&ptt.mod,ptt.bits+ptt.queued,200)!=200) {ptt_end("Audio queue error",true);return;}
            ptt.fill=0;ptt.queued+=200;
            if(!ptt.tx && ptt.queued<sizeof ptt.bits) continue;
        }
        bool again;
        if(!write_bits(now,&again) || again) return;
        if(ptt.automatic) {say.pos+=256;continue;}
        ptt.queued-=200;
        if(ptt.queued) memmove(ptt.bits,ptt.bits+200,ptt.queued);
    }
}
/* A message goes out while the rest of it is still being coded. It starts once
   the rest will surely be ready before it is due, even if coding slows down. */
static bool lead_enough(uint32_t now) {
    const unsigned spent=now-ptt.start,total=say.length+9000;
    if(coded_all || coded_out) return true;
    if(coded<9000 || coded>total || !spent) return false;
    const unsigned left=(unsigned)((uint64_t)(total-coded)*spent/coded);
    return left+left/3+400<total/16;
}
/* P25 ends on a whole voice superframe of 360 ms, then its terminator. */
static void p25_feed(uint32_t now) {
    static int16_t part[256];
    /* Coding shares a core with the screen: hurry only while the lead is short. */
    const int blocks=!ptt.clip?6:!coded_out?24:coded-coded_out<24000?8:3;
    if(ptt.clip && !encoded) {
        coded_room=say.length+24576;
        encoded=malloc(coded_room*sizeof *encoded);
        if(!encoded) {ptt_end("Not enough memory",true);return;}
    }
    for(int i=0;i<blocks && !finishing;i++) {
        int r=BLOCK_READY,count=256;
        if(!ptt.ending) {
            r=source(now,true);
            if(r==WAIT) break;
            if(r==SOURCE_FAILED) return;
            if(r==SOURCE_DONE) {ending(now);continue;}
        } else {
            const unsigned past=submitted%5760;
            if(!past && !ptt.fill) {
                const int rc=lap_p25(LAP_P25_FINISH,NULL,0);
                if(rc<0) {ptt_end("Codec stopped",true);return;}
                finishing=rc>0;break;
            }
            if(!ptt.fill) {
                memset(ptt.samples,0,sizeof ptt.samples);
                if(5760-past<256) count=5760-past;
            }
        }
        const int rc=lap_p25(LAP_P25_PUSH,ptt.samples,count);
        if(rc<0) {ptt_end("P25 codec error",true);return;}
        if(!rc) {ptt.last=now;break;}
        submitted+=count;ptt.fill=0;
    }
    lap_p25_stats_t s;
    if(lap_p25(LAP_P25_STATS,&s,sizeof s)>0) digi=s;
    if(ptt.clip && !coded_all) {
        for(int k=0;k<24;k++) {
            if(coded+256>coded_room) {ptt_end("P25 buffer full",true);return;}
            const int n=lap_p25(LAP_P25_PULL,encoded+coded,256);
            if(!n) break;
            if(n==LAP_P25_DRAINED) {coded_all=true;break;}
            if(n<0) {ptt_end("P25 codec error",true);return;}
            coded+=n;ptt.last=now;
        }
        if(!lead_enough(now)) return;
    }
    if(!ptt.clip && !ptt.ending && digi.ldu<2) return;
    for(int i=0;i<(ptt.clip?48:12);i++) {
        if(closing) {drain(now);return;}
        if(!ptt.queued) {
            int n;
            if(ptt.clip) {
                n=coded-coded_out>256?256:(int)(coded-coded_out);
                if(n<256 && !coded_all) return;
                if(!n) {ptt.release=now;drain(now);return;}
                memcpy(part,encoded+coded_out,n*sizeof *part);coded_out+=n;
                heard=coded_all?(int)((uint64_t)coded_out*say.length/coded):(int)coded_out;
                if(heard>say.length) heard=say.length;
            } else {
                n=lap_p25(LAP_P25_PULL,part,256);
                if(!n) return;
                if(n==LAP_P25_DRAINED) {drain(now);return;}
                if(n<0) {ptt_end("P25 output error",true);return;}
            }
            /* A quiet lead lets the receiver settle before frame sync. */
            for(int k=0;k<256;k++) {
                const float x=k<n?part[k]*(.84f/32768.f):0.f;
                if(!star_tx_baseband(&ptt.mod,ptt.blocks<5?0.f:x)) {ptt_end("P25 output error",true);return;}
            }
            if(star_tx_pull(&ptt.mod,ptt.bits,200)!=200) {ptt_end("P25 output error",true);return;}
            ptt.queued=200;
        }
        bool again;
        if(!write_bits(now,&again) || again) return;
        ptt.queued=0;
    }
}
/* FLRC, GFSK and LoRa: the session stays open, frames go out between. */
static void packet_feed(uint32_t now) {
    wire.status.h=wire.h;
    const int rc=wire.h>0?lap_p25(LAP_LINK_STATUS,&wire.status,sizeof wire.status):LAP_IO_ECLOSED;
    if(rc<0 || wire.status.state<0) {ptt_end(ptt_reason(rc<0?rc:wire.status.state),true);return;}
    if(!ptt.live && wire.status.sending) {ptt.live=true;ptt.air_at=now;}
    if(closing) {
        if((!wire.status.queued && !wire.status.sending) || now-ptt.release>1500) ptt_end("Sent",true);
        return;
    }
    const unsigned part=st.mode==LORA?LORA_FRAMES*320:LINK_VOICE;
    for(int i=0;i<12;i++) {
        /* A clip is ready at once. Send it no faster than it is spoken. */
        if(ptt.clip && link_sent>(now-ptt.start)*16+3*LINK_VOICE) return;
        bool full=st.mode==LORA?wire.frames==LORA_FRAMES:wire.fill==LINK_VOICE;
        if(!full) {
            if(!ptt.ending) {
                const int r=source(now,true);
                if(r==SOURCE_DONE) {ending(now);continue;}
                if(r!=BLOCK_READY) return;
            } else if(!ptt.fill) {memset(ptt.samples,0,sizeof ptt.samples);ptt.fill=256;}
            if(st.mode==LORA) {
                const int n=lap_p25(LAP_P25_PUSH,ptt.samples,256);
                if(n<0) {ptt_end("Voice module error",true);return;}
                if(n) ptt.fill=0;
                int16_t code[6];
                while(wire.frames<LORA_FRAMES && lap_p25(LAP_P25_PULL,code,6)==6)
                    memcpy(wire.voice+11*wire.frames++,code,11);
                if(!n && wire.frames<LORA_FRAMES) {ptt.last=now;return;}
            } else {
                static int used;
                const int room=LINK_VOICE-wire.fill,n=256-used<room?256-used:room;
                memcpy(wire.pcm+wire.fill,ptt.samples+used,n*sizeof *wire.pcm);
                wire.fill+=n;used+=n;
                if(used==256) used=ptt.fill=0;
            }
            full=st.mode==LORA?wire.frames==LORA_FRAMES:wire.fill==LINK_VOICE;
            if(!full) continue;
        }
        const int e=link_send(ptt.ending);
        if(!e) {ptt.last=now;return;}
        if(e<0) {ptt_end(ptt_reason(e),true);return;}
        wire.fill=wire.frames=0;link_sent+=part;ptt.blocks++;
        if(ptt.ending) {closing=true;return;}
    }
}
/* LS-SL: the firmware codes and sends, and holds back when it has enough.
   Nothing is said before it has taken the location, or that there is none:
   the last call's may not go out again. */
static bool far_placed;
static bool far_place(void) {
    lap_gps_t g;
    lap_long_place_t p={0};
    if(st.place==PLACE_ON && lap_gps(&g) && g.fix)
        p=(lap_long_place_t){1,(int32_t)(g.lat*1e6),(int32_t)(g.lon*1e6)};
    return lap_p25(LAP_LONG_PLACE,&p,sizeof p)>0;
}
static void far_feed(uint32_t now) {
    const int rc=wire.h>0?far_status():LAP_IO_ECLOSED;
    if(rc<0 || wire.far.state<0) {ptt_end(ptt_reason(rc<0?rc:wire.far.state),true);return;}
    if(!ptt.live && wire.far.sending && wire.far.sent) {ptt.live=true;ptt.air_at=now;}
    if(closing) {
        if(!wire.far.sending || now-ptt.release>6000) ptt_end("Sent",true);
        return;
    }
    if(!far_placed && !(far_placed=far_place())) {
        if(now-ptt.start>1500) ptt_end("Radio busy",true);
        return;
    }
    for(int i=0;i<12;i++) {
        if(ptt.ending && !ptt.fill) {
            closing=lap_p25(LAP_LONG_TALK,NULL,0)>0;
            if(!closing) ptt_end("Sent",true);
            return;
        }
        if(!ptt.ending) {
            const int r=source(now,true);
            if(r==SOURCE_DONE) {ending(now);continue;}
            if(r!=BLOCK_READY) return;
        }
        const int n=lap_p25(LAP_LONG_TALK,ptt.samples,256);
        if(!n || n==LAP_RX_EAGAIN) {ptt.last=now;return;}
        if(n<0) {ptt_end(ptt_reason(n),true);return;}
        ptt.fill=0;ptt.blocks++;link_sent+=n;
    }
}
static void ptt_feed(uint32_t now) {
    if(!on_air(now)) return;
    if(!ptt.ending && ptt.live && now-ptt.air_at>=LAP_NFM_LIMIT_MS-900u) {
        note("30 s limit");
        ending(now);
    }
    if(st.mode==LONG) far_feed(now);
    else if(linked) packet_feed(now);
    else if(st.mode==P25) p25_feed(now);
    else fm_feed(now);
}
#include "automatic.h"
static const char *tx_blocked(bool clip) {
    if(tx_lock) return "TX is locked";
    if(writing_words) return "Saving filter";
    if(!radio.on) return "Receiver is paused";
    if(onboard()<0) return "This board only listens";
    if(linked && (wire.h<=0 || wire.status.state!=LAP_IO_RUNNING)) return wire.error?status:"Radio is opening";
    if(st.mode==DMR && clip && say.length>DMR_CLIP_SAMPLES) return "Message over 10 s";
    if(st.mode==P25 && clip && say.length>440000) return "Shorten the message";
    return NULL;
}
static void dmr_config(void) {
    bench=(lap_dmr_bench_t){.hz=tx_hz(),.source=st.id,.destination=st.talkgroup,.radio=onboard(),
        .dbm=st.dbm,.cc=st.cc,.individual=st.individual,.delay_us=tx_delay()};
}
static bool ptt_start(uint32_t now,bool clip) {
    const char *blocked=tx_blocked(clip);
    if(blocked) {note(blocked);return false;}
    stop_preview();
    replaying=scanning=locked=false;
    const int index=radio_word();
    const int mic=clip?-1:lap_mic_open_voice();
    if(!clip && mic<=0) {note(mic==LAP_IO_EACCES?"Allow the microphone":"Mic unavailable");return false;}
    const int hold_x=ptt.x0,hold_y=ptt.y0;
    memset(&ptt,0,sizeof ptt);
    ptt.x0=hold_x;ptt.y0=hold_y;
    ptt.clip=clip;ptt.mic=mic;ptt.radio=index;ptt.hz=tx_hz();ptt.tone=tx_code();
    ptt.start=ptt.last=now;
    say.pos=0;submitted=link_sent=0;closing=finishing=false;
    notice=NULL;wanted=0;
    if(linked) {
        wire.predictor=wire.index=wire.fill=wire.frames=0;wire.active=passing=false;
        link_waiting=false;
        far_placed=false;
        if(st.mode==LORA) {
            lap_p25(LAP_P25_STOP,NULL,0);
            lap_p25_config_t g={0,0,LAP_CODEC_IMBE};
            if(lap_p25(LAP_P25_TX,&g,sizeof g)<=0) {ptt_end("Voice module missing",true);return false;}
        }
        silence();
        return true;
    }
    close_rx();
    radio.on=true;
    if(dmr) {
        dmr_config();
        if(clip) {
            bench.clip=say.handle;
            int rc=0;
            for(int k=0;k<4;k++) {
                rc=lap_p25(LAP_DMR_TTS_TAP,&bench,sizeof bench);
                if(rc!=LAP_IO_EBUSY && rc!=LAP_IO_EAGAIN) break;
            }
            if(rc==LAP_IO_ECLOSED) {                 /* the speech engine moved on */
                ptt_end(NULL,true);say_prepare(say.text);wanted=now?now:1;
                note("Preparing speech");
                return false;
            }
            if(rc!=1) {ptt_end(rc==LAP_RX_EINVAL?"Check DMR settings":ptt_reason(rc),true);return false;}
            bench.dialog=-1;
        } else dmr_ptt=(lap_dmr_ptt_t){.config=bench,.mic=mic,.gain=(int)mic_level};
        ptt.dmr_live=!clip;
        return true;
    }
    star_tx_init(&ptt.mod,ptt.tone);
    if(st.mode==P25) {
        lap_p25_config_t g={st.nac,(uint16_t)st.talkgroup,st.id};
        if(lap_p25(LAP_P25_TX,&g,sizeof g)<=0) {ptt_end("Voice module missing",true);return false;}
    } else {
        if(!clip) star_tx_mic_start(&ptt.mod);
        star_tx_set_gain(&ptt.mod,clip?1.f:mic_level/100.f);
    }
    return true;
}
/* The one tap that sends speech, the same in every mode. The first tap also
   makes a message when there is none. */
static void send_tap(void) {
    const uint32_t now=lap_millis();
    if(ptt.mic) {ptt_end("Stopped",true);return;}
    if(wanted) {wanted=0;note("Cancelled");return;}
    if(automatic.armed) {note("A routine is armed");return;}
    const char *why=tx_blocked(true);
    if(why) {note(why);return;}
    const int r=lap_nfm_arm(radio_word(),tx_hz(),tx_code(),LAP_NFM_TAP);
    if(r!=LAP_NFM_TAPPED) {note(ptt_reason(r));return;}
    if(!say.text[0]) {
        quiet_speech=true;
        say_pick(2);
    } else if(!say.length && !say.handle) say_prepare(say.text);
    wanted=now?now:1;
    /* The system may have dropped the clip since it was made. */
    if(say.length>0 && lap_voice_read(say.handle,0,NULL,0)!=say.length) say_prepare(say.text);
    if(say.length>0) ptt_start(now,true);
    else note("Preparing speech");
}
static void dmr_step(uint32_t now) {
    if(ptt.clip) {
        if(bench.dialog==-1) {
            if(now-ptt.start>=1000) {ptt_end("Radio busy",true);return;}
            const int h=lap_p25(LAP_DMR_BENCH_SEND,&bench,sizeof bench);
            if(!h) return;
            bench.dialog=0;
            if(h<0) {ptt_end(ptt_reason(h),true);return;}
            ptt.tx=h;ptt.start=now;
            return;
        }
        if(on_air(now) && now-ptt.start>=15000) ptt_end("TX stopped",true);
        return;
    }
    if(!ptt.tx) {
        const int h=lap_p25(LAP_DMR_PTT_BEGIN,&dmr_ptt,sizeof dmr_ptt);
        if((h==LAP_RX_EBUSY || h==LAP_RX_EAGAIN || h==LAP_IO_EBUSY || h==LAP_IO_EAGAIN) && now-ptt.start<900) return;
        if(h<=0) {ptt_end(ptt_reason(h),true);return;}
        ptt.tx=dmr_ptt.tx=h;
    }
    if(!on_air(now)) return;
    if(ptt.ending) {
        if(now-ptt.release>=2000) ptt_end("Sent",true);
        return;
    }
    if(ptt.live && now-ptt.air_at>=LAP_NFM_LIMIT_MS-900u) {note("30 s limit");closing=true;}
    const int e=lap_p25(closing?LAP_DMR_PTT_FINISH:LAP_DMR_PTT_HOLD,&dmr_ptt,sizeof dmr_ptt);
    if(e<=0) {ptt_end(ptt_reason(e),true);return;}
    if(closing) ending(now);
}
static bool on_tx_key(const lap_touch_t *t);
static bool tx_ready(void);
static void ptt_step(uint32_t now) {
    if(auto_step(now)) return;
    if(wanted) {
        if(say.length>0) ptt_start(now,true);
        else if(now-wanted>40000 || (!say.handle && !say.length)) {wanted=0;note("Speech unavailable");}
        if(!ptt.mic) return;
    }
    lap_touch_t t={0};
    const bool down=lap_touch(&t) && t.down;
    if(ptt.mic) {
        /* Letting go or sliding off the key ends what the hold began. */
        if(!ptt.clip && !ptt.ending && (!down || !on_tx_key(&t))) {
            ptt.blocked=down;
            if(!ptt.tx && !linked) {ptt_end("Hold TX to talk",true);ptt.blocked=down;return;}
            if(dmr) {
                if(!ptt.live) {ptt_end("Hold TX to talk",true);ptt.blocked=down;return;}
                closing=true;
            } else ending(now);
        }
        if(dmr) dmr_step(now); else ptt_feed(now);
        if(!ptt.mic) ptt.blocked=down;
        return;
    }
    if(!down) {ptt.blocked=false;return;}
    if(ptt.blocked) return;
    if(!on_tx_key(&t) || !tx_ready()) {ptt.blocked=true;return;}
    if(t.held_ms<90) return;
    if(!ptt_start(now,false)) ptt.blocked=true;
}
static void reset_ptt(void) {
    tx_lock=false;wanted=0;
    memset(&ptt,0,sizeof ptt);
    memset(&say,0,sizeof say);
    memset(&automatic,0,sizeof automatic);
    init_book();
    /* A message is ready before the first tap. */
    quiet_speech=true;
    say_pick(2);
}
