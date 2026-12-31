/* SPDX-License-Identifier: GPL-3.0-only
 * TX, TTS, the deck and the keys for listening. A key has its name and the setting it
 * changes, or a small sign when the glass already shows that setting. */
/* The second line of a key. Levels are bars with their number. */
#include <ctype.h>
static const char *second_line(const item_t *t,int w) {
    static char bar[24];
    const char *sign=NULL;
    int steps=-1;
    switch(t->id) {
    case A_SQL:if(st.mode==FM) steps=st.sql;break;
    case A_POWER:for(int i=0;i<(int)(sizeof powers);i++) if(powers[i]==st.dbm) steps=2*(i+1);break;
    case A_CHAN:sign="<  |  >";break;
    case A_FREQ:sign="|''|''|''|";break;
    case A_PLAN:sign="[1][2][3]";break;
    case A_CODE:sign=st.mode==FM?"/\\/\\/\\/\\":"[1-2-3]";break;
    case A_TEXT:sign="\"abc ...\"";break;
    case A_VIEWS+FALL:sign="_.:|i|:._";break;
    case A_VIEWS+SCOPE:sign="/\\_/\\_/\\";break;
    case A_VIEWS+CALL:sign="ID > ID";break;
    case A_VIEWS+BAND:sign="| |:| |:|";break;
    }
    if(sign && !t->value[0]) return (int)strlen(sign)+2<=w?sign:NULL;
    if(steps<0 || w<14+(int)strlen(t->value)) return t->value;
    steps=steps>10?8:(steps*8+5)/10;
    snprintf(bar,sizeof bar,"%.*s%.*s %s",steps,"||||||||",8-steps,"........",t->value);
    return bar;
}
static void draw_deck(void) {
    if(drawer==CLOSED) {
        if(dial_shown()) draw_dial();
        else for(int i=0;i<DIAL_FACES;i++) key_slot(deck,DIAL_FACES,i,mode_labels[i],NULL,mode_hues[i],i==mode_at());
        return;
    }
    fill_drawer(drawer);
    for(int i=0;i<item_n;i++) {
        const item_t *t=items+i;
        const place_t p=deck_place(item_n,i);
        char name[20];
        snprintf(name,sizeof name,picked==i+1?"> %s <":"%s",t->name);
        key_slot(p.row,p.count,p.at,name,second_line(t,p.row.w/p.count),t->idle?LAP_WHITE:t->hue,pressed==i || t->on);
    }
}
static void draw_messages(void) {
    static const char *const top[]={"TYPE","EDIT","PLAY","TOOLS"};
    static const uint8_t hues[]={LAP_YELLOW,LAP_YELLOW,LAP_GREEN,LAP_CYAN};
    for(int i=0;i<4;i++) key_slot(message_place(i).row,4,i,i==2 && previewing?"STOP":top[i],NULL,hues[i],pressed==20+i || (i==2 && previewing) || (i && i==tap_does));
    for(int i=0;i<SLOTS;i++) {
        const message_t *m=book.slots+i;
        const bool on=pressed==24+i || (slot==i && say.selected);
        key_slot(message_place(4+i).row,3,i%3,m->name[0]?m->name:say.length?"SAVE HERE":"NEW",!m->name[0]?NULL:tap_does==DO_EDIT?"EDIT":tap_does==DO_PLAY?"PLAY":inbox==i+1?"ASKED":"SEND",m->name[0]?LAP_MAGENTA:LAP_WHITE,on);
    }
}
/* Arrows are an even number of dots wide, on the exact middle of the key. */
static void arrow_key(face_t f,bool up) {
    static lap_canvas_t c;
    const bool on=pressed==(up?-3:-2);
    if(f.h<4 || f.w<7) {key_face(f,up?"CH +":"CH -",NULL,LAP_CYAN,on);return;}
    if(!panel_key(&c,f,LAP_CYAN,on)) return;
    const int rows=c.h>=9?c.h-2-!(c.h&1):c.h-2,head=(rows+1)/2,first=(c.h-rows)/2;
    for(int r=0;r<rows;r++) {
        const int half=r<head?1+2*r:3;
        lc_fill_rect(&c,c.w/2-half,up?first+r:first+rows-1-r,2*half,1,on?LC_BR_WHITE:LC_BR_CYAN);
    }
    lap_canvas_show(&c,f.x+1,f.y+1);
}
/* TX: the carrier leaves the middle on both sides. On the air the key turns
   red and the lit waves follow the microphone. */
static void draw_tx(bool talking) {
    static lap_canvas_t c;
    const bool shut=tx_lock || listen_only;
    const char *under=listen_only?"RECEIVE ONLY":tx_lock?"LOCKED":talking?(ptt.ending?"ENDING":ptt.live?"TALK NOW":"WAIT"):"HOLD";
    const int hue=shut?LAP_WHITE:LAP_RED,len=(int)strlen(under);
    if(tx.h<5) {key_slot(tx,1,0,"TX",under,hue,talking);return;}
    if(!panel_key(&c,tx,hue,talking)) return;
    static float swing;
    const float now=talking && ptt.live?ptt.peak/32768.f:0;
    swing+=(now>swing?.6f:.15f)*(now-swing);
    const float mid=(c.w-1)*.5f,mid_y=(c.h-1)*.5f;
    const int first=len>8?18:14,waves=(c.w/2-first)/7;
    const int lit=(int)(waves*(swing>.0001f?1+log10f(swing)/2:0)+.5f);
    for(int k=0;k<waves;k++) {
        const uint8_t ink=talking?(k<lit?LC_BR_WHITE:LC_BR_RED):shut?LC_GREY:k<waves/3?LC_BR_RED:LC_RED;
        const float r=first+7*k;
        for(int y=0;y<c.h;y++) {
            /* Rings around the middle, two dots thick. */
            const float dy=(y-mid_y)*1.3f,x=sqrtf(r*r-dy*dy);
            if(!talking && !shut && k>=2*waves/3 && (y&1)) continue;
            const int off=(int)lrintf(x);
            for(int t=0;t<2;t++) {lc_pset(&c,(int)(mid+.5f)+off+t,y,ink);lc_pset(&c,c.w-1-(int)(mid+.5f)-off-t,y,ink);}
        }
    }
    lap_canvas_show(&c,tx.x+1,tx.y+1);
    const uint8_t ink=talking?LAP_ATTR(LAP_WHITE|LAP_BRIGHT,LAP_RED):shut?LAP_UI_DIM:ATTR(LAP_RED);
    const int cx=tx.x+tx.w/2,y=tx.y+tx.h/2-1;
    if(tx.h&1) {
        char one[24];
        snprintf(one,sizeof one,"TX  %s",under);
        lap_put_str(cx-(int)strlen(one)/2,y,one,ink);
    } else {
        lap_put_str(cx-1,y,"TX",talking?ink:ATTR(LAP_WHITE));
        lap_put_str(cx-len/2,y+1,under,ink);
    }
}
static void draw_bar(void) {
    if(!bar.h) return;
    char sql[8],tape[12];
    const unsigned tenths=tape_length()/(LAP_AUDIO_RATE/10);
    snprintf(sql,sizeof sql,st.sql?"%d":"OPEN",st.sql);
    snprintf(tape,sizeof tape,"%u.%u s",tenths/10,tenths%10);
    key_slot(bar,BAR,B_SCAN,"SCAN",scanning?"ON":"OFF",linked?LAP_WHITE:LAP_GREEN,pressed==90+B_SCAN || scanning);
    key_slot(bar,BAR,B_SQL,st.mode==FM?"SQL":"CALLS",st.mode==FM?sql:st.mine || st.mode==LONG?"MINE":"ALL",LAP_YELLOW,pressed==90+B_SQL);
    key_slot(bar,BAR,B_REPLAY,"REPLAY",replaying?"STOP":tenths?tape:"--",tenths?LAP_MAGENTA:LAP_WHITE,pressed==90+B_REPLAY || replaying);
    char loud[8];
    snprintf(loud,sizeof loud,"%d%%",(int)audio_level);
    if(page==MIX) key_slot(bar,BAR,B_LEVEL,"BACK",NULL,LAP_CYAN,false);
    else if(small) key_slot(bar,BAR,B_LEVEL,"PICTURE",NULL,LAP_CYAN,drawer==VIEW);
    else key_slot(bar,BAR,B_LEVEL,"VOL",audible?loud:"MUTED",LAP_CYAN,!audible);
}
static void draw_keys(uint32_t now) {
    (void)now;
    if(!tx.h) return;
    const bool sending=(ptt.mic && ptt.clip) || automatic.stage;
    draw_tx(ptt.mic && !ptt.clip);
    /* The speech key names what it will send. */
    if(tts.h) {
        char what[24];
        const int room=tts.w-3<22?tts.w-3:22;
        what[0]=0;
        if(sending) strcpy(what,"TAP TO STOP");
        else if(slot>=0) snprintf(what,sizeof what,"%.*s",room,book.slots[slot].name);
        else snprintf(what,sizeof what,"%.*s",room,say.text);
        /* A typed message shows its first sentence, or whole words. */
        char *dot=!sending && slot<0?strchr(what,'.'):NULL;
        if(dot && dot>what+3) *dot=0;
        else if(!sending && slot<0 && (int)strlen(say.text)>room && isalnum((unsigned char)say.text[room])) {char *cut=strrchr(what,' ');if(cut) *cut=0;}
        const char *title=sending?"STOP":wanted?"WAIT":tts.w>=10?"SEND TTS":"TTS";
        key_face(tts,title,tts.h>=4 && room>=8?what:NULL,listen_only?LAP_WHITE:LAP_YELLOW,sending);
        if(list_key.h) key_face(list_key,list_key.w>=10?"TTS LIST":"LIST",list_key.h>=4?inbox>=0?"INBOX":"[1]..[6]":NULL,LAP_YELLOW,page==MESSAGES || inbox>=0);
        if(back_key()) key_face(down_key,"BACK",NULL,LAP_CYAN,false);
        else {arrow_key(down_key,false);arrow_key(up_key,true);}
    }
    draw_bar();
    if(page==MESSAGES) draw_messages();
    else if(page==MIX) mix_panel();
    else draw_deck();
    sheet_keys();
}
