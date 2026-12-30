/* SPDX-License-Identifier: GPL-3.0-only
 * The SDK worker renders only the requested message, without a speaker tap.
 * Only named presets persist on the card. A new send needs a separate tap. */
static struct {
    int handle,dialog,length,pos;
    uint32_t requested;
    bool selected;
    char text[81];
} say;

#include "speech_filter.h"
static bool auto_request(int i);
static void say_prepare(const char *text);
static void say_pick(int choice);
#include "messages.h"

static bool quiet_speech;
static void say_prepare(const char *text) {
    stop_preview();
    slot=-1;drawn=played=0;
    lap_wave_init(&clip_wave,clip_marks,625,LAP_AUDIO_RATE);
    say.selected=true;
    say.length=say.pos=0;
    char clean[81]={0};
    if(!speech_clean(clean,text)) {
        say.handle=0;say.text[0]=0;note("Check message");return;
    }
    strcpy(say.text,clean);
    say.requested=lap_millis();
    say.handle=LAP_IO_EBUSY;
    if(!quiet_speech) note("Preparing speech");
}
static void say_pick(int choice) {
    if(choice==0) {
        stop_preview();
        say.selected=false;
        note("TX microphone");
    } else if(choice==1) {
        message_input(EDIT_TEXT,say.text);
    } else if(choice==2) {
        char text[60];
        snprintf(text,sizeof text,"Radio check. This is unit %u. How do you hear me?",(unsigned)st.id);
        say_prepare(text);
    }
    else if(choice==3 && say.length>0) say.selected=true;
}
/* A full stop starts a new synthesis pass on sentence-based voices.
 * Use a clause pause within a radio clip. Leave the draft, final stop,
 * decimal points and deliberate ellipses alone. */
static void say_phrasing(char spoken[81],const char *text) {
    strcpy(spoken,text);
    for(int i=0;spoken[i];i++) {
        if(!i || spoken[i]!='.' || spoken[i-1]=='.' || spoken[i+1]!=' ')continue;
        int j=i+2;
        while(spoken[j]==' ')j++;
        if(spoken[j])spoken[i]=',';
    }
}
static void say_poll(void) {
    if(say.dialog>0) {
        char text[81]={0};
        int choice=0;
        int result=lap_dialog_poll(say.dialog,text,sizeof text,&choice);
        if(!result) return;
        say.dialog=0;
        if(result==1) accept_input(text,choice);
    }
    if(say.handle==LAP_IO_EBUSY) {
        char spoken[81];
        say_phrasing(spoken,say.text);
        say.handle=lap_voice_prepare(spoken);
        if(say.handle==LAP_IO_EBUSY && lap_millis()-say.requested<15000) return;
        if(say.handle<=0) {
            say.handle=0;
            if(!quiet_speech || wanted) note("Speech unavailable");
            return;
        }
    }
    if(say.handle>0 && !say.length) {
        int n=lap_voice_read(say.handle,0,NULL,0);
        if(n==LAP_IO_EBUSY || !n) return;
        if(n<0) {
            say.handle=0;
            note("TTS failed / try shorter text");
        } else {
            say.length=n;
            if(say.selected && !quiet_speech) note("Speech ready");
            quiet_speech=false;
        }
    }
}
/* Let remote squelch and tone detection settle before the first word.
   Trailing silence covers both the mailbox and the hardware queue. */
static int say_lead(void) { return linked?0:tx_code()?12800:4096; }
enum { SAY_TAIL=5120 };
static int say_tail(void) { return linked?1600:SAY_TAIL; }
static int say_samples(int16_t *out,int max) {
    int offset=say.pos-say_lead(),n;
    if(offset<0 || offset>=say.length) {
        int left=offset<0?-offset:say.length+say_tail()-offset;
        if(left<=0) return 0;
        n=left<max?left:max;
        memset(out,0,n*sizeof *out);
    } else {
        n=lap_voice_read(say.handle,offset,out,max);
        if(n<=0) return n?n:LAP_IO_ECLOSED;
    }
    say.pos+=n;
    return n;
}
