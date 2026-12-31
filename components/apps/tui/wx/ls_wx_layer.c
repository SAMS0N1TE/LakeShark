#include "ls_wx_layer.h"
#include "ls_tz.h"
#include "../ls_picker.h"
#include "../ls_action.h"
#include "esp_timer.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static const char *const modes[]={"OFF","Stations","SAME alerts","FIS-B radar","Storm ranges",
                                   "Pressure","Temperature"};
static const uint8_t colors[]={TUI_BLUE|8,TUI_CYAN,TUI_GREEN|8,TUI_YELLOW|8,TUI_RED|8,
                               TUI_MAGENTA|8,TUI_WHITE|8};
static const uint8_t ink[]={0, TUI_CYAN|8,TUI_GREEN|8,TUI_MAGENTA|8,TUI_YELLOW|8};
static const wx_view *scene;
static tui_rect legend,area;
static int selected,described=-1;
static unsigned current;
static EXT_RAM_BSS_ATTR char text[4][56];
static const uint8_t info[]={TUI_CYAN|8,TUI_WHITE|8,TUI_YELLOW|8,TUI_WHITE};
static uint8_t style[4];

/* A station with no number of its own goes by its name. */
static uint64_t chosen;
static uint64_t number(const wx_view *v,int i)
{
    const wx_site *s=v->site+i;
    uint64_t h=s->site ? s->site : 14695981039346656037ull;
    if(!s->site)for(const char *p=s->name;*p;p++)h=(h^(uint8_t)*p)*1099511628211ull;
    return h^(uint64_t)s->source<<56;
}

static bool ranges(void) { return wx_choice==WX_RANGE; }
static bool active(void) { return wx_choice!=WX_OFF; }

static void station(const wx_view *v)
{
    if(!v->count) { strcpy(text[0],"Weather: no station heard in 10 minutes");return; }
    int64_t newest=0;
    for(int i=0;i<v->count;i++)if(v->site[i].received>newest)newest=v->site[i].received;
    snprintf(text[0],56,"%sWeather: %d station%s, last %dm ago",v->replay?"SIM   ":"",v->count,
             v->count==1?"":"s",(int)((v->now-newest)/60000000));
}

static void describe(const wx_view *v)
{
    unsigned mode=wx_choice;
    memset(text,0,sizeof text);
    memcpy(style,info,sizeof style);
    if(!mode || mode>=WX_MODES)return;
    snprintf(text[0],56,"%s%s",v && v->replay?"SIM   ":"",modes[mode]);
    if(!v) { strcpy(text[1],"Waiting for current view"); return; }
    if(mode==WX_POINTS) { station(v);return; }
    if(mode==WX_WARN) {
        if(!v->alerts) { strcpy(text[1],v->utc?"No active SAME messages":"UTC required for expiry");return; }
        const wx_alert *a=v->alert+selected;
        snprintf(text[0],56,"%sSAME   %s   %s",v->replay?"SIM   ":"",a->event,
                 a->code%100000==36061?"New York County":"Alert");
        snprintf(text[1],56,"%.38s",same_event_name(a->event));
        snprintf(text[2],56,"%06lu    Until %02lu:%02lu UTC    %lum",(unsigned long)a->code,
                 (unsigned long)(a->expires/3600%24),(unsigned long)(a->expires/60%60),
                 (unsigned long)((a->expires-v->utc+59)/60));
        snprintf(text[3],56,"%s    %d/%d",a->partial?"Partial county / code only":
            v->replay?"Approximate county hatch":"Code only",selected+1,v->alerts);
        style[0]=TUI_ATTR(TUI_WHITE|8,TUI_RED);
    } else if(mode==WX_RADAR || mode==WX_RANGE) {
        if(v->blocks) {
            snprintf(text[0],56,"%sFIS-B   %dm old   %d blocks",v->replay?"SIM   ":"",
                     (v->oldest+59)/60,v->blocks);
            if(mode==WX_RANGE) {
                const char *unit=v->camera.imperial?"mi":"km";
                snprintf(text[1],56,"Ranges from centre    5  10  20 %s",unit);
                if(v->nearest>0)snprintf(text[2],56,"Echo within %d %s   Gap unknown",v->nearest,unit);
                else if(!v->nearest)snprintf(text[2],56,"Echo beyond 20 %s   Gap unknown",unit);
                else strcpy(text[2],"No measured range   Gap unknown");
            } else {
                strcpy(text[1],"Light                  Heavy");
                snprintf(text[2],56,"Oldest %dm   Hatched: not received",(v->oldest+59)/60);
            }
        } else strcpy(text[1],v->utc?"No fresh radar blocks":"UTC required for radar age");
        strcpy(text[3],"Delayed / not for warnings or avoidance");
        style[3]=TUI_YELLOW|8;
    } else {
        const wx_estimate *e=&v->estimate;
        bool imperial=v->camera.imperial,press=mode==WX_PRESS;
        const char *unit=press?(imperial?"inHg":"hPa"):imperial?"F":"C";
        char value[14],spread[14],low[14],high[14];
        if(press) {
            wx_barometer(value,14,e->value,imperial);wx_barometer(spread,14,e->spread,imperial);
            wx_barometer(low,14,v->low,imperial);wx_barometer(high,14,v->high,imperial);
        } else {
            wx_reading(value,14,wx_degrees(e->value,imperial));
            wx_reading(spread,14,lround(e->spread*(imperial?.18:.1)));
            wx_reading(low,14,wx_degrees(v->low,imperial));wx_reading(high,14,wx_degrees(v->high,imperial));
        }
        if(v->estimated) {
            snprintf(text[0],56,"%s%s    %s %s",v->replay?"SIM   ":"",
                     press?"MSL pressure":"Temperature",value,unit);
            snprintf(text[1],56,"Centre estimate   Spread %s %s",spread,unit);
            snprintf(text[2],56,"%.10s  %.10s  %.10s",v->site[e->ids[0]].name,
                     v->site[e->ids[1]].name,v->site[e->ids[2]].name);
        } else strcpy(text[1],"No estimate at centre / sites only");
        if(v->high)snprintf(text[3],56,"%-6s            %6s %s%s",low,high,unit,press?" MSL":"");
    }
}

static void dot(tui_surface *sf,const wx_view *v,int i)
{
    int x=area.x+v->x[i],y=area.y+v->y[i];
    if(!tui_rect_contains(area,x,y) || tui_rect_contains(legend,x,y) ||
       (v->mode==WX_PRESS && !v->reading[i][0]))return;
    uint8_t a=ink[v->site[i].source];
    bool focus=v->mode==WX_POINTS && i==selected;
    if(focus) {
        if(x>area.x)ls_tui_put_glass(sf,area,x-1,y,0x2878,TUI_WHITE|8);
        if(x+1<area.x+area.w)ls_tui_put_glass(sf,area,x+1,y,0x2807,TUI_WHITE|8);
    }
    ls_tui_put_glass(sf,area,x,y,focus?0x28ff:0x28bd,a);
}

/* Place weather numbers after the priority pass and before ordinary air
   traffic. The shared placement mask clips, separates and tracks names. */
static uint32_t caption_mask;
static bool captioned(uint64_t id)
{
    if(!scene)return false;
    for(int i=0;i<scene->count;i++)
        if((caption_mask&(1u<<i)) && scene->site[i].site==id) return true;
    return false;
}

static void labels(tui_surface *sf,tui_rect a,ls_weather_label put,int right)
{
    const wx_view *v=scene;
    caption_mask=0;
    if(!v || !v->count)return;
    for(int j=0;j<v->count;j++) {
        int i=(j+selected)%v->count;
        int x=v->x[i],y=v->y[i];
        if(x<0 || x>=a.w || y<0 || y>=a.h || tui_rect_contains(legend,x+a.x,y+a.y))continue;
        const wx_site *s=v->site+i;
        bool focus=!j && v->mode==WX_POINTS;
        if(!focus && !v->reading[i][0])continue;
        unsigned hue=ink[s->source];
        uint64_t key=((uint64_t)LS_MAP_WX_SITE<<32)|(s->source<<24)|(s->site?s->site&0xffffff:(unsigned)i+1);
        if(put(sf,a,x,y,2,focus?s->name:v->reading[i],focus?v->reading[i]:NULL,
            focus?TUI_ATTR(TUI_BLACK,hue):hue,focus,key,right) && s->source==WX_BEAM)caption_mask|=1u<<i;
    }
}

static bool points(void) { return wx_choice==WX_POINTS; }
static tui_rect box(const ls_overlay_frame *f)
{
    tui_rect a=f->body,r=tui_rect_make(a.x,a.y,a.w<43?a.w:43,wx_choice==WX_POINTS?1:4);
    if(f->card.h && f->card.y<r.y+r.h)r.y=f->card.y+f->card.h;
    if(a.w<26 || r.y+r.h>a.y+a.h)r.h=0;
    return r;
}
static tui_rect paint(const ls_overlay_frame *f)
{
    area=f->body;
    /* Asked for here and not in the worker: the first answer reads flash. */
    static int64_t asked;
    static int imperial;
    int64_t now=esp_timer_get_time();
    if(!asked || now-asked>1000000) { asked=now;imperial=ls_units_imperial(); }
    wx_camera c={f->cx,f->cy,f->dx/f->world,f->dy/f->world,area.w,area.h,imperial,0};
    const wx_view *v=wx_front(&c);
    if(v!=scene) {
        if(v && v->mode!=current) { selected=0;current=v->mode; }
        scene=v;
        described=-1;
    }
    if(v && selected>=(v->mode==WX_WARN?v->alerts:v->count)) selected=0;
    legend=box(f);
    if(!v)return legend;
    for(int i=0;i<v->marks;i++) {
        int x=v->ink[i].x,y=v->ink[i].y,value=v->ink[i].code;
        int col=area.x+x,r=area.y+y;
        if(tui_rect_contains(legend,col,r) || tui_rect_contains(f->card,col,r) ||
           tui_rect_contains(f->pad,col,r))continue;
        tui_cell old=f->sf->back[r*f->sf->w+col];
        if(old.ch>32 && old.ch<127)continue;
        int attr=TUI_WHITE,mask=0x81;
        int phase=x+y;
        if(value==WX_AREA) { attr=phase%4?TUI_RED|8:TUI_YELLOW|8; mask=phase%2?0x8a:0x31; }
        else if(value==WX_GAP) { attr=TUI_WHITE; mask=phase&1?0x74:0x2e; }
        else if(value==WX_RING) { attr=TUI_CYAN|8; mask=0x7e; }
        else if(value==WX_CLEAR) { attr=TUI_BLUE|8;mask=0x02; }
        else {
            int bin=value-2;
            attr=colors[bin];
            /* Colour alone carries a field. Radar also thickens with intensity. */
            if(v->mode==WX_PRESS || v->mode==WX_TEMP)mask=phase&1?0xbd:0x7e;
            else mask=bin<=1?(phase&1?0x95:0x6a):bin<=3?(phase&1?0xbd:0x7e):0xff;
        }
        if(mask)ls_tui_put_glass(f->sf,area,col,r,0x2800|mask,attr);
    }
    for(int i=0;i<v->count;i++)if(!tui_rect_contains(f->pad,area.x+v->x[i],area.y+v->y[i]) &&
        !tui_rect_contains(f->card,area.x+v->x[i],area.y+v->y[i]))dot(f->sf,v,i);
    return legend;
}

static void draw(tui_surface *sf,tui_rect body)
{
    (void)body;
    if(!legend.h)return;
    if(described!=selected) { describe(scene);described=selected; }
    for(int y=0;y<legend.h;y++) {
        int r=legend.y+y;
        for(int x=0;x<legend.w;x++)sf->back[r*sf->w+legend.x+x]=(tui_cell){' ',style[y]};
        tui_put_str(sf,legend,legend.x+1,r,text[y],style[y]);
    }
    if(scene && ((scene->mode==WX_RADAR && scene->blocks) || ((scene->mode==WX_PRESS || scene->mode==WX_TEMP) && scene->high))) {
        int y=legend.y+(scene->mode==WX_RADAR?1:3);
        int n=scene->mode==WX_RADAR?7:5;
        for(int i=0;i<n;i++)for(int j=0;j<2;j++)
            sf->back[y*sf->w+legend.x+8+i*2+j]=(tui_cell){j?0x28ff:0x28bd,colors[i]};
    }
}

static bool tap(int col,int r)
{
    const wx_view *v=scene;
    if(!active() || !v)return false;
    chosen=0;
    if(tui_rect_contains(legend,col,r)) {
        if(v->mode==WX_POINTS) return true;
        int n=v->mode==WX_WARN?v->alerts:v->count;
        if(n)selected=(selected+1)%n;
        return true;
    }
    if(v->mode==WX_POINTS) {
        int nearest=99,pick=-1;
        for(int i=0;i<v->count;i++) {
            int x=abs(col-area.x-v->x[i]),y=abs(r-area.y-v->y[i]);
            /* Its dot, or its value written beside it. */
            int reach=y ? 2 : 2+(int)strlen(v->reading[i]);
            if(x<=reach && y<=1 && x+2*y<nearest) { nearest=x+2*y;pick=i; }
        }
        if(pick>=0) { selected=pick;chosen=number(v,pick);return true; }
    }
    return false;
}

static uint64_t picked(double *lat,double *lon)
{
    if(!chosen || !scene || selected>=scene->count)return 0;
    *lat=scene->site[selected].lat;*lon=scene->site[selected].lon;
    return chosen;
}
static bool site(uint64_t id,void *out)
{
    const wx_view *v=scene;
    if(v)for(int i=0;i<v->count;i++)if(number(v,i)==id) { *(wx_site *)out=v->site[i];selected=i;return true; }
    return false;
}

static const wx_site *reference(void)
{
    return scene && scene->mode==WX_POINTS && !scene->replay && selected<scene->count ?
           &scene->site[selected]:NULL;
}

static int s_row;
static void options(int base)
{
    if(base>0) s_row=base;
    const char *name=modes[wx_choice];
    if(base<0)ls_picker_set_detail(-base,name);
    else ls_picker_add("Weather",name);
    for(int i=0;i<2;i++) {
        char detail[40];
        wx_pair(i,detail,false);
        if(base<0)ls_picker_set_detail(-base+1+i,detail);
        else ls_picker_add(i?"915 at centre":"433 at centre",detail);
    }
    char detail[40];
    wx_approve(reference(),detail,false);
    if(base<0)ls_picker_set_detail(-base+3,detail);
    else ls_picker_add("APRS estimates",detail);
}
static void show(int mode) { wx_choice=mode;selected=0;scene=NULL;described=-1; }
static void mode_pick(int i)
{
    if(i>=0 && i<WX_MODES) show(i);
    ls_val_t out;
    ls_action_call("map.layers",&(ls_args_t){0},&out,LS_CAP_UI);
    ls_picker_select(s_row);
}
static void pick(int i)
{
    if(i<0) show(WX_OFF);
    else if(!i) {
        ls_picker_open("WEATHER",mode_pick);
        for(int k=0;k<WX_MODES;k++) ls_picker_add(modes[k],NULL);
        ls_picker_select(wx_choice);
    }
    else if(i<=2) { char detail[40];wx_pair(i-1,detail,true); }
    else if(i==3) { char detail[40];wx_approve(reference(),detail,true); }
}
const ls_weather *ls_wx_module(void)
{
    static const ls_weather api={{wx_tick,active,paint,draw,tap,options,pick,wx_replay,wx_cost,NULL,NULL},wx_offer,labels,ranges,captioned,points,box,picked,site};
    return &api;
}
