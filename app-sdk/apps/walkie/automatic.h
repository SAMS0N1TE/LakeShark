/* SPDX-License-Identifier: GPL-3.0-only
 * One armed ROUTINES action. A rule can only ask for the report or a saved
 * message. This code never opens the microphone, listens before it sends and
 * keeps the limits of the firmware: one a minute, three in ten. */
enum { IDLE_AUTO, RENDER_AUTO, GUARD_AUTO, RETURN_AUTO, AIR_AUTO };
static struct {
    int stage,action,dialog,radio,tone;
    bool armed;
    uint32_t hz,began,phase_at;
    char text[81],line[34];
} automatic;
static struct { char key[81]; uint32_t at; } repeats[3];
static uint32_t last_attempt;
static bool attempted;
static int radio_word(void) { const int i=onboard();return i<0?i:i|LAP_NFM_POWER(st.dbm); }
static void auto_off(void) {
    if(automatic.dialog>0) lap_dialog_cancel(automatic.dialog);
    if(ptt.automatic) ptt_end("Routine stopped",true);
    if(automatic.armed || automatic.dialog>0) lap_nfm_arm(-1,0,0,0);
    if(checking_tx) {checking_tx=false;retune(false);}
    memset(&automatic,0,sizeof automatic);
}
static void abort_auto(const char *reason) { auto_off();ptt.blocked=true;note(reason); }
static bool interrupt_auto(void) {
    if(!automatic.stage) return false;
    abort_auto("Routine cancelled");return true;
}
static bool matching_route(void) {
    return st.mode==FM && automatic.hz==tx_hz() && automatic.tone==tx_code() && !scanning && !editing;
}
static void message_id(char *dst,const char *s) {
    while(*s) {
        if(word_char(*s)) *dst++=*s>='A' && *s<='Z'?*s+32:*s;
        s++;
    }
    *dst=0;
}
static bool too_soon(uint32_t now) { return attempted && now-last_attempt<LAP_NFM_PAUSE_MS; }
static bool duplicate(uint32_t now) {
    char id[81];
    message_id(id,say.text);
    for(int j=0;j<3;j++)
        if(repeats[j].key[0] && now-repeats[j].at<300000 && !strcmp(repeats[j].key,id)) return true;
    return false;
}
static bool auto_request(int i) {
    if(!automatic.armed || i!=automatic.action) return false;
    const uint32_t now=lap_millis();
    if(automatic.stage || automatic.dialog || say.dialog>0 || previewing || ptt.mic ||
       lap_ui_overlay() || book_job>=0 || !seen || too_soon(now)) {
        if(!automatic.stage) note("Routine skipped, busy");
        return true;
    }
    if(!matching_route() || (i && strcmp(automatic.text,book.slots[i-1].text))) {
        abort_auto("Routine off, settings changed");return true;
    }
    if(i) recall(i-1); else message_tool(1);
    automatic.stage=RENDER_AUTO;automatic.began=lap_millis();
    page=MESSAGES;notice=NULL;inbox=-1;
    return true;
}
/* i=0 arms the report, 1..6 a saved message. */
static void arm_routine(int i) {
    if(automatic.armed) {abort_auto("Routine off");return;}
    if(st.mode!=FM) {note("Routines send in FM");return;}
    if(i<0 || i>SLOTS || automatic.dialog>0 || ptt.mic || say.dialog>0) return;
    if(!radio.on || !seen || scanning || !level) {note("Needs live RX and squelch");return;}
    if(i && !book.slots[i-1].name[0]) {note("Empty message");return;}
    if(i && !report_allowed(book.slots[i-1].text)) {note("Text blocked for routines");return;}
    const int index=radio_word();
    if(index<0) {note("This board only listens");return;}
    automatic.radio=index;automatic.hz=tx_hz();automatic.tone=tx_code();automatic.action=i;
    if(i) strcpy(automatic.text,book.slots[i-1].text);
    automatic.dialog=lap_nfm_arm(index,automatic.hz,automatic.tone,0);
    if(automatic.dialog<=0) {automatic.dialog=0;note("Routines unavailable");}
}
static void start_auto(uint32_t now) {
    memmove(repeats+1,repeats,2*sizeof *repeats);
    message_id(repeats[0].key,say.text);repeats[0].at=last_attempt=now;
    attempted=true;
    memset(&ptt,0,sizeof ptt);
    ptt.mic=-1;ptt.clip=ptt.automatic=true;ptt.radio=automatic.radio;
    ptt.hz=automatic.hz;ptt.tone=automatic.tone;ptt.start=ptt.last=now;
    say.pos=0;
    close_rx();
    automatic.stage=AIR_AUTO;
}
static bool auto_step(uint32_t now) {
    if(automatic.dialog>0) {
        const int r=lap_nfm_arm(automatic.radio,automatic.hz,automatic.tone,automatic.dialog);
        if(!r) return true;
        automatic.dialog=0;
        if(r!=1) {abort_auto("Not armed");return true;}
        automatic.armed=true;
        note("Routine armed");
        return true;
    }
    if(!automatic.armed) return false;
    if(!matching_route() || !level ||
       (automatic.action>0 && strcmp(automatic.text,book.slots[automatic.action-1].text))) {
        abort_auto("Routine off, settings changed");return true;
    }
    if(!automatic.stage) return false;
    lap_touch_t t={0};
    if((lap_touch(&t) && t.down) || lap_ui_overlay() || say.dialog>0 || now-automatic.began>40000) {
        abort_auto("Routine cancelled");return true;
    }
    if(automatic.stage==AIR_AUTO) {
        if(ptt.automatic) ptt_feed(now);
        if(!ptt.automatic) automatic.stage=IDLE_AUTO;
        return true;
    }
    if(!radio.on || !say.selected || !report_allowed(say.text)) {abort_auto("Routine blocked");return true;}
    if(automatic.stage==RENDER_AUTO) {
        if(!say.length) {
            if(!say.handle) abort_auto("Speech unavailable");
            return true;
        }
        if(duplicate(now) || too_soon(now)) {automatic.stage=IDLE_AUTO;note("Repeat skipped");return true;}
        if(!seen || now-last_data>250 || occupied) {abort_auto("Channel busy, skipped");return true;}
        if(st.split) {checking_tx=true;retune(false);}
        automatic.stage=GUARD_AUTO;automatic.phase_at=now;
        return true;
    }
    const uint32_t elapsed=now-automatic.phase_at;
    if(occupied) {abort_auto("Channel busy, skipped");return true;}
    if(automatic.stage==GUARD_AUTO && elapsed<3000) return true;
    if(!seen || now-last_data>250) {
        if(automatic.stage==RETURN_AUTO && elapsed<1000) return true;
        abort_auto("No clear channel");return true;
    }
    if(automatic.stage==GUARD_AUTO) {
        if(quiet_samples<STAR_CHANNEL_RATE) {abort_auto("No clear channel");return true;}
        if(checking_tx) {
            checking_tx=false;retune(false);
            automatic.stage=RETURN_AUTO;automatic.phase_at=now;
            return true;
        }
    }
    start_auto(now);
    return true;
}
static const char *auto_status(uint32_t now) {
    if(automatic.stage==GUARD_AUTO) {
        const unsigned elapsed=now-automatic.phase_at;
        snprintf(automatic.line,sizeof automatic.line,"TX in %us, tap to stop",elapsed<3000?3-elapsed/1000:0);
        return automatic.line;
    }
    if(automatic.stage) return "Routine, tap to stop";
    snprintf(automatic.line,sizeof automatic.line,"Routine %s armed",requests[automatic.action]);
    return automatic.line;
}
