/* SPDX-License-Identifier: GPL-3.0-only
 * One explicitly armed ROUTINES action or one confirmed clip. This code
 * never asks for mic samples and never supplies arbitrary TX bytes. */
enum { IDLE_AUTO, RENDER_AUTO, GUARD_AUTO, RETURN_AUTO, AIR_AUTO };
static struct {
    int stage,action,dialog,radio,tone,mode;
    bool armed,usb;
    uint32_t hz,began,phase_at;
    char text[81],line[34];
} automatic;
static struct { char key[81]; uint32_t at; } repeats[3];
static uint32_t last_attempt;
static bool attempted;
static int tx_code(void) { return link_mode==DUPLEX?standby_code:code; }
static void retune_guard(bool check) {
    checking_tx=check;
    reset_signal();
    last_data=lap_millis();
    if(!lap_listen_tune(&radio,rx_center())) {
        lap_listen_off(&radio);
        lap_listen_on(&radio);
    }
}
static void auto_off(void) {
    if(automatic.dialog>0) lap_dialog_cancel(automatic.dialog);
    if(ptt.automatic) ptt_end("Auto stopped",true);
    if(automatic.armed || automatic.dialog>0) lap_nfm_arm(-1,0,0,0);
    if(checking_tx) retune_guard(false);
    memset(&automatic,0,sizeof automatic);
}
static void abort_auto(const char *reason) {
    auto_off();
    ptt.blocked=true;
    ptt.candidate=false;
    note(reason);
}
static bool interrupt_auto(void) {
    if(!automatic.stage) return false;
    abort_auto("Auto cancelled");return true;
}
static bool matching_route(void) {
    return automatic.usb==rtl && automatic.mode==link_mode && automatic.hz==tx_hz() &&
           automatic.tone==tx_code() && !scanning && !editing && first<0 &&
           (link_mode!=DUPLEX || tx_hz()!=station(channel)) &&
           (rtl || link_mode<DUPLEX);
}
static void message_id(char *dst,const char *s) {
    while(*s) {
        if(word_char(*s)) *dst++=*s>='A' && *s<='Z'?*s+32:*s;
        s++;
    }
    *dst=0;
}
static bool too_soon(uint32_t now) {
    return attempted && now-last_attempt<LAP_NFM_PAUSE_MS;
}
static bool duplicate(uint32_t now) {
    char id[81];
    message_id(id,say.text);
    for(int j=0;j<3;j++)
        if(repeats[j].key[0] && now-repeats[j].at<300000 && !strcmp(repeats[j].key,id)) return true;
    return false;
}
static void schedule_auto(void) {
    automatic.stage=RENDER_AUTO;
    automatic.began=lap_millis();
    auto_page=false;
    page=MESSAGES;
    notice=NULL;
    inbox=-1;
}
static bool auto_request(int i) {
    if(!automatic.armed || i!=automatic.action) return false;
    uint32_t now=lap_millis();
    if(automatic.stage || automatic.dialog || say.dialog>0 || previewing || ptt.mic ||
       lap_ui_overlay() || book_job>=0 || !seen || !radio.h || too_soon(now)) {
        if(!automatic.stage) note("Auto skipped / busy");
        return true;
    }
    if(!matching_route() ||
       (i && strcmp(automatic.text,book.slots[i-1].text))) {
        abort_auto("Auto off / changed");return true;
    }
    if(i) recall(i-1);
    else message_tool(1);
    schedule_auto();
    return true;
}
static void start_routine(int i,bool tapped) {
    if(digital){note(dmr?"Use DMR TX":"P25 / hold TTS");return;}
    if(i<0 || i>SLOTS+2) return;
    if(automatic.armed || automatic.dialog>0 || ptt.mic || say.dialog>0) return;
    if(i==SLOTS+2) {
        if(book_job>=0 || save_job>=0) {note("Card busy / retry");return;}
        message_input(BLOCK_WORDS,custom_words);
        return;
    }
    if(!tx_enabled) {tx_menu();return;}
    if(!i && say.length>10*LAP_AUDIO_RATE) {note("Over 10s / use HOLD");return;}
    if(!radio.h || !seen || !radio.on || scanning || first>=0 || editing || !level ||
       (link_mode>=DUPLEX && !rtl) || (link_mode==DUPLEX && station(channel)==tx_hz())) {
        note("Check RX / split / SQL");return;
    }
    if(previewing || book_job>=0) {note("Finish preview or save");return;}
    if(!i && (!say.selected || !say.length)) {note("Need TTS ready");return;}
    if(!i && too_soon(lap_millis())) {note("60s TX cooldown");return;}
    if(!i && duplicate(lap_millis())) {note("Repeat blocked 5 min");return;}
    if(i>1 && !book.slots[i-2].name[0]) {note("Empty preset");return;}
    if(i!=1 && !report_allowed(i?book.slots[i-2].text:say.text)) {
        note("Text blocked for auto");return;
    }
    int index=rtl?find_frontend(false,tx_hz()):radio.radio;
    if(index<0 || (rtl && index==radio.radio)) {note("Onboard TX unavailable");return;}
    if(voice_0dbm) index|=LAP_NFM_LR_0DBM;
    automatic.radio=index;automatic.hz=tx_hz();automatic.tone=tx_code();
    automatic.mode=link_mode;automatic.usb=rtl;automatic.action=i-1;
    if(i>1) strcpy(automatic.text,book.slots[i-2].text);
    if(tapped && !i) {
        int rc=lap_nfm_arm(index,automatic.hz,automatic.tone,LAP_NFM_TAP);
        if(rc==LAP_NFM_TAPPED) {
            automatic.armed=true;
            schedule_auto();
            return;
        }
        /* Earlier firmware opens its usual confirmation dialog. */
        automatic.dialog=rc;
    } else automatic.dialog=lap_nfm_arm(index,automatic.hz,automatic.tone,i?0:-1);
    if(automatic.dialog<=0) {automatic.dialog=0;note("Auto unavailable");}
}
static void choose_auto(int i) { start_routine(i,false); }
static void auto_menu(void) {
    if(automatic.armed) {abort_auto("Auto off");return;}
    if(strip.h) {stop_preview();auto_page=true;return;}
    if(!lap_picker_open("AUTO / ROUTINES",choose_auto)) return;
    lap_picker_add("SEND ONCE",say.length && say.selected?"Ready clip / no hold":"Prepare TTS first");
    lap_picker_add("ARM REPORT","ROUTINES / report");
    for(int i=0;i<SLOTS;i++) {
        char label[28];
        snprintf(label,sizeof label,"ARM P%d  %s",i+1,book.slots[i].name);
        lap_picker_add(label,*book.slots[i].name?"ROUTINES / preset":"Empty");
    }
    lap_picker_add("CENSOR WORDS","Extra words / edit list");
    lap_picker_select(0);
}
static void start_auto(uint32_t now) {
    memmove(repeats+1,repeats,2*sizeof *repeats);
    message_id(repeats[0].key,say.text);repeats[0].at=last_attempt=now;
    attempted=true;
    memset(&ptt,0,sizeof ptt);
    ptt.mic=-1;ptt.clip=ptt.automatic=true;ptt.radio=automatic.radio;
    ptt.hz=automatic.hz;ptt.tone=automatic.tone;ptt.start=ptt.last=now;
    say.pos=0;
    together=rtl;suppress=rtl && link_mode!=DUPLEX;
    if(!together) close_rx();
    else if(suppress) {pending_audio=attack=0;primed=false;}
    automatic.stage=AIR_AUTO;
}
static bool auto_step(uint32_t now) {
    if(dmr && (automatic.armed || automatic.dialog>0)) {abort_auto("DMR / routine off");return true;}
    if(automatic.dialog>0) {
        int r=lap_nfm_arm(automatic.radio,automatic.hz,automatic.tone,automatic.dialog);
        if(!r) return true;
        automatic.dialog=0;
        if(r!=1) {abort_auto("Auto not armed");return true;}
        automatic.armed=true;
        if(automatic.action<0) schedule_auto();
        else note("Armed / tap OFF to stop");
        return true;
    }
    if(!automatic.armed) return false;
    if(!matching_route() || !level ||
       (automatic.action>0 && strcmp(automatic.text,book.slots[automatic.action-1].text))) {
        abort_auto("Auto off / changed");return true;
    }
    if(!automatic.stage) return false;
    lap_touch_t touch={0};
    if((lap_touch(&touch) && touch.down) || lap_ui_overlay() || say.dialog>0 ||
       now-automatic.began>40000) {
        abort_auto("Auto cancelled");return true;
    }
    if(automatic.stage==AIR_AUTO) {
        if(ptt.automatic) ptt_feed(now);
        if(!ptt.automatic) {
            automatic.stage=IDLE_AUTO;
            if(automatic.action<0 || !ptt.result || strcmp(ptt.result,"Auto complete")) auto_off();
        }
        return true;
    }
    if(!radio.h || !radio.on || !say.selected || !report_allowed(say.text)) {
        abort_auto("Auto blocked");return true;
    }
    if(automatic.stage==RENDER_AUTO) {
        if(!say.length) {
            if(!say.handle) abort_auto("Speech unavailable");
            return true;
        }
        if(duplicate(now) || too_soon(now)) {
            automatic.stage=IDLE_AUTO;
            if(automatic.action<0) auto_off();
            note("Repeat blocked 5 min");return true;
        }
        if(!seen || now-last_data>250 || occupied) {abort_auto("Busy / skipped");return true;}
        if(link_mode==DUPLEX) retune_guard(true);
        automatic.stage=GUARD_AUTO;
        automatic.phase_at=now;
        return true;
    }
    uint32_t elapsed=now-automatic.phase_at;
    if(occupied) {abort_auto("Busy / skipped");return true;}
    if(automatic.stage==GUARD_AUTO && elapsed<3000) return true;
    if(!seen || now-last_data>250) {
        if(automatic.stage==RETURN_AUTO && elapsed<1000) return true;
        abort_auto("No clear channel");return true;
    }
    if(automatic.stage==GUARD_AUTO) {
        if(quiet_samples<(radio.cfg.flags==LAP_RX_NFM16?LAP_NFM_RATE:STAR_IQ_RATE)) {
            abort_auto("No clear channel");return true;
        }
        if(checking_tx) {
            retune_guard(false);
            automatic.stage=RETURN_AUTO;automatic.phase_at=now;
            return true;
        }
    }
    start_auto(now);
    return true;
}
static const char *auto_status(uint32_t now) {
    if(automatic.stage==GUARD_AUTO) {
        unsigned elapsed=now-automatic.phase_at;
        snprintf(automatic.line,sizeof automatic.line,"TX in %us / tap to stop",elapsed<3000?3-elapsed/1000:0);
        return automatic.line;
    }
    if(automatic.stage==RENDER_AUTO) return "Auto TTS / tap to stop";
    if(automatic.stage==RETURN_AUTO) return "TX check / tap to stop";
    if(automatic.action<0) return "SEND ONCE";
    snprintf(automatic.line,sizeof automatic.line,"AUTO %s / ARMED",requests[automatic.action]);
    return automatic.line;
}
