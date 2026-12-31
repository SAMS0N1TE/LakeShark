/* SPDX-License-Identifier: GPL-3.0-only
 * The glass and the instrument bay. Everything shown was measured or set. */
#include "hops.h"
static void code_text(char *a,int size,int i) {
    if(st.mode==FM) {
        const int t=star_ctcss_dhz(L.tone[i]);
        if(L.tone[i]) snprintf(a,size,"CT %d.%d",t/10,t%10); else snprintf(a,size,"CT OFF");
    } else if(st.mode==P25) snprintf(a,size,"NAC %03X",st.nac);
    else if(dmr) snprintf(a,size,"CC %d",st.cc);
    else snprintf(a,size,"GROUP %d",st.group);
}
static void line(int i) {
    const bool live=bank==i;
    const int w=glass.w,y=line_ys[i],line_h=line_hs[i];
    const uint32_t hz=line_hz(i);
    char number[12],code[16];
    snprintf(number,sizeof number,"%03u.%05u",(unsigned)(hz/1000000),(unsigned)(hz%1000000/10));
    code_text(code,sizeof code,i);
    const int bg=prefs.light?inks[prefs.light]|(live?LAP_BRIGHT:0):LAP_BLACK;
    const uint8_t ink=bg?LAP_ATTR(LAP_BLACK,bg):live?ATTR(LAP_CYAN):LAP_UI_DIM;
    if(bg) lap_fill(1,y,w-2,line_h,' ',ink);
    const bool second_here=ears.h>0 && !linked && st.second==EAR_DUAL && !live;
    if(line_h<5) {
        const int m=y+(line_h-1)/2;
        char where[16];
        if(L.vfo[i]) strcpy(where,"VFO"); else snprintf(where,sizeof where,"%s %02d",plans[L.plan[i]].label,L.ch[i]);
        lap_printf(2,m,ink,"%c%c %s %s",live?'>':second_here?'+':' ',i+'A',number,where);
        if(w>=36) lap_put_str(w-2-(int)strlen(code),m,code,ink);
        return;
    }
    const int top=y+(line_h-5)/2,x=w<50?5:(w-30)/2-2;
    lap_printf(2,top+2,bg?ink:live?LAP_ATTR(LAP_BLACK,LAP_UI_LIVE):LAP_UI_DIM," %c ",i+'A');
    if(live && w>=50) lap_put_cell(5,top+2,'>',ink);
    const bool sends=tx_line()==i;
    if(st.split) lap_put_str(2,top,live?"RX":"TX",ink);
    if(second_here) lap_put_str(2,top+4,second.passing?"RTL <":"RTL",ink);
    (void)sends;
    for(int j=0;j<7;j++) {
        if(j==3) lap_put_cell(x+12,top+4,LAP_QUAD(1,1,0,0),ink);
        else lcd_digit(x+j*4-(j>3?2:0),top,number[j]-'0',ink);
    }
    lap_put_str(x+26,top+3,number+7,ink);
    const int right=w-13;
    if(L.vfo[i]) {
        lap_put_str(right,top,"VFO",ink);
        lap_printf(right,top+2,ink,"%s kHz",steps[L.step[i]].label);
    } else {
        lap_put_str(right,top,plans[L.plan[i]].name,ink);
        lap_printf(right,top+2,ink,"CH %02d",L.ch[i]);
    }
    lap_put_str(right,top+4,code,ink);
}
static const char *headline(uint32_t now,uint8_t *ink) {
    static char a[48];
    *ink=ATTR(LAP_CYAN);
    if(ptt.mic) {
        *ink=ATTR(LAP_RED);
        if(!ptt.live) return st.mode==P25 && ptt.clip?"ENCODING":"STARTING";
        snprintf(a,sizeof a,"%s  %u.%us",ptt.ending && coded_out==coded?"ENDING":"ON AIR",(unsigned)((now-ptt.air_at)/1000),(unsigned)((now-ptt.air_at)/100%10));
        return a;
    }
    if(notice) {*ink=ATTR(LAP_YELLOW);return notice;}
    if(automatic.armed) {*ink=ATTR(LAP_YELLOW);return auto_status(now);}
    if(wanted) {*ink=ATTR(LAP_YELLOW);return "Preparing speech";}
    if(replaying) {snprintf(a,sizeof a,"REPLAY  %s",tape_name);*ink=ATTR(LAP_MAGENTA);return a;}
    if(second.passing && ears.tap && st.second && talking==FROM_USB && now-talked_at<400) {
        snprintf(a,sizeof a,"RTL PLAYS %s",tape_name);*ink=ATTR(LAP_MAGENTA);return a;
    }
    /* The receiver lets go of a foreign call and finds it again as long as it lasts. */
    if(st.mode==LONG && !wire.unit && wire.foreign_at && now-wire.foreign_at<3500) {*ink=ATTR(LAP_YELLOW);return "OTHER KEY OR GROUP";}
    if(passing) {
        *ink=ATTR(LAP_GREEN);
        if(linked && wire.unit) {snprintf(a,sizeof a,keyed?"PRIVATE CALL ID %u":"RECEIVING ID %u",(unsigned)wire.unit);return a;}
        if(st.mode==LONG && wire.far.seal==LAP_LONG_JOINING) return "JOINING PRIVATE CALL";
        if(digital && digi.unit) {snprintf(a,sizeof a,"RECEIVING ID %u",(unsigned)(digi.unit&0xffffff));return a;}
        return linked && keyed?"PRIVATE CALL":"RECEIVING";
    }
    if(scanning) {*ink=ATTR(LAP_GREEN);return locked?"SCAN HOLDS":"SCANNING";}
    const char *name=name_typed(now);
    if(name) {*ink=ATTR(LAP_WHITE);return name;}
    return status;
}
static void draw_glass(uint32_t now) {
    const int w=glass.w,h=glass.h;
    line_hs[0]=line_hs[1]=0;
    if(w<24 || h<5) {
        lap_printf(0,0,LAP_UI_TEXT,"%c %u.%04u",bank+'A',(unsigned)(rx_hz()/1000000),(unsigned)(rx_hz()%1000000/100));
        return;
    }
    char title[24];
    snprintf(title,sizeof title," %s ",mode_name(st.mode));
    const bool tight=h==7 && w>=46;      /* no row to spare for a frame */
    if(!tight) lap_ui_bezel(0,0,w,h,title);
    int x=w-2;
    if(!tight && ears.present && w>=34) {
        const bool on=ears.h>0 && ears.ready;
        x-=5;lap_put_str(x,0," RTL ",on?ATTR(LAP_GREEN):LAP_UI_DIM);
    }
    onboard();
    const char *name=main_usb() || listen_only?"":lr_board?" LR2021 ":" SX1262 ";
    if(*name && w>=34 && !tight) {x-=(int)strlen(name)+1;lap_put_str(x,0,name,ATTR(LAP_YELLOW));}
    const int top=h>=17?2:!tight;
    /* A short glass has room for one line in large digits: the live one. */
    const int even=h>=19?7:h>=17?6:1;
    line_hs[bank]=even>1?even:h>=7 && w>=46?h>=10?6:5:h>=9?2:1;
    line_hs[1-bank]=even>1?even:h>=11 || h==9?2:1;
    line_ys[bank]=even>1?top+bank*even:top;
    line_ys[1-bank]=even>1?top+(1-bank)*even:top+line_hs[bank];
    line(0);line(1);
    int y=top+line_hs[0]+line_hs[1];
    uint8_t ink;
    const char *head=headline(now,&ink);
    const int text=top>1?1:y<=h-2?h-2:h-1;
    if(tight) lap_printf(1,text,ink,"%s  %.*s",mode_name(st.mode),w-22,head);
    else lap_printf(2,text,ink,"%.*s",w-16,head);
    if(!audible) lap_put_str(w-8,text,"MUTED",ATTR(LAP_RED));
    if(text==h-1) lap_hline(w-16,text,16,' ',LAP_UI_DIM);
    if(y>h-1) return;
    /* Signal: how far the channel stands over the noise. */
    float frac=0;char value[16]="";
    if(ptt.mic) {
        frac=ptt.peak/32768.f;snprintf(value,sizeof value,"%d dBm",st.dbm);
    } else if(st.mode==LONG) {
        if(wire.got && now-wire.heard_at<600) {frac=far_margin()/15.f;snprintf(value,sizeof value,"+%d dB",far_margin());}
    } else if(linked) {
        if(wire.got && now-wire.heard_at<600) {frac=(wire.rssi+120)/90.f;snprintf(value,sizeof value,"%d dBm",wire.rssi);}
    } else if(seen) {
        static int q;static uint32_t q_at;
        if(now-q_at>300) {q=(int)main_ear.quality;q_at=now;}
        frac=main_ear.quality/50.f;snprintf(value,sizeof value,"C/N %d",q);
    }
    static float shown;                   /* quick up, slow down */
    frac=frac<0?0:frac>1?1:frac;
    shown+=(frac>shown?.5f:.12f)*(frac-shown);
    if(y==text) {lap_put_str(w-2-(int)strlen(value)-(audible?0:7),y,value,LAP_UI_DIM);return;}
    lap_put_str(2,y,ptt.mic?"MIC":"SIG",ATTR(LAP_CYAN));
    lap_ui_bargraph(6,y,w-18,h-1-y>=2 && top>1?2:1,shown,-1);
    lap_put_str(w-2-(int)strlen(value),y,value,ATTR(LAP_YELLOW));
}
/* ---- the bay ----------------------------------------------------------- */
static void burst_row(int x,int y,int w,const char *log,unsigned count) {
    int n=count>32?32:(int)count;
    if(n>w) n=w;
    for(int i=0;i<n;i++) {
        const char c=log[(count-n+i)%32];
        lap_put_cell(x+i,y,c,c=='='?ATTR(LAP_GREEN):c=='X' || c=='-'?ATTR(LAP_RED):ATTR(LAP_YELLOW));
    }
}
static void field(int x,int y,const char *name,const char *value,uint8_t hue) {
    lap_put_str(x,y,name,LAP_UI_DIM);
    lap_put_str(x+(int)strlen(name)+1,y,value,ATTR(hue));
}
static void level_history(int x,int y,int w,int h) {
    int v[BARS];
    int n=levels<BARS?(int)levels:BARS;
    if(n>w) n=w;
    for(int i=0;i<n;i++) {const int q=level_hist[(levels-n+i)%BARS];v[i]=q==LEVEL_GAP || q<0?0:q>50?50:q;}
    if(n>0 && h>0) lap_ui_sparkline(x+w-n,y,n,h,v,n,50,-1);
}
static void call_view(face_t f,uint32_t now) {
    char a[40];
    const int x=f.x+2,w=f.w-4,half=x+w/2;
    int y=f.y+1;
    const int end=f.y+f.h-1;
    if(linked) {
        const bool far=st.mode==LONG;
        if(far?!wire.got && !wire.lost:!wire.unit) {lap_put_str(x,y,"No call yet",LAP_UI_DIM);return;}
        if(wire.unit) snprintf(a,sizeof a,"%u",(unsigned)wire.unit); else strcpy(a,"--");field(x,y,"FROM ID",a,LAP_CYAN);
        snprintf(a,sizeof a,"%us ago",(unsigned)((now-wire.heard_at)/1000));field(half,y++,"HEARD",wire.active?"now":a,wire.active?LAP_GREEN:LAP_YELLOW);
        if(far) {snprintf(a,sizeof a,"%d dB",far_margin());field(x,y,"MARGIN",a,LAP_YELLOW);}
        else {snprintf(a,sizeof a,"%d dBm",wire.rssi);field(x,y,"SIGNAL",a,LAP_YELLOW);}
        if(wire.snr!=127) {snprintf(a,sizeof a,"%d dB",wire.snr);field(half,y,"SNR",a,LAP_YELLOW);}
        y++;
        const unsigned all=wire.got+wire.lost;
        snprintf(a,sizeof a,"%u of %u",wire.got,all);field(x,y,far?"BLOCKS":"PACKETS",a,LAP_GREEN);
        snprintf(a,sizeof a,"%u%%",all?100*wire.lost/all:0);field(half,y++,"LOST",a,wire.lost?LAP_RED:LAP_GREEN);
        if(far && y<end) {
            const lap_long_status_t *f=&wire.far;
            if(f->located) snprintf(a,sizeof a,"%.4f %.4f",f->lat_e6*1e-6,f->lon_e6*1e-6); else strcpy(a,"not sent");
            field(x,y++,"FROM",a,f->located?LAP_MAGENTA:LAP_WHITE);
        }
        if(++y<end) burst_row(x,y++,w,wire.marks,wire.got+wire.lost+wire.bad);
        if(end-y>=4) trace(x,y+1,w,end-y-1);
        return;
    }
    if(digital) {
        const lap_p25_stats_t *c=received();
        if(!c) {
            lap_put_str(x,y++,st.mine?"Waiting for own talkgroup":"Waiting for any call",LAP_UI_DIM);
            level_history(x,y+1,w,end-y-2);return;
        }
        const unsigned from=c->unit&0xffffff,to=dmr?c->hdu:c->tg;
        snprintf(a,sizeof a,"%u",from);field(x,y,"FROM ID",from?a:"not sent",from?LAP_CYAN:LAP_UI_DIM);
        snprintf(a,sizeof a,"%u",to);field(half,y++,"TO",to?a:"not sent",to?LAP_CYAN:LAP_UI_DIM);
        if(dmr) {
            snprintf(a,sizeof a,"%u",c->nac&15);field(x,y,"COLOR CODE",a,LAP_YELLOW);
            snprintf(a,sizeof a,"%u",c->duid);field(half,y++,"SLOT",a,LAP_YELLOW);
        } else {
            snprintf(a,sizeof a,"%03X",c->nac);field(x,y,"NAC",a,LAP_YELLOW);
            snprintf(a,sizeof a,"%s",c->alg && c->alg!=0x80?"Encrypted":"Clear");field(half,y++,"VOICE",a,c->alg && c->alg!=0x80?LAP_RED:LAP_GREEN);
        }
        snprintf(a,sizeof a,"%d Hz",c->offset);field(x,y,"OFF BY",a,LAP_YELLOW);
        snprintf(a,sizeof a,"%u",(unsigned)c->errors);field(half,y++,"BIT ERRORS",a,c->errors?LAP_RED:LAP_GREEN);
        if(++y<end) burst_row(x,y++,w,c==&digi?block_log:last_blocks,c->ldu);
        if(end-y>=4) level_history(x,y+1,w,end-y-1);
        return;
    }
    bool on=false;
    const unsigned ms=lap_held_ms(&air,signal_row(),now,&on);
    const int t=star_ctcss_dhz(main_ear.heard);
    snprintf(a,sizeof a,"%d.%d Hz",t/10,t%10);field(x,y,"TONE",main_ear.heard?a:"none",main_ear.heard?LAP_YELLOW:LAP_WHITE);
    snprintf(a,sizeof a,"%u.%us",ms/1000,ms/100%10);if(ms || on) field(half,y,on?"OPEN":"LAST",a,on?LAP_GREEN:LAP_YELLOW);
    y+=2;
    static char names[32][6];static lap_held_line_t rows[32];
    const int n=L.vfo[bank]?1:plans[L.plan[bank]].count;
    for(int i=0;i<n;i++) {snprintf(names[i],sizeof names[i],L.vfo[bank]?"VFO":"CH%02d",i+1);rows[i]=(lap_held_line_t){names[i],LAP_CYAN|LAP_BRIGHT};}
    int used=0;
    if(end-y>=8) used=lap_held_draw(&air,x,y,w,(end-y)/2,rows,n,30000,now);
    y+=used+(used?1:0);
    if(end-y>=2) level_history(x,y,w,end-y);
}
static int band_x(int i,int n,int *width) {
    const int w=plot.w-4,each=w/n;
    *width=each>1?each-(each>3):1;
    return plot.x+2+(w-each*n)/2+i*each;
}
static int band_hit(int x) {
    const int n=band_count();
    for(int i=0,bw;i<n;i++) {
        const int a=band_x(i,n,&bw),b=i+1<n?band_x(i+1,n,&bw):a+(plot.w-4)/n;
        if(x>=a && x<b) return i;
    }
    return -1;
}
static void band_view(face_t f,uint32_t now) {
    const int n=band_count(),h=f.h-5,base=f.y+f.h-4;
    char a[48];
    if(!ears.h || !ears.ready) {
        lap_put_str(f.x+2,f.y+1,!ears.present?"Plug in an RTL-SDR to hear every channel at once":
                    st.second || st.usb?"Opening the RTL":"HEAR, then WATCH starts the RTL",ATTR(LAP_YELLOW));
    } else {
        snprintf(a,sizeof a,"%s  %d open",E.vfo[E.sel]?"AROUND THE VFO":plans[E.plan[E.sel]].name,ears.live);
        lap_put_str(f.x+2,f.y+1,a,ATTR(LAP_CYAN));
        snprintf(a,sizeof a,st.second==EAR_CATCH?(ears.open>=0?"PLAYS CH %02d":"CATCHES ANY"):st.second==EAR_DUAL?"PLAYS LINE %c":"",
                 st.second==EAR_CATCH?ears.open+1:dual_line()+'A');
        lap_put_str(f.x+f.w-2-(int)strlen(a),f.y+1,a,ATTR(LAP_MAGENTA));
    }
    if(h<2) return;
    for(int i=0,bw;i<n;i++) {
        const int x=band_x(i,n,&bw);
        const uint32_t hz=band_hz(i);
        const bool here=hz==rx_hz() && !linked,played=ears.tap==hz && ears.h>0;
        const bool heard=ears.seen_at[i] && now-ears.seen_at[i]<30000;
        const uint8_t ink=here?ATTR(LAP_YELLOW):played?ATTR(LAP_MAGENTA):heard?ATTR(LAP_GREEN):LAP_UI_DIM;
        if(bw>=2) lap_printf(x,base+1,ink,"%02d",i+1);
        else {lap_put_cell(x,base+1,'0'+(i+1)/10,ink);lap_put_cell(x,base+2,'0'+(i+1)%10,ink);}
        if(bw>=2) lap_put_str(x,base+2,here?"^^":played?"<<":"  ",ink);
        if(!ears.ready || !covered(hz)) {lap_hline(x,base,bw,'.',LAP_UI_FAINT);continue;}
        /* One bar and one colour to a channel. It rises quickly, falls slowly
           and starts above the usual movement of the noise. */
        static float shown[32];
        const float want=ears.level_db[i]<4?0:ears.level_db[i]>45?1:(ears.level_db[i]-4)/41;
        shown[i]+=(want>shown[i]?.4f:.08f)*(want-shown[i]);
        const int bars=(int)(shown[i]*h+.5f);
        const bool open=ears.hits[i]>=2 || (ears.seen_at[i] && now-ears.seen_at[i]<800);
        lap_hline(x,base,bw,'_',LAP_UI_FAINT);
        if(bars) for(int k=0;k<bw;k++) lap_vline(x+k,base-bars+1,bars,'|',
            open?ATTR(played?LAP_MAGENTA:LAP_GREEN):LAP_ATTR(LAP_CYAN,LAP_BLACK));
    }
}
static void message_view(face_t f) {
    const int x=f.x+2,w=f.w-4;
    const bool sending=ptt.mic && ptt.clip;
    if(slot>=0) lap_printf(x,f.y+1,ATTR(LAP_YELLOW),"P%d  %s",slot+1,book.slots[slot].name);
    else lap_put_str(x,f.y+1,"DRAFT",ATTR(LAP_YELLOW));
    const char *state=sending?"SENDING":previewing?"PLAYING HERE":say.length?"READY":say.handle?"PREPARING":"EMPTY";
    lap_put_str(x+w-(int)strlen(state),f.y+1,state,sending?ATTR(LAP_RED):say.length?ATTR(LAP_GREEN):ATTR(LAP_YELLOW));
    const char *p=say.text[0]?say.text:"Type a message or choose one below.";
    int y=f.y+2;
    const int last=f.y+f.h-2;
    while(*p && y<last) {
        int n=(int)strlen(p);
        if(n>w) {n=w;while(n && p[n]!=' ') --n;if(!n) n=w;}
        for(int k=0;k<n;k++) lap_put_cell(x+k,y,p[k],say.text[0]?LAP_UI_TEXT:LAP_UI_DIM);
        p+=n;while(*p==' ') p++;
        y++;
    }
    const int half=(last-y)/2,mid=y+half;
    if(inbox>=0) {if(y<=last) lap_printf(x,last,ATTR(LAP_YELLOW),"Routine asks for %s. Tap to load.",requests[inbox]);return;}
    if(half<1 || !say.length) return;
    int pos=sending?(st.mode==P25?heard:say.pos-say_lead()):previewing?played:0;
    pos=pos<0?0:pos>say.length?say.length:pos;
    const uint32_t total=(unsigned)say.length/LAP_WAVE_STEP;
    for(int j=0;j<w;j++) {
        if(!total || (unsigned)(j+1)*total/w>(unsigned)clip_wave.n) continue;
        const lap_mark_t m=lap_wave_at(&clip_wave,j,w,0,total);
        const uint8_t ink=(int64_t)j*say.length<(int64_t)pos*w?ATTR(sending?LAP_RED:LAP_GREEN):m.peak?ATTR(LAP_CYAN):LAP_UI_DIM;
        int n=(m.peak*half+127)/160;if(n>half) n=half;
        lap_put_cell(x+j,mid,m.peak?'|':'.',ink);
        if(n) {lap_vline(x+j,mid-n,n,'|',ink);lap_vline(x+j,mid+1,n,'|',ink);}
    }
}
static void draw_bay(uint32_t now) {
    if(st.mode==LONG) hops_step(now);
    static const char *const names[]={" SPECTRUM "," SOUND "," CALL "," BAND "};
    const face_t f=plot;
    if(page==MESSAGES) {lap_ui_bezel(f.x,f.y,f.w,f.h," MESSAGE ");message_view(f);return;}
    if(hops_on()) {
        const bool fly=hops_fly() && !name_ms(now);
        lap_ui_bezel(f.x,f.y,f.w,f.h,ptt.mic || (fly && wire.far.out)?" STARLIGHT SENDING ":fly?" STARLIGHT RECEIVING ":" STARLIGHT ");
        draw_hops(f,now);return;
    }
    lap_ui_bezel(f.x,f.y,f.w,f.h,ptt.mic && prefs.view!=BAND?(ptt.clip?" SENDING SPEECH ":" MICROPHONE "):names[prefs.view]);
    if(ptt.mic && prefs.view!=BAND) {trace(f.x+2,f.y+1,f.w-4,f.h-2);return;}
    if(prefs.view==FALL) {
        if(!have_plot) {lap_put_str(f.x+2,f.y+1,radio.on?"Waiting for signal data":"Receiver is paused",LAP_UI_DIM);return;}
        const int band=shown_band();
        lap_wf_draw(f.x+1,f.y+1,f.w-2,f.h-3,LAP_WF_MINI);
        char a[40];
        const uint32_t hz=band==SHOW_RTL?ears.line.center:rx_hz();
        if(band==SHOW_AUDIO) snprintf(a,sizeof a,"AUDIO 0 to %u Hz",(LAP_AUDIO_RATE/2)>>prefs.zoom);
        else snprintf(a,sizeof a,"%u.%04u MHz  %u kHz wide",(unsigned)(hz/1000000),(unsigned)(hz%1000000/100),
                      band==SHOW_RTL?1000u:(iq_rate>>(prefs.zoom>(iq_rate==STAR_IQ_RATE?2:1)?1:prefs.zoom))/1000);
        lap_put_str(f.x+2,f.y+f.h-2,a,ATTR(LAP_YELLOW));
    } else if(prefs.view==SCOPE) {
        scope(f.x+1,f.y+1,f.w-2,f.h-3);
        lap_printf(f.x+2,f.y+f.h-2,ATTR(LAP_YELLOW),"%u ms",scope_samples()/16);
        lap_printf(f.x+f.w-12,f.y+f.h-2,ATTR(LAP_CYAN),"PEAK %3u%%",af_now*100/32768);
    } else if(prefs.view==CALL) call_view(f,now);
    else band_view(f,now);
}
