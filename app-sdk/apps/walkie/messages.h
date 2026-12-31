/* SPDX-License-Identifier: GPL-3.0-only
 * Fixed preset numbers are also the stable ROUTINES interface. Keep the
 * committed copy intact until the SDK confirms its recoverable SD write. */
#include "lap_rules.h"
enum { SLOTS=6, NEW_TEXT, EDIT_TEXT, CREATE_SLOT, NAME_SLOT, ERASE_SLOT, BLOCK_WORDS, ASK_NAC, ASK_KEY };
static bool writing_words;
typedef struct { char name[11],text[81]; } message_t;
typedef struct { uint32_t schema; message_t slots[SLOTS]; } book_t;
static book_t book,change;
static int book_job,slot,target,dialog_kind,inbox;
static uint32_t inbox_at;
static bool rules_on;
static bool book_locked;
static lap_wave_t clip_wave;
static lap_mark_t clip_marks[625];
static int16_t clip_chunk[512];
static int drawn,played;
static uint32_t preview_at;
static const char *const requests[]={"report","p1","p2","p3","p4","p5","p6"};

static void stop_preview(void) {
    if(previewing) {
        previewing=false;
        silence();
    }
}
static void init_book(void) {
    static const book_t defaults={1,{
        {"COPY","Copy that. Over."},
        {"STANDBY","Stand by. I will call you back."},
        {"REPEAT","Please repeat your last message."}
    }};
    int n=lap_load("messages",&book,sizeof book);
    book_locked=n!=LAP_SD_ENOENT && (n!=(int)sizeof book || book.schema!=1);
    if(n==(int)sizeof book) for(int i=0;i<SLOTS;i++) {
        message_t *m=book.slots+i;
        if(m->name[10] || m->text[80] || (!m->name[0])!=(!m->text[0])) book_locked=true;
    }
    if(n==LAP_SD_ENOENT || book_locked) book=defaults;
    slot=inbox=book_job=-1;
    writing_words=false;
    if(lap_settings_get("censor",custom_words,sizeof custom_words)!=sizeof custom_words ||
       custom_words[80] || !custom_valid(custom_words)) custom_words[0]=0;
    previewing=false;
    rules_on=lap_rule_listen()==0;
    if(rules_on) {
        lap_rule_offer("report","Stage Talk radio report",LAP_RULE_DOES);
        for(int i=1;i<=SLOTS;i++) {
            char label[32];
            snprintf(label,sizeof label,"Stage Talk preset %d",i);
            lap_rule_offer(requests[i],label,LAP_RULE_DOES);
        }
    }
}
static void poll_rules(void) {
    if(!rules_on) return;
    char word[LAP_RULE_WORD];
    if(inbox>=0 && lap_millis()-inbox_at>=60000) inbox=-1;
    while(lap_rule_next(word)) for(int i=0;i<=SLOTS;i++) {
        if(strcmp(word,requests[i]) || (i && !book.slots[i-1].name[0])) continue;
        if(auto_request(i)) continue;
        /* Unarmed actions only light the inbox. */
        inbox=i;inbox_at=lap_millis();
        note("TTS / INBOX request");
    }
}
static void save_book(void) {
    writing_words=false;
    book_job=lap_save("messages",&change,sizeof change);
    if(book_job<0) note("Card busy / not saved");
    else note("Saving preset");
}
static void poll_book(void) {
    if(book_job<0) return;
    int r=lap_sd_poll(book_job);
    if(r==LAP_SD_PENDING) return;
    book_job=-1;
    if(writing_words) {
        writing_words=false;
        if(r<0) {note("Filter save failed");return;}
        strcpy(custom_words,pending_words);
        if(say.text[0]) {
            bool selected=say.selected;
            say_prepare(say.text);say.selected=selected;
        }
        note(custom_words[0]?"Word filter saved":"Custom words cleared");
        return;
    }
    if(r<0) {note("Preset save failed");return;}
    book=change;
    if(book.slots[target].name[0]) {
        slot=!strcmp(say.text,book.slots[target].text)?target:-1;
        note("Preset saved");
    } else {
        if(slot==target) slot=-1;
        if(inbox==target+1) inbox=-1;
        note("Preset erased");
    }
}
static void message_input(int kind,const char *initial) {
    stop_preview();
    dialog_kind=kind;
    bool name=kind==NAME_SLOT;
    say.dialog=lap_text_input(kind==BLOCK_WORDS?"Censor words / space separated":name?"Preset name / 10 characters":kind==EDIT_TEXT?"Edit message / 80 bytes":"Type message / 80 bytes",
                              initial,name?10:80,name?0:LAP_TEXT_LOWER);
    if(say.dialog<=0) note("Keyboard busy");
}
static void pick_save(int i) {
    if(i<0 || i>=SLOTS) return;
    target=i;
    message_input(NAME_SLOT,book.slots[i].name);
}
static void choose_slot(bool erase) {
    stop_preview();
    if(book_locked) {note("Check preset file");return;}
    if(book_job>=0 || station_job>=0 || save_job>=0) {note("Card busy / retry");return;}
    if(!erase && (!say.length || !say.selected)) {note("Prepare a message first");return;}
    if(erase) {
        if(slot<0) {note("Choose preset first");return;}
        target=slot;
        char msg[64];
        snprintf(msg,sizeof msg,"Erase P%d %s from this card?",slot+1,book.slots[slot].name);
        dialog_kind=ERASE_SLOT;
        say.dialog=lap_confirm(msg);
        if(say.dialog<=0) note("Dialog busy");
        return;
    }
    if(!lap_picker_open("SAVE TO / choose slot",pick_save)) return;
    int at=-1;
    for(int i=0;i<SLOTS;i++) {
        char label[25];
        const char *name=book.slots[i].name;
        if(!*name && at<0) at=i;
        snprintf(label,sizeof label,"P%d  %s",i+1,*name?name:"EMPTY");
        lap_picker_add(label,*name?"Replace and name":"New preset");
    }
    lap_picker_select(slot>=0?slot:at<0?0:at);
}
static void accept_input(char *text,int yes) {
    if(dialog_kind==BLOCK_WORDS) {
        if(!custom_valid(text)) {note("Use words of 3-20 letters");return;}
        memset(pending_words,0,sizeof pending_words);
        strcpy(pending_words,text);
        book_job=lap_settings_set("censor",pending_words,sizeof pending_words);
        writing_words=book_job>=0;
        if(!writing_words) note("Filter not saved");
        return;
    }
    if(dialog_kind==ASK_NAC) {
        char *end;
        const long v=strtol(text,&end,16);
        if(*end || end==text || v<0 || v>0xfff) {note("NAC 000 to FFF");return;}
        st.nac=(uint16_t)v;station_changed();
        return;
    }
    if(dialog_kind==ASK_KEY) {
        const char *wrong=secret_words(text);
        if(wrong) note(wrong);
        memset(text,0,strlen(text));
        return;
    }
    if(dialog_kind==ERASE_SLOT) {
        if(yes) {change=book; memset(change.slots+target,0,sizeof(message_t));save_book();}
        return;
    }
    while(*text==' ') ++text;
    size_t len=strlen(text);
    while(len && text[len-1]==' ') text[--len]=0;
    if(!len) {note("Nothing changed");return;}
    if(dialog_kind==NAME_SLOT) {
        change=book;
        message_t *m=change.slots+target;
        memset(m,0,sizeof *m);
        snprintf(m->name,sizeof m->name,"%.10s",text);
        strcpy(m->text,say.text);
        save_book();
    } else {
        int old=slot;
        say_prepare(text);
        if(dialog_kind==EDIT_TEXT) slot=old;
        else if(dialog_kind==CREATE_SLOT) pick_save(target);
    }
}
static void recall(int i) {
    if(i<0 || i>=SLOTS) return;
    if(!book.slots[i].name[0]) {
        if(book_locked || book_job>=0 || station_job>=0 || save_job>=0) {note("Check preset storage");return;}
        if(say.selected && say.length) pick_save(i);
        else {
            target=i;
            message_input(CREATE_SLOT,"");
        }
        return;
    }
    if(say.length && !strcmp(say.text,book.slots[i].text)) {
        stop_preview();say.selected=true;
    } else say_prepare(book.slots[i].text);
    slot=i;
}
static void message_tool(int i) {
    if(i==0) {say_pick(2);return;}
    if(i==2) {
        if(!rules_on) {note("Routines unavailable");return;}
        if(inbox<0) {note("No routine requests");return;}
        int next=inbox;inbox=-1;
        if(next) {recall(next-1);return;}
    }
    if(!seen || scanning || !radio.on) {note("Need steady RX first");return;}
    char msg[81];
    if(L.vfo[bank]) snprintf(msg,sizeof msg,"Radio report. Unit %u. %u.%04u megahertz. %s.",(unsigned)st.id,
             (unsigned)(rx_hz()/1000000),(unsigned)(rx_hz()%1000000/100),passing?"Receiving":"Listening");
    else snprintf(msg,sizeof msg,"Radio report. Unit %u. %s channel %d. %s.",(unsigned)st.id,
             plans[L.plan[bank]].name,L.ch[bank],passing?"Receiving":"Listening");
    say_prepare(msg);
}
static void message_key(int i) {
    if(i==0) message_input(NEW_TEXT,"");
    else if(i==1) message_input(EDIT_TEXT,say.text);
    else if(i==2) {
        if(previewing) stop_preview();
        else if(!say.length) note("Prepare a message first");
        else {
            previewing=true;played=0;preview_at=lap_millis();
            replaying=false;silence();
        }
    } else if(i>=3 && i<=8) recall(i-3);
    else if(i==9 || i==10) choose_slot(i==10);
}
static void clip_tick(void) {
    if(!say.length) return;
    /* Bound per-frame reads. The trace and preview use the same SDK clip. */
    if(previewing) {
        for(int i=0;i<4;i++) {
            int n=lap_voice_read(say.handle,played,clip_chunk,512);
            if(n==LAP_IO_EBUSY) break;
            if(n<=0) {stop_preview();note("Preview unavailable");break;}
            int put=play_local(clip_chunk,n);
            if(put==LAP_IO_EAGAIN || put==LAP_IO_EBUSY || !put) break;
            if(put<0) {stop_preview();note("Speaker unavailable");break;}
            preview_at=lap_millis();
            played+=put;
            if(played>=say.length) {stop_preview();break;}
        }
        if(previewing && lap_millis()-preview_at>1500) {stop_preview();note("Speaker busy");}
    }
    if(page==MESSAGES) for(int i=0;i<8 && drawn<say.length;i++) {
        int n=lap_voice_read(say.handle,drawn,clip_chunk,512);
        if(n<=0) break;
        lap_wave_put(&clip_wave,clip_chunk,n);
        drawn+=n;
    }
}
