/* SPDX-License-Identifier: GPL-3.0-or-later
 * Shared by the two SD apps and the SUB-GHZ module. Keep samples in the
 * caller. Only the measured envelope crosses back to the coprocessor. */
#pragma once
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef C6_MODULE
#include "../../components/lakeshark/radio/c6_client.h"
typedef ls_btn_t burst_key_t;
#if CONFIG_LS_C6_SDR
#include "esp_heap_caps.h"
#define burst_alloc() heap_caps_malloc(4*LAP_C6_PAIRS,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)
#define burst_rx(p) ls_c6_request(C6_TOOLS,p)
#define burst_read(i,l) ls_c6_poll(C6_TOOLS,i,l)
#define burst_tx(p) ls_c6_send(C6_TOOLS,p)
#define burst_result(r) ls_c6_result(C6_TOOLS,r)
#define burst_stop() ls_c6_close(C6_TOOLS)
#else
#define burst_alloc() malloc(4*LAP_C6_PAIRS)
#define burst_rx(p) ((void)(p),LAP_RX_ENODEV)
#define burst_read(i,l) ((void)(i),(void)(l),LAP_RX_ENODEV)
#define burst_tx(p) ((void)(p),LAP_RX_ENODEV)
#define burst_result(r) ((void)(r),LAP_RX_ENODEV)
#define burst_stop() ((void)0)
#endif
#else
#include "lakeshark_ui.h"
typedef lap_btn_t burst_key_t;
#define burst_alloc() malloc(4*LAP_C6_PAIRS)
#define burst_rx(p) lap_c6_start(p)
#define burst_read(i,l) lap_c6_read(i,LAP_C6_PAIRS,l)
#define burst_tx(p) lap_c6_tx(p)
#define burst_result(r) lap_c6_result(r)
#define burst_stop() lap_c6_stop()
#endif

enum { BURST_CAPTURE, BURST_TONE, BURST_SWEEP, BURST_EDIT };
static struct {
    int16_t *iq;
    bool active, lab, have, sending, recording, edit;
    unsigned mode, point, scans;
    uint32_t captured_us;
    int error;
    lap_c6_tx_t plan;
    lap_c6_result_t report;
    burst_key_t keys[8];
    char value[8][16], note[52];
} burst;

static void burst_cancel(void)
{
    if(burst.sending || burst.recording)burst_stop();
    burst.sending=burst.recording=false;
    free(burst.iq);
    burst.iq=NULL;
}
static void burst_leave(void)
{
    burst_cancel();
    burst.active=false;
}

static void burst_mode(unsigned mode)
{
    burst.mode=mode;
    burst.have=burst.edit=false;
    burst.error=0;
    burst.note[0]=0;
    burst.plan.count=mode==BURST_EDIT?32:0;
    burst.plan.dwell_us=mode==BURST_EDIT?1024:5000;
    burst.plan.steps=mode==BURST_SWEEP?14-burst.plan.channel:1;
    burst.plan.repeats=1;
    burst.point=0;
    memset(burst.plan.envelope,12,sizeof(burst.plan.envelope));
}

static void burst_open(bool lab)
{
    burst_leave();
    memset(&burst,0,sizeof(burst));
    burst.active=true;
    burst.lab=lab;
    burst.plan.channel=1;
    burst.plan.backoff_db=20;
    burst_mode(lab?BURST_TONE:BURST_CAPTURE);
}

#include "lap_c6_envelope.h"

static bool burst_measure(const int16_t *iq,const lap_c6_look_t *l)
{
    float span;
    if(!lap_c6_envelope(&burst.plan,iq,l,&span))return false;
    burst.captured_us=l->device_us;
    burst.have=true;
    snprintf(burst.note,sizeof(burst.note),"992 us   %.0f dB span   #%u",span,burst.scans);
    return true;
}

static void burst_poll(void)
{
    if(burst.recording){
        lap_c6_look_t l={0};
        int n=burst_read(burst.iq,&l);
        if(n<0){burst.error=n;burst_cancel();}
        else if(n>0){
            burst.scans++;
            if(burst_measure(burst.iq,&l))burst_cancel();
            else if(burst.scans>=64){
                strcpy(burst.note,"No clean burst in 64 looks");
                burst_cancel();
            } else snprintf(burst.note,sizeof(burst.note),"Look %u / 64   %s",burst.scans,l.clipped?"clipped":"waiting");
        }
    } else if(burst.sending){
        lap_c6_result_t r={0};
        int n=burst_result(&r);
        if(n<0){burst.error=n;burst_cancel();}
        else if(n){
            burst.report=r;
            snprintf(burst.note,sizeof(burst.note),"%u sent   %u us elapsed",
                     (unsigned)r.bursts,(unsigned)(r.off_us-r.first_us));
            burst_cancel();
        }
    }
}

static bool burst_action(char key)
{
    lap_c6_tx_t *p=&burst.plan;
    if(key=='b'){
        if(burst.edit)burst.edit=false;
        else burst_leave();
        return true;
    }
    if(burst.sending || burst.recording){
        if(key=='x'){burst_cancel();strcpy(burst.note,"Stop requested");}
        return true;
    }
    if(burst.edit){
        if(key=='n')burst.point=(burst.point+1)%8;
        if(key=='a')burst.point=(burst.point+7)%8;
        int db=p->envelope[burst.point*4];
        if(key=='u' && db>=3)db-=3;
        if(key=='d' && db<=21)db+=3;
        memset(p->envelope+burst.point*4,db,4);
        return true;
    }
    if(!key)return true;
    burst.error=0;
    burst.note[0]=0;
    if(key=='m' && burst.lab)burst_mode((burst.mode+1)%4);
    if(key=='e' && burst.mode==BURST_EDIT)burst.edit=true;
    if(key=='c'){
        p->channel=p->channel%13+1;
        burst_mode(burst.mode);
    }
    if(key=='p')p->backoff_db=p->backoff_db==16?20:p->backoff_db-2;
    if(key=='r'){
        unsigned max=300000u/(p->steps*(10000u+p->dwell_us));
        p->repeats=p->repeats>=max || p->repeats==8?1:p->repeats+1;
    }
    if(key=='t' && burst.mode==BURST_TONE){
        p->dwell_us=p->dwell_us==5000?10000:p->dwell_us==10000?25000:p->dwell_us==25000?50000:5000;
        p->repeats=1;
    }
    if(key=='l' && burst.mode==BURST_CAPTURE){
        burst.have=false;
        burst.scans=0;
        burst.iq=burst_alloc();
        lap_c6_plan_t q={.center_hz=(2407u+5u*p->channel)*1000000u,
                         .steps=1,.rate_hz=16000000,.gain=40};
        burst.error=burst.iq?burst_rx(&q):LAP_RX_ENOMEM;
        if(burst.error)burst_cancel();
        else burst.recording=true;
    }
    if(key=='s' && (burst.mode!=BURST_CAPTURE || burst.have)){
        lap_c6_tx_t plan=*p;
        burst.error=burst_tx(&plan);
        burst.sending=!burst.error;
    }
    return true;
}

static const char *burst_status(void)
{
    switch(burst.error){
    case 0:break;
    case LAP_RX_ENODEV:return "C6 unavailable";
    case LAP_RX_EBUSY:return "Busy or cooling down";
    case LAP_RX_EACCES:return "Radio permission denied";
    case LAP_RX_ENOMEM:return "No sample memory";
    case LAP_RX_EUNSUPPORTED:return "C6 refused this plan";
    default:return "Link or radio fault";
    }
    if(burst.sending)return "Waiting for C6";
    if(burst.note[0])return burst.note;
    if(burst.recording)return "Waiting for samples";
    if(burst.mode==BURST_CAPTURE && !burst.have)return "No burst recorded";
    return "Ready";
}

#ifdef C6_MODULE
static void burst_draw(tui_surface *sf,tui_rect area)
{
    int w=area.w,h=area.h;
#define B_TEXT(bx,by,t,at) tui_put_str(sf,area,area.x+(bx),area.y+(by),t,at)
#else
static void burst_draw(void)
{
    int w=lap_cols(),h=lap_rows();
    lap_clear(LAP_ATTR(LAP_WHITE,LAP_BLACK));
#define B_TEXT(x,y,t,at) lap_put_str(x,y,t,at)
#endif
    burst_poll();
    static const char *const modes[]={"ENVELOPE","CARRIER","STEP SWEEP","CUSTOM AM"};
    bool busy=burst.sending || burst.recording;
    lap_c6_tx_t *p=&burst.plan;
    burst_key_t *k=burst.keys;
    char (*v)[16]=burst.value;
    unsigned mhz=2407+5*p->channel;
    int n=0;
#define B_KEY(label,val,ch,on,dim) k[n++]=(burst_key_t){label,val,ch,on,dim,false}
    B_KEY(burst.edit?"DONE":"BACK",NULL,'b',false,false);
    if(busy){B_KEY("STOP",NULL,'x',true,false);}
    else if(burst.edit){
        B_KEY("RAISE","3 dB",'u',false,false);
        B_KEY("NEXT",NULL,'n',false,false);
        B_KEY("LOWER","3 dB",'d',false,false);
        B_KEY("PREV",NULL,'a',false,false);
    } else {
        if(burst.lab){B_KEY("MODE",NULL,'m',false,false);}
        snprintf(v[0],16,"%u MHz",mhz);
        B_KEY("CHANNEL",v[0],'c',false,false);
        if(burst.mode==BURST_CAPTURE){B_KEY("RECORD",NULL,'l',false,false);}
        if(burst.mode==BURST_EDIT){B_KEY("EDIT",NULL,'e',false,false);}
        B_KEY(burst.mode==BURST_CAPTURE?"REPLAY":"SEND",NULL,'s',true,burst.mode==BURST_CAPTURE && !burst.have);
        snprintf(v[1],16,"-%u dB",p->backoff_db);
        B_KEY("POWER",v[1],'p',false,false);
        snprintf(v[2],16,"x%u",p->repeats);
        B_KEY("REPEAT",v[2],'r',false,false);
        if(burst.mode==BURST_TONE){
            snprintf(v[3],16,"%u ms",p->dwell_us/1000);
            B_KEY("LENGTH",v[3],'t',false,false);
        }
    }
#undef B_KEY
    burst.keys[n].key=0;
#ifdef C6_MODULE
    int rows=w>=72?1:(n+1)/2,kh=rows*(h>=27?4:2);
    ls_btn_bar_grid_slot(sf,tui_rect_make(area.x,area.y+h-kh,w,kh),k,n,-1,LS_BTN_SLOT_SCREEN,rows,NULL);
#else
    int kh=lap_ui_keys_rows(n);
    lap_ui_keys(0,h-kh,w,kh,k,n,-1);
#endif
    int end=h-kh;
    if(w<24 || end<12)return;
    char line[160];
    snprintf(line,sizeof(line)," C6 / %s ",modes[burst.mode]);
    B_TEXT(1,0,line,LAP_ATTR(LAP_BLACK,LAP_CYAN|LAP_BRIGHT));
    if(burst.mode==BURST_SWEEP)snprintf(line,sizeof(line),"%u..2472 MHz   %u x 5 ms",mhz,p->steps);
    else if(burst.mode==BURST_CAPTURE && !burst.have)snprintf(line,sizeof(line),"%u MHz   16 MS/s   gain 40",mhz);
    else snprintf(line,sizeof(line),"%u MHz   %u us   x%u",mhz,p->dwell_us,p->repeats);
    B_TEXT(1,2,line,LAP_ATTR(LAP_WHITE|LAP_BRIGHT,LAP_BLACK));
    const char *detail=burst.mode==BURST_CAPTURE?"Amplitude only / 32 us":burst.mode==BURST_EDIT?"8 levels / 128 us each":
        burst.mode==BURST_SWEEP?"5 MHz steps / 10 ms gaps":"Single tone";
    if(burst.edit){
        snprintf(line,sizeof(line),"Point %u / 8    -%u dB",burst.point+1,p->envelope[burst.point*4]);
        detail=line;
    }
    B_TEXT(1,3,detail,LAP_ATTR(LAP_YELLOW,LAP_BLACK));
    const bool empty=burst.mode==BURST_CAPTURE && !burst.have;
    const bool tall=end>=37;
    unsigned total=p->steps*p->repeats;
    if(tall){
        B_TEXT(1,8,empty?" TRIGGER ":" PLAN ",LAP_ATTR(LAP_BLACK,LAP_YELLOW|LAP_BRIGHT));
        if(empty)strcpy(line,"64 looks max   10 dB minimum span");
        else snprintf(line,sizeof(line),"%u us on   %u gaps of 10 ms",p->dwell_us*total,total-1);
        B_TEXT(1,10,line,LAP_ATTR(LAP_WHITE|LAP_BRIGHT,LAP_BLACK));
        if(empty)strcpy(line,"31 points   512 pairs per point");
        else if(burst.mode==BURST_SWEEP)snprintf(line,sizeof(line),"CH %02u..13   %u pass%s",p->channel,p->repeats,p->repeats==1?"":"es");
        else if(burst.mode==BURST_EDIT)strcpy(line,"Additional attenuation per point");
        else if(burst.mode==BURST_CAPTURE)snprintf(line,sizeof(line),"C6 clock %u us", (unsigned)burst.captured_us);
        else strcpy(line,"Single channel   2 s cooldown");
        B_TEXT(1,12,line,LAP_ATTR(LAP_WHITE,LAP_BLACK));
    }
    int width=w-4;
    if(width>150)width=150;
    int height=end-10;
    if(height>16)height=16;
    int top=5+(end-9-height)/2;
    if(end>=21){
        snprintf(line,sizeof(line),"Backoff %u dB   %u burst%s",p->backoff_db,
                 p->steps*p->repeats,p->steps*p->repeats==1?"":"s");
        B_TEXT(1,5,line,LAP_ATTR(LAP_CYAN,LAP_BLACK));
        top=7+(end-11-height)/2;
    }
    if(tall){top=16;height=end-top-10;if(height>24)height=24;}
    if(top+height>end-4)top=end-4-height;
    if(!tall && end>=21 && top<=5){top=7;height=end-11;}
    for(int y=0;y<height;y++){
        for(int x=0;x<width;x++){
            unsigned i=x*32/width;
            int level=burst.mode==BURST_SWEEP?((x*p->steps/width+1)*height-1)/p->steps:
                p->count?(24-p->envelope[x*p->count/width])*(height-1)/24:height-1;
            char mark=y==height-1?'-':x%8==0?'.':' ';
            if(burst.mode!=BURST_CAPTURE || burst.have){
                if(height-1-y==level)mark='=';
                else if(height-1-y<level)mark=burst.edit && i/4==burst.point?'#':y%2==0 && x%2==0?'.':' ';
            }
            line[x]=mark;
        }
        line[width]=0;
        B_TEXT(2,top+y,line,LAP_ATTR((empty?LAP_BLACK:LAP_GREEN)|LAP_BRIGHT,LAP_BLACK));
        if(empty && y==height/2)
            B_TEXT((w-18)/2,top+y,"  NO SAMPLES YET  ",LAP_ATTR(LAP_BLACK,LAP_WHITE));
    }
    if(height>0){
        snprintf(line,sizeof(line),"%s",burst.mode==BURST_CAPTURE && !burst.have?"0                 992 us":
            burst.mode==BURST_SWEEP?"Channel / time":burst.mode==BURST_TONE?"Carrier / time":"Relative amplitude / time");
        B_TEXT(2,top+height,line,LAP_ATTR(LAP_CYAN,LAP_BLACK));
    }
    if(tall){
        B_TEXT(1,end-7," C6 STATUS ",LAP_ATTR(LAP_BLACK,LAP_CYAN|LAP_BRIGHT));
        const char *what=burst.mode==BURST_CAPTURE?"Replay keeps amplitude only":
                         burst.mode==BURST_EDIT?"32 us per gain update":"Channel spacing 5 MHz";
        B_TEXT(1,end-5,what,LAP_ATTR(LAP_WHITE,LAP_BLACK));
    }
    B_TEXT(1,end-2,burst_status(),LAP_ATTR((burst.error?LAP_RED:LAP_YELLOW)|LAP_BRIGHT,LAP_BLACK));
    if(!busy)B_TEXT(1,end-1,"Wi-Fi and BLE may pause",LAP_ATTR(LAP_WHITE,LAP_BLACK));
#undef B_TEXT
}

static bool burst_touch(int x,int y)
{
#ifdef C6_MODULE
    int i=ls_btn_hit(x,y);
#else
    int i=lap_ui_key_hit(x,y);
#endif
    return i>=0 && i<8?burst_action(burst.keys[i].key):true;
}
