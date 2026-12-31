/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included in the FALLS and SWEEP modules. Each has its own view lifetime.
 * 80 MS/s, centre 28 MHz of three successive looks. */
#include "ls_picker.h"
#include "ls_tui_ui.h"
#include "../../lakeshark/radio/c6_client.h"
#include "../../lakeshark/dsp/spectrum.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if CONFIG_LS_C6_SDR
#include "esp_heap_caps.h"
#endif
enum { WIDE_COLUMNS=168, WIDE_ROWS=96 };
typedef struct {
    int16_t iq[2*LAP_C6_PAIRS];
    spectrum_t fft;
    float db[SPEC_FFT_N];
    int8_t line[WIDE_COLUMNS], peak[WIDE_COLUMNS], history[WIDE_ROWS][WIDE_COLUMNS];
    unsigned rows,next,lost,previous,gap,number;
    bool clipped;
    int error;
} wide_t;
static wide_t *wide;
static bool wide_active;

static void wide_end(void)
{
#if CONFIG_LS_C6_SDR
    ls_c6_close(WIDE_OWNER);
#endif
    free(wide);wide=NULL;wide_active=false;
}

static void wide_choose(int i)
{
    if(i!=1)return;
    wide_end();
    wide_active=true;
#if CONFIG_LS_C6_SDR
    wide=heap_caps_calloc(1,sizeof(*wide),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
    wide=calloc(1,sizeof(*wide));
#endif
    if(!wide)return;
    spectrum_context_init(&wide->fft);
    memset(wide->peak,-120,sizeof(wide->peak));
#if CONFIG_LS_C6_SDR
    lap_c6_plan_t p={.center_hz=2414000000u,.rate_hz=80000000,.gain=42,
                     .step_hz=28000000,.steps=3,.jitter_us=500};
    wide->error=ls_c6_request(WIDE_OWNER,&p);
#endif
}

static void wide_open(const ls_opt_t *o)
{
    (void)o;
    ls_picker_open("C6 / WI-FI + BT PAUSE",wide_choose);
    ls_picker_add("CANCEL","Keep listening"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("2.4 GHz LOOKS","Remote ID and network pause"); ls_picker_as(LS_PICK_DO);
}
#define WIDE_OPT { .label="C6 / 2.4 GHz", .kind=LS_OPT_ACTION, .act=wide_open, .leaves=true }

static void wide_line(wide_t *v,lap_c6_look_t l)
{
    if(l.step>=3 || l.center_hz!=2414000000u+l.step*28000000u || l.rate_hz!=80000000 ||
       l.pairs<SPEC_FFT_N || l.pairs>LAP_C6_PAIRS)return;
    if(l.step==0){v->next=0;v->clipped=false;}
    if(v->next!=l.step || (l.step && l.number!=v->number+1))return;
    v->clipped |= l.clipped;
    v->number=l.number;
    v->lost=l.lost;
    if(v->previous)v->gap=l.device_us-v->previous;
    v->previous=l.device_us;
    spectrum_context_reset(&v->fft);
    for(unsigned n=0;n+SPEC_FFT_N<=l.pairs;n+=SPEC_FFT_N){
        for(unsigned j=0;j<SPEC_FFT_N;j++){
            float scale=v->fft.win[j]/32768.f;
            v->fft.re[j]=scale*v->iq[2*(n+j)];
            v->fft.im[j]=scale*v->iq[2*(n+j)+1];
        }
        spectrum_context_accum(&v->fft);
    }
    if(!spectrum_context_read_db(&v->fft,v->db,SPEC_FFT_N))return;
    for(int j=0;j<56;j++){
        float p=-120;
        for(int k=0;k<SPEC_FFT_N;k++){
            int offset=(k-SPEC_FFT_N/2)*80000;
            if(offset>=(j-28)*500*SPEC_FFT_N && offset<(j-27)*500*SPEC_FFT_N && v->db[k]>p)p=v->db[k];
        }
        int x=l.step*56+j;
        v->line[x]=(int8_t)(p>0?0:p);
    }
    if(++v->next==3){
        for(int j=0;j<WIDE_COLUMNS;j++)if(v->line[j]>v->peak[j])v->peak[j]=v->line[j];
        memcpy(v->history[v->rows++%WIDE_ROWS],v->line,WIDE_COLUMNS);
    }
}
static void wide_update(void)
{
    if(!wide || wide->error)return;
    lap_c6_look_t l;
#if CONFIG_LS_C6_SDR
    int n=ls_c6_poll(WIDE_OWNER,wide->iq,&l);
    if(n<0)wide->error=n;
    if(n>0)wide_line(wide,l);
#else
    if(!getenv("LSSIM_C6_WIDE")){wide->error=LAP_RX_ENODEV;return;}
    for(int k=0;k<3;k++){
        unsigned id=3*wide->rows+k;
        l=(lap_c6_look_t){.device_us=17000*(id+1),.step=k,.number=id,.pairs=2048,
            .center_hz=2414000000u+k*28000000u,.rate_hz=80000000};
        for(int j=0;j<l.pairs;j++){
            double a=6.28318530718*j*((k*101+wide->rows*11)%135-67.)/512.;
            wide->iq[2*j]=(int16_t)(7000*cos(a));
            wide->iq[2*j+1]=(int16_t)(7000*sin(a));
        }
        wide_line(wide,l);
    }
#endif
}
static void wide_draw(tui_surface *sf,tui_rect box)
{
    wide_update();
    tui_rect bar=tui_rect_make(box.x,box.y+box.h-4,box.w,4);
    box.h-=4;
    const ls_btn_t b[]={{"BACK","RELEASE C6",'b',true,false},{"CLEAR","PEAK HOLD",'c',false,false}};
    ls_btn_bar_raised(sf,bar,b,2,-1);
    if(!wide || wide->error){
        ls_panel_notice(sf,box,"C6",!wide?"No free memory":wide->error==LAP_RX_EIO?"C6 link lost":"Receiver busy or unavailable",NULL);
        return;
    }
    int x=box.x+1,y=box.y,w=box.w-2;
    const uint8_t cyan=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK);
#if CONFIG_LS_C6_SDR
    const char *title=" C6 LOOKS / WI-FI + BT PAUSED ";
#else
    const char *title=" C6 LOOKS / SIMULATED ";
#endif
    tui_put_str(sf,box,x,y,title,TUI_ATTR(TUI_BLACK,TUI_CYAN|TUI_BRIGHT));
    if(!wide->rows){tui_put_str(sf,box,x,y+2,"Waiting for three looks",cyan);return;}
    char t[80];
    snprintf(t,sizeof(t),"3 x 205 us / starts %u us apart",wide->gap);
    tui_put_str(sf,box,x,y+1,t,TUI_ATTR(TUI_WHITE,TUI_BLACK));
    int at=0;
    for(int j=1;j<WIDE_COLUMNS;j++)if(wide->peak[j]>wide->peak[at])at=j;
    snprintf(t,sizeof(t),"%.1f MHz  %d dBFS  lost %u%s",2400.25+at*.5,wide->peak[at],wide->lost,wide->clipped?" CLIP":"");
    tui_put_str(sf,box,x,y+2,t,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    int h=box.h-6,bars=h/(WIDE_OWNER==C6_FALLS?3:2);
    if(bars<1 || w<16)return;
    int axis=y+3+bars;
    tui_hline(sf,box,x,axis,w,'-',cyan);
    tui_put_str(sf,box,x,axis,"2400",cyan);
    tui_put_str(sf,box,x+w/2-2,axis,"2442",cyan);
    tui_put_str(sf,box,x+w-4,axis,"2484",cyan);
    for(int j=0;j<w;j++){
        int from=j*WIDE_COLUMNS/w,to=(j+1)*WIDE_COLUMNS/w;
        if(to==from)to++;
        int peak=-120;
        for(int i=from;i<to;i++)if(wide->peak[i]>peak)peak=wide->peak[i];
        for(int row=0;row<h-bars && row<WIDE_ROWS && row<(int)wide->rows;row++){
            int p=-120;
            for(int i=from;i<to;i++){
                int val=wide->history[(wide->rows-1-row)%WIDE_ROWS][i];
                if(val>p)p=val;
            }
            if(!row){
                for(int k=0;k<bars;k++){
                    bool hold=k==(peak+100)*(bars-1)/100 && peak>=-100;
                    if(hold || k*100<(p+100)*bars)tui_put_char(sf,box,x+j,axis-1-k,
                        hold?'-':'|',hold?TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK):cyan);
                }
            }
            int level=p<-95?0:p<-83?1:p<-70?2:p<-55?3:p<-40?4:5;
            static const uint8_t ink[]={TUI_BLUE,TUI_CYAN,TUI_GREEN,TUI_YELLOW,TUI_MAGENTA,TUI_RED};
            tui_put_char(sf,box,x+j,axis+1+row," .:+#@"[level],TUI_ATTR(ink[level]|TUI_BRIGHT,TUI_BLACK));
        }
    }
}
static bool wide_key(ls_tk_t k,char ch)
{
    if(k==LS_TK_ESC || ch=='b' || ch=='B')wide_end();
    else if(wide && (ch=='c' || ch=='C'))memset(wide->peak,-120,sizeof(wide->peak));
    return true;
}
static bool wide_touch(int col,int row)
{
    int i=ls_btn_hit(col,row);
    if(i==0 || i==1)wide_key(LS_TK_CHAR,i?'c':'b');
    return true;
}
