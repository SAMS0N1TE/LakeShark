/* SPDX-License-Identifier: GPL-3.0-only
 * lap_nfm_write requires a live touch on every call, even for clips.
 * Only firmware-confirmed sends may continue after release. */
#include "lap_nfm.h"
static bool tx_enabled, fm_hold;
static bool hold_clip(void) { return !dmr && (digital || fm_hold); }
static void tx_menu(void);
#include "speech.h"
/* Party's level is the default. Extra modulation gain is opt-in. */
static bool boost;
static bool auto_step(uint32_t now);
static void auto_off(void);
static struct {
    bool blocked,live,candidate,ignore_tap,clip,automatic,dmr_live,dmr_limit;
    int mic,tx,radio,fill,tone;
    int16_t x0,y0,samples[256];
    uint8_t bits[1600];
    unsigned queued,started_at;
    uint32_t hz,start,last,air_at,release,held,air_ms,blocks;
    const char *result;
    unsigned lost,active_loss,peak;
    star_tx_t mod;
} ptt;
static lap_dmr_ptt_t dmr_ptt;
#define DMR_TTS_MAX_SAMPLES (10*LAP_AUDIO_RATE)
static const char *dmr_tx_block_reason(void) {
    if(!tx_enabled) return "TX off / tap TX OFF";
    if(writing_words) return "Saving filter";
    if(previewing) return "Stop preview first";
    if(!radio.on || !radio.h || rtl || scanning || first>=0 || !dmr_ready || p25_fault)
        return "Need live native DMR";
    if(passing) return "Call in progress";
    if(!bench.source || !bench.destination) return "Set both DMR IDs";
    lap_dmr_bench_t config=bench;
    config.hz=station(channel);
    config.radio=radio.radio;
    return lap_dmr_config_valid(&config)?NULL:"Invalid DMR settings";
}
static void discard_call(void);
static void ptt_end(const char *reason,bool resume) {
    bench.dialog=0;
    ptt.air_ms=ptt.live?lap_millis()-ptt.air_at:0;
    ptt.result=reason;
    discard_call();
    if(digital)lap_p25(LAP_P25_STOP,NULL,0);
    if(ptt.tx>0) lap_tx_cancel(ptt.tx);
    if(ptt.mic>0) lap_mic_close(ptt.mic);
    ptt.mic=ptt.tx=ptt.fill=0;
    ptt.automatic=false;
    ptt.blocked=ptt.ignore_tap=true;
    ptt.candidate=ptt.live=ptt.dmr_live=false;
    ptt.release=lap_millis();
    bool retained=together;
    together=false;
    if(suppress) tail_at=ptt.release;
    if(!retained) reset_signal();
    if(resume && retained) note(reason);
    if(resume && !retained) {
        last_data=ptt.release;
        lap_listen_on(&radio);
        status="Returning to RX";
        note(reason);
    }
}
static void leave(void) {
    if(id_dialog>0)lap_dialog_cancel(id_dialog);
    auto_off();
    stop_preview();
    if(say.dialog>0) lap_dialog_cancel(say.dialog);
    memset(&say,0,sizeof say);
    if(ptt.mic) ptt_end("",false);
    close_rx();
}
static const char *ptt_reason(int e) {
    if(e==LAP_IO_EACCES || e==LAP_RX_EACCES)
        return ptt.automatic?"TX blocked / check limits":"TX blocked / check access";
    if(e==LAP_RX_ENOMEM) return "Not enough memory";
    if(e==LAP_RX_EBUSY || e==LAP_IO_EBUSY) return "Radio busy";
    if(e==LAP_IO_ETIMEOUT || e==LAP_IO_ECLOSED) return "TX stream stopped";
    if(e==LAP_RX_EUNSUPPORTED || e==LAP_IO_ENOTSUP) return "PTT firmware needed";
    return "TX failed";
}
#include "digital_tx.h"
static void ptt_feed(uint32_t now) {
    if(now-(digital && ptt.clip && ptt.live?ptt.air_at:ptt.start)>=LAP_NFM_LIMIT_MS) {
        ptt_end(ptt.clip?"TTS time limit":"30s limit - release",true);return;
    }
    if(now-ptt.last>(ptt.blocks?300u:1150u)) {ptt_end(ptt.clip?"TTS stalled":"Mic stalled",true);return;}
    if(ptt.tx) {
        lap_io_status_t st={0};
        int e=lap_tx_status(ptt.tx,&st);
        if(!e && ptt.automatic && st.state==LAP_IO_DONE) {
            ptt_end("Auto complete",true);return;
        }
        if(e<0 || (st.state!=LAP_IO_RUNNING && st.state!=LAP_IO_QUEUED)) {
            ptt_end(ptt_reason(e<0?e:st.error),true);return;
        }
        if(!ptt.live && st.state==LAP_IO_RUNNING) {
            ptt.live=true;ptt.air_at=now;
        }
    }
    if(digital){p25_feed(now);return;}
    for(int i=0;i<18;i++) {
        if(!ptt.automatic && ptt.queued<(ptt.tx?200u:sizeof ptt.bits)) {
            lap_operation_t op={0};
            int n=ptt.clip?say_samples(ptt.samples+ptt.fill,256-ptt.fill):
                lap_mic_read(ptt.mic,ptt.samples+ptt.fill,256-ptt.fill,&op);
            if(ptt.clip && !n) {ptt_end("TTS complete",true);return;}
            if(op.error) {ptt_end(op.error==LAP_IO_EBUSY?"Mic busy":"Mic error",true);return;}
            /* The codec's loss count is cumulative. The first pass may
               include DMA loss while the worker was releasing RX. Never
               queue stale audio from that startup window. */
            if(op.size && op.dropped!=ptt.lost) {
                unsigned missed=op.dropped-ptt.lost;
                ptt.lost=op.dropped;
                if(ptt.tx) {
                    ptt.active_loss+=missed;
                    if(missed>1024) {ptt_end("Mic overrun",true);return;}
                    /* Keep tone phase continuous over a one-off DMA gap.
                       No old voice is repeated. The hardware watchdog
                       still cuts off an empty stream. */
                    static const int16_t quiet[256]={0};
                    for(;missed>=256;missed-=256) {
                        if(star_tx_push(&ptt.mod,quiet,256)!=256 ||
                           star_tx_pull(&ptt.mod,ptt.bits+ptt.queued,200)!=200) {
                            ptt_end("Audio queue error",true);return;
                        }
                        ptt.queued+=200;
                    }
                } else {
                    ptt.fill=ptt.queued=0;
                    uint16_t mic_fade=ptt.mod.mic_fade;
                    star_tx_init(&ptt.mod,ptt.tone);
                    ptt.mod.mic_fade=mic_fade;
                    star_tx_set_gain(&ptt.mod,mic_level/100.f);
                    if(n>0) continue;
                }
            }
            if(n==LAP_IO_EAGAIN || n==LAP_IO_EBUSY || n==0) return;
            if(n<0) {ptt_end(ptt.clip?"TTS unavailable":"Mic stopped",true);return;}
            ptt.last=now;
            ptt.fill+=n;
            if(ptt.fill<256) continue;
            for(int k=0;k<256;k++) {
                int v=ptt.samples[k];
                if(v<0) v=-v;
                if((unsigned)v>ptt.peak) ptt.peak=v;
            }
            if(!together) {
                lap_wave_put(&voice,ptt.samples,256);
                put_pcm(ptt.samples,256);
            }
            if(star_tx_push(&ptt.mod,ptt.samples,256)!=256 ||
               star_tx_pull(&ptt.mod,ptt.bits+ptt.queued,200)!=200) {
                ptt_end("Audio queue error",true);return;
            }
            ptt.fill=0;
            ptt.queued+=200;
            if(!ptt.tx && ptt.queued<sizeof ptt.bits) continue;
        }
        int h=ptt.automatic?lap_nfm_auto(ptt.radio,ptt.tx,ptt.hz,ptt.tone,say.handle):
                            lap_nfm_write(ptt.radio,ptt.tx,ptt.hz,ptt.bits,200);
        if(ptt.automatic && h==LAP_NFM_COMPLETE) {ptt_end("Auto complete",true);return;}
        if((h==LAP_RX_EBUSY || h==LAP_RX_EAGAIN) && !ptt.tx && now-ptt.start<900) return;
        if(h==LAP_RX_EAGAIN && ptt.tx) return;
        if(h<=0) {ptt_end(ptt_reason(h),true);return;}
        if(!ptt.tx) ptt.started_at=now-ptt.start;
        ptt.tx=h;
        ptt.blocks++;
        if(ptt.automatic) {
            ptt.last=now;say.pos+=256;
            continue;
        }
        ptt.queued-=200;
        if(ptt.queued) memmove(ptt.bits,ptt.bits+200,ptt.queued);
    }
}
#include "automatic.h"
static const char *ptt_block_reason(bool clip) {
    if(!tx_enabled) return "TX off / tap TX OFF";
    if(dmr) return clip?"Use DMR TTS menu":dmr_tx_block_reason();
    if(writing_words) return "Saving filter";
    if(previewing) return "Stop preview first";
    if(!radio.h || !radio.on || scanning || first>=0)
        return scanning?"Stop scan first":"Select live channel";
    if(clip && (say.length<=0 || say.handle<=0))
        return say.handle && !say.length?"Preparing TTS":"Choose a TTS message";
    if(link_mode>=DUPLEX && (!rtl || !seen)) return "TX needs live RTL";
    if(link_mode==DUPLEX && tx_hz()==station(channel)) return "Split A/B frequencies";
    return NULL;
}
static int ptt_radio_index(void) {
    int index=rtl?find_frontend(false,tx_hz()):radio.radio;
    return rtl && index==radio.radio?-1:index;
}
static bool ptt_start(uint32_t now,bool clip) {
    const char *blocked=ptt_block_reason(clip);
    if(blocked) {note(blocked);return false;}
    int index=ptt_radio_index();
    if(index<0) {note("Onboard TX unavailable");return false;}
    /* A negative marker owns no microphone. Close only real handles. */
    int mic=clip?-1:lap_mic_open_voice();
    if(!clip && mic<=0) {
        note(mic==LAP_IO_EACCES?"Mic access denied":"Mic unavailable");return false;
    }
    ptt.clip=clip;
    ptt.dmr_live=dmr;ptt.dmr_limit=false;
    ptt.ignore_tap=false;
    say.pos=0;
    ptt.mic=mic;ptt.radio=index;ptt.hz=dmr?station(channel):tx_hz();
    if(!digital && voice_0dbm) ptt.radio|=LAP_NFM_LR_0DBM;
    ptt.tone=link_mode==DUPLEX?standby_code:code;
    ptt.start=ptt.last=now;
    ptt.queued=ptt.started_at=ptt.blocks=ptt.air_ms=0;
    ptt.active_loss=ptt.lost=ptt.peak=0;
    ptt.result=NULL;
    together=rtl && !digital;
    suppress=together && link_mode!=DUPLEX;
    if(!together) close_rx();
    else if(suppress) { pending_audio=attack=0;primed=false; }
    if(dmr) {
        dmr_ptt=(lap_dmr_ptt_t){.config=bench,.mic=mic,.gain=mic_level};
        dmr_ptt.config.hz=ptt.hz;
        dmr_ptt.config.radio=index;
        dmr_ptt.config.clip=dmr_ptt.config.dialog=0;
        notice=NULL;
        return true;
    }
    if(digital) {
        ptt.tone=0;finishing=false;submitted=0;
        if(lap_p25(LAP_P25_TX,&group,sizeof group)<=0) {
            ptt_end("No P25 module",true);return false;
        }
    }
    notice=NULL;
    star_tx_init(&ptt.mod,ptt.tone);
    if(!clip && !digital) star_tx_mic_start(&ptt.mod);
    star_tx_set_gain(&ptt.mod,clip?1.f:mic_level/100.f);
    return true;
}
static int dmr_ptt_status(uint32_t now) {
    lap_io_status_t st={0};
    int e=lap_tx_status(ptt.tx,&st);
    if(!e && st.state==LAP_IO_DONE) {
        ptt.tx=0;
        ptt_end(ptt.dmr_limit?"30s limit - release":"DMR sent",true);
        return 0;
    }
    if(e<0 || (st.state!=LAP_IO_RUNNING && st.state!=LAP_IO_QUEUED)) {
        ptt_end(ptt_reason(e<0?e:st.error),true);
        return 0;
    }
    if(st.state==LAP_IO_RUNNING && !ptt.live) {
        ptt.live=true;ptt.air_at=now;
    }
    return st.state;
}
static void dmr_ptt_release(uint32_t now) {
    if(!ptt.tx) {ptt_end("Released",true);return;}
    int state=dmr_ptt_status(now);
    if(!state) return;
    if(state!=LAP_IO_RUNNING) {ptt_end("Released",true);return;}
    int e=lap_p25(LAP_DMR_PTT_FINISH,&dmr_ptt,sizeof dmr_ptt);
    if(e<=0) {ptt_end(ptt_reason(e),true);return;}
    lap_mic_close(ptt.mic);
    ptt.mic=-1;
    ptt.release=now;
}
static void dmr_ptt_hold(uint32_t now) {
    if(!ptt.tx) {
        int h=lap_p25(LAP_DMR_PTT_BEGIN,&dmr_ptt,sizeof dmr_ptt);
        if((h==LAP_RX_EBUSY || h==LAP_RX_EAGAIN || h==LAP_IO_EBUSY || h==LAP_IO_EAGAIN) &&
           now-ptt.start<900) return;
        if(h<=0) {ptt_end(ptt_reason(h),true);return;}
        ptt.tx=dmr_ptt.tx=h;
    }
    if(!dmr_ptt_status(now)) return;
    /* Reserve the final part of the radio watchdog for buffered
       speech, superframe padding and the terminator. */
    if(ptt.live && now-ptt.air_at>=LAP_NFM_LIMIT_MS-700u) {
        ptt.dmr_limit=true;
        dmr_ptt_release(now);
        return;
    }
    int e=lap_p25(LAP_DMR_PTT_HOLD,&dmr_ptt,sizeof dmr_ptt);
    if(e<=0) ptt_end(ptt_reason(e),true);
}
static void ptt_step(uint32_t now) {
    if(ptt.dmr_live && lap_ui_overlay()) {ptt_end("DMR stopped",true);return;}
    if(ptt.dmr_live && ptt.mic<0) {
        if(dmr_ptt_status(now) && now-ptt.release>=2000) ptt_end("DMR tail timeout",true);
        return;
    }
    if(dmr && ptt.mic && ptt.clip) {
        if(bench.dialog==-1) {
            if(lap_ui_overlay() || now-ptt.start>=1000) {ptt_end("TTS stopped",true);return;}
            int h=lap_p25(LAP_DMR_BENCH_SEND,&bench,sizeof bench);
            if(!h) return;
            bench.dialog=0;
            if(h<0) {ptt_end(h==LAP_RX_EACCES?"TTS cancelled":ptt_reason(h),true);return;}
            ptt.tx=h;ptt.start=now;
            return;
        }
        lap_io_status_t st={0};
        int e=lap_tx_status(ptt.tx,&st);
        if(e<0 || st.state==LAP_IO_FAILED || st.state==LAP_IO_CANCELLED)
            ptt_end(ptt_reason(e<0?e:st.error),true);
        else if(st.state==LAP_IO_DONE) {ptt.tx=0;ptt_end("DMR TTS sent",true);}
        else if(now-ptt.start>=15000 || lap_ui_overlay()) ptt_end("TTS stopped",true);
        else if(!ptt.live && st.state==LAP_IO_RUNNING) {ptt.live=true;ptt.air_at=now;}
        return;
    }
    if(auto_step(now)) return;
    if(!tx_enabled) return;
    lap_touch_t t={0};
    bool down=lap_touch(&t) && t.down;
    if(!down) {
        if(ptt.dmr_live) {dmr_ptt_release(now);return;}
        if(ptt.mic) ptt_end(ptt.clip?"TTS stopped":"Released",true);
        else if(page==MESSAGES && ptt.blocked) {
            /* The completed tap can reach the app after the lift frame. */
            ptt.ignore_tap=true;
            ptt.release=now;
        }
        ptt.blocked=ptt.candidate=false;
        return;
    }
    if(ptt.blocked) return;
    int cw,ch;
    lap_cell_px(&cw,&ch);
    if(cw<=0 || ch<=0 || id_dialog>0 || editing || say.dialog>0 || lap_ui_overlay() ||
       t.x<0 || t.y<0 || t.x0<0 || t.y0<0 ||
       !inside(tx_face(),t.x0/cw,t.y0/ch) || !inside(tx_face(),t.x/cw,t.y/ch) ||
       (ptt.candidate && (ptt.x0!=t.x0 || ptt.y0!=t.y0 || t.held_ms<ptt.held))) {
        if(ptt.dmr_live) dmr_ptt_release(now);
        else if(ptt.mic) ptt_end("Released",true);
        ptt.blocked=true;return;
    }
    if(!ptt.candidate) {
        if(t.held_ms>220) {ptt.blocked=true;return;}
        ptt.x0=t.x0;ptt.y0=t.y0;
        ptt.candidate=true;ptt.ignore_tap=false;
    }
    ptt.held=t.held_ms;
    if(page==MESSAGES) {
        int dx=t.x-t.x0,dy=t.y-t.y0;
        if(dx>cw || dx< -cw || dy>ch || dy< -ch) {
            if(ptt.mic) ptt_end("TTS stopped",true);
            ptt.blocked=true;
            return;
        }
        if(!hold_clip() || automatic.armed || auto_page) {
            if(t.held_ms>=350) ptt.blocked=true;
            return;
        }
        if(!ptt.mic) {
            if(!say.selected || say.length<=0) {ptt.blocked=true;return;}
            if(t.held_ms<350) return;
            if(!ptt_start(now,true)) {ptt.blocked=true;return;}
        }
        ptt_feed(now);
        return;
    }
    if(!ptt.mic) {
        if(t.held_ms<90) return;
        if(!ptt_start(now,false)) {ptt.blocked=true;return;}
    }
    if(ptt.dmr_live) dmr_ptt_hold(now);
    else ptt_feed(now);
}
