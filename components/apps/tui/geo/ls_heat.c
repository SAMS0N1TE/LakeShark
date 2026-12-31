#include "ls_geo_live.h"
#include "../ls_picker.h"
#include "../ls_action.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

/* TUI equivalents of #2766AA #19AFA5 #83D36D #FFC857 #FF725C. */
static const uint8_t ramp[]={TUI_BLUE|8,TUI_CYAN,TUI_GREEN|8,TUI_YELLOW|8,TUI_RED|8};
static const char *const names[]={"Off","Wi-Fi","BLE","LoRa","Mesh direct","Mesh relay","Mesh SNR",
                                  "ADS-B","Survey","IQ floor","Sub-GHz","Bursts"};
static const char *const period[]={"1 h","24 h","7 d","30 d"};
static EXT_RAM_BSS_ATTR heat_view view;
typedef struct { int16_t x0,x1,y0,y1; uint8_t attr,dots,alt; } patch;
static EXT_RAM_BSS_ATTR patch patches[HEAT_BINS];
static EXT_RAM_BSS_ATTR ls_overlay_frame last;
static tui_rect legend;
static int inspected=-1;
static unsigned state;
static EXT_RAM_BSS_ATTR char detail[56],title[56];
#if CONFIG_LS_DEV_CONSOLE
static EXT_RAM_BSS_ATTR atomic_uint cost[81];
static unsigned paint_us;
#endif
static bool active(void) { return heat_choice!=0; }

static bool radio_band(unsigned k)
{
    return k==GEO_WIFI || k==GEO_LORA || k==GEO_MESH || k==GEO_RELAY ||
           k==GEO_SNR || k==GEO_SUB || k==GEO_BURST;
}
static const char *band_name(unsigned choice)
{
    static const char *const wifi[]={"All","ch1","ch6","ch11"};
    static const char *const mhz[]={"All","433","868","915"};
    return ((choice&255)==GEO_WIFI ? wifi : mhz)[(choice>>24)&3];
}

static void describe(void)
{
    int k=state&255;
    const char *unit=k==GEO_AIR?"nm":k==GEO_DBFS?"dBFS":k==GEO_SNR?"dB":k==GEO_BURST?"hits":"dBm";
    const char *scale=k==GEO_AIR?(((state>>16)&255)>=12?"0 ... 1.5":"0 ... 60"):k==GEO_SNR?"-20 ... 10":k==GEO_BURST?"1 ... 20":"-100 ... -40";
    snprintf(title,sizeof(title),"%s %s %s %s",names[k],state>>24?band_name(state):"",scale,unit);
    if(inspected>=0 && inspected<view.count) {
        heat_bin *b=view.bin+inspected;
        snprintf(detail,sizeof(detail),"n%u  mean %d  max %d  %u%s",(unsigned)b->n,b->mean/10,b->peak/10,
                 (unsigned)(b->age<3600?b->age/60:b->age/3600),b->age<3600?"m":"h");
    } else if(view.choice!=state) strcpy(detail,"Reading history");
    else if(!view.count) strcpy(detail,"No samples in window");
    else {
        unsigned n=0,age=UINT32_MAX;
        for(int i=0;i<view.count;i++) { n+=view.bin[i].n; if(view.bin[i].age<age) age=view.bin[i].age; }
        snprintf(detail,sizeof detail,"%u readings in %d places, last %u%s",n,view.count,
                 age<5400?age/60:age<172800?age/3600:age/86400,age<5400?" min":age<172800?" h":" d");
    }
}

static void project(const ls_overlay_frame *f)
{
    last=*f;
    int z=(state>>16)&255,k=state&255;
    double n=1u<<(z+5),width=f->world/n;
    double x0=f->cx*n,y0=f->cy*n;
    for(int i=0;i<view.count;i++) {
        const heat_bin *b=view.bin+i;
        patch *p=patches+i;
        p->x1=0;
        double dx=b->x-x0;
        if(dx>n/2) dx-=n;
        if(dx< -n/2) dx+=n;
        double left=f->pw*.5+dx*width,top=f->ph*.5+(b->y-y0)*width;
        if(left>=f->pw || top>=f->ph || left+width<=0 || top+width<=0) continue;
        int x=lround(left/f->dx),y=lround(top/f->dy);
        int end=lround((left+width)/f->dx),bottom=lround((top+width)/f->dy);
        if(end<=x) end=x+1;
        if(bottom<=y) bottom=y+1;
        p->x0=x<0?0:x; p->x1=end>f->body.w?f->body.w:end;
        p->y0=y<0?0:y; p->y1=bottom>f->body.h?f->body.h:bottom;
        int v=k==GEO_AIR?b->peak*(z>=12?40:1)-1000:k==GEO_SNR?2*b->mean-600:
              k==GEO_BURST?(int)(b->n>20?20:b->n)*30-1000:b->mean;
        p->attr=ramp[geo_colour(v)];
        unsigned span=heat_span[(state>>8)&3];
        unsigned phase=b->x^b->y;
        p->dots=geo_dots(b->age,span,b->n,phase);
        p->alt=geo_dots(b->age,span,b->n,phase+1);
    }
}

static tui_rect paint(const ls_overlay_frame *f)
{
#if CONFIG_LS_DEV_CONSOLE
    int64_t start=esp_timer_get_time();
#endif
    unsigned choice=heat_choice;
    if(!choice) return (tui_rect){0};
    unsigned request=heat_mode(choice&255,(choice>>8)&3,f->z)|(choice&0xff000000u);
    if(request!=choice) atomic_compare_exchange_strong(&heat_choice,&choice,request);
    bool changed=heat_copy(&view) || state!=request;
    if(changed) { inspected=-1; state=request; describe(); }
    tui_rect a=f->body;
    int w=a.w<42?a.w:42;
    legend=tui_rect_make(a.x,a.y,w,3);
    if(f->card.h>0 && f->card.y<a.y+3) legend.y=f->card.y+f->card.h;
    if(f->above.h) {
        if(a.w>f->above.w+w) legend.x=f->above.x+f->above.w+1;
        else legend.y=f->above.y+f->above.h;
        if(legend.x+w>a.x+a.w) legend.w=w=a.x+a.w-legend.x;
    }
    if(a.w<32 || legend.y+3>a.y+a.h) legend.h=0;
    if(view.choice==state) {
        if(changed || last.pw!=f->pw || last.ph!=f->ph || last.dx!=f->dx || last.dy!=f->dy ||
           last.cx!=f->cx || last.cy!=f->cy || last.world!=f->world ||
           last.body.w!=a.w || last.body.h!=a.h) project(f);
        if(inspected>=0 && !patches[inspected].x1) {
            inspected=-1;
            describe();
        }
        for(int i=0;i<view.count;i++) {
            const patch *p=patches+i;
            if(!p->x1) continue;
            for(int y=p->y0;y<p->y1;y++) for(int x=p->x0;x<p->x1;x++) {
                int c=x+a.x,r=y+a.y;
                if(tui_rect_contains(legend,c,r) || tui_rect_contains(f->card,c,r) ||
                   tui_rect_contains(f->pad,c,r) || tui_rect_contains(f->above,c,r)) continue;
                const tui_cell cell=f->sf->back[r*f->sf->w+c];
                if(cell.ch>32 && cell.ch<127) continue;
                /* Bracket the projected bin, including partial bins at the
                   edge. Symbols and priority labels still draw above it. */
                if(i==inspected && (x==p->x0 || x+1==p->x1)) {
                    int mark=p->x1-p->x0==1?'+':x==p->x0?'[':']';
                    f->sf->back[r*f->sf->w+c]=(tui_cell){mark,TUI_ATTR(TUI_BLACK,TUI_YELLOW|TUI_BRIGHT)};
                    continue;
                }
                uint8_t mask=((x-p->x0)^(y-p->y0))&1?p->alt:p->dots;
                if(view.bin[i].n==1 && x>p->x0 && x+1<p->x1 && y>p->y0 && y+1<p->y1) continue;
                if(mask==255 && ((x-p->x0+y-p->y0)&1)) mask=0xbd;
                ls_tui_put_glass(f->sf,a,c,r,0x2800|mask,p->attr);
            }
        }
    }
#if CONFIG_LS_DEV_CONSOLE
    paint_us=esp_timer_get_time()-start;
#endif
    return legend;
}

static void draw_legend(tui_surface *sf,tui_rect a)
{
    (void)a;
    if(!legend.h) return;
#if CONFIG_LS_DEV_CONSOLE
    int64_t start=esp_timer_get_time();
#endif
    int x=legend.x,y=legend.y,w=legend.w;
    for(int j=0;j<2;j++) for(int i=0;i<w;i++)
        sf->back[(y+j)*sf->w+x+i]=(tui_cell){' ',TUI_ATTR(TUI_WHITE,TUI_BLACK)};
    tui_put_str(sf,legend,x+1,y,title,TUI_WHITE|8);
    for(int i=0;i<5;i++) {
        int c=x+w-11+i*2;
        sf->back[y*sf->w+c]=(tui_cell){0x28bd,ramp[i]};
        sf->back[y*sf->w+c+1]=(tui_cell){0x28ff,ramp[i]};
    }
    tui_put_str(sf,legend,x+1,y+1,detail,inspected>=0?TUI_YELLOW|8:TUI_CYAN);
    for(int j=0;j<4;j++) {
        int left=j*w/4,right=(j+1)*w/4;
        uint8_t attr=j==((state>>8)&3)?TUI_ATTR(TUI_BLACK,TUI_CYAN|8):TUI_WHITE;
        for(int i=left;i<right;i++) sf->back[(y+2)*sf->w+x+i]=(tui_cell){' ',attr};
        tui_put_str(sf,legend,x+(left+right-(int)strlen(period[j]))/2,y+2,period[j],attr);
    }
#if CONFIG_LS_DEV_CONSOLE
    unsigned bin=(paint_us+esp_timer_get_time()-start)/25;
    cost[bin<80?bin:80]++;
#endif
}

static bool tap(int c,int r)
{
    if(!active() || state!=heat_choice) return false;
    if(tui_rect_contains(legend,c,r)) {
        int p=((c-legend.x+1)*4-1)/legend.w;
        heat_choice=(state&~0x300u)|(p<<8);
        inspected=-1;
        describe();
        return true;
    }
    if(view.choice!=state) return false;
    c-=last.body.x; r-=last.body.y;
    for(int i=view.count-1;i>=0;i--) {
        const patch *p=patches+i;
        if(c>=p->x0 && c<p->x1 && r>=p->y0 && r<p->y1) {
            inspected=i;
            describe();
            return true;
        }
    }
    return false;
}

static int s_row;                    /* where LAYERS has these rows */
static void options(int base)
{
    unsigned choice=heat_choice;
    if(base>0) s_row=base;
    if(base<0) {
        ls_picker_set_detail(-base,names[choice&255]);
        ls_picker_set_detail(-base+1,period[(choice>>8)&3]);
        ls_picker_set_detail(-base+2,band_name(choice));
        return;
    }
    ls_picker_add("Learned coverage",names[choice&255]);
    ls_picker_add("Coverage history",period[(choice>>8)&3]);
    ls_picker_off(base+1,!choice);
    ls_picker_add("Band / channel",band_name(choice));
    ls_picker_off(base+2,!radio_band(choice&255));
}

static void again(int row)
{
    ls_val_t out;
    ls_action_call("map.layers",&(ls_args_t){0},&out,LS_CAP_UI);
    ls_picker_select(s_row+row);
}

/* Every radio, with what it has to show. */
static void radio_pick(int i)
{
    unsigned choice=heat_choice,span=choice ? (choice>>8)&3 : 1;
    if(i>=0 && i<GEO_COUNT) heat_choice=i ? heat_mode(i,span,12) : 0;
    again(0);
}
static void radios(void)
{
    ls_picker_open("COVERAGE BY RADIO",radio_pick);
    for(int k=0;k<GEO_COUNT;k++) {
        char what[40];
        unsigned n=heat_have[k][0],at=heat_have[k][1];
        if(!k) strcpy(what,"map only");
        else if(n) snprintf(what,sizeof what,"%u in %u place%s",n,at,at==1?"":"s");
        else strcpy(what,"nothing heard yet");
        ls_picker_add(names[k],what);
    }
    ls_picker_select(heat_choice&255);
}

static void history_pick(int i)
{
    if(i>=0 && i<4 && heat_choice) heat_choice=(heat_choice&~0x300u)|((unsigned)i<<8);
    again(1);
}
static void band_pick(int i)
{
    if(i>=0 && i<4 && heat_choice) heat_choice=(heat_choice&0xffffffu)|((unsigned)i<<24);
    again(2);
}
static void pick(int i)
{
    const unsigned choice=heat_choice;
    if(!i) { radios(); return; }
    ls_picker_open(i==1?"COVERAGE HISTORY":"BAND / CHANNEL",i==1?history_pick:band_pick);
    for(unsigned k=0;k<4;k++) ls_picker_add(i==1?period[k]:band_name((choice&0xffffffu)|(k<<24)),NULL);
    ls_picker_select(i==1?(choice>>8)&3:choice>>24);
}

static void report_cost(void)
{
#if CONFIG_LS_DEV_CONSOLE
    unsigned n=0,total=0;
    for(int i=0;i<=80;i++) total+=cost[i];
    for(int i=0;i<=80 && total;i++) {
        n+=cost[i];
        if(n*100>=total*95) {
            printf("heat n=%u p95 bin=%d us writes=0\n",total,i*25);
            break;
        }
    }
#endif
}

const ls_overlay *ls_geo_module(void)
{
    static const ls_overlay api={heat_tick,active,paint,draw_legend,tap,options,pick,heat_replay,report_cost,heat_feed,heat_here};
    return &api;
}
