/* SPDX-License-Identifier: GPL-3.0-only
 * Dual memory display. Reuse the FM pad, SDK picker, layout spans and bargraph. */
enum { SCAN, SOUND, MATCH, TONE, SQL, PAUSE };
static bool recent(int ch, uint32_t now) {
    return lap_held_at(&history[frs[bank]],ch-1,now-30000,now+1);
}
static void set_tone(int i) {
    if (i<0 || i>STAR_CTCSS_TONES) return;
    silence(); code=i; scanning=false; locked=false;
}
static void set_sql(int i) {
    if (i<0 || i>9) return;
    silence(); level=i;
}
static void choose(bool tones) {
    if (!lap_picker_open(tones?"CTCSS":"SQUELCH",tones?set_tone:set_sql)) return;
    lap_picker_add(tones?"OFF":"OPEN",tones?"Any tone":"Open squelch");
    for(int i=1;i<=(tones?STAR_CTCSS_TONES:9);i++) {
        char label[12], value[20];
        snprintf(label,sizeof label,"%02d",i);
        int t=star_ctcss_dhz(i);
        snprintf(value,sizeof value,"%d.%d Hz",t/10,t%10);
        lap_picker_add(label,tones ? value : i==1?"Weak signals":i==9?"Strong only":"");
    }
    lap_picker_select(tones?code:level);
}
static bool can_match(void) {
    return radio.on && seen && hint && hint!=code && lap_millis()-hint_at<=3000;
}
static bool action(int which) {
    if(digital && which!=SOUND && which!=PAUSE)return false;
    switch(which) {
    case SCAN:
        if (!radio.on) return false;
        scanning=!scanning; locked=false; dwell=quiet=0;
        if (scanning) tune(channel%channels()+1,false);
        break;
    case SOUND:
        audible=!audible;
        if (!audible) silence();
        break;
    case MATCH:
        if (!can_match()) return false;
        set_tone(hint); break;
    case TONE: choose(true); break;
    case SQL: choose(false); break;
    case PAUSE:
        scanning=false; fault=0;
        if (radio.on) { close_rx(); status="Paused"; }
        else { lap_listen_on(&radio); last_data=lap_millis(); status="Tuning"; }
        break;
    default: return false;
    }
    return true;
}
static void frequency(char *buf,size_t n,int ch,bool us) {
    unsigned hz=us?lap_frs_hz(ch):star_channel_hz(ch);
    snprintf(buf,n,"%u.%05u",hz/1000000,(hz%1000000)/10);
}
/* The pad displays three MHz digits and up to five fractional digits.
   Parse in Hz so a short entry and its zero-padded form tune identically. */
static uint32_t pad_hz(void) {
    size_t n=strlen(entry);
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
static bool tune_vfo(uint32_t hz) {
    if(hz<100000000 || hz>=1000000000) return false;
    static lap_radio_info_t hw[LAP_RADIOS_MAX];
    int count=lap_radio_list(hw,LAP_RADIOS_MAX);
    uint32_t center=hz+(rtl?OFFSET:0);
    for(int i=0;i<count;i++) {
        const lap_radio_info_t *r=&hw[i];
        if(!r->present || center<r->min_hz || center>r->max_hz) continue;
        if(rtl ? r->kind!=LAP_RADIO_KIND_RTL :
           (r->kind!=LAP_RADIO_KIND_SX1262 && r->kind!=LAP_RADIO_KIND_LR2021)) continue;
        lap_held_put(&air,0,lap_millis());
        if(vfo[bank]!=hz) lap_held_clear(&history[2+bank]);
        vfo[bank]=hz;
        retune(channel,true);
        return true;
    }
    return false;
}
static bool pad_key(char c) {
    size_t n=strlen(entry);
    invalid=false;
    if (c=='x') editing=false;
    else if (c=='c') entry[0]=0;
    else if (c=='d') { if (n) entry[n-1]=0; }
    else if (c=='t') {
        uint32_t hz=pad_hz();
        for(int us=0;us<=1;us++) for(int i=1;i<=(us?22:16);i++) {
            if(hz==(us?lap_frs_hz(i):star_channel_hz(i))) {
                lap_held_put(&air,0,lap_millis());
                frs[bank]=us;
                editing=false; tune(i,true); return true;
            }
        }
        if(tune_vfo(hz)) editing=false;
        else invalid=true;
    } else if (c>='0' && c<='9') {
        if(n==3) entry[n++]='.';
        if(n+1<sizeof entry) { entry[n]=c; entry[n+1]=0; }
    } else if (c=='.' && n==3) { entry[3]='.';entry[4]=0; }
    return true;
}
static void edit(void) {
    scanning=locked=invalid=false;
    first=-1;
    editing=true;
    entry[0]=0;
}
/* The front panel has one column of glass and one keypad. Landscape
   places them beside one another. Paint and hit test the same rectangles. */
typedef struct { int x,y,w,h; } face_t;
enum { MENU=0, UP, DOWN, EXIT, ONE, STAR=13, ZERO, HASH, TX, COUNT };
static face_t faces[COUNT];
static int glass_w;
static face_t strip,views,plot;
static bool auto_page;
static bool swipe_blocked;
static const int primary_pages[]={DIGITS,VOICE,MESSAGES};
static int primary_tab(void) {
    for(int i=0;i<3;i++) if(primary_pages[i]==page) return i;
    return -1;
}
static face_t tab_span(face_t f,int count,int i) {
    int x,w;
    lap_ui_span(f.w,count,i,&x,&w);
    return (face_t){f.x+x,f.y,w,f.h};
}
static int body;
static void layout(int w,int h) {
    memset(faces,0,sizeof faces);
    strip=views=plot=(face_t){0};
    glass_w=w;body=h;
    if(w<24 || h<10) return;
    bool split=w>=60 && w>=h*2;
    if(split) glass_w=w/2;
    int txh=h>=51 || (split && h>=26)?9:h>=34?5:h>=18?3:1;
    if(page==MESSAGES && h>=23 && txh<4) txh=4;
    int tabs=h>=34 || (split && h>=24)?4:0;
    int kh=split?h-txh-tabs:page==VOICE?4:h>=54?20:h>=38?15:h>=23?15:h>=17?10:8;
    int x0=split?glass_w:0;
    int y0=h-kh;
    strip=(face_t){x0,y0-tabs,w-x0,tabs};
    int ty=split?0:strip.y-txh, tw=split?w-x0:w;
    int ptt=page!=MESSAGES && txh>=9 && tw>=40?tw*2/5:tw;
    faces[TX]=(face_t){x0,ty,ptt,txh};
    if(ptt<tw) views=(face_t){x0+ptt+1,ty+txh-4,tw-ptt-1,4};
    body=split?h:ty;
    if(body>=25 && glass_w>=35) {
        int top=glass_w>=46?19:12;
        plot=(face_t){0,top,glass_w,body-top};
        body=top;
    }
    int nav=page==VOICE?(kh<4?kh:4):kh/5;
    for(int row=0;row<(page==VOICE?1:5);row++) {
        int n=row?3:4;
        int y=row?nav+(row-1)*(kh-nav)/4:0;
        int end=nav+row*(kh-nav)/4;
        for(int col=0;col<n;col++) {
            int x,ww;
            lap_ui_span(w-x0-2,n,col,&x,&ww);
            if(col<n-1 && ww>5) {
                int next,unused;
                lap_ui_span(w-x0-2,n,col+1,&next,&unused);
                if(next==x+ww) --ww;
            }
            faces[row?ONE+(row-1)*3+col:col]=(face_t){x0+1+x,y0+y,ww,end-y};
        }
    }
}
/* Settings share the keypad's vertical rhythm and hit rectangles.
   The middle row has two toggles, the others have end arrows. */
static face_t panel_face(int i) {
    face_t f=faces[i];
    if(page==MESSAGES && !auto_page && (i==HASH || i==ONE+9 || i==ONE+10)) return (face_t){0};
    if(page==MESSAGES && i!=TX && strip.h) {
        int row,col,count;
        if(i>=ONE+3 && i<=ONE+8) {
            row=1+(i-ONE-3)/2; col=(i-ONE-3)%2;count=2;
        } else if(i==ONE || i==ONE+1 || i==ONE+2 || i==HASH) {
            row=0;col=i==HASH?3:i-ONE;count=3;
            if(auto_page) {if(col>=2)return (face_t){0};count=2;}
        } else {
            row=4;count=4;
            if(i==ONE+9) col=0;
            else if(i==ONE+10) col=1;
            else if(i==MENU) col=2;
            else if(i==EXIT) col=3;
            else return (face_t){0};
            if(auto_page) {
                if(col==1 || col==2) return (face_t){0};
                count=2;col=col?1:0;
            } else { count=2; col-=2; }
        }
        face_t line=faces[row?ONE+3*(row-1):MENU];
        int start=strip.x+1+col*(strip.w-1)/count;
        int end=strip.x+(col+1)*(strip.w-1)/count;
        return (face_t){start,line.y,end-start,line.h};
    }
    if(page!=DISPLAY || i<ONE || i>HASH) return f;
    int slot=(i-ONE)%3;
    int left=faces[ONE].x,w=faces[ONE+2].x+faces[ONE+2].w-left;
    if(i>=ONE+3 && i<=ONE+5) {
        if(slot==1) return (face_t){0};
        f.x=left+(slot?w/2:0);
        f.w=slot?w-w/2:w/2-1;
    } else {
        int end=w/5;
        f.x=left+(slot==0?0:slot==1?end:w-end);
        f.w=slot==1?w-2*end-1:end-1;
    }
    return f;
}
static bool inside(face_t f,int x,int y) {
    return x>=f.x && x<f.x+f.w && y>=f.y && y<f.y+f.h;
}
static void note(const char *msg) {
    notice=msg; notice_at=lap_millis();
}
static void select_page(int i);
static void menu(void);
static face_t tx_face(void);
#include "ptt.h"
static face_t mic_face(void) {
    if(page!=MESSAGES || dmr) return (face_t){0};
    face_t f=faces[TX];
    int w=f.w*2/5;
    return (face_t){f.x+f.w-w,f.y,w,f.h};
}
static face_t tx_face(void) {
    face_t f=faces[TX], mic=mic_face();
    if(mic.h) f.w-=mic.w+1;
    return f;
}
/* The switch lasts only until the app closes. Enabling never keys the radio.
   The firmware still checks grants, touch, destination and per-send consent. */
static void tx_pick(int i) {
    if(i<0 || i>(digital?1:2) || ptt.mic || automatic.stage || automatic.dialog>0) return;
    auto_off();
    tx_enabled=i!=0;
    if(!digital) fm_hold=i==2;
    ptt.blocked=true;
    ptt.candidate=false;
    note(!tx_enabled?"RX only":dmr?"TX on / set both IDs":hold_clip()?"TX on / hold for TTS":"TX on / tap FM TTS");
}
static void tx_menu(void) {
    if(ptt.mic || automatic.stage || automatic.dialog>0 ||
       !lap_picker_open("TX / ALL MODES",tx_pick)) return;
    lap_picker_add("RX only","Disable TX");
    lap_picker_add("Enable TX",dmr?"Set IDs":digital?"Hold TTS":"Tap TTS");
    if(!digital) lap_picker_add("TX + hold","Hold TTS");
    lap_picker_select(!tx_enabled?0:!digital && fm_hold?2:1);
}
static void reset_ptt(void) {
    tx_enabled=true;
    fm_hold=false;
    bench=(lap_dmr_bench_t){.dbm=-9,.cc=1};
    memset(&ptt,0,sizeof ptt);
    memset(&say,0,sizeof say);
    memset(&automatic,0,sizeof automatic);
    auto_page=swipe_blocked=false;
    init_book();
}
static void choose_channel(int i) {
    if(i>=0 && i<channels()) tune(i+1,true);
}
static const char *const links[]={"AUTO","NATIVE","HYBRID","DUPLEX","MONITOR"};
static const char *link_name(void) {
    if(link_mode==DUPLEX || link_mode==MONITOR) return rtl?links[link_mode]:"NEED RTL";
    return rtl?"HYBRID":"NATIVE";
}
static void select_view(int i);
static void set_link(int i) {
    if(i<0 || i>MONITOR || ptt.mic) return;
    if(digital && i>=DUPLEX){note(dmr?"DMR / half duplex":"P25 / half duplex");return;}
    link_mode=i;
    probe();
    if(i==MONITOR) select_view(DATA);
    note(i==DUPLEX?"RX selected / TX other":i==MONITOR?"Own RF / speaker cut":link_name());
}
static void link_menu(void) {
    if(!lap_picker_open("StarLight / LINK",set_link)) return;
    lap_picker_add("AUTO","RTL if attached");
    lap_picker_add("NATIVE","Onboard RX and TX");
    lap_picker_add("HYBRID",dmr?"RTL receiver":"RTL RX / onboard PTT");
    if(!dmr) {
        lap_picker_add("DUPLEX","Selected RX / other TX");
        lap_picker_add("MONITOR","Check own RF / silent");
    }
    lap_picker_select(link_mode);
}
static void trace(int x,int y,int w,int h);
#include "digital_panel.h"
static void radio_tools(void);
static void choose_step(int i) {
    if(i>=0 && (unsigned)i<sizeof steps/sizeof steps[0]) step_index[bank]=i;
}
static void menu_pick(int i) {
    if(digital && i>=2 && i<=4) {
        if(dmr)choose_dmr_filter(i-2);
        else edit_id(i-2);
        return;
    }
    if(digital && (i==8 || i==9)){note("Analog only");return;}
    switch(i) {
    case 0:
        if(!lap_picker_open(frs[bank]?"FRS CHANNEL":"PMR446 CHANNEL",choose_channel)) return;
        for(int j=1;j<=channels();j++) {
            char name[24],value[12];
            frequency(value,sizeof value,j,frs[bank]);
            snprintf(name,sizeof name,"CH %02d  %s",j,value);
            lap_picker_add(name,recent(j,lap_millis())?"Heard in last 30s":"MHz");
        }
        lap_picker_select(channel-1);
        break;
    case 1: action(SOUND); break;
    case 2: action(SQL); break;
    case 3: action(TONE); break;
    case 4: if(!action(MATCH)) note("No recent tone"); break;
    case 5: action(PAUSE); break;
    case 6: edit(); break;
    case 7: select_page(MESSAGES); break;
    case 8: reduction=!reduction;silence();note(reduction?"Noise reduction on":"Noise reduction off");break;
    case 10: link_menu();break;
    case 9: boost=!boost;mic_level=boost?300:100;note(boost?"Mic boost 3x":"Mic level / Party");break;
    case 11: select_page(VOICE); break;
    case 12: radio_tools(); break;
    case 13:
        if(!vfo[bank] || !lap_picker_open("VFO STEP / kHz",choose_step)) return;
        for(unsigned j=0;j<sizeof steps/sizeof steps[0];j++) lap_picker_add(steps[j].label,NULL);
        lap_picker_select(step_index[bank]);
        break;
    }
}
static void select_page(int i) {
    if(i<0 || i>=PAGE_COUNT) return;
    stop_preview();
    auto_page=false;
    first=pressed=-1; notice=NULL;page=i;
    if(i==MESSAGES) say.selected=say.length || say.handle;
    else say.selected=false;
    if(i==VOICE) {ptt.blocked=true;ptt.candidate=false;}
}
static void tools_pick(int i) {
    if(i>=0 && i<3) select_page(RADIO+i);
    if(i==3 && dmr) {select_page(MESSAGES);bench_menu();return;}
    if(i==3 && lr_voice && !digital && !ptt.mic) {
        auto_off();
        voice_0dbm=!voice_0dbm;
        note(voice_0dbm?"FM TX 0 dBm":"FM TX -9 dBm");
    }
}
static void radio_tools(void) {
    if(!lap_picker_open("RADIO CONTROLS",tools_pick)) return;
    lap_picker_add("Radio",NULL);
    lap_picker_add("Display",NULL);
    lap_picker_add("Mixer",NULL);
    if(dmr) lap_picker_add("DMR TX","Simplex settings");
    if(lr_voice && !digital) lap_picker_add("FM TX power",voice_0dbm?"0 dBm":"-9 dBm");
}
static void select_view(int i) {
    if(i<0 || i>=VIEW_COUNT || i==prefs.view) return;
    prefs.view=i;dirty=true;revision++;invalidate_plot();
}
static void set_light(int i) {
    if(i<0 || i>=SHADES) return;
    if(i) prefs.tint=i;
    prefs.light=i;dirty=true;
}
static void select_plan(int i) {
    if(i<0 || i>1 || (i==frs[bank] && !vfo[bank])) return;
    lap_held_put(&air,0,lap_millis());
    frs[bank]=i;
    tune(1,true);
}
enum { MODE_CHANNEL, MODE_SCAN, MODE_OPEN, MODE_P25, MODE_DMR };
static void mode_pick(int i) {
    if(i<MODE_CHANNEL || i>MODE_DMR || !radio.on || ptt.mic)return;
    bool next_digital=i>=MODE_P25,next_dmr=i==MODE_DMR;
    if(next_digital && link_mode>=DUPLEX){note("Select AUTO or NATIVE");return;}
    if(digital!=next_digital || dmr!=next_dmr) {
        if(digital && radio.cfg.flags==LAP_RX_NFM16) {
            lap_p25_sx_filter_t f={radio.h,0,0};
            lap_p25(LAP_P25_SX_FILTER,&f,sizeof f);
        }
        auto_off();
        auto_page=false;
        bool reset_dmr=dmr || next_dmr;
        digital=next_digital;dmr=next_dmr;scanning=locked=false;
        ptt.result=NULL;
        if(reset_dmr)reset_dmr_rx();
        else reset_signal();
        if(digital)select_view(DATA);
    }
    if(digital) {
        if(!dmr)note("P25 / Phase 1");
        return;
    }
    if(i==MODE_SCAN) {if(!scanning) action(SCAN);return;}
    scanning=locked=false;
    if(i==MODE_OPEN) set_sql(0);
    else if(!level) set_sql(3);
}
static void choose_mode(void) {
    if(!radio.on) {note("Resume RX first");return;}
    if(!lap_picker_open("MODE",mode_pick))return;
    lap_picker_add("Channel","Listen on one channel");
    lap_picker_add("Scan","Hold on active channels");
    lap_picker_add("Open squelch",sx_source()?"SQL 0, SX gate stays active":"SQL 0, open squelch");
    lap_picker_add("P25 Phase 1","Clear C4FM / manual PTT");
    lap_picker_add("DMR","Clear voice / PTT + TTS");
    lap_picker_select(dmr?MODE_DMR:digital?MODE_P25:scanning?MODE_SCAN:level?MODE_CHANNEL:MODE_OPEN);
}
static void change_source(void) {
    if(sx_source()) {note("SX audio only");return;}
    prefs.audio=!prefs.audio;
    select_view(FALL);dirty=true;invalidate_plot();
}
static void control(int n) {
    if(page==MESSAGES && auto_page) {
        auto_page=false;
        choose_auto(n==9?8:n>=3?n-1:n);
        return;
    }
    if(page==MESSAGES) {message_key(n);return;}
    if(page==DISPLAY) {
        int dir=n%3==0?-1:1;
        switch(n/3) {
        case 0:
            if(n==1) set_light(prefs.light?0:prefs.tint);
            else set_light(1+(prefs.tint-1+SHADES-1+dir)%(SHADES-1));
            break;
        case 1:
            if(n==3) {prefs.compact=!prefs.compact;dirty=true;}
            else if(n==5) change_source();
            break;
        case 2:
            prefs.zoom=(prefs.zoom+3+dir)%3;
            select_view(FALL);invalidate_plot();dirty=true;break;
        case 3:
            prefs.span=(prefs.span+4+dir)%4;
            revision++;select_view(SCOPE);dirty=true;break;
        }
        return;
    }
    switch(n) {
    case 0:choose_mode();break;
    case 1:
        if(lap_picker_open("CHANNEL PLAN",select_plan)) {
            lap_picker_add("PMR446","16 channels");
            lap_picker_add("US FRS","22 channels");
            lap_picker_select(frs[bank]);
        }
        break;
    case 2:menu_pick(0);break;
    case 3:case 4:case 5:case 6:case 7:case 8:menu_pick(n-2);break;
    case 9:if(digital){select_view(DATA);break;}if(!action(SCAN)) note("RX is paused");break;
    case 10:select_page(MESSAGES);break;
    case 11:link_menu();break;
    }
}
static void key_face(face_t f,const char *name,const char *value,int hue,bool on);
static void center(face_t f,const char *s,uint8_t ink);
#include "mix.h"
static bool menu_blocked(void) {
    return editing || id_dialog>0 || say.dialog>0 || ptt.mic ||
           automatic.dialog>0 || automatic.stage || lap_ui_overlay();
}
static bool swipe_panel(void) {
    int sw=lap_swipe();
    bool blocked=menu_blocked();
    lap_touch_t t;
    bool have_touch=lap_touch(&t);
    if(have_touch && t.down) {
        swipe_blocked|=blocked;
        return sw!=LAP_SWIPE_NONE;
    }
    /* A drag that started on an overlay belongs to it through release. */
    blocked|=swipe_blocked;
    swipe_blocked=false;
    if(sw==LAP_SWIPE_NONE) return false;
    if(blocked || !have_touch || t.x0<0 || t.y0<0) return true;
    int cw,ch;
    lap_cell_px(&cw,&ch);
    if(cw<=0 || ch<=0) return true;
    int x=t.x0/cw,y=t.y0/ch;
    if(sw==LAP_SWIPE_UP) {
        int rows=lap_rows();
        if(x<lap_cols() && y>=rows-2 && y<rows) menu();
        return true;
    }
    if(sw!=LAP_SWIPE_LEFT && sw!=LAP_SWIPE_RIGHT) return true;
    int d=sw==LAP_SWIPE_LEFT?1:-1;
    if(x>=strip.x && y>=strip.y && strip.w) {
        int i=primary_tab();
        select_page(primary_pages[((i<0?0:i)+d+3)%3]);
    }
    else if(page!=MESSAGES && inside(plot,x,y))
        select_view((prefs.view+d+VIEW_COUNT)%VIEW_COUNT);
    return true;
}
static void tts_options_pick(int i) {
    if(dmr && i==5) {bench_menu();return;}
    switch(i) {
    case 0:case 1:case 2: auto_page=false;message_tool(i);break;
    case 3: choose_slot(false); break;
    case 4: choose_slot(true); break;
    case 5: auto_menu(); break;
    case 6: radio_tools(); break;
    case 7: if(strip.h) tx_menu();else select_page(DIGITS);break;
    case 8: tx_menu();break;
    }
}
static void options_pick(int i) {
    if(!i) {choose_mode();return;}
    --i;
    if(dmr && i>=8)i+=2;
    if(i==13+(vfo[bank]!=0)) {tx_menu();return;}
    menu_pick(i);
}
static void menu(void) {
    if(page==MESSAGES) {
        if(!lap_picker_open("TTS OPTIONS",tts_options_pick)) return;
        lap_picker_add("Radio check",NULL);
        lap_picker_add("Channel report",NULL);
        lap_picker_add("Inbox",inbox>=0?"Message ready":NULL);
        lap_picker_add("Save preset",NULL);
        lap_picker_add("Erase preset",NULL);
        if(dmr)lap_picker_add("DMR TX","Simplex settings");
        else lap_picker_add(automatic.armed?"Turn off routine":"Routines",NULL);
        lap_picker_add("Radio controls",NULL);
        if(!strip.h) lap_picker_add("Keys",NULL);
        lap_picker_add("TX control",tx_enabled?"ON":"OFF");
        return;
    }
    if(!lap_picker_open("StarLight",options_pick)) return;
    first=pressed=-1;
    char label[16], filter[12];
    lap_picker_add("Mode",dmr?"DMR":digital?"P25 Phase 1":"FM");
    lap_picker_add("Channels",NULL);
    lap_picker_add(audible?"Mute audio":"Unmute RX",NULL);
    if(dmr) {
        lap_picker_add("Color code",dmr_cc_text(filter));
        lap_picker_add("Time slot",dmr_slot_text());
        lap_picker_add("Destination",dmr_dest_text(filter));
    } else if(digital) {
        bool local_visible=p25_data_shows_ids() || p25_voice_shows_local();
        snprintf(label,sizeof label,"%03X",group.nac);
        lap_picker_add("NAC",local_visible?NULL:label);
        snprintf(label,sizeof label,"%u",group.tg);
        lap_picker_add("Talkgroup",local_visible?NULL:label);
        snprintf(label,sizeof label,"%u",group.unit);
        lap_picker_add("Radio ID",local_visible?NULL:label);
    } else {
        snprintf(label,sizeof label,"%d",level);
        lap_picker_add("Squelch",body>=10?NULL:label);
        int tone=star_ctcss_dhz(code), match=star_ctcss_dhz(hint);
        snprintf(label,sizeof label,code?"%d.%d Hz":"Any tone",tone/10,tone%10);
        lap_picker_add("RX/TX tone",label);
        snprintf(label,sizeof label,can_match()?"%d.%d Hz":"None heard",match/10,match%10);
        lap_picker_add("Match tone",label);
    }
    lap_picker_add(radio.on?"Pause RX":"Resume RX",NULL);
    lap_picker_add("Frequency","MHz");
    lap_picker_add("TTS",dmr?"Preview and send":NULL);
    if(!dmr) {
        lap_picker_add("Noise cut",reduction?"On":"Off");
        snprintf(label,sizeof label,"%u%%",mic_level);
        lap_picker_add("Mic gain",label);
    }
    lap_picker_add("Radio link",glass_w>=36 && !strcmp(links[link_mode],link_name())?NULL:links[link_mode]);
    lap_picker_add("Voice",NULL);
    lap_picker_add("Radio controls",NULL);
    if(vfo[bank]) {
        snprintf(label,sizeof label,"%s kHz",steps[step_index[bank]].label);
        lap_picker_add("VFO step",label);
    }
    lap_picker_add("TX control",tx_enabled?"ON":"OFF");
}
static bool press(int id) {
    if(id<0 || id>=COUNT) return false;
    if(page==MESSAGES && id==EXIT && auto_page) {auto_page=false;return true;}
    if(id==MENU && page==MESSAGES && automatic.armed) {auto_menu();return true;}
    if(id==TX && !tx_enabled) {tx_menu();return true;}
    if(id==TX && dmr && page==MESSAGES) {
        if(!bench.source || !bench.destination) bench_menu();
        else if(!ptt.blocked && !auto_page) bench_send();
        return true;
    }
    if(id==TX) {
        first=-1;
        const char *blocked=dmr?dmr_tx_block_reason():NULL;
        note(blocked?blocked:page==MESSAGES?"Prepare a TTS message":"Hold TX to talk");
        return true;
    }
    notice=NULL;
    pressed=id; press_at=lap_millis();
    if((id>=ONE && id<STAR) || id==ZERO) {
        int d=id==ZERO?0:id-ONE+1;
        scanning=locked=false;
        if(first<0 && d<=channels()/10) {
            first=d; digit_at=lap_millis(); return true;
        }
        int ch=first<0?d:first*10+d;
        first=-1;
        if(ch<1 || ch>channels()) note(frs[bank]?"Use 01 to 22":"Use 01 to 16");
        else tune(ch,true);
        return true;
    }
    int pending=first; first=-1;
    switch(id) {
    case MENU:
        if(pending>0) tune(pending,true);
        else if(!pending) note("Enter channel");
        else if(dmr && page==VOICE) bench_menu();
        else menu();
        break;
    case UP: case DOWN:
        if(vfo[bank]) {
            uint32_t step=steps[step_index[bank]].hz;
            if(!tune_vfo(id==UP?vfo[bank]+step:vfo[bank]-step)) note("Radio limit");
        } else tune((channel-1+(id==UP?1:channels()-1))%channels()+1,true);
        break;
    case EXIT:
        if(pending<0) {
            if(scanning) scanning=locked=false;
            else lap_exit();
        }
        break;
    case STAR: if(dmr)select_view(DATA);else if(!action(SCAN)) note("RX is paused"); break;
    case HASH: select_line(1-bank); break;
    }
    return true;
}
static bool key(lap_key_t k, char ch) {
    if(k==LAP_KEY_CHAR && ch=='o') {
        if(!menu_blocked()) menu();
        return true;
    }
    if(interrupt_auto()) return true;
    if(ptt.mic) {
        if(!ptt.clip || k==LAP_KEY_BACK || k==LAP_KEY_BACKSPACE)
            ptt_end(ptt.dmr_live?"DMR stopped":ptt.clip?"TTS stopped":"Released",true);
        return true;
    }
    if (editing) return pad_key(k==LAP_KEY_BACK?'x':k==LAP_KEY_BACKSPACE?'d':
                                k==LAP_KEY_ENTER?'t':k==LAP_KEY_CHAR?ch:0);
    if(page==MESSAGES && auto_page) {
        if(k==LAP_KEY_BACK || k==LAP_KEY_BACKSPACE) auto_page=false;
        else if(k==LAP_KEY_CHAR && ch>='1' && ch<='6') control(3+ch-'1');
        return true;
    }
    if(page==MESSAGES) {
        if(k==LAP_KEY_BACK) {select_page(DIGITS);return true;}
        if(k==LAP_KEY_ENTER) {message_key(1);return true;}
        if(k==LAP_KEY_CHAR && ch>=32 && ch<127) {
            char initial[2]={ch,0};
            message_input(NEW_TEXT,initial);
            return true;
        }
    }
    switch(k) {
    case LAP_KEY_LEFT: case LAP_KEY_DOWN: return press(DOWN);
    case LAP_KEY_RIGHT: case LAP_KEY_UP: return press(UP);
    case LAP_KEY_ENTER: return press(MENU);
    case LAP_KEY_TAB: return press(HASH);
    case LAP_KEY_BACK: case LAP_KEY_BACKSPACE:
        return (first>=0 || scanning) && press(EXIT);
    case LAP_KEY_CHAR:
        if(ch>='0' && ch<='9') return press(ch=='0'?ZERO:ONE+ch-'1');
        if(ch=='b'||ch=='#') return press(HASH);
        if(ch=='s'||ch=='*') return press(STAR);
        first=-1;
        if(ch=='f') { edit();return true; }
        if(ch=='m') return action(SOUND);
        if(ch=='g'){mode_pick(digital && !dmr?MODE_CHANNEL:MODE_P25);return true;}
        if(ch=='d'){mode_pick(dmr?MODE_CHANNEL:MODE_DMR);return true;}
        if(ch=='l') {link_menu();return true;}
        if(ch=='v') {select_page(MESSAGES);return true;}
        if(ch=='t') return action(MATCH);
        if(ch=='c') return action(TONE);
        if(ch=='q') return action(SQL);
        if(ch=='p') return action(PAUSE);
        break;
    default:break;
    }
    return false;
}
static bool touch(int x,int y) {
    bool swipe=swipe_panel();
    bool tx=inside(tx_face(),x,y), mic=inside(mic_face(),x,y);
    if(interrupt_auto()) {
        if(mic && !swipe && !lap_ui_overlay()) select_page(VOICE);
        return true;
    }
    if(ptt.mic) {
        if(ptt.dmr_live) {
            if(ptt.mic>0 && !swipe && !lap_ui_overlay() && inside(faces[EXIT],x,y))
                ptt_end("DMR stopped",true);
            return true;
        }
        if(!ptt.clip || ((tx || mic) && !swipe && !lap_ui_overlay())) {
            ptt_end(ptt.clip?"TTS stopped":"Released",true);
            if(mic && !swipe) select_page(VOICE);
        }
        return true;
    }
    if(swipe || lap_ui_overlay()) return true;
    if (x<0 || x>=lap_cols() || y<0 || y>=lap_rows()) return false;
    if (editing) return pad_key(lap_ui_freq_hit(x,y));
    if(mic) {
        select_page(VOICE);
        return true;
    }
    if(tx) {
        if(ptt.ignore_tap && lap_millis()-ptt.release<160) return true;
        if(!tx_enabled || dmr || page!=MESSAGES || !say.selected) return press(TX);
        if(!auto_page && !ptt.blocked && !say.dialog && !id_dialog && !automatic.dialog) {
            if(automatic.armed) note("Turn off routine first");
            else if(hold_clip()) note("Hold TTS until finished");
            else if(previewing) note("Stop preview first");
            else start_routine(0,true);
        }
        return true;
    }
    if(page==MIX && inside(mix_box(),x,y)){mix_set(x,y,true);return true;}
    if(inside(strip,x,y)) {
        for(int i=0;i<3;i++) if(inside(tab_span(strip,3,i),x,y)) select_page(primary_pages[i]);
        return true;
    }
    if(page==MESSAGES && inside(plot,x,y)) {
        if(auto_page) {auto_page=false;return true;}
        if(inbox>=0) message_tool(2);
        else message_key(say.text[0]?1:0);
        return true;
    }
    if(inside(views,x,y)) {select_view(lap_ui_tab_hit(x-views.x,views.w,3));return true;}
    if(inside(plot,x,y)) {select_view((prefs.view+1)%VIEW_COUNT);return true;}
    if(page!=DIGITS && page!=VOICE) for(int i=ONE;i<=HASH;i++) if(inside(panel_face(i),x,y)) {
        pressed=i;press_at=lap_millis();notice=NULL;
        control(i-ONE);return true;
    }
    for(int i=0;i<TX;i++) {
        face_t f=panel_face(i);
        if(x>=f.x && x<f.x+f.w && y>=f.y && y<f.y+f.h) return press(i);
    }
    if (x<glass_w && y>=line_y && y<line_y+line_h*2) {
        int which=(y-line_y)/line_h;
        first=-1;notice=NULL;
        if (which==bank) edit();
        else select_line(which);
        return true;
    }
    return false;
}

static void trace(int x,int y,int w,int h) {
    /* Two 16 ms marks per column. The newest sample is at the right.
       No stored samples or no open gate means an empty baseline. */
    if (h<3 || w<8) return;
    int mid=y+(h-1)/2, half=(h-1)/2;
    lap_hline(x,mid,w,'.',LAP_UI_FAINT);
    for(int i=0;i<w;i++) {
        unsigned back=2u*(w-1-i);
        if(back>=(unsigned)voice.n) continue;
        uint32_t end=voice.total-back, start=end-(back+1<(unsigned)voice.n?2:1);
        lap_mark_t m=lap_wave_at(&voice,0,1,start,end);
        if(!m.peak) continue;
        int n=(m.peak*half+127)/255;
        uint8_t ink=LAP_ATTR(lap_wave_ink(m.pitch)|LAP_BRIGHT,LAP_BLACK);
        if(n) lap_vline(x+i,mid-n,2*n+1,'|',ink);
        lap_put_cell(x+i,mid,n?'+':'-',ink);
    }
}
/* The FM glass rolls a single four-place MHz value. These two memories
   need independent, exact five-place readouts (the last digit is 50 Hz).
   lap_big_char clears its holes to black. Use half-cell LCD segments so
   unlit segments keep the same backing as their own row. */
static void lcd_digit(int x,int y,int d,uint8_t ink) {
    static const uint8_t segments[10]={63,6,91,79,102,109,125,7,127,111};
    unsigned m=segments[d];
    if(m&1)  lap_hline(x,y,3,LAP_QUAD(1,1,0,0),ink);
    if(m&64) lap_hline(x,y+2,3,LAP_QUAD(1,1,0,0),ink);
    if(m&8)  lap_hline(x,y+4,3,LAP_QUAD(1,1,0,0),ink);
    for(int i=0;i<2;i++) {
        int row=y+2*i;
        bool horizontal=(m&(i?64:1))!=0;
        if (m&(i?16:32)) {
            lap_put_cell(x,row,LAP_QUAD(horizontal,horizontal,1,0),ink);
            lap_put_cell(x,row+1,LAP_QUAD(1,0,1,0),ink);
        }
        if (m&(i?4:2)) {
            lap_put_cell(x+2,row,LAP_QUAD(horizontal,horizontal,0,1),ink);
            lap_put_cell(x+2,row+1,LAP_QUAD(0,1,0,1),ink);
        }
    }
}
static void memory(int width,int i) {
    bool live=bank==i;
    int ch=live?channel:standby, ct=live?code:standby_code;
    int y=line_y+i*line_h;
    char number[12];
    unsigned hz=memory_hz(i,ch);
    snprintf(number,sizeof number,"%u.%05u",hz/1000000,hz%1000000/10);
    int bg=prefs.light?inks[prefs.light]|(live?LAP_BRIGHT:0):LAP_BLACK;
    uint8_t ink=bg?LAP_ATTR(LAP_BLACK,bg):live?ATTR(LAP_CYAN):LAP_UI_DIM;
    if(bg) lap_fill(1,y,width-2,line_h,' ',ink);
    if(line_h<6) {
        if(vfo[i]) {
            lap_printf(2,y+(line_h-1)/2,ink,"%c%c %s  VFO",live?'>':' ',i+'A',number);
            if(!digital && width>=28) lap_printf(20,y+(line_h-1)/2,ink,"CT %02d",ct);
            else if(digital && !dmr && width>=24) lap_put_str(20,y+(line_h-1)/2,"P25",ink);
        }
        else if(dmr)lap_printf(2,y+(line_h-1)/2,ink,"%c%c %s  %02d",live?'>':' ',i+'A',number,ch);
        else if(digital)lap_printf(2,y+(line_h-1)/2,ink,"%c%c %s  %02d  P25",live?'>':' ',i+'A',number,ch);
        else lap_printf(2,y+(line_h-1)/2,ink,"%c%c %s  %02d  CT %02d",live?'>':' ',i+'A',number,ch,ct);
        return;
    }
    int top=y+(line_h-5)/2, x=(width-30)/2-1;
    lap_printf(2,top+2,bg?ink:live?LAP_ATTR(LAP_BLACK,LAP_UI_LIVE):LAP_UI_DIM," %c ",i+'A');
    if(link_mode==DUPLEX) lap_put_str(2,top,live?" RX ":" TX ",LAP_ATTR(LAP_BLACK,(live?LAP_GREEN:LAP_RED)|LAP_BRIGHT));
    if(live) lap_put_cell(5,top+2,'>',bg?ink:ATTR(LAP_GREEN));
    for(int j=0;j<7;j++) {
        if(j==3) lap_put_cell(x+12,top+4,LAP_QUAD(1,1,0,0),ink);
        else lcd_digit(x+j*4-(j>3?2:0),top,number[j]-'0',ink);
    }
    lap_put_str(x+26,top+3,number+7,ink);
    int right=width-9;
    if(vfo[i]) {
        lap_put_str(right,top,"VFO",bg?ink:ATTR(LAP_CYAN));
        lap_printf(right,top+2,bg?ink:ATTR(LAP_YELLOW),"%skHz",steps[step_index[i]].label);
    } else {
        lap_put_str(right,top,frs[i]?"FRS":"PMR446",bg?ink:LAP_UI_DIM);
        lap_put_str(right,top+2,"CH",bg?ink:ATTR(LAP_CYAN));
        lap_printf(right+4,top+2,bg?ink:ATTR(LAP_YELLOW),"%02d",ch);
    }
    if(digital) return;
    lap_put_str(right,top+4,"CT",bg?ink:ATTR(LAP_CYAN));
    if(ct) lap_printf(right+4,top+4,bg?ink:ATTR(LAP_YELLOW),"%02d",ct);
    else lap_put_str(right+4,top+4,"--",bg?ink:LAP_UI_DIM);
}
static void compact_message(int w,int y);
static void display(int w,int h,uint32_t now) {
    line_h=0;
    if(h<1) return;
    if(w<28 || h<5) {
        if(vfo[bank] && w>=11) lap_printf(0,0,LAP_UI_TEXT,"%c %u.%05u",bank+'A',vfo[bank]/1000000,vfo[bank]%1000000/10);
        else if(w>=5) lap_printf(0,0,LAP_UI_TEXT,"%c %02d",bank+'A',channel);
        if(h>=2 && w>=17) lap_put_str(0,1,notice?notice:status,LAP_UI_DIM);
        return;
    }
    bool sx=radio.cfg.flags==LAP_RX_NFM16;
    int top=h>=10?2:1;
    line_h=w>=46 && h>=19?7:w>=46 && h>=17?6:h>=11?3:1;
    line_y=top;
    int bottom=line_y+line_h*2;
    const char *title=digital?(ptt.mic?" P25 / TALK ":" P25 / PHASE 1 "):ptt.mic?" NFM / TALK ":" NFM / RECEIVER ";
    if(dmr)title=ptt.mic?(ptt.clip?" DMR TTS ":" DMR PTT "):page==VOICE?" VOICE / DMR ":" DMR RX ";
    else if(page==VOICE && !ptt.mic) title=digital?" VOICE / P25 ":" VOICE / NFM ";
    lap_ui_bezel(0,0,w,h,title);
    if(w>=36) lap_printf(w-22,0,ATTR(rtl?LAP_GREEN:LAP_YELLOW)," %s ",link_name());
    if(w>=34) lap_printf(w-11,0,LAP_UI_TEXT," %.8s ",radio.h?lap_listen_name(&radio):"RADIO");
    if(top>=2) {
        if(first>=0) lap_printf(2,1,ATTR(LAP_YELLOW),"CHANNEL  %d_",first);
        else if(scanning) lap_put_str(2,1,locked?"SCAN HOLD":"SCANNING",ATTR(LAP_GREEN));
        else if(ptt.mic) {
            const char *tx_state=ptt.dmr_live && ptt.mic<0?"ENDING":
                ptt.live?"ON AIR":dmr && bench.dialog?"STARTING":
                digital && ptt.clip && !prepared?"ENCODING":"STARTING";
            lap_put_str(2,1,tx_state,ATTR(LAP_RED));
        }
        else lap_printf(2,1,LAP_UI_DIM,"%s",radio.on?(!tx_enabled?"RX ONLY":dmr?(radio.h && dmr_ready && !p25_fault?"LISTENING":""):"RX / PTT"):"PAUSED");
        if(page!=MESSAGES && inbox>=0 && !say.selected && w>=44) lap_put_str(14,1,"TTS INBOX",ATTR(LAP_YELLOW));
        if(!dmr && page!=MESSAGES && say.selected && w>=44) lap_put_str(14,1,ptt.mic?"TTS":say.length?"TTS READY":say.handle?"TTS WAIT":"TTS ERROR",ATTR(LAP_YELLOW));
        if(digital)lap_put_str(w-7,1,audible?(dmr?"SPKR":"AUDIO"):"MUTED",LAP_UI_DIM);
        else lap_printf(w-17,1,LAP_UI_DIM,"SQL %d   %s",level,audible?"AUDIO":"MUTED");
    }
    memory(w,0); memory(w,1);
    if(h<=bottom+1) return;
    int y=h-2;
    bool compact_tts=page==MESSAGES && plot.h<6 && h>=bottom+4;
    if(compact_tts) compact_message(w,bottom);
    if(ptt.mic) {
        unsigned elapsed=now-(digital && ptt.clip && ptt.live?ptt.air_at:ptt.start);
        if(dmr) {
            if(bench.dialog)
                lap_printf(2,y,ATTR(LAP_YELLOW),"FROM %u  DELAY %dus",(unsigned)bench.source,(int)bench.delay_us);
            else lap_printf(2,y,ATTR(LAP_RED),"%s %d dBm",ptt.clip?"DMR TTS":"DMR TX",
                            (int)bench.dbm);
            return;
        }
        lap_printf(2,y,ATTR(LAP_RED),"%s   %u.%us / 30s",ptt.live?((ptt.radio & LAP_NFM_LR_0DBM)?"TX 0 dBm":"TX -9 dBm"):ptt.clip?digital?"ENCODE":"TTS":"MIC",elapsed/1000,elapsed/100%10);
        if(together && w>=44) lap_printf(w-17,y,ATTR(LAP_CYAN),"RX %c  TX %c",bank+65,(link_mode==DUPLEX?1-bank:bank)+65);
        if(!compact_tts && h>=bottom+3)
            lap_ui_bargraph(2,bottom,w-4,1,ptt.clip?(float)say.pos/(say_lead()+say.length+5120):elapsed/30000.f,-1);
        return;
    }
    if(automatic.armed && (automatic.stage || !notice)) lap_put_str(2,y,auto_status(now),ATTR(LAP_YELLOW));
    else if(!dmr && page!=MESSAGES && ptt.result && (!digital || now-ptt.release<4000) && prefs.view==DATA && w>=48 && (!notice || notice==ptt.result) && !passing) {
        lap_printf(2,y,ATTR(LAP_YELLOW),"PTT %ums %uB %.15s",ptt.air_ms,ptt.blocks*200,ptt.result);
        if(!digital && plot.h>=14) lap_printf(2,plot.y+3,LAP_UI_TEXT,"%s PK %u  START %ums  LOST %u",ptt.clip?"TTS":"MIC",ptt.peak,ptt.started_at,ptt.active_loss);
    }
    else if(notice) lap_put_str(2,y,notice,ATTR(LAP_YELLOW));
    else if(audible && passing && mix_error && mix_error!=LAP_IO_EBUSY && mix_error!=LAP_IO_EAGAIN)
        lap_printf(2,y,ATTR(LAP_YELLOW),"Speaker %d",mix_error);
    else if(first>=0 && top==1) lap_printf(2,y,ATTR(LAP_YELLOW),"CHANNEL  %d_",first);
    else lap_printf(2,y,ATTR(passing?LAP_GREEN:LAP_CYAN),"%s",status);
    if(seen && sx && dmr && sx_sign) {
        lap_put_str(w-12,y,"1-BIT I/Q",ATTR(LAP_CYAN));
    } else if(seen) {
        lap_printf(w-12,y,LAP_UI_DIM,"%d %s",power,sx?"dBm":"dBFS");
        if(!compact_tts && h>=bottom+3) {
            int v=power+(sx?128:96);
            lap_put_str(2,bottom,"SIG",ATTR(LAP_CYAN));
            lap_ui_bargraph(6,bottom,w-8,1,v<0?0:v>96?1:v/96.f,-1);
        }
    } else if(fault) lap_printf(w-11,y,ATTR(LAP_RED),"ERR %d",fault);
    if(dmr && page!=MESSAGES && prefs.view==DATA && plot.h<5 && w>=34 && h>=bottom+5) {
        int first_row=bottom+(seen?1:0);
        dmr_compact_data((face_t){0,first_row,w,y-first_row});
    } else if(!compact_tts && h>=bottom+5) {
        if(faces[TX].w==w) trace(2,bottom+1,w-4,y-bottom-1);
        else {
            lap_put_str(2,bottom+2,"LAST 30s",LAP_UI_DIM);
            int x=12;
            for(int i=1;i<=channels() && x<=w-4;i++) if(recent(i,now)) {
                lap_printf(x,bottom+2,ATTR(LAP_GREEN),"%02d",i); x+=3;
            }
        }
    }
}
static void live_panel(face_t tx,uint32_t now) {
    int x=views.x,w=views.w,y=tx.y,h=tx.h-views.h;
    if(w<20 || h<5) return;
    if(ptt.dmr_live) {
        lap_ui_bezel(x,y,w,h," DMR MIC ");
        const char *state=ptt.mic<0?"ENDING CALL":ptt.live?"TALK NOW":"OPENING CHANNEL";
        lap_put_str(x+2,y+1,state,ptt.live && ptt.mic>0?ATTR(LAP_GREEN):ATTR(LAP_YELLOW));
        return;
    }
    if(ptt.mic) {
        lap_ui_bezel(x,y,w,h,ptt.clip?" TTS ":" MIC ");
        bool ready=ptt.live && now-ptt.air_at>=(ptt.tone?600u:160u);
        lap_put_str(x+2,y+1,ptt.clip?(ptt.automatic?"TAP TO STOP":"HOLD TO SEND"):ready?"TALK NOW":"OPENING CHANNEL",ready?ATTR(LAP_GREEN):ATTR(LAP_YELLOW));
        int peak=together?(int)(ptt.peak>>7):voice.n?marks[(voice.total-1)%128].peak:0;
        lap_ui_bargraph(x+2,y+3,w-4,1,peak/255.f,-1);
        return;
    }
    if(dmr) {
        dmr_voice((face_t){x,y,w,h});
        return;
    }
    if(digital) {
        const lap_p25_stats_t *call=p25_received();
        if(p25_voice_shows_local()) {
            lap_ui_bezel(x,y,w,h," LOCAL P25 ");
            lap_printf(x+2,y+1,LAP_UI_TEXT,"NAC %03X TG %u",group.nac,group.tg);
            lap_printf(x+2,y+2,LAP_UI_TEXT,"ID %u",group.unit);
            if(call && call->unit) lap_printf(x+2,y+3,ATTR(LAP_CYAN),"%s ID %u",p25_receiving(call)?"RX":"LAST",call->unit);
            return;
        }
        lap_ui_bezel(x,y,w,h," RX VOICE ");
        if(!p25_data_shows_ids() && call && call->unit)
            lap_printf(x+2,y+1,ATTR(LAP_CYAN),"%s ID %u",p25_receiving(call)?"RX":"LAST",call->unit);
        else lap_put_str(x+2,y+1,passing?"Clear voice":"No active voice",passing?ATTR(LAP_GREEN):LAP_UI_DIM);
        if(h>=5)trace(x+2,y+2,w-4,h-3);
        return;
    }
    lap_ui_bezel(x,y,w,h," VOICE ");
    bool on=false;
    unsigned ms=lap_held_ms(&air,signal_row(),now,&on);
    int t=star_ctcss_dhz(heard);
    lap_put_str(x+2,y+1,"CTCSS",ATTR(LAP_CYAN));
    if(seen && heard && on) lap_printf(x+8,y+1,ATTR(LAP_YELLOW),"%d.%d Hz",t/10,t%10);
    else lap_put_str(x+8,y+1,"--",LAP_UI_DIM);
    if(w>=30 && (ms||on)) lap_printf(x+w-12,y+1,on?ATTR(LAP_GREEN):LAP_UI_DIM,"%s %u.%us",on?"LIVE":"LAST",ms/1000%1000,ms/100%10);
    if(h>=6) trace(x+2,y+2,w-4,h-3);
    else if(seen) {
        lap_put_str(x+2,y+3,"AF",LAP_UI_DIM);
        int peak=voice.n?marks[(voice.total-1)%128].peak:0;
        lap_ui_bargraph(x+5,y+3,w-7,1,peak/255.f,-1);
    }
}
static void center(face_t f,const char *s,uint8_t ink) {
    int n=(int)strlen(s);
    if(n<=f.w) lap_put_str(f.x+(f.w-n)/2,f.y+(f.h-1)/2,s,ink);
}
/* Two rows of dots inside the SDK key well. Keep the same touch
   targets, but use the canvas font for high-contrast legends. */
#include "lap_canvas.h"
/* Give diagonals and the two radio symbols an extra column when
   space allows. A fixed three-dot N can read as a D at this size. */
static const uint8_t *wide_mark(char ch) {
    static const uint8_t forms[][5]={
        {17,27,21,17,17},{17,17,21,27,17},{17,25,21,19,17},
        {4,21,14,21,4},{10,31,10,31,10}
    };
    switch(ch) {
    case 'M':return forms[0]; case 'W':return forms[1]; case 'N':return forms[2];
    case '*':return forms[3]; case '#':return forms[4]; default:return NULL;
    }
}
static void legend(int x,int y,const char *s,uint8_t ink,int extra) {
    for(;*s;s++) {
        const uint8_t *wide=extra?wide_mark(*s):NULL;
        if(wide) extra--;
        int cols=wide?3:2;
        uint16_t g=*s=='S'?0x79cf:lc_glyph(*s);
        for(int j=0;j<2;j++) for(int i=0;i<cols;i++) {
            unsigned bits=0;
            for(int r=0;r<3;r++) {
                int row=j*3+r;
                if(row==5) break;
                unsigned line=wide?wide[row]:(g>>(12-row*3))&7;
                unsigned pair=(line<<1)>>(2*(cols-i-1));
                bits|=((pair&1)*2+((pair>>1)&1))<<(2*r);
            }
            lap_put_cell(x+i,y+j,LAP_SEXT(bits),ink);
        }
        x+=cols;
    }
}
static uint8_t key_ink(int hue,bool on) {
    return on?LAP_UI_TEXT:hue==LAP_WHITE?LAP_UI_DIM:ATTR(hue);
}
static void paint_key(face_t f,const char *name,const char *value,int hue,bool on,bool large_font) {
    uint8_t ink=key_ink(hue,on);
    if(f.h<3 || f.w<3) {center(f,name,ink);return;}
    int n=2*(int)strlen(name),v=value?(int)strlen(value):0;
    int need=n+(v?1+v:0);
    int extra=0;
    for(const char *p=name;*p && need<f.w-2;p++) if(wide_mark(*p)) {extra++;need++;}
    bool large=large_font && f.h>=4 && need<=f.w-2;
    lap_ui_face(f.x,f.y,f.w,f.h,1,0,"",NULL,hue,on);
    if(!large) {
        int len=n/2, room=f.w-2;
        bool value_row=v && f.h>=4 && v<=room;
        int y=f.y+(f.h-(value_row?2:1))/2;
        uint8_t value_ink=on?ink:ATTR(LAP_YELLOW);
        if(v && f.h==3 && len+1+v<=room) {
            int x=f.x+(f.w-len-1-v)/2;
            lap_put_str(x,y,name,ink);
            lap_put_str(x+len+1,y,value,value_ink);
            return;
        }
        if(len>room) len=room;
        if(len) lap_printf(f.x+(f.w-len)/2,y,ink,"%.*s",len,name);
        if(value_row) lap_put_str(f.x+(f.w-v)/2,y+1,value,value_ink);
        return;
    }
    int x=f.x+(f.w-need)/2,y=f.y+(f.h-2)/2;
    legend(x,y,name,ink,extra);
    if(v) lap_put_str(x+n+extra+1,y+1,value,on?ink:ATTR(LAP_YELLOW));
}
static void key_face(face_t f,const char *name,const char *value,int hue,bool on) {
    paint_key(f,name,value,hue,on,!prefs.compact);
}
static void tabs(face_t f,const char *const *items,const uint8_t *hues,int count,int active) {
    if(!f.h) return;
    for(int i=0;i<count;i++) {
        key_face(tab_span(f,count,i),items[i],NULL,hues[i],active==i);
    }
}
/* Six dot rows keep arrows as tall as numbers without using the
   device font's small ASCII caret. Each icon spans five cells. */
static void key_icon(int x,int y,const uint16_t rows[6],bool flip,uint8_t ink) {
    for(int j=0;j<2;j++) for(int i=0;i<5;i++) {
        unsigned bits=0;
        for(int r=0;r<3;r++) {
            int k=j*3+r;
            unsigned pair=rows[flip?5-k:k]>>(8-2*i);
            bits|=((pair&1)*2+((pair>>1)&1))<<(2*r);
        }
        lap_put_cell(x+i,y+j,LAP_SEXT(bits),ink);
    }
}
static void step_key(face_t f,bool up,bool down) {
    static const uint16_t arrow[]={0x030,0x078,0x0fc,0x1fe,0x078,0x078};
    if(f.h<4 || f.w<7) {key_face(f,up?"^":"v",NULL,LAP_CYAN,down);return;}
    key_face(f,"",NULL,LAP_CYAN,down);
    key_icon(f.x+(f.w-5)/2,f.y+(f.h-2)/2,arrow,!up,
             key_ink(LAP_CYAN,down));
}
static void controls(int i,face_t f,bool down) {
    static const char *const rxkeys[]={"MODE","BAND","CH","AUDIO","SQL","TONE","MATCH","RX","FREQ","SCAN","TTS","LINK"};
    int n=i-ONE;
    const char *name=NULL,*value=NULL;
    char v[16];
    int hue=page==DISPLAY?LAP_MAGENTA:LAP_CYAN;
    bool lit=down;
    if(page==RADIO) {
        name=rxkeys[n];
        if(dmr && (n==4 || n==5 || n==6 || n==9)) {
            name=n==4?"CC":n==5?"SLOT":n==6?"DST":"DATA";
            value=n==4?dmr_cc_text(v):n==5?dmr_slot_text():n==6?dmr_dest_text(v):"DMR";
            key_face(f,name,value,n==9?LAP_GREEN:LAP_YELLOW,down);return;
        }
        if(digital && (n==4 || n==5 || n==6 || n==9)) {
            name=n==4?"NAC":n==5?"GROUP":n==6?"UNIT":"DATA";
            snprintf(v,sizeof v,n==4?"%03X":"%u",n==4?group.nac:n==5?group.tg:group.unit);
            key_face(f,name,n==9?"P25":p25_data_shows_ids()?NULL:v,n==9?LAP_GREEN:LAP_YELLOW,down);return;
        }
        switch(n) {
        case 0:value=!radio.on?"HOLD":dmr?"DMR":digital?"P25":scanning?"SCAN":level?"CH":"MON";hue=LAP_YELLOW;break;
        case 1:value=frs[bank]?"FRS":"PMR";hue=LAP_YELLOW;break;
        case 2:snprintf(v,sizeof v,"%02d",channel);value=vfo[bank]?"VFO":v;break;
        case 3:name="AUDIO";value=audible?"ON":"OFF";lit|=audible;hue=audible?LAP_GREEN:LAP_RED;break;
        case 4:snprintf(v,sizeof v,"%d",level);value=level?v:"OPEN";hue=LAP_YELLOW;break;
        case 5:snprintf(v,sizeof v,"%02d",code);value=code?v:"OFF";hue=LAP_YELLOW;break;
        case 6:snprintf(v,sizeof v,"%02d",hint);value=can_match()?v:"--";hue=LAP_YELLOW;break;
        case 7:
            hue=radio.on?LAP_YELLOW:LAP_GREEN;
            if(f.w>=13 && f.h>=4) {
                static const uint16_t pause[]={0x198,0x198,0x198,0x198,0x198,0x198};
                static const uint16_t play[]={0x180,0x1e0,0x1f8,0x1f8,0x1e0,0x180};
                int x=f.x+(f.w-10)/2,y=f.y+(f.h-2)/2;
                key_face(f,"",NULL,hue,down);
                legend(x,y,"RX",key_ink(hue,down),0);
                key_icon(x+5,y,radio.on?pause:play,false,key_ink(hue,down));
                return;
            }
            value=radio.on?"PAUSE":"RESUME";break;
        case 8:value="MHz";break;
        case 9:value=scanning?"STOP":"START";lit|=scanning;hue=scanning?LAP_RED:LAP_GREEN;break;
        case 11:value=links[link_mode];hue=LAP_CYAN;break;
        case 10:value=dmr?"PLAY":say.selected?"ON":"MIC";lit|=!dmr && say.selected;hue=LAP_YELLOW;break;
        }
    } else if(n==3) {
        name="TEXT";value=prefs.compact?"COMPACT":"LARGE";
    } else if(n==5) {
        name="FFT";value=audio_band()?"AUDIO":"RF";
    } else if(n%3!=1) {
        bool prev=n%3==0;
        if(f.h>=4 && f.w>=7) {
            static const uint16_t left[]={0x030,0x060,0x0ff,0x0ff,0x060,0x030};
            static const uint16_t right[]={0x030,0x018,0x3fc,0x3fc,0x018,0x030};
            key_face(f,"",NULL,hue,down);
            key_icon(f.x+(f.w-5)/2,f.y+(f.h-2)/2,prev?left:right,false,key_ink(hue,down));
        } else key_face(f,prev?"<":">",NULL,hue,down);
        return;
    } else if(n==1) {
        name="LIGHT";value=shades[prefs.light];lit|=prefs.light!=0;
        hue=prefs.light?inks[prefs.light]:LAP_CYAN;
    } else if(n==7) {
        name="ZOOM";snprintf(v,sizeof v,"%uX",1u<<prefs.zoom);value=v;
    } else {
        name="TIME";snprintf(v,sizeof v,"%u MS",scope_samples()/16);value=v;
    }
    if(page==DISPLAY && !prefs.compact && f.h>=4 && value) {
        int len=(int)strlen(name)*2, val=(int)strlen(value)*2;
        if(len+val+4<=f.w) {
            key_face(f,"",NULL,hue,lit);
            int x=f.x+(f.w-len-val-2)/2,y=f.y+(f.h-2)/2;
            legend(x,y,name,key_ink(hue,lit),0);
            legend(x+len+2,y,value,lit?LAP_UI_TEXT:ATTR(LAP_YELLOW),0);
            return;
        }
    }
    key_face(f,name,value,hue,lit);
}
/* Two rows inside a four-cell key. SDK big glyphs need five rows
   before the frame. Sextants keep the short legends readable. */
static void numeral(int x,int y,int digit,uint8_t ink) {
    static const uint8_t mask[10][6]={
        {62,99,99,99,99,62},{12,28,60,12,12,63},{62,99,6,28,48,127},
        {126,3,30,3,99,62},{6,14,30,54,127,6},{127,96,126,3,99,62},
        {30,48,126,99,99,62},{127,3,6,12,24,24},{62,99,62,99,99,62},
        {62,99,99,63,6,60}
    };
    for(int j=0;j<2;j++) for(int i=0;i<4;i++) {
        int bits=0;
        for(int r=0;r<3;r++) {
            unsigned row=mask[digit][j*3+r];
            if(row&(64u>>(2*i))) bits|=1<<(2*r);
            if(row&(32u>>(2*i))) bits|=2<<(2*r);
        }
        lap_put_cell(x+i,y+j,LAP_SEXT(bits),ink);
    }
}
static bool tts_send_ready(void) {
    if(!tx_enabled) return false;
    if(dmr) return say.selected && say.handle>0 && say.length>0 &&
        say.length<=DMR_TTS_MAX_SAMPLES && !dmr_tx_block_reason();
    return !auto_page && say.selected && !ptt_block_reason(true) && ptt_radio_index()>=0;
}
#include "message_panel.h"
static void keypad(uint32_t now) {
    static const char *const pages[]={"KEYS","VOICE","TTS"};
    static const char *const modes[]={"FFT","WAVE","DATA"};
    static const uint8_t page_hues[]={LAP_CYAN,LAP_GREEN,LAP_YELLOW};
    static const uint8_t mode_hues[]={LAP_GREEN,LAP_GREEN,LAP_GREEN};
    tabs(strip,pages,page_hues,3,primary_tab());
    if(page!=MESSAGES) tabs(views,modes,mode_hues,3,prefs.view);
    if(page==MIX)mix_panel();
    if(pressed>=0 && now-press_at>=150) pressed=-1;
    for(int i=0;i<COUNT;i++) {
        if(page==MIX && i!=TX)continue;
        face_t f=panel_face(i);
        if(f.w<1 || f.h<1) continue;
        bool down=pressed==i;
        if(i==TX) {
            f=tx_face();
            face_t mic=mic_face();
            if(!tx_enabled) {
                if(mic.h) paint_key(mic,"MIC",NULL,LAP_GREEN,false,true);
                paint_key(f,f.w>=8?"TX OFF":"OFF",NULL,LAP_YELLOW,false,true);
                continue;
            }
            if(dmr) {
                const char *label=ptt.dmr_live?(ptt.mic<0?"ENDING":ptt.live?"ON AIR":"STARTING"):
                    ptt.mic?"STOP":page==MESSAGES?
                    (!bench.source || !bench.destination?"SET IDs":f.w>=12?"SEND TTS":"SEND"):f.w>=10?"HOLD TX":"TX";
                bool ready=page==MESSAGES?tts_send_ready():!dmr_tx_block_reason();
                paint_key(f,label,NULL,ptt.mic || ready?LAP_RED:LAP_YELLOW,ptt.mic,true);
                continue;
            }
            if(mic.h) paint_key(mic,"MIC",NULL,LAP_GREEN,false,true);
            if((ptt.mic && ptt.clip) || automatic.stage) {
                paint_key(f,automatic.stage?"STOP":f.w>=17?"HOLD TO SEND":"HOLD",NULL,LAP_RED,true,true);
                continue;
            }
            if(page==MESSAGES) {
                paint_key(f,hold_clip()?(f.w>=12?"HOLD TTS":"HOLD"):(f.w>=18?"SEND TTS":"SEND"),NULL,tts_send_ready()?LAP_RED:LAP_WHITE,false,true);
                continue;
            }
            if(!prefs.compact && f.h>=9 && f.w>=13) {
                int mid=f.x+(f.w-1)/2;
                lap_ui_face(f.x,f.y,f.w,f.h,1,0,"",NULL,LAP_RED,ptt.live);
                uint8_t ink=key_ink(LAP_RED,ptt.live);
                lap_big_char(mid-3,f.y+(f.h-7)/2,'T',ink);
                lap_big_char(mid+1,f.y+(f.h-7)/2,'X',ink);
                lap_put_str(mid-3,f.y+f.h-2,ptt.live?"ON AIR":ptt.mic?" MIC  ":" HOLD ",ink);
            } else key_face(f,ptt.live?"ON AIR":"HOLD TX",NULL,LAP_RED,ptt.live);
            continue;
        }
        if(i>=ONE && page==MESSAGES) {message_face(i-ONE,f,down);continue;}
        if(i>=ONE && page!=DIGITS) { controls(i,f,down);continue; }
        char number[2]={0};
        const char *name=NULL,*value=NULL;
        int hue=LAP_CYAN;
        switch(i) {
        case MENU:
            name=page==MESSAGES && automatic.armed?"OFF":first>=0?"OK":
                dmr && page==VOICE?(f.w>=9?"DMR TX":"DMR"):"MENU";
            hue=automatic.armed?LAP_RED:LAP_YELLOW;
            break;
        case UP:case DOWN:step_key(f,i==UP,down);continue;
        case EXIT:name=auto_page?"BACK":first>=0?"CLR":scanning?"STOP":"EXIT";hue=scanning?LAP_RED:LAP_CYAN;break;
        case STAR:
            name=f.h>=4?(dmr?"* DATA":scanning?"* STOP":"* SCAN"):"*";
            value=f.h>=4?NULL:dmr?"DATA":scanning?"STOP":"SCAN";
            hue=scanning?LAP_RED:LAP_GREEN;break;
        case HASH:name=f.h>=4?"# A/B":"#";value=f.h>=4?NULL:"A/B";hue=LAP_YELLOW;break;
        default:number[0]=i==ZERO?'0':'1'+i-ONE;name=number;break;
        }
        bool big=!prefs.compact && number[0] && f.h>=4 && f.w>=7;
        key_face(f,big?"":name,value,hue,down||(i==STAR && scanning));
        if(big) numeral(f.x+(f.w-4)/2,f.y+(f.h-2)/2,*name-'0',key_ink(hue,down));
    }
}
static void draw(void) {
    uint32_t now=lap_millis();
    int w=lap_cols(),h=lap_rows();
    layout(w,h);
    swipe_panel();
    poll_book();poll_id();
    if(!ptt.mic) {poll_rules();say_poll();}
    mix_drag();
    ptt_step(lap_millis());
    if(!ptt.mic) clip_tick();
    if(!ptt.mic || together) pump();
    if(together && (!rtl || !radio.h || !seen || lap_millis()-last_data>250))
        ptt_end("RTL RX lost",true);
    now=lap_millis();
    if(notice && now-notice_at>1700) notice=NULL;
    if(first>=0 && now-digit_at>=1800) {
        if(first>0) tune(first,true);
        first=-1;
    }
    lap_clear(LAP_UI_TEXT);
    if(editing) {
        lap_ui_freq_pad(0,0,w,h,entry,invalid);
        return;
    }
    if(book_job<0) display_flush();
    if(page!=MESSAGES) waterfall();
    if(page==MESSAGES) message_panel(plot);
    else if(ptt.dmr_live && plot.h>=6) {
        lap_ui_bezel(0,plot.y,plot.w,plot.h," DMR PTT ");
        lap_printf(2,plot.y+1,ATTR(LAP_YELLOW),"ID %u > %u",
                   (unsigned)bench.source,(unsigned)bench.destination);
        lap_printf(2,plot.y+2,LAP_UI_TEXT,"CC %d  %d dBm",(int)bench.cc,(int)bench.dbm);
    } else if(ptt.mic && !together && plot.h>=6) {
        lap_ui_bezel(0,plot.y,plot.w,plot.h,ptt.clip?" TTS / 16 kHz ":" MICROPHONE / 16 kHz ");
        trace(2,plot.y+1,plot.w-4,plot.h-2);
    } else if(dmr && prefs.view==DATA)dmr_data(plot);
    else if(digital && prefs.view==DATA)p25_data(plot);
    else instrument(plot.w,plot.y,plot.h,now);
    if(!dmr && page!=MESSAGES && say.selected && say.length && plot.w>=32 && plot.h>=6 && !passing && !together && (ptt.mic || prefs.view!=DATA))
        lap_printf(2,plot.y+1,ATTR(LAP_YELLOW),"TTS  %.22s",say.text);
    display(glass_w,body,now);
    if(page!=MESSAGES) live_panel(faces[TX],now);
    keypad(now);
}
