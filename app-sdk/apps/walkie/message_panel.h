/* SPDX-License-Identifier: GPL-3.0-only
 * The message uses the same instrument bay and keypad spans as the radio. */
static void message_face(int i,face_t f,bool down) {
    if(i<3 || i>8) {
        if(auto_page) {
            key_face(f,i==0?"SEND ONCE":i==1?"ARM REPORT":"CENSOR",NULL,
                     i==0?LAP_RED:LAP_YELLOW,down);
            return;
        }
        if(i>2) return;
        const char *label=i==0?"TYPE":i==1?"EDIT":previewing?"STOP":"PLAY";
        key_face(f,label,NULL,i==2?(previewing?LAP_RED:LAP_GREEN):LAP_YELLOW,down || (i==2 && previewing));
        return;
    }
    int n=i-3;
    const message_t *m=book.slots+n;
    bool filled=m->name[0],active=!auto_page && slot==n && say.selected;
    int hue=filled?LAP_MAGENTA:LAP_WHITE;
    char tag[4]={'P',(char)('1'+n),0};
    const char *name=filled?m->name:auto_page?"EMPTY":say.selected && say.length?"+ SAVE":"+ NEW";
    if(f.h<4 || f.w<8) {
        char label[15];
        int room=f.w-(f.h>=3?5:3);
        if(room>0) snprintf(label,sizeof label,"%s %.*s",tag,room<10?room:10,name);
        else memcpy(label,tag,sizeof tag);
        key_face(f,label,NULL,hue,active||down);
        return;
    }
    key_face(f,"",NULL,hue,active||down);
    uint8_t ink=key_ink(hue,active||down);
    int y=f.y+f.h/2-1;
    int len=(int)strlen(name);
    if(!prefs.compact && f.w>=2*len+4) {
        const char *id=f.w>=2*len+7?tag:tag+1;
        int left=f.x+1+2*(int)strlen(id),room=f.x+f.w-1-left;
        int extra=0;
        char word[11];
        for(int j=0;j<len;j++) {
            char c=name[j];
            if(c>='a' && c<='z') c-=32;
            word[j]=c==' ' || lc_glyph(c)?c:'?';
            if(wide_mark(c) && 2*len+extra+1<room) extra++;
        }
        word[len]=0;
        legend(f.x+1,y,id,ink,0);
        legend(left+(room-2*len-extra)/2,y,word,ink,extra);
        if(inbox==n+1) lap_put_cell(f.x+f.w-2,f.y,'!',ATTR(LAP_YELLOW));
        return;
    }
    lap_put_str(f.x+2,y,tag,ink);
    if(active || inbox==n+1) lap_put_str(f.x+f.w-4,y,inbox==n+1?"!":"<",ink);
    if(len>f.w-2) len=f.w-2;
    for(int k=0;k<len;k++)
        lap_put_cell(f.x+(f.w-len)/2+k,y+1,name[k],ink);
}
static const char *message_state(bool ready) {
    if(dmr && ptt.mic) return bench.dialog?"STARTING":ptt.live?"SENDING":"ENCODING";
    if(ptt.mic && ptt.clip) return ptt.live?"ON AIR":digital?"ENCODING":"STARTING";
    if(previewing) return "LOCAL PLAY";
    if(!say.text[0]) return "NEW";
    if(say.length) return ready?"READY":"CLIP READY";
    return say.handle?"RENDERING":"RETRY";
}
static void compact_message(int w,int y) {
    bool ready=tts_send_ready();
    const char *state=message_state(ready);
    uint8_t ink=ptt.mic && ptt.clip?ATTR(LAP_RED):previewing || ready?ATTR(LAP_GREEN):ATTR(LAP_YELLOW);
    lap_put_str(2,y,dmr?"DMR TTS":"TTS",ATTR(LAP_YELLOW));
    lap_put_str(w-2-(int)strlen(state),y,state,ink);
    const char *draft=say.text[0]?say.text:"Type a message or choose a preset.";
    int room=w-4;
    ink=say.text[0]?LAP_UI_TEXT:ATTR(LAP_CYAN);
    if(strlen(draft)>(unsigned)room)lap_printf(2,y+1,ink,"%.*s...",room-3,draft);
    else lap_put_str(2,y+1,draft,ink);
}
static void message_panel(face_t f) {
    if(f.w<26 || f.h<6) return;
    int x=f.x+2,y=f.y,w=f.w-4;
    bool sending=ptt.mic && ptt.clip;
    const char *state=message_state(tts_send_ready());
    lap_ui_bezel(f.x,y,f.w,f.h,dmr?" TTS / DMR ":auto_page?" AUTO / ROUTINES ":" TTS / MESSAGE ");
    lap_printf(x+w-12,y,sending?ATTR(LAP_RED):ATTR(LAP_GREEN)," %s ",state);
    if(slot>=0 && w>=35)
        lap_printf(x,y+1,ATTR(LAP_YELLOW),"P%d  %s%s",slot+1,book.slots[slot].name,
                   strcmp(book.slots[slot].text,say.text)?" *":"");
    else lap_put_str(x,y+1,slot<0?"DRAFT":"PRESET",ATTR(LAP_YELLOW));
    lap_printf(x+w-9,y+1,LAP_UI_TEXT,"%u / 80",(unsigned)strlen(say.text));
    const char *p=say.text[0]?say.text:"Tap here to type or choose a preset.";
    int row=y+2;
    while(*p && row<y+f.h-2) {
        int n=(int)strlen(p);
        if(n>w) {
            n=w;
            while(n && p[n]!=' ') --n;
            if(!n) n=w;
        }
        for(int k=0;k<n;k++) lap_put_cell(x+k,row,p[k],say.text[0]?LAP_UI_TEXT:ATTR(LAP_CYAN));
        p+=n;while(*p==' ') p++;
        ++row;
    }
    int last=y+f.h-2;
    if(dmr && !sending && !previewing && w>=32) {
        if(bench.source && bench.destination)
            lap_printf(x,last,ATTR(LAP_YELLOW),"CC%d %s%u %ddBm",bench.cc,
                       bench.individual?"ID":"TG",(unsigned)bench.destination,bench.dbm);
        else lap_put_str(x,last,"Set both DMR IDs",ATTR(LAP_YELLOW));
    }
    int pos=sending?say.pos-say_lead():previewing?played:0;
    if(pos<0) pos=0;
    if(pos>say.length) pos=say.length;
    if(f.h>=10 && w>=(dmr?38:32) && say.length)
        lap_printf(x+w-14,last,LAP_UI_TEXT,"%d.%d / %d.%ds",
                                   pos/16000,pos/1600%10,say.length/16000,say.length/1600%10);
    int half=(last-row-2)/2;
    if(half<1) return;
    int mid=row+half+1;
    if(inbox>=0 && !sending && !previewing && w>=32) {
        lap_printf(x,mid,ATTR(LAP_YELLOW),"INBOX > %s   TAP TO LOAD",requests[inbox]);
        return;
    }
    if(!say.length) return;
    uint32_t total=(unsigned)say.length/LAP_WAVE_STEP;
    for(int j=0;j<w;j++) {
        if(!total || (unsigned)(j+1)*total/w>(unsigned)clip_wave.n) continue;
        lap_mark_t m=lap_wave_at(&clip_wave,j,w,0,total);
        bool past=j*say.length<pos*w;
        uint8_t ink=past?ATTR(sending?LAP_RED:LAP_GREEN):m.peak?ATTR(LAP_CYAN):LAP_UI_DIM;
        int ht=(m.peak*half+127)/160;if(ht>half) ht=half;
        lap_put_cell(x+j,mid,m.peak?'|':'.',ink);
        for(int k=1;k<=ht;k++) {
            lap_put_cell(x+j,mid-k,LAP_QUAD(1,0,1,0),ink);
            lap_put_cell(x+j,mid+k,LAP_QUAD(1,0,1,0),ink);
        }
    }
}
