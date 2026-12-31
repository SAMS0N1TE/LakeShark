/* SPDX-License-Identifier: GPL-3.0-only
 * The front panel. From the top: the glass with lines A and B, one instrument
 * bay, TX alone and full width, the channel keys around SEND TTS and its list,
 * the deck with the mode dial, and four keys for listening. The settings
 * are on the sheet that a swipe up brings.
 * A setting has one place, the same in every mode. */
#include "paint.h"
enum { TUNE, HEAR, SEND, VIEW, DRAWERS, CLOSED=-1 };
static face_t glass,plot,tx,tts,list_key,down_key,up_key,deck,bar;
static bool small;                       /* a short screen shows the bay in the VIEW drawer only */
static int line_ys[2],line_hs[2],pressed,drawer;    /* drawer: a page of settings in the deck, or CLOSED */
static bool drawer_key(lap_key_t k,char ch);
static int picked;
static uint32_t press_at;
static void init_panel(void) { small=false;pressed=-1;drawer=CLOSED; }
static face_t cell(face_t f,int cols,int rows,int i) {
    int x,w;
    lap_ui_span(f.w,cols,i%cols,&x,&w);
    const int row=i/cols,y=row*f.h/rows;
    if(i%cols<cols-1 && w>6) {
        int next,unused;
        lap_ui_span(f.w,cols,i%cols+1,&next,&unused);
        if(next==x+w) w--;
    }
    return (face_t){f.x+x,f.y+y,w,(row+1)*f.h/rows-y};
}
static void layout(int w,int h) {
    glass=plot=tx=tts=list_key=down_key=up_key=deck=bar=(face_t){0};
    if(w<24 || h<16) {glass=(face_t){0,0,w,h};return;}
    /* Rows for: channel keys, deck, the keys for listening, the gap under TX, TX, and the bottom edge. */
    static const uint8_t sizes[][6]={{5,17,5,1,8,2},{4,15,4,2,6,0},{4,9,4,1,6,0},{4,8,4,1,5,0},{3,8,3,1,4,0},{3,4,3,0,3,0}};
    const bool split=w>=60 && w>=h*2;
    const int left=split?w/2:0,cw=w-left,least=split?0:h>=54?17:h>=40?9:h>=22?7:3;
    int k=0,need=0;
    for(;;k++) {
        need=0;
        for(int i=0;i<6;i++) need+=sizes[k][i];
        if(k==5 || need+least<=h) break;
    }
    const uint8_t *z=sizes[k];
    const int body=split?h:h-need;
    int y=split?0:body;
    const int extra=split?h-need:0;      /* beside the glass the deck takes the rest */
    const int side=cw/5<7?7:cw/5;
    tx=(face_t){left,y,cw,z[4]};y+=z[4]+z[3];
    down_key=(face_t){left,y,side,z[0]};
    {
        const int mid=cw-2*side-2,list=mid*2/5;
        tts=(face_t){left+side+1,y,mid-list-1,z[0]};
        list_key=(face_t){tts.x+tts.w+1,y,list,z[0]};
    }
    up_key=(face_t){left+cw-side,y,side,z[0]};
    y+=z[0];
    deck=(face_t){left,y,cw,z[1]+extra};y+=deck.h;
    const int inset=z[5]?2:0;
    bar=(face_t){left+inset,y,cw-2*inset,z[2]};
    const int gw=split?left-1:w;
    const int want=gw>=46 && body>=30?19:gw>=46 && body>=26?17:body>=20?12:body;
    small=body-want<8;
    if(!small) {
        glass=(face_t){0,0,gw,want};
        plot=(face_t){0,want,gw,body-want};
        return;
    }
    glass=(face_t){0,0,gw,body};
    if(drawer==CLOSED && page==KEYS) return;
    if(split) return;
    if(page==MESSAGES) {
        /* SEND TTS stays, with the way back beside it. */
        list_key.w=up_key.x+up_key.w-list_key.x;up_key=(face_t){0};
        deck.h+=bar.h;bar=(face_t){0};
        return;
    }
    /* On a short screen an open drawer needs the rows of the channel keys. */
    {
        deck.y-=down_key.h;deck.h+=down_key.h;
        down_key=tts=list_key=up_key=(face_t){0};
    }
    if(drawer==VIEW && page==KEYS) {
        const int keys=deck.h>=10?4:3;
        plot=(face_t){deck.x,deck.y,deck.w,deck.h-keys};
        deck=(face_t){deck.x,deck.y+deck.h-keys,deck.w,keys};
    }
}
static bool tx_ready(void) {
    return !editing && !say.dialog && !lap_ui_overlay() && !automatic.dialog && !automatic.stage;
}
static bool on_tx_key(const lap_touch_t *t) {
    int cw,ch;
    lap_cell_px(&cw,&ch);
    return cw>0 && ch>0 && t->x>=0 && t->y>=0 && t->x0>=0 && t->y0>=0 &&
           inside(tx,t->x0/cw,t->y0/ch) && inside(tx,t->x/cw,t->y/ch);
}
/* ---- what the keys do -------------------------------------------------- */
static uint32_t mix_at;                 /* when the sliders came up */
static uint32_t named_at;               /* when StarLight was chosen */
static void select_page(int i) {
    stop_preview();
    if(i==MIX) {mix_at=lap_millis();drawer=CLOSED;}
    page=i;notice=NULL;pressed=-1;
}
static void mute(void) {
    audible=!audible;
    if(!audible) silence();
    note(audible?"Speaker on":"Muted");
}
static void set_mode(int m) {
    if(m<0 || m>=MODES || ptt.mic) return;
    if(m==st.mode) {
        if(m==HD) {st.wave=!st.wave;route_main();station_changed();note(st.wave?"GFSK, 100 kbit/s":"FLRC, 260 kbit/s");}
        return;
    }
    auto_off();
    lap_held_put(&air,0,lap_millis());
    link_close();
    if(p25_started) reset_signal();
    st.mode=m;scanning=locked=false;
    if(m==LONG) named_at=lap_millis()|1;
    memset(&last_burst,0,sizeof last_burst);
    station_changed();
    route_main();
}
static bool tune_vfo(uint32_t hz) {
    const int i=onboard();
    if(hz<100000000 || hz>=1000000000 || (i>=0 && !main_usb() && (hz<hw[i].min_hz || hz>hw[i].max_hz))) return false;
    if(L.vfo[bank]!=hz) lap_held_clear(&history[PLANS+bank]);
    L.vfo[bank]=hz;
    retune(true);
    return true;
}
static void step_channel(int d) {
    if(L.vfo[bank]) {
        if(!tune_vfo(L.vfo[bank]+d*(int)steps[L.step[bank]].hz)) note("End of the band");
        return;
    }
    const int n=plans[L.plan[bank]].count;
    tune((L.ch[bank]-1+d+n)%n+1,true);
}
static void pick_plan(int i) {
    if(i<0 || i>=PLANS) return;
    lap_held_put(&air,0,lap_millis());
    L.plan[bank]=i;
    tune(1,true);
}
static void pick_sql(int i) { if(i>=0 && i<=9) {st.sql=i;station_changed();silence();} }
static void pick_tone(int i) { if(i>=0 && i<=STAR_CTCSS_TONES) {L.tone[bank]=i;station_changed();silence();} }
static void rx_filter(void) {
    if(p25_started) reset_signal();
    station_changed();
}
static void pick_cc(int i) { if(i>=0 && i<=15) {st.cc=i;rx_filter();} }
static void pick_group(double v) {
    if(v<1 || v>255) {note("Group 1 to 255");return;}
    st.group=(uint8_t)v;station_changed();
}
static void pick_id(double v) {
    if(v<1 || v>16777215) {note("ID 1 to 16777215");return;}
    st.id=(uint32_t)v;rx_filter();
}
static void pick_talkgroup(double v) {
    if(v<1 || v>(dmr?16777215:65535)) {note("Number out of range");return;}
    st.talkgroup=(uint32_t)v;rx_filter();
}
static const int8_t powers[]={-9,0,10,17,22};
static void pick_power(int i) {
    if(i<0 || i>=(int)sizeof powers) return;
    st.dbm=powers[i];station_changed();
    if(linked) route_main();
}
static void pick_step(int i) { if(i>=0 && i<STEPS) {L.step[bank]=i;station_changed();} }
static void pick_gain(int i) {
    watch_gain=i<=0?LAP_GAIN_AUTO:i*50;
    ears.tried=0;
}
static void pick_watch(int i) {
    if(i<0 || i>EAR_CATCH) return;
    if(i && !ears.present) {note("Plug in an RTL-SDR");return;}
    st.second=i;station_changed();ears.open=-1;ears.tried=0;ear_reset(&second);
    if(i==EAR_CATCH) {prefs.view=BAND;dirty=true;}
    note(!i?"Second receiver off":i==EAR_DUAL?"RTL plays the other line too":"RTL plays any channel that opens");
}
static void code_key(void) {
    char a[24],b[24];
    if(st.mode==FM) {
        if(!lap_picker_open("TONE / CTCSS",pick_tone)) return;
        lap_picker_add("OFF","Any tone");
        for(int i=1;i<=STAR_CTCSS_TONES;i++) {
            const int t=star_ctcss_dhz(i);
            snprintf(a,sizeof a,"%d.%d",t/10,t%10);
            snprintf(b,sizeof b,hint==i?"Heard now":"Code %02d",i);
            lap_picker_add(a,b);
        }
        lap_picker_select(hint?hint:L.tone[bank]);
    } else if(st.mode==P25) {
        snprintf(a,sizeof a,"%03X",st.nac);
        dialog_kind=ASK_NAC;
        say.dialog=lap_text_input("P25 NAC / 000 to FFF",a,3,0);
        if(say.dialog<=0) note("Keyboard busy");
    } else if(dmr) {
        if(!lap_picker_open("DMR COLOR CODE",pick_cc)) return;
        for(int i=0;i<16;i++) {snprintf(a,sizeof a,"CC %d",i);lap_picker_add(a,i==digi.nac && digi.sync?"Heard now":NULL);}
        lap_picker_select(st.cc);
    } else lap_numpad_open("Voice group","1 to 255",st.group,pick_group);
}
static void squelch_key(void) {
    if(st.mode==LONG) {note("LS-SL hears own group only");return;}
    if(st.mode!=FM) {
        st.mine=!st.mine;rx_filter();
        note(!st.mine?"Hears everyone":linked?"Hears own group only":"Hears own talkgroup only");
        return;
    }
    if(!lap_picker_open("SQUELCH",pick_sql)) return;
    lap_picker_add("OPEN","No squelch");
    for(int i=1;i<=9;i++) {char a[4];snprintf(a,sizeof a,"%d",i);lap_picker_add(a,i==1?"Weak signals":i==3?"Normal":i==9?"Strong only":NULL);}
    lap_picker_select(st.sql);
}
static void pick_channel(double v) {
    if(v<1 || v>plans[L.plan[bank]].count) {note("No such channel");return;}
    tune((int)v,true);
}
static void open_freq(void) {scanning=locked=invalid=false;editing=true;entry[0]=0;}
static void pick_delay(int i) { if(i>=0 && i<=8) {st.delay=i==(lr_board?5:0)?-1:i*100;station_changed();} }
static void pick_routine(int i) { arm_routine(i); }
static void pick_look(int i) {
    if(i==0) prefs.light=(prefs.light+1)%SHADES;
    else if(i==1) {prefs.audio=(prefs.audio+1)%3;invalidate_plot();}
    else if(i==2) {prefs.zoom=(prefs.zoom+1)%3;invalidate_plot();}
    else if(i==3) {prefs.span=(prefs.span+1)%4;revision++;}
    else return;
    if(prefs.light) prefs.tint=prefs.light;
    dirty=true;
}
static void pick_tool(int i) {
    switch(i) {
    case 0:message_tool(0);break;
    case 1:message_tool(1);break;
    case 2:message_tool(2);break;
    case 3:choose_slot(false);break;
    case 4:choose_slot(true);break;
    case 5:message_input(BLOCK_WORDS,custom_words);break;
    }
}
static void message_tools(void) {
    if(!lap_picker_open("MESSAGE TOOLS",pick_tool)) return;
    lap_picker_add("Radio check",NULL);
    lap_picker_add("Channel report",NULL);
    lap_picker_add("Inbox",inbox>=0?"Waiting":"Empty");
    lap_picker_add("Save to",NULL);
    lap_picker_add("Erase",NULL);
    lap_picker_add("Word filter",custom_words[0]?"On":"Off");
}
/* ---- the drawers ------------------------------------------------------- */
/* A_RF is the gain of the radio that plays. */
enum { A_CHAN, A_FREQ, A_PLAN, A_STEP, A_CODE, A_SCAN, A_KEY,
       A_VOL, A_SQL, A_CLEAN, A_SLOT, A_REPLAY, A_WATCH, A_MAIN, A_GAIN, A_ECHO, A_PAUSE, A_RF,
       A_POWER, A_MIC, A_TEXT, A_ID, A_TO, A_CALL, A_SPLIT, A_LOCK, A_ROUTINE, A_DELAY, A_PLACE,
       A_VIEWS, A_GLASS=A_VIEWS+VIEW_COUNT, A_SHOWS, A_ZOOM, A_TIME, A_MORE };
typedef struct { uint8_t id,hue; bool on,idle; const char *name; char value[14]; } item_t;
static item_t items[12];
static int item_n;
static item_t *put(int id,const char *name,int hue,const char *value) {
    item_t *t=items+item_n++;
    *t=(item_t){.id=id,.hue=hue,.name=name};
    if(value) snprintf(t->value,sizeof t->value,"%s",value);
    return t;
}
static const lap_radio_info_t *gain_radio(void);
static void fill_drawer(int which) {
    static const char *const view_names[]={"FFT","WAVE","CALL","BAND"};
    const bool fm=st.mode==FM;
    char a[16];
    item_n=0;
    switch(which) {
    case TUNE:
        if(L.vfo[bank]) strcpy(a,"VFO"); else snprintf(a,sizeof a,"%02d",L.ch[bank]);
        put(A_CHAN,"CHAN",LAP_CYAN,a);
        snprintf(a,sizeof a,"%u.%05u",(unsigned)(rx_hz()/1000000),(unsigned)(rx_hz()%1000000/10));
        put(A_FREQ,"FREQ",LAP_CYAN,a);
        put(A_PLAN,"PLAN",LAP_CYAN,plans[L.plan[bank]].name);
        put(A_STEP,"STEP",LAP_YELLOW,steps[L.step[bank]].label);
        if(fm) {const int t=L.tone[bank]?star_ctcss_dhz(L.tone[bank]):0;snprintf(a,sizeof a,t?"%d.%d Hz":"OFF",t/10,t%10);}
        else snprintf(a,sizeof a,st.mode==P25?"%03X":"%d",st.mode==P25?st.nac:dmr?st.cc:st.group);
        put(A_CODE,fm?"TONE":st.mode==P25?"NAC":dmr?"COLOR":"GROUP",LAP_YELLOW,a);
        if(linked) {secret_name(a,sizeof a);put(A_KEY,"KEY",LAP_GREEN,a)->on=keyed || secret.making;}
        else put(A_SCAN,"SCAN",LAP_GREEN,scanning?"ON":"OFF")->on=scanning;
        break;
    case HEAR: {
        snprintf(a,sizeof a,"%d%%",(int)audio_level);put(A_VOL,"VOL",LAP_GREEN,a);
        if(fm) {snprintf(a,sizeof a,st.sql?"%d":"OPEN",st.sql);put(A_SQL,"SQL",LAP_YELLOW,a);}
        else put(A_SQL,"CALLS",LAP_YELLOW,st.mine || st.mode==LONG?"MINE":"ALL");
        if(fm) put(A_CLEAN,"CLEAN",LAP_YELLOW,st.nr?"ON":"OFF")->on=st.nr;
        if(dmr) put(A_SLOT,"SLOT",LAP_YELLOW,st.slot==1?"1":st.slot==2?"2":"BOTH");
        if(!main_usb()) {
            const bool manual=gain_radio() && radio.st.gain_tenths_db!=LAP_GAIN_AUTO;
            snprintf(a,sizeof a,"%d dB",radio.st.gain_tenths_db/10);
            put(A_RF,"RF GAIN",LAP_CYAN,manual?a:"AUTO")->idle=!gain_radio();
        }
        const unsigned tenths=tape_length()/(LAP_AUDIO_RATE/10);
        snprintf(a,sizeof a,"%u.%us",tenths/10,tenths%10);
        item_t *t=put(A_REPLAY,"REPLAY",LAP_MAGENTA,tenths?a:"--");t->on=replaying;t->idle=!tenths;
        put(A_PAUSE,"RX",LAP_CYAN,radio.on?"RUNNING":"PAUSED")->on=!radio.on;
        t=put(A_WATCH,"WATCH",LAP_MAGENTA,!ears.present?"NO RTL":st.second==EAR_DUAL?"DUAL":st.second==EAR_CATCH?"CATCH":"OFF");
        t->on=st.second && ears.h>0;t->idle=!ears.present;
        if(!ears.present) break;
        if(!linked && !listen_only) put(A_MAIN,"RADIO",LAP_MAGENTA,st.usb?"RTL":"ONBOARD");
        snprintf(a,sizeof a,"%d dB",watch_gain/10);put(A_GAIN,"GAIN",LAP_MAGENTA,watch_gain==LAP_GAIN_AUTO?"RTL AUTO":a);
        put(A_ECHO,"RTL TX",LAP_MAGENTA,st.hear?"PLAYS":"SILENT");
        break;
    }
    case SEND:
        snprintf(a,sizeof a,"%d dBm",st.dbm);put(A_POWER,"POWER",LAP_RED,a);
        snprintf(a,sizeof a,"%d%%",(int)mic_level);put(A_MIC,"MIC",LAP_YELLOW,a);
        put(A_TEXT,"TEXT",LAP_YELLOW,inbox>=0?"INBOX":NULL)->on=inbox>=0;
        if(!fm) {snprintf(a,sizeof a,"%u",(unsigned)st.id);put(A_ID,"MY ID",LAP_CYAN,a);}
        if(digital) {snprintf(a,sizeof a,"%u",(unsigned)st.talkgroup);put(A_TO,"TO",LAP_CYAN,a);}
        if(dmr) {
            put(A_CALL,"CALL",LAP_CYAN,st.individual?"PRIVATE":"GROUP");
            snprintf(a,sizeof a,"%d us",tx_delay());put(A_DELAY,"TIMING",LAP_CYAN,a);
        }
        if(!linked) put(A_SPLIT,"SPLIT",LAP_CYAN,st.split?"OTHER LINE":"OFF")->on=st.split;
        if(st.mode==LONG) put(A_PLACE,"LOCATION",LAP_MAGENTA,st.place==PLACE_ON?"SENT":"OFF")->on=st.place==PLACE_ON;
        put(A_LOCK,"LOCK",LAP_RED,tx_lock || listen_only?"ON":"OFF")->on=tx_lock || listen_only;
        if(fm) put(A_ROUTINE,"AUTO",LAP_MAGENTA,automatic.armed?"ARMED":"OFF")->on=automatic.armed;
        break;
    case VIEW:
        for(int i=0;i<VIEW_COUNT;i++) put(A_VIEWS+i,i==FALL && st.mode==LONG?"HOPS":view_names[i],LAP_GREEN,NULL)->on=prefs.view==i;
        if(small) {put(A_MORE,"MORE",LAP_CYAN,NULL);break;}
        put(A_GLASS,"GLASS",LAP_CYAN,shades[prefs.light]);
        put(A_SHOWS,"SHOWS",LAP_YELLOW,prefs.audio==SHOW_AUDIO?"AUDIO":prefs.audio==SHOW_RTL?"RTL 1 MHz":st.mode==LONG?"HOPS":"CHANNEL");
        snprintf(a,sizeof a,"%dx",1<<prefs.zoom);put(A_ZOOM,"ZOOM",LAP_YELLOW,a);
        snprintf(a,sizeof a,"%u ms",scope_samples()/16);put(A_TIME,"TIME",LAP_YELLOW,a);
        break;
    }
}
static void act(int id) {
    char a[24];
    notice=NULL;
    switch(id) {
    case A_CHAN:
        snprintf(a,sizeof a,"1 to %d",plans[L.plan[bank]].count);
        lap_numpad_open("Channel",a,L.ch[bank],pick_channel);break;
    case A_FREQ:open_freq();break;
    case A_PLAN:
        if(!lap_picker_open("CHANNEL PLAN",pick_plan)) return;
        for(int i=0;i<PLANS;i++) {snprintf(a,sizeof a,"%d channels",plans[i].count);lap_picker_add(plans[i].name,a);}
        lap_picker_select(L.plan[bank]);break;
    case A_STEP:
        if(!lap_picker_open("STEP / kHz",pick_step)) return;
        for(int k=0;k<STEPS;k++) lap_picker_add(steps[k].label,NULL);
        lap_picker_select(L.step[bank]);break;
    case A_CODE:code_key();break;
    case A_KEY:
        dialog_kind=ASK_KEY;
        say.dialog=lap_text_input("Secret words, same on every radio / empty: off","",WORDS_MOST,LAP_TEXT_LOWER);
        if(say.dialog<=0) note("Keyboard busy");
        break;
    case A_SCAN:
        if(linked) {note("Scan works in FM, P25 and DMR");break;}
        if(L.vfo[bank] && !scanning) L.vfo[bank]=0;
        scanning=!scanning;locked=false;dwell=quiet=0;
        if(scanning) tune(L.ch[bank]%plans[L.plan[bank]].count+1,false);
        break;
    case A_SQL:squelch_key();break;
    case A_CLEAN:st.nr=!st.nr;station_changed();break;
    case A_SLOT:st.slot=(st.slot+1)%3;rx_filter();break;
    case A_REPLAY:if(!replay()) note("No call yet");break;
    case A_WATCH:pick_watch((st.second+1)%3);break;
    case A_MAIN:watch_close();st.usb=!st.usb;station_changed();route_main();break;
    case A_GAIN:
        if(!lap_picker_open("RTL GAIN",pick_gain)) return;
        lap_picker_add("AUTO",NULL);
        for(int k=1;k<=9;k++) {snprintf(a,sizeof a,"%d dB",k*5);lap_picker_add(a,NULL);}
        lap_picker_select(watch_gain==LAP_GAIN_AUTO?0:watch_gain/50);break;
    case A_ECHO:st.hear=!st.hear;station_changed();break;
    case A_PAUSE:radio.on=!radio.on;fault=0;route_main();break;
    case A_POWER:
        if(!lap_picker_open("TRANSMIT POWER",pick_power)) return;
        for(int i=0;i<(int)(sizeof powers);i++) {
            snprintf(a,sizeof a,"%d dBm",powers[i]);
            lap_picker_add(a,(const char *[]){"0.1 mW","1 mW","10 mW","50 mW","160 mW"}[i]);
            if(powers[i]==st.dbm) lap_picker_select(i);
        }
        break;
    case A_VOL:case A_MIC:case A_RF:select_page(MIX);break;
    case A_TEXT:select_page(MESSAGES);break;
    case A_ID:lap_numpad_open("Radio ID","1 to 16777215",st.id,pick_id);break;
    case A_TO:lap_numpad_open(dmr && st.individual?"Call ID":"Talkgroup",dmr?"1 to 16777215":"1 to 65535",st.talkgroup,pick_talkgroup);break;
    case A_CALL:st.individual=!st.individual;station_changed();break;
    case A_SPLIT:st.split=!st.split;station_changed();break;
    case A_PLACE:
        st.place=st.place==PLACE_ON?0:PLACE_ON;station_changed();
        note(st.place?"Calls carry your location":"Location stays private");break;
    case A_LOCK:tx_lock=!tx_lock;break;
    case A_ROUTINE:
        if(automatic.armed) {abort_auto("Routine off");break;}
        if(!lap_picker_open("ROUTINE MAY SEND",pick_routine)) return;
        lap_picker_add("Radio report","Made when it is asked for");
        for(int k=0;k<SLOTS;k++) {snprintf(a,sizeof a,"P%d %s",k+1,book.slots[k].name[0]?book.slots[k].name:"EMPTY");lap_picker_add(a,NULL);}
        break;
    case A_DELAY:
        if(!lap_picker_open("DMR TX TIMING",pick_delay)) return;
        for(int k=0;k<=8;k++) {snprintf(a,sizeof a,"%d us",k*100);lap_picker_add(a,k==(lr_board?5:0)?"Normal":NULL);}
        lap_picker_select(tx_delay()/100);break;
    case A_MORE:
        if(!lap_picker_open("DISPLAY",pick_look)) return;
        lap_picker_add("Glass",shades[prefs.light]);
        lap_picker_add("FFT shows",prefs.audio==SHOW_AUDIO?"Audio":prefs.audio==SHOW_RTL?"RTL, 1 MHz":st.mode==LONG?"The hops":"The channel");
        snprintf(a,sizeof a,"%dx",1<<prefs.zoom);lap_picker_add("FFT zoom",a);
        snprintf(a,sizeof a,"%u ms",scope_samples()/16);lap_picker_add("Wave time",a);
        break;
    default:
        if(id>=A_GLASS && id<=A_TIME) pick_look(id-A_GLASS);
        else if(id>=A_VIEWS && id<A_GLASS) {prefs.view=id-A_VIEWS;dirty=true;revision++;invalidate_plot();}
    }
}
static void open_drawer(int i) {
    const bool same=drawer==i && page==KEYS;
    select_page(KEYS);
    drawer=same?CLOSED:i;picked=0;
}
/* The seven modes. FLRC and GFSK are one packet mode with two waveforms. */
static int mode_at(void) { return st.mode>=LORA?st.mode+1:st.mode==HD?3+st.wave:st.mode; }
static void go_mode(int i) {
    if(i<0 || i>=DIAL_FACES || i==mode_at()) return;
    if(i==3 || i==4) {
        const uint8_t wave=i-3;
        if(st.mode==HD) set_mode(HD);
        else {st.wave=wave;set_mode(HD);}
    } else set_mode(i>=5?i-1:i);
}
/* The deck: columns and rows for so many keys. */
/* The row a key is in, how many share it and its place there. */
typedef struct { face_t row; int count,at; } place_t;
static face_t place_box(place_t p) {
    int x,w;
    lap_ui_span(p.row.w,p.count,p.at,&x,&w);
    return (face_t){p.row.x+x,p.row.y,w,p.row.h};
}
static place_t deck_place(int n,int i) {
    if((drawer==VIEW && small && page==KEYS) || deck.h<6) return (place_t){deck,n,i};
    /* Every row is filled: five keys make a row of three and one of two. */
    const int rows=(n+2)/3;
    for(int j=0,first=0;j<rows;j++) {
        const int k=n/rows+(j<n%rows);
        if(i<first+k) {
            const int y=j*deck.h/rows;
            return (place_t){{deck.x,deck.y+y,deck.w,(j+1)*deck.h/rows-y},k,i-first};
        }
        first+=k;
    }
    return (place_t){{0},1,0};
}
static face_t deck_key(int n,int i) { return place_box(deck_place(n,i)); }
static void deck_press(int i) {
    pressed=i;press_at=lap_millis();
    if(drawer==CLOSED) {go_mode(i);return;}
    fill_drawer(drawer);
    if(i<item_n) {picked=i+1;act(items[i].id);}
}
/* ---- four keys for listening, under the dial ---------------------------- */
enum { B_SCAN, B_SQL, B_REPLAY, B_LEVEL, BAR };
static void bar_press(int i) {
    pressed=90+i;press_at=lap_millis();
    switch(i) {
    case B_SCAN:act(A_SCAN);break;
    case B_SQL:if(st.mode==FM) pick_sql((st.sql+1)%10); else act(A_SQL);break;
    case B_REPLAY:act(A_REPLAY);break;
    case B_LEVEL:                       /* the sliders; a short screen has no room for the picture and gets that */
        if(page==MIX) select_page(KEYS);
        else if(small) open_drawer(VIEW);
        else select_page(MIX);
        break;
    }
}
/* ---- keys and touch ---------------------------------------------------- */
static uint32_t pad_hz(void) {
    const size_t n=strlen(entry);
    if(n<3 || n==4 || (n>3 && entry[3]!='.')) return 0;
    uint32_t hz=0,place=100000000;
    for(size_t i=0;i<n;i++) {
        if(i==3) continue;
        if(entry[i]<'0' || entry[i]>'9') return 0;
        hz+=(entry[i]-'0')*place;
        place/=10;
    }
    return hz>=100000000 && hz%250==0 ? hz : 0;
}
static bool pad_key(char c) {
    const size_t n=strlen(entry);
    invalid=false;
    if(c=='x') editing=false;
    else if(c=='c') entry[0]=0;
    else if(c=='d') { if(n) entry[n-1]=0; }
    else if(c=='t') {
        const uint32_t hz=pad_hz();
        for(int p=0;p<PLANS && hz;p++) for(int i=1;i<=plans[p].count;i++) if(hz==plan_hz(p,i)) {
            editing=false;L.plan[bank]=p;tune(i,true);return true;
        }
        if(hz && tune_vfo(hz)) editing=false;
        else invalid=true;
    } else if(c>='0' && c<='9') {
        size_t k=n;
        if(k==3) entry[k++]='.';
        if(k+1<sizeof entry) {entry[k]=c;entry[k+1]=0;}
    } else if(c=='.' && n==3) {entry[3]='.';entry[4]=0;}
    return true;
}
static bool menu_blocked(void) {
    return editing || say.dialog>0 || ptt.mic || automatic.dialog>0 || automatic.stage || lap_ui_overlay();
}
static void select_view(int i) {
    prefs.view=(i+VIEW_COUNT)%VIEW_COUNT;dirty=true;revision++;invalidate_plot();
}
static bool swipe_blocked;
static bool swipe_panel(void) {
    const int sw=lap_swipe();
    bool blocked=menu_blocked();
    lap_touch_t t;
    const bool have=lap_touch(&t);
    if(have && t.down) {swipe_blocked|=blocked;return sw!=LAP_SWIPE_NONE;}
    blocked|=swipe_blocked;swipe_blocked=false;
    if(sw==LAP_SWIPE_NONE) return false;
    if(blocked || !have || t.x0<0 || t.y0<0) return true;
    int cw,ch;
    lap_cell_px(&cw,&ch);
    if(cw<=0 || ch<=0) return true;
    const int x=t.x0/cw,y=t.y0/ch;
    if((sw==LAP_SWIPE_LEFT || sw==LAP_SWIPE_RIGHT) && inside(plot,x,y) && page!=MESSAGES)
        select_view(prefs.view+(sw==LAP_SWIPE_LEFT?1:-1));
    return true;
}
/* What a tap on a message does: it is sent, or the tool that was chosen gets it. */
enum { DO_SEND, DO_EDIT, DO_PLAY };
static int tap_does;
static bool play_next;
static void message_tap(int i) {
    const bool empty=i<0 || i>=SLOTS || !book.slots[i].name[0];
    const int what=tap_does;
    tap_does=DO_SEND;
    recall(i);
    if(empty) return;
    if(what==DO_EDIT) message_key(1);
    else if(what==DO_PLAY) play_next=true;
    else send_tap();
}
static void message_top(int i) {
    /* A message that was only typed is the one these mean. */
    const bool typed=slot<0 && say.text[0];
    if(i==0) {tap_does=DO_SEND;message_key(0);}
    else if(i==3) message_tools();
    else if(i==2 && previewing) stop_preview();
    else if(typed) message_key(i);
    else {const int want=i==1?DO_EDIT:DO_PLAY;tap_does=tap_does==want?DO_SEND:want;}
}
static bool key(lap_key_t k,char ch) {
    if(interrupt_auto()) return true;
    if(ptt.mic) {
        if(ptt.clip) ptt_end("Stopped",true);
        return true;
    }
    if(editing) return pad_key(k==LAP_KEY_BACK?'x':k==LAP_KEY_BACKSPACE?'d':k==LAP_KEY_ENTER?'t':k==LAP_KEY_CHAR?ch:0);
    if(page==MESSAGES) {
        if(k==LAP_KEY_BACK) {select_page(KEYS);return true;}
        if(k==LAP_KEY_ENTER) {send_tap();return true;}
        if(k==LAP_KEY_CHAR && ch>='1' && ch<='6') {message_tap(ch-'1');return true;}
        if(k==LAP_KEY_CHAR && ch>32 && ch<127) {
            char initial[2]={ch,0};
            message_input(NEW_TEXT,initial);
            return true;
        }
    }
    if(page==KEYS && drawer!=CLOSED && drawer_key(k,ch)) return true;
    switch(k) {
    case LAP_KEY_LEFT:case LAP_KEY_DOWN:step_channel(-1);return true;
    case LAP_KEY_RIGHT:case LAP_KEY_UP:step_channel(1);return true;
    case LAP_KEY_TAB:select_line(1-bank);return true;
    case LAP_KEY_BACK:case LAP_KEY_BACKSPACE:
        if(page!=KEYS) {select_page(KEYS);return true;}
        if(drawer!=CLOSED) {drawer=CLOSED;return true;}
        if(scanning) {scanning=locked=false;return true;}
        return false;
    case LAP_KEY_CHAR:
        /* Numbers press the keys of the deck, letters open the menu. */
        if(ch>='1' && ch<='9') {if(page==KEYS) deck_press(ch-'1');return true;}
        if(ch=='t') {send_tap();return true;}
        if(ch=='l') {select_page(page==MESSAGES?KEYS:MESSAGES);return true;}
        if(ch=='m') {go_mode((mode_at()+1)%DIAL_FACES);return true;}
        if(ch=='c' || ch=='o') {open_drawer(TUNE);return true;}
        if(ch=='h') {open_drawer(HEAR);return true;}
        if(ch=='s') {open_drawer(SEND);return true;}
        if(ch=='v') {open_drawer(VIEW);return true;}
        if(ch=='f') {open_freq();return true;}
        if(ch=='w') {act(A_WATCH);return true;}
        if(ch=='r') {act(A_REPLAY);return true;}
        if(ch=='q') {mute();return true;}
        break;
    default:break;
    }
    return false;
}
static int band_hit(int x);
#include "mix.h"
#include "menu.h"
#include "dial.h"
/* On a short screen the message page puts BACK in the place of the arrow. */
static bool back_key(void) { return page==MESSAGES && !bar.h; }
/* Messages: four tools above the six presets. */
static place_t message_place(int i) {
    const int top=deck.h/3,rest=deck.h-top;
    if(i<4) return (place_t){{deck.x,deck.y,deck.w,top},4,i};
    const int r=(i-4)/3,y=r*rest/2;
    return (place_t){{deck.x,deck.y+top+y,deck.w,(r+1)*rest/2-y},3,(i-4)%3};
}
static face_t message_cell(int i) { return place_box(message_place(i)); }
static bool touch(int x,int y) {
    if(sheet_touch(x,y)) return true;
    const bool swiped=swipe_panel();
    if(interrupt_auto()) return true;
    if(ptt.mic) {
        if(ptt.clip && !swiped && (inside(tts,x,y) || inside(tx,x,y))) ptt_end("Stopped",true);
        return true;
    }
    if(swiped || lap_ui_overlay()) return true;
    if(editing) {const char c=lap_ui_freq_hit(x,y);if(c) pad_key(c);return true;}
    if(inside(tts,x,y)) {send_tap();return true;}
    if(inside(list_key,x,y)) {select_page(page==MESSAGES?KEYS:MESSAGES);tap_does=DO_SEND;return true;}
    if(inside(tx,x,y)) {
        if(!ptt.release || lap_millis()-ptt.release>400) note(listen_only?"This board only listens":tx_lock?"TX is locked":"Hold TX to talk");
        return true;
    }
    if(inside(down_key,x,y) || inside(up_key,x,y)) {
        const bool up=inside(up_key,x,y);
        if(!up && back_key()) {select_page(KEYS);return true;}
        pressed=up?-3:-2;press_at=lap_millis();
        step_channel(up?1:-1);return true;
    }
    if(inside(bar,x,y)) {
        for(int i=0;i<BAR;i++) if(inside(cell(bar,BAR,1,i),x,y)) bar_press(i);
        return true;
    }
    if(inside(plot,x,y)) {
        if(page==MESSAGES) {
            if(inbox>=0) message_tool(2);
            else message_key(say.text[0]?1:0);
        } else if(prefs.view==BAND) {
            const int i=band_hit(x);
            if(i>=0) {
                if(linked) note("Channels of the FM lines");
                else if(E.vfo[E.sel]) tune_vfo(band_hz(i));
                else tune(i+1,true);
            }
        }
        return true;
    }
    if(inside(deck,x,y)) {
        if(page==MIX) {mix_set(x,y,true);return true;}
        if(page==MESSAGES) {
            for(int i=0;i<4+SLOTS;i++) if(inside(message_cell(i),x,y)) {
                pressed=20+i;press_at=lap_millis();
                if(i<4) message_top(i); else message_tap(i-4);
            }
            return true;
        }
        if(dial_shown()) {
            lap_touch_t t;
            if(!dial.moved && !(lap_touch(&t) && dial_moving(&t))) go_mode(dial_hit(x));
            return true;
        }
        if(drawer!=CLOSED) fill_drawer(drawer);
        const int n=drawer==CLOSED?DIAL_FACES:item_n;
        for(int i=0;i<n;i++) if(inside(deck_key(n,i),x,y)) {deck_press(i);return true;}
        return true;
    }
    for(int which=0;which<2;which++) if(inside(glass,x,y) && y>=line_ys[which] && y<line_ys[which]+line_hs[which]) {
        if(which==bank) open_freq();
        else select_line(which);
        return true;
    }
    return false;
}
#include "glass.h"
#include "keys.h"
static void draw(void) {
    uint32_t now=lap_millis();
    const int w=lap_cols(),h=lap_rows();
    layout(w,h);
    swipe_panel();
    poll_book();
    if(!ptt.mic) {poll_rules();say_poll();}
    if(play_next && say.length>0) {play_next=false;message_key(2);}
    dial_step();
    mix_drag();
    watch_step(now);
    ptt_step(now);
    if(!ptt.mic) {clip_tick();pump();}
    replay_tick();
    speaker_flush();
    now=lap_millis();
    if(notice && now-notice_at>2200) notice=NULL;
    if(pressed!=-1 && now-press_at>=150) pressed=-1;
    lap_clear(LAP_UI_TEXT);
    if(editing) {lap_ui_freq_pad(0,0,w,h,entry,invalid);return;}
    if(book_job<0 && station_job<0) display_flush();
    if(book_job<0 && save_job<0 && secret.job<0) station_flush(now,ptt.mic!=0);
    secret_step(ptt.mic || station_job>=0 || book_job>=0 || save_job>=0);
    if(page!=MESSAGES && plot.h && !hops_on()) waterfall();
    draw_glass(now);
    if(plot.h) draw_bay(now);
    draw_keys(now);
}
