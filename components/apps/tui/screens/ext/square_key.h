#pragma once
/* A thumb key on a square face: an outline, its name, and under that how the
   thing it opens stands. No fill: the glass behind it is the page's. */
#include <stdio.h>
#include <string.h>
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_slide.h"
#include "../../ls_radio_select.h"
#include "../../ls_square_list.h"
#include "core/ls_tz.h"

#define SQUARE_KEY_H 4
void ls_radios_open(void) __attribute__((weak));
/* The LoRa socket is empty: neither at work nor parked by the mesh. */
__attribute__((unused,cold)) static bool square_no_lora(void){return ls_rsel_absent(LS_RSEL_LORA)!=NULL;}
/* RADIOS: everything there is and who has it; the app's own list without it. */
__attribute__((unused,cold)) static void square_radios(ls_rsel_job_t job){if(ls_radios_open)ls_radios_open();else ls_rsel_open(job,NULL);}
/* A distance as these faces say it: feet, then miles, or as SET has it. */
static inline const char *square_dist(char *out,size_t n,double metres)
{
    if(!ls_sq_miles())snprintf(out,n,metres<1000?"%.0f m":metres<10000?"%.1f km":"%.0f km",metres<1000?metres:metres/1000);
    else if(metres<304.8)snprintf(out,n,"%.0f ft",metres*3.28084);
    else snprintf(out,n,"%.*f mi",metres<16093?1:0,metres/1609.344);
    return out;
}
static inline void square_key(tui_surface *sf,tui_rect r,const char *name,const char *now,uint8_t hue,bool on)
{
    if(r.w<4 || r.h<3)return;
    const uint8_t ink=TUI_ATTR(hue|TUI_BRIGHT,TUI_BLACK);
    tui_fill(sf,r,' ',LS_ATTR_DIM);
    ls_rframe(sf,r,r,on?'=':'-',ink);
    const bool two=now && now[0] && r.h>=4;
    char line[48];
    const int in=r.w-2<(int)sizeof(line)-1?r.w-2:(int)sizeof(line)-1,y=r.y+(r.h-(two?2:1))/2;
    snprintf(line,sizeof(line),"%.*s",in,name);
    tui_put_str(sf,r,r.x+(r.w-(int)strlen(line))/2,y,line,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    if(!two)return;
    snprintf(line,sizeof(line),"%.*s",in,now);
    tui_put_str(sf,r,r.x+(r.w-(int)strlen(line))/2,y+1,line,ink);
}
/* When something was, on the board's own clock: "7:33a" today, "Sep 24, 2:40p" before that. */
__attribute__((unused,cold)) static const char *square_when(char *out,size_t n,time_t utc)
{
    static const char MON[]="JanFebMarAprMayJunJulAugSepOctNovDec";
    struct tm at,now;char c[8];
    if(utc<=0 || !ls_tz_local(utc,&at)){snprintf(out,n,"no clock");return out;}
    ls_tz_clock_text(c,sizeof(c),at.tm_hour,at.tm_min,ls_tz_24h());
    if(ls_tz_local(time(NULL),&now) && now.tm_year==at.tm_year && now.tm_yday==at.tm_yday)snprintf(out,n,"%s",c);
    else snprintf(out,n,"%.3s %d, %s",MON+at.tm_mon%12*3,at.tm_mday,c);
    return out;
}
/* A bar of them: `w` is each one's share of the width, key 0 cannot be pressed. */
typedef struct { const char *name, *now; uint8_t hue, w; char key; bool on; } square_btn_t;
typedef struct { tui_rect r[5]; char key[5]; int n; } square_bar_t;
static inline void square_bar(tui_surface *sf,tui_rect r,const square_btn_t *b,int n,square_bar_t *bar)
{
    int all=0,x=r.x;
    for(int i=0;i<n;i++)all+=b[i].w;
    bar->n=n;
    for(int i=0;i<n;i++) {
        const int w=i==n-1?r.x+r.w-x:(r.w-n+1)*b[i].w/all;
        bar->r[i]=tui_rect_make(x,r.y,w,r.h);bar->key[i]=b[i].key;
        square_key(sf,bar->r[i],b[i].name,b[i].now,b[i].hue,b[i].on);
        x+=w+1;
    }
}
static inline char square_bar_hit(const square_bar_t *bar,int col,int row)
{
    for(int i=0;i<bar->n;i++)if(tui_rect_contains(bar->r[i],col,row))return bar->key[i];
    return 0;
}
/* Words set into a frame's top or bottom line. */
static inline void square_edge(tui_surface *sf,tui_rect r,int y,bool right,const char *text,uint8_t at)
{
    char t[64];
    snprintf(t,sizeof(t)," %.*s ",r.w-4<60?r.w-4:60,text);
    tui_put_str(sf,r,right?r.x+r.w-1-(int)strlen(t):r.x+1,y,t,at);
}
/* Line figures, w cells each and one between; a point takes one cell. Answers the width. */
static inline int square_figures(tui_surface *sf,tui_rect clip,int x,int y,int w,int h,const char *s,uint8_t at)
{
    const int x0=x;
    for(;*s;s++) {
        if(*s=='.'){tui_put_char(sf,clip,x,y+h-1,'.',at);x+=2;}
        else {ls_dui_seg(sf,clip,x,y,w,h,*s,at,0);x+=w+1;}
    }
    return x-x0;
}
