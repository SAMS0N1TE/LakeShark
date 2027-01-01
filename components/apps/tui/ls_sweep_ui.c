#include "ls_sigs.h"
#include "ls_sweep_ui.h"
#include "ls_wf_source.h"
#include "ls_slide.h"
#include "ls_braille.h"
#include "ls_sweep_app.h"
#include "ls_ble_names.h"
#include "ls_rid.h"
#include "ls_options.h"
#include "ls_gps.h"
#include "ls_glyph.h"
#include "ls_theme.h"
#include <stdlib.h>
#include "ls_sweep_scope.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"
#include "ls_text.h"
#include "ls_deskframe.h"
#include "ls_deskui.h"
#include "ls_drag_scroll.h"
#include "ls_wireless.h"
#include "ls_lora.h"
#include "ls_radio_select.h"
#include "apps/rec/rec_watch.h"
#include "ls_sweep_history.h"
#include "../../../app-sdk/lib/lap_room.h"
#include "screens/ext/square_key.h"

/* SWEEP screen.

   Palette roles, kept strict so colour always means something:
     chrome    dim cyan: frames, rules, joints (the house frame colour)
     words     bright white for values, dim white for labels and notes
     category  one hue per category, only on its spine, ID letter, label
               and history strip (CAM yellow, BWC magenta, UAS cyan,
               TRK green, ATK red)
     heat      the HUNT gauge alone: cold blue, cyan, yellow, hot red
     alert     red inverse, only for a GPS-backed WITH YOU and a flood
     freshness brightness: bright under 2 s, normal after, faint after 10 s

   Grid: one table geometry (cols_t) is computed per frame from the area
   and every panel, rule and row hangs off its left edge and width, so the
   header box, section rules, columns and HUNT panels share both edges. */

static EXT_RAM_BSS_ATTR ls_sweep_device_t view[LS_SWEEP_CAP];
static EXT_RAM_BSS_ATTR ls_rid_drone_t drones[LS_RID_MAX];
/* Capacity-sized rendering scratch belongs in PSRAM, not the UI task stack. */
static EXT_RAM_BSS_ATTR int row_device[128];

static unsigned count,pick;
static uint32_t selected;
static bool owner_selected;
/* What the last press did, in place of the status line for a few seconds:
   SELECT DEVICE used to change only a one-cell marker, or nothing at all. */
static char note[72];
static int64_t note_until;
EXT_RAM_BSS_ATTR static ls_sweep_device_t near_target;
static tui_rect list_area;
typedef enum { VIEW_LIST, VIEW_HUNT, VIEW_ROOM } sweep_view_t;
static sweep_view_t screen_view; /* Retained across app visits; no frame-time NVS. */
static const char *const view_names[]={"LIST","HUNT","ROOM CHECK"};
static EXT_RAM_BSS_ATTR ls_wireless_snapshot_t air; /* a square face: whether the add-on is there */
static unsigned list_shown;
static bool slow;
static int mode_row=-1; /* HUNT: the averaging line, which toggles FAST/SLOW on a tap */
#ifndef LS_MODULE_BUILD /* a module would bind this stub, not the real one */
__attribute__((weak)) bool ls_sweep_find_target(const uint8_t *mac,uint8_t radio,const char *label) {(void)mac;(void)radio;(void)label;return false;}
#else
bool ls_sweep_find_target(const uint8_t *mac,uint8_t radio,const char *label); /* firmware stub -> FIND module */
#endif
static const char *const modes[]={"OFF","SOUND","MUTED"};
static const char *const filters[]={"ALL","CAMERA","BODYCAM","DRONE","TRACKER","ATTACK"};
static int get(const ls_opt_t *o) {
    ls_sweep_settings_t s;ls_sweep_settings_get(&s);
    if(o->arg<SW_CATS) return !(s.enabled&(1<<o->arg))?0:s.muted&(1<<o->arg)?2:1;
    return o->arg==5?s.logging:o->arg==6?s.receive_only:s.filter;
}
static void set(const ls_opt_t *o,int v) {
    ls_sweep_settings_t s;ls_sweep_settings_get(&s);
    if(o->arg<SW_CATS) {s.enabled=(s.enabled&~(1<<o->arg))|(v?1<<o->arg:0);s.muted=(s.muted&~(1<<o->arg))|(v==2?1<<o->arg:0);}
    else if(o->arg==5) s.logging=v;else if(o->arg==7) s.filter=v;
    ls_sweep_settings_set(&s);
}
static void reload(const ls_opt_t *o) {(void)o;ls_sweep_reload_request();}
static const char *receive_only(const ls_opt_t *o) {(void)o;return "always on";}
static const ls_opt_t cats[]={
    {.label="CAMERA",.kind=LS_OPT_CYCLE,.arg=0,.names=modes,.n=3,.get=get,.set=set},
    {.label="BODYCAM",.kind=LS_OPT_CYCLE,.arg=1,.names=modes,.n=3,.get=get,.set=set},
    {.label="DRONE",.kind=LS_OPT_CYCLE,.arg=2,.names=modes,.n=3,.get=get,.set=set},
    {.label="TRACKER",.kind=LS_OPT_CYCLE,.arg=3,.names=modes,.n=3,.get=get,.set=set},
    {.label="ATTACK",.kind=LS_OPT_CYCLE,.arg=4,.names=modes,.n=3,.get=get,.set=set}
};
static const ls_opt_ctx_t cats_ctx={.name="CATEGORIES",.job=-1,.radio=LS_RSEL_NONE,LS_OPT_ROWS(cats)};
static const ls_opt_t privacy[]={
    {.label="SD LOG",.kind=LS_OPT_TOGGLE,.arg=5,.get=get,.set=set},
    {.label="RECEIVE ONLY",.kind=LS_OPT_TOGGLE,.arg=6,.get=get,.set=set,.why_not=receive_only}
};
static const ls_opt_ctx_t privacy_ctx={.name="PRIVACY",.job=-1,.radio=LS_RSEL_NONE,LS_OPT_ROWS(privacy)};
static const ls_opt_t display[]={
    {.label="FILTER",.kind=LS_OPT_CYCLE,.arg=7,.names=filters,.n=6,.get=get,.set=set}
};
static const ls_opt_ctx_t display_ctx={.name="DISPLAY",.job=-1,.radio=LS_RSEL_NONE,LS_OPT_ROWS(display)};
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
#define WIDE_OWNER C6_SWEEP
#include "ls_c6_wide.inc"
#endif
static const ls_opt_t opts[]={
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    WIDE_OPT,
#endif

    {.label="CATEGORIES / MUTE",.kind=LS_OPT_MENU,.sub=&cats_ctx},
    {.label="PRIVACY / LOGGING",.kind=LS_OPT_MENU,.sub=&privacy_ctx},
    {.label="DISPLAY / FILTER",.kind=LS_OPT_MENU,.sub=&display_ctx},
    {.label="RELOAD SD RULES",.kind=LS_OPT_ACTION,.act=reload}
};
static const ls_opt_ctx_t ctx={.name="SWEEP",.job=-1,.radio=LS_RSEL_NONE,LS_OPT_ROWS(opts)};

/* ------------------------------------------------------------ palette -- */

#define FRESH_US INT64_C(2000000)
#define STALE_US INT64_C(10000000)
#define INK(c)   ls_ink_hue(TUI_ATTR((c),TUI_BLACK))
#define CHROME   INK(TUI_CYAN)
#define VALUE    INK(TUI_WHITE|TUI_BRIGHT)
#define NOTE     LS_ATTR_DIM
#define GHOST    LS_ATTR_FAINT
#define ALERT    TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_RED)
static const uint8_t cat_hue[SW_CATS]={TUI_YELLOW,TUI_MAGENTA,TUI_CYAN,TUI_GREEN,TUI_RED};
static const uint8_t zone_hue[4]={TUI_BLUE,TUI_CYAN,TUI_YELLOW,TUI_RED};

static uint8_t category_ink(unsigned cat,int64_t age) {
    uint8_t c=cat<SW_CATS?cat_hue[cat]:TUI_WHITE;
    return INK(c|(age<FRESH_US?TUI_BRIGHT:0));
}
/* Received strength on the -100..-35 dBm scale every meter here shares. */
static float scale01(float rssi) {float v=(rssi+100.0f)/65.0f;return !isfinite(v)||v<0?0:v>1?1:v;}
static int zone(float rssi) {int z=(int)(scale01(rssi)*4);return z>3?3:z;}
/* Heat ink. Daylight's bright blue and bright cyan are both near-navy on
   white, so its cool end steps down to plain teal to stay distinct. */
static uint8_t zone_ink(int z,bool lit) {
    static const uint8_t day[4]={TUI_BLUE|TUI_BRIGHT,TUI_CYAN,TUI_YELLOW,TUI_RED};
    if(ls_tui_daylight()) return INK(day[z]);
    return INK(zone_hue[z]|(lit?TUI_BRIGHT:0));
}

/* -------------------------------------------------------------- cells -- */

static void put(tui_surface *sf,tui_rect clip,int x,int y,int16_t ch,uint8_t at) {
    ls_braille_put(sf,clip,x,y,ch,at);
}
static void str(tui_surface *sf,tui_rect clip,int x,int y,int w,const char *s,uint8_t at) {
    if(w>0) tui_put_str(sf,tui_rect_intersect(clip,tui_rect_make(x,y,w,1)),x,y,s,at);
}
static void centre(tui_surface *sf,tui_rect clip,int x,int w,int y,const char *s,uint8_t at) {
    int n=(int)strlen(s);if(n>w) n=w;
    str(sf,clip,x+(w-n)/2,y,n,s,at);
}
static void right(tui_surface *sf,tui_rect clip,int x,int w,int y,const char *s,uint8_t at) {
    int n=(int)strlen(s);if(n>w) n=w;
    str(sf,clip,x+w-n,y,n,s,at);
}
/* A house panel: dim cyan frame, inverse title chip on the left of the top
   edge, optional quiet text on the right of it. */
static void panel(tui_surface *sf,tui_rect clip,tui_rect r,const char *chip,const char *note,uint8_t note_at) {
    if(r.w<8 || r.h<2) return;
    tui_box(sf,tui_rect_intersect(r,clip),NULL,CHROME);
    if(chip) str(sf,clip,r.x+2,r.y,r.w-4,chip,TUI_ATTR(TUI_BLACK,TUI_CYAN|TUI_BRIGHT));
    if(note && *note) {
        char t[64];snprintf(t,sizeof(t)," %s ",note);
        int n=(int)strlen(t),room=r.w-4-(chip?(int)strlen(chip)+2:0);
        if(n<=room) str(sf,clip,r.x+r.w-2-n,r.y,n,t,note_at);
    }
}
/* A full-width rule with its title centred on it. Empty sections recede. */
static void rule(tui_surface *sf,tui_rect clip,int x,int w,int y,const char *title,unsigned n,bool alarm) {
    for(int i=0;i<w;i++) tui_put_char(sf,clip,x+i,y,'-',CHROME);
    char num[12];snprintf(num,sizeof(num),"%u",n);
    int tl=(int)strlen(title),nl=(int)strlen(num),total=tl+nl+4,xs=x+(w-total)/2;
    for(int i=0;i<total;i++) tui_put_char(sf,clip,xs+i,y,' ',CHROME);
    str(sf,clip,xs+1,y,tl,title,alarm?INK(TUI_RED|TUI_BRIGHT):n?VALUE:NOTE);
    str(sf,clip,xs+tl+3,y,nl,num,NOTE);
}

/* ------------------------------------------------------------- layout -- */

/* Column origins, all absolute. `wide` puts a contact on one line with its
   history beside it; otherwise the history sits on a second line, under
   the meter, so the strip reads as that meter's last minute. */
typedef struct {
    int x,w,id,label,label_w,state,meter,segs,dbm,trend,age,strip,sub,sub_w;
    bool wide;
} cols_t;
static cols_t layout(tui_rect a) {
    cols_t c={0};
    int avail=a.w-2;
    c.segs=12;
    if(avail>=99) {c.wide=true;c.label_w=avail-79>28?28:avail-79;}
    else {
        c.label_w=avail-35;
        if(c.label_w<8) {c.segs=6;c.label_w=avail-29;}
        if(c.label_w>24) c.label_w=24;
        if(c.label_w<4) c.label_w=4;
    }
    int w=35+c.label_w-(12-c.segs)+(c.wide?44:0);
    c.x=a.x+(a.w-w)/2;if(c.x<a.x) c.x=a.x;
    c.w=w;
    /* The spine is a left half-block, so the ID can sit hard against it. */
    c.id=c.x+1;c.label=c.id+5;c.state=c.label+c.label_w+1;
    c.meter=c.state+6;c.dbm=c.meter+c.segs+1;c.trend=c.dbm+4;c.age=c.trend+2;
    if(c.wide) {c.strip=c.age+5;c.sub=c.strip+14;c.sub_w=c.x+c.w-c.sub;}
    else {c.strip=c.meter+c.segs-12;c.sub=c.id;c.sub_w=c.strip-2-c.sub;}
    return c;
}
/* Cut a label at a word boundary when it does not fit its column. */
static void fit(char *out,size_t n,const char *s,int w) {
    snprintf(out,n,"%s",s);
    if(w<=0 || (int)strlen(out)<=w) return;
    out[w]=0;
    char *sp=strrchr(out,' '),*open=strrchr(out,'(');
    if(open && !strchr(open,')')) {while(open>out && open[-1]==' ') open--;*open=0;return;}     /* half a bracket says nothing */
    if(sp && sp-out>=w*3/5) *sp=0;
}

/* ------------------------------------------------------------- meters -- */

/* Twelve thin bars rising like a signal wedge: lit length is strength,
   ink brightness is freshness, unlit bars leave a faint baseline. */
static void meter(tui_surface *sf,tui_rect clip,int x,int y,int segs,int rssi,int64_t age) {
    int lit=(int)ceilf(scale01((float)rssi)*segs);
    uint8_t at=age<FRESH_US?VALUE:age<STALE_US?INK(TUI_WHITE):GHOST;
    for(int k=0;k<segs;k++) {
        int e=segs>1?2+k*6/(segs-1):8;
        tui_put_char(sf,clip,x+k,y,k<lit?LS_TUI_TRACE(e):LS_TUI_TRACE(1),k<lit?at:GHOST);
    }
}
static int bucket_level(int r,int levels) {
    int v=1+(r+100)*(levels-1)/65;return v<1?1:v>levels?levels:v;
}
/* 24 x 2.5 s buckets in twelve braille cells, two buckets to a cell, each a
   column of up to four dots. A bucket with no advert stays blank. */
static void strip(tui_surface *sf,tui_rect clip,int x,int y,const ls_sweep_device_t *d,int64_t now,uint8_t at) {
    for(int cell=0;cell<12;cell++) {
        unsigned bits=0;
        for(int half=0;half<2;half++) {
            int r=ls_sweep_bucket(d,now,23-(cell*2+half));
            if(r==-128) continue;
            bits |= ls_braille_column(bucket_level(r,4),half);
        }
        put(sf,clip,x+cell,y,bits?(int16_t)(0x2800|bits):' ',at);
    }
}
/* HUNT: one bucket per `pitch` cells, two rows tall, eight dot levels. */
static void strip_tall(tui_surface *sf,tui_rect clip,int x,int y,int pitch,const ls_sweep_device_t *d,int64_t now,uint8_t at) {
    for(int b=0;b<24;b++) {
        int r=ls_sweep_bucket(d,now,23-b);
        unsigned lo=0,hi=0;
        if(r!=-128) for(int k=0,lv=bucket_level(r,8);k<lv;k++) {if(k<4) lo|=ls_braille_dot(k,0)|ls_braille_dot(k,1);else hi|=ls_braille_dot(k-4,0)|ls_braille_dot(k-4,1);}
        for(int p=0;p<pitch;p++) {
            put(sf,clip,x+b*pitch+p,y,hi?(int16_t)(0x2800|hi):' ',at);
            put(sf,clip,x+b*pitch+p,y+1,lo?(int16_t)(0x2800|lo):' ',at);
        }
    }
}
static char trend(const ls_sweep_device_t *d,int64_t now) {
    float slope=ls_sweep_trend(d,now);return !isfinite(slope)?' ':slope>3?'^':slope<-3?'v':'=';
}
static void bearing(tui_surface *sf,tui_rect clip,int x,int w,int y,const char *name,double lat,double lon,const ls_gps_state_t *gps) {
    const double rad=.0174532925199433;
    double l1=gps->lat_deg*rad,l2=lat*rad,dl=(lon-gps->lon_deg)*rad;
    double h=pow(sin((l2-l1)/2),2)+cos(l1)*cos(l2)*pow(sin(dl/2),2);
    double distance=6371000*2*atan2(sqrt(h),sqrt(fmax(0,1-h)));
    double angle=fmod(atan2(sin(dl)*cos(l2),cos(l1)*sin(l2)-sin(l1)*cos(l2)*cos(dl))/rad+360,360);
    /* Same two columns as the TARGET facts it is listed with. */
    char t[64],far[16];snprintf(t,sizeof(t),"%03.0f deg  %s",angle,square_dist(far,sizeof(far),distance));
    str(sf,clip,x,y,9,name,NOTE);str(sf,clip,x+10,y,w-10,t,VALUE);
}
/* Stroke figures from the house glyph set, plus a minus bar. */
static int big_width(const char *s,int sx) {int n=(int)strlen(s);return n?n*3*sx+(n-1)*sx:0;}
static void big(tui_surface *sf,tui_rect clip,int x,int y,const char *s,int sx,int sy,uint8_t at) {
    for(int i=0;s[i];i++,x+=4*sx) {
        if(s[i]=='-') {for(int r=0;r<sy;r++) for(int k=0;k<3*sx;k++) tui_put_char(sf,clip,x+k,y+2*sy+r,LS_TUI_SHADE_FULL,at);}
        else if(ls_glyph_has(s[i])) ls_glyph_draw(sf,tui_rect_make(x-sx,y-(sy>1),5*sx,6*sy),s[i],at);
    }
}

/* ------------------------------------------------------------- header -- */

/* Instrument strip: five category counters, a joint, adverts/s and GPS. */
static int header(tui_surface *sf,tui_rect a,const cols_t *c,const ls_sweep_settings_t *s,const ls_sweep_status_t *st,bool fix,int64_t now) {
    tui_rect box=tui_rect_make(c->x,a.y,c->w,4);
    panel(sf,a,box," SWEEP ",NULL,0);
    unsigned n[SW_CATS]={0};for(unsigned i=0;i<count;i++) if(view[i].match.category<SW_CATS) n[view[i].match.category]++;
    static const unsigned order[]={SW_TRACKER,SW_CAMERA,SW_BODYCAM,SW_DRONE,SW_ATTACK};
    static const char *const code[]={"TRK","CAM","BWC","UAS","ATK"};
    /* Five equal category cells, a joint, then two receiver cells sharing
       what is left, so the divider never touches a label. */
    int iw=box.w-2,cw=(iw-1)/7,x0=box.x+1,rw=iw-1-5*cw,r1=rw/2,r2=rw-r1;
    char t[40];
    for(int j=0;j<5;j++) {
        unsigned cat=order[j];bool off=cat==SW_ATTACK && !(s->enabled&(1<<SW_ATTACK));
        centre(sf,a,x0+j*cw,cw,box.y+1,code[j],INK(cat_hue[cat]));
        snprintf(t,sizeof(t),"%u",n[cat]);
        centre(sf,a,x0+j*cw,cw,box.y+2,off?"off":t,off||!n[cat]?NOTE:INK(cat_hue[cat]|TUI_BRIGHT));
    }
    int jx=x0+5*cw;
    tui_put_char(sf,a,jx,box.y,'+',CHROME);tui_put_char(sf,a,jx,box.y+3,'+',CHROME);
    tui_put_char(sf,a,jx,box.y+1,'|',CHROME);tui_put_char(sf,a,jx,box.y+2,'|',CHROME);
    centre(sf,a,jx+1,r1,box.y+1,"ADV/S",NOTE);
    snprintf(t,sizeof(t),st->adverts_s>=999.5f?"%.0f":"%.1f",st->adverts_s);centre(sf,a,jx+1,r1,box.y+2,t,VALUE);
    centre(sf,a,jx+1+r1,r2,box.y+1,"GPS",NOTE);
    centre(sf,a,jx+1+r1,r2,box.y+2,fix?"FIX":"--",fix?VALUE:NOTE);
    /* View and sound on the bottom edge, left; receiver chips on the right. */
    snprintf(t,sizeof(t)," %s / %s ",view_names[screen_view],s->alerts_muted?"MUTED":"SOUND");
    if(box.x+2+(int)strlen(t)<jx) str(sf,a,box.x+2,box.y+3,(int)strlen(t),t,NOTE);
    int view_end=box.x+2+(int)strlen(t),xr=box.x+box.w-2;
    if(st->flood) {xr-=7;str(sf,a,xr,box.y+3,7," FLOOD ",ALERT);xr-=1;}
    LS_SNPRINTF(t_ls_sweep_ui_ble_s_wifi_cache, t,sizeof(t)," BLE %s / WiFi CACHE ",st->running?"RX":st->requested?"WAIT":"OFF");
    if(xr-(int)strlen(t)<=view_end) snprintf(t,sizeof(t)," BLE %s CACHE ",st->running?"RX":st->requested?"WAIT":"OFF");
    int rl=(int)strlen(t);str(sf,a,xr-rl,box.y+3,rl,t,NOTE);
    int y=box.y+box.h;
    if(st->reader_state!=SW_READER_OFF) {
        char line[80];
        const ls_sweep_reader_t *r=&st->reader;
        if(r->seen_us && now-r->seen_us<LS_SWEEP_LIST_US) {
            snprintf(line,sizeof(line),"READERS %s %u/100",r->hopping?"hopping":"possible toll",r->confidence);
            int used=(int)strlen(line);
            if(c->w<58) {
                str(sf,a,c->x,y++,c->w,line,VALUE);
                used=0;
            }
            snprintf(line+used,sizeof(line)-used,"  %.2f MHz  %u ch  %lds ago",
                     r->hz/1e6,r->channels,(long)((now-r->seen_us)/1000000));
        } else snprintf(line,sizeof(line),"READERS  %s",st->reader_state==SW_READER_LISTEN?"listening":
                        st->reader_state==SW_READER_ERROR?"scan failed":st->reader_state==SW_READER_IDLE?"between scans":"waiting for radio");
        str(sf,a,c->x,y++,c->w,line,r->seen_us && now-r->seen_us<LS_SWEEP_LIST_US?VALUE:NOTE);
    }
    return y;
}

/* --------------------------------------------------------------- LIST -- */

/* The names the card has for a contact (ls_ble_names.h, cache reads only):
   the name a Bluetooth device gave before, and its maker when the address
   is public. Addresses as shown, a Bluetooth one turned from air order. */
static void shown_mac(const ls_sweep_device_t *d,uint8_t be[6]) {for(int i=0;i<6;i++) be[i]=d->mac[d->radio?i:5-i];}
static bool own_name(const ls_sweep_device_t *d,char *out,size_t n) {
    if(d->radio) return false;
    uint8_t be[6];shown_mac(d,be);
    return ls_ble_names_device(be,d->address_type,out,n);
}
static bool maker(const ls_sweep_device_t *d,char *out,size_t n) {
    if(!d->radio && (d->address_type&1)) return false;     /* random: no maker */
    uint8_t be[6];shown_mac(d,be);
    return ls_ble_names_maker(be,out,n);
}
static void sub_text(char *t,size_t n,const ls_sweep_device_t *d,unsigned section,int64_t now,bool fix,bool *badge) {
    int64_t age=now-d->seen_us;*badge=false;
    if(section==SW_WITH_YOU) {
        if(age>=60000000) {snprintf(t,n,"LOST  unheard %ldm",(long)(age/60000000));return;}
        long m=(long)((now-d->separated_us)/60000000);
        char moved[24];
        if(d->places) snprintf(moved,sizeof(moved),"%u places",d->places);
        else {char far[16];snprintf(moved,sizeof(moved),"moved %s",square_dist(far,sizeof(far),d->moved_m));}
        if(ls_sweep_alarm(d,fix)) {*badge=true;snprintf(t,n,"%ldm  %s",m,moved);return;}
        if(fix) snprintf(t,n,"with you %ldm  %s",m,moved);
        else LS_SNPRINTF(t_ls_sweep_ui_with_you_ldm_time, t,n,"with you %ldm (time only)",m);
        return;
    }
    char own[LS_BLE_NAMES_LEN],mk[LS_BLE_NAMES_LEN];
    const char *v=*d->match.vendor?d->match.vendor:maker(d,mk,sizeof(mk))?mk:"";
    char who[80];
    if(own_name(d,own,sizeof(own))) snprintf(who,sizeof(who),"\"%s\"%s%s",own,*v?"  ":"",v);
    else snprintf(who,sizeof(who),"%s",v);
    if(d->places) snprintf(t,n,"%s  %u places",who,d->places);
    else snprintf(t,n,"%s",who);
}
static int draw_row(tui_surface *sf,tui_rect a,const cols_t *c,const ls_sweep_device_t *d,int y,int64_t now,bool fix,unsigned section,bool sel) {
    int64_t age=now-d->seen_us;uint8_t hue=category_ink(d->match.category,age);
    bool two=!c->wide && section!=SW_PASSING;
    char t[64],id[16];ls_sweep_track_id(d,id,sizeof(id));
    /* Spine: a half-block tab in the category hue down the entry, its last
       line cut short so neighbours of one category never run together. */
    if(two) tui_put_char(sf,a,c->x,y,LS_TUI_BLOCK_LEFT,hue);
    tui_put_char(sf,a,c->x,y+(two?1:0),LS_TUI_SEXT(0x05),hue);
    /* Selection is the house inverse, on the ID alone. */
    if(sel) str(sf,a,c->id,y,4,id,TUI_ATTR(TUI_BLACK,TUI_ATTR_FG(hue)|TUI_BRIGHT));
    else {str(sf,a,c->id,y,4,id,NOTE);put(sf,a,c->id,y,id[0],hue);}
    fit(t,sizeof(t),d->match.label,c->label_w);
    str(sf,a,c->label,y,c->label_w,t,hue);
    str(sf,a,c->state,y,4,d->match.state==SW_STATE_SEPARATED?"sep":d->match.state==SW_STATE_NEAR?"near":"",NOTE);
    meter(sf,a,c->meter,y,c->segs,d->rssi,age);
    snprintf(t,sizeof(t),"%d",d->rssi<-99?-99:d->rssi);
    right(sf,a,c->dbm,3,y,t,age<STALE_US?VALUE:NOTE);
    tui_put_char(sf,a,c->trend,y,trend(d,now),VALUE);
    long seconds=(long)((now-d->first_us)/1000000);
    if(seconds<60) snprintf(t,sizeof(t),"%lds",seconds);
    else if(seconds<3600) snprintf(t,sizeof(t),"%ldm",seconds/60);
    else snprintf(t,sizeof(t),"%ldh",seconds/3600>99?99:seconds/3600);
    right(sf,a,c->age,3,y,t,NOTE);
    if(section==SW_PASSING && !c->wide) return 1;
    int sy=c->wide?y:y+1;
    if(section!=SW_PASSING) strip(sf,a,c->strip,sy,d,now,hue);
    bool badge;sub_text(t,sizeof(t),d,section,now,fix,&badge);
    int x=c->sub,w=c->sub_w;
    /* The one alarm on this screen: GPS-backed WITH YOU, red inverse. It
       sits under the numbers in portrait, ahead of the detail in landscape. */
    if(badge) {
        if(c->wide) {str(sf,a,x,sy,10," WITH YOU ",ALERT);x+=11;w-=11;}
        else str(sf,a,c->dbm-1,sy,10," WITH YOU ",ALERT);
    }
    str(sf,a,x,sy,w,t,NOTE);
    return two?2:1;
}
/* --------------------------------------------------- while it is quiet -- */

/* What the last run held, kept by this screen while the list showed it:
   stopping clears the receiver's table, and a stopped screen should still
   say what was there. */
typedef struct { char label[22]; uint8_t cat; int8_t rssi; } last_one_t;
static struct {
    bool valid;
    int64_t end_us;
    unsigned n[SW_CATS],total;
    last_one_t top[4];
    unsigned ntop;
} last_run;
static void last_run_keep(int64_t now) {
    if(!count) return;
    last_run.valid=true;last_run.end_us=now;last_run.total=count;
    memset(last_run.n,0,sizeof(last_run.n));
    for(unsigned i=0;i<count;i++) if(view[i].match.category<SW_CATS) last_run.n[view[i].match.category]++;
    last_run.ntop=0;
    for(unsigned i=0;i<count && last_run.ntop<4;i++) {
        last_one_t *o=&last_run.top[last_run.ntop++];
        snprintf(o->label,sizeof(o->label),"%s",view[i].match.label[0]?view[i].match.label:view[i].match.vendor);
        o->cat=view[i].match.category;o->rssi=view[i].rssi;
    }
}
static void fmt_ago(char *t,size_t n,int64_t us) {
    long s=(long)(us/1000000);
    if(s<60) snprintf(t,n,"%lds",s);else if(s<3600) snprintf(t,n,"%ldm",s/60);else snprintf(t,n,"%ldh",s/3600);
}
static const unsigned cat_order[]={SW_TRACKER,SW_CAMERA,SW_BODYCAM,SW_DRONE,SW_ATTACK};
static const char *const cat_code[]={"TRK","CAM","BWC","UAS","ATK"};
static const char cat_letter[SW_CATS]={'C','B','D','T','A'};

/* LAST RUN: the counts and the strongest few, as they were. */
static int last_box(tui_surface *sf,tui_rect a,const cols_t *c,int y,int64_t now) {
    if(!last_run.valid) return 0;
    int h=4+(int)last_run.ntop;
    char t[64],ago[16];fmt_ago(ago,sizeof(ago),now-last_run.end_us);
    snprintf(t,sizeof(t),"%u heard, %s ago",last_run.total,ago);
    panel(sf,a,tui_rect_make(c->x,y,c->w,h)," LAST HEARD ",t,NOTE);
    int x=c->x+2;
    for(int j=0;j<5;j++) {
        unsigned cat=cat_order[j];
        snprintf(t,sizeof(t),"%s %u",cat_code[j],last_run.n[cat]);
        str(sf,a,x,y+1,(int)strlen(t),t,last_run.n[cat]?INK(cat_hue[cat]|TUI_BRIGHT):GHOST);
        x+=(int)strlen(t)+2;
    }
    for(unsigned i=0;i<last_run.ntop;i++) {
        const last_one_t *o=&last_run.top[i];
        int yy=y+3+(int)i;uint8_t hue=o->cat<SW_CATS?cat_hue[o->cat]:TUI_WHITE;
        tui_put_char(sf,a,c->x+2,yy,o->cat<SW_CATS?cat_letter[o->cat]:'?',INK(hue|TUI_BRIGHT));
        str(sf,a,c->x+4,yy,c->w-16,o->label,INK(hue));
        meter(sf,a,c->x+c->w-14,yy,8,o->rssi,STALE_US);
        snprintf(t,sizeof(t),"%4d",o->rssi);right(sf,a,c->x+c->w-6,4,yy,t,NOTE);
    }
    return h+1;
}

/* SINCE BOOT: the receiver's lifetime counters, a line meter per category
   on a log scale (a hundred adverts is half, ten thousand the whole). */
static int boot_box(tui_surface *sf,tui_rect a,const cols_t *c,int y,int64_t now) {
    static ls_sweep_stats_t s;static int64_t at=-1;
    if(at<0 || now-at>1000000 || now<at) {ls_sweep_stats(&s,now);at=now;}
    ls_sweep_settings_t set;ls_sweep_settings_get(&set);
    const int h=7;
    char t[48];
    snprintf(t,sizeof(t),"%lu adverts",(unsigned long)s.adverts_in);
    panel(sf,a,tui_rect_make(c->x,y,c->w,h)," SINCE BOOT ",t,NOTE);
    const bool two=c->w>=44;
    const int mw=two?c->w-34:c->w-16;
    for(int j=0;j<5;j++) {
        unsigned cat=cat_order[j];bool on=set.enabled&(1u<<cat);
        int yy=y+1+j;uint32_t n=s.accepted[cat];
        str(sf,a,c->x+2,yy,3,cat_code[j],INK(cat_hue[cat]|(n?TUI_BRIGHT:0)));
        float f=n?log10f((float)n+1.0f)/4.0f:0;if(f>1) f=1;
        int lit=(int)lroundf(f*mw);if(n && !lit) lit=1;
        tui_put_char(sf,a,c->x+6,yy,'[',GHOST);
        for(int k=0;k<mw;k++) tui_put_char(sf,a,c->x+7+k,yy,k<lit?'=':'.',k<lit?INK(cat_hue[cat]|TUI_BRIGHT):INK(cat_hue[cat]));
        tui_put_char(sf,a,c->x+7+mw,yy,']',GHOST);
        if(on) snprintf(t,sizeof(t),"%lu",(unsigned long)n);else snprintf(t,sizeof(t),"off");
        right(sf,a,c->x+8+mw,6,yy,t,on && n?VALUE:NOTE);
    }
    if(two) {
        int x=c->x+c->w-18;
        static const char *const L[]={"ADDR/60S","EXPIRED","FLOODS","TABLE"};
        unsigned long v[4]={(unsigned long)s.unique_addresses_min,(unsigned long)s.expiries,(unsigned long)s.flood_entries,(unsigned long)s.table_size};
        for(int i=0;i<4;i++) {
            tui_put_char(sf,a,x-2,y+1+i,'|',CHROME);
            str(sf,a,x,y+1+i,9,L[i],NOTE);
            snprintf(t,sizeof(t),"%lu",v[i]);right(sf,a,x+9,7,y+1+i,t,i==2 && v[i]?INK(TUI_RED|TUI_BRIGHT):VALUE);
        }
        tui_put_char(sf,a,x-2,y+5,'|',CHROME);
        str(sf,a,x,y+5,16,set.logging?"log to card ON":"log to card off",set.logging?INK(TUI_GREEN):NOTE);
    }
    return h+1;
}

/* THE BAND: 2.4 GHz as SWEEP hears it. The three BLE advertising channels
   it listens on stand as masts (37, 38, 39), the data channels it does not
   are a faint comb, and the three Wi-Fi channels the cache holds are the
   humps. Static: it is a plan, lit while the receiver runs. */
static int band_box(tui_surface *sf,tui_rect a,const cols_t *c,int y,bool live) {
    const int h=10,w=c->w-4,x=c->x+2;
    if(w<30) return 0;
    panel(sf,a,tui_rect_make(c->x,y,c->w,h)," 2.4 GHz ",live?"listening on 37 38 39":ls_tui_is_square()?"BLE and Wi-Fi":"what START listens to",NOTE);
    const float lo=2400.0f,hi=2484.0f;
#define COL(mhz) (x+(int)lroundf(((mhz)-lo)*(float)(w-1)/(hi-lo)))
    const int base=y+6;
    /* the comb: BLE data channels every 2 MHz, 2404..2478 */
    for(int f=2404;f<=2478;f+=2) if(f!=2426) tui_put_char(sf,a,COL((float)f),base,':',GHOST);
    /* Wi-Fi 1, 6, 11: 22 MHz humps */
    static const int WIFI[3]={2412,2437,2462};
    static const char *const WN[3]={"1","6","11"};
    for(int i=0;i<3;i++) {
        int l=COL(WIFI[i]-10.0f),r=COL(WIFI[i]+10.0f),m=COL((float)WIFI[i]);
        uint8_t at=INK(TUI_BLUE|TUI_BRIGHT);
        tui_put_char(sf,a,l,base-1,'/',at);tui_put_char(sf,a,r,base-1,'\\',at);
        tui_put_char(sf,a,l+1,base-2,'.',at);tui_put_char(sf,a,r-1,base-2,'.',at);
        for(int k=l+2;k<=r-2;k++) tui_put_char(sf,a,k,base-2,'-',at);
        str(sf,a,m-(int)strlen(WN[i])/2,base+2,3,WN[i],INK(TUI_BLUE|TUI_BRIGHT));
    }
    /* the masts */
    static const int ADV[3]={2402,2426,2480};
    static const char *const AN[3]={"37","38","39"};
    const uint8_t mast=live?INK(TUI_GREEN|TUI_BRIGHT):INK(TUI_GREEN);
    for(int i=0;i<3;i++) {
        int m=COL((float)ADV[i]);
        for(int r=base-3;r<=base;r++) tui_put_char(sf,a,m,r,'|',mast);
        tui_put_char(sf,a,m,base-4,live?'*':'o',mast);
        int lx=m-1;if(lx<x) lx=x;if(lx+2>x+w) lx=x+w-2;
        str(sf,a,lx,base-5,2,AN[i],mast);
    }
    /* the scale */
    for(int k=0;k<w;k++) tui_put_char(sf,a,x+k,base+1,'-',CHROME);
    str(sf,a,x,base+1,4,"2400",NOTE);
    right(sf,a,x,w,base+1,"2484",NOTE);
    right(sf,a,x,w,base+2,"Wi-Fi",NOTE);
    str(sf,a,x+w-17,base-5,8,"BLE adv",NOTE);
#undef COL
    return h+1;
}

/* KNOWS BY NAME: what the signature table holds, kind by kind in the kind's
   colour, as many as fit. */
static void names_box(tui_surface *sf,tui_rect a,const cols_t *c,int y,int h) {
    if(h<4 || c->w<30) return;
    wd_sig_ensure();
    const int n=wd_sig_count();
    char t[32];
    snprintf(t,sizeof(t),"%d signatures",n);
    panel(sf,a,tui_rect_make(c->x,y,c->w,h)," KNOWS BY NAME ",t,NOTE);
    const int x0=c->x+2,x1=c->x+c->w-2,y1=y+h-1;
    int x=x0,yy=y+1;
    static const uint8_t order[SW_CATS]={SW_TRACKER,SW_CAMERA,SW_BODYCAM,SW_DRONE,SW_ATTACK};
    for(int k=0;k<SW_CATS;k++) for(int i=0;i<n;i++) {
        const wd_sig_info_t *g=wd_sig_at(i);
        if(!g || ls_sweep_tag_category(g->tags)!=order[k]) continue;
        const int w=(int)strlen(g->label);
        if(x>x0 && x+w>x1) {x=x0;yy++;}
        if(yy>=y1) return;
        str(sf,a,x,yy,x1-x,g->label,INK(cat_hue[order[k]]|(i&1?TUI_BRIGHT:0)));
        x+=w+2;
    }
}

static EXT_RAM_BSS_ATTR sweep_history_t session;      /* the last session, stopped or not */
static bool session_on;
static void session_step(const ls_sweep_status_t *st,int64_t now) {
    if(!st->requested) {session_on=false;return;}
    if(!session_on || now<session.start_us) {sweep_history_begin(&session,now);session_on=true;}
    unsigned n[SW_CATS]={0};
    for(unsigned i=0;i<count;i++) if(view[i].match.category<SW_CATS) n[view[i].match.category]++;
    sweep_history_add(&session,n,st->adverts_s,now);
}
/* The session, stacked by kind. A cell takes the kind with most of its dots. */
static void session_graph(tui_surface *sf,tui_rect g) {
    static const uint8_t bit[4][2]={{0x01,0x08},{0x02,0x10},{0x04,0x20},{0x40,0x80}};
    const int most=sweep_history_top(&session),dots=g.h*4,top=most<1 || ls_tui_is_square()?most:most<4?4:most;     /* one contact does not fill a tall box */
    if(!session.used) return;
    /* A second a column, newest at the right, each as broad as lets them all
       in: ten seconds fill the box, and it holds more as the session grows. */
    const int wide=g.w*2,used=session.used,each=!session_on || used>=wide?0:wide/used>8?8:wide/used,from=wide-used*each;
#define AT(dot) (!each?(dot)*used/wide:(dot)<from?-1:((dot)-from)/each)
    if(top<1) {                 /* no contacts: what the receiver takes in */
        int most=1;for(int i=0;i<session.used;i++) if(session.rate[i]>most) most=session.rate[i];
        for(int cx=0;cx<g.w;cx++) for(int cy=0;cy<g.h;cy++) {
            unsigned bits=0;
            for(int half=0;half<2;half++) {
                const int i=AT(cx*2+half);if(i<0) continue;
                const int h=session.rate[i]*dots/most-(g.h-1-cy)*4;
                if(h>0) bits|=ls_braille_column(h>4?4:h,half);
            }
            if(bits) put(sf,g,g.x+cx,g.y+cy,(int16_t)(0x2800|bits),INK(TUI_BLUE|TUI_BRIGHT));
        }
        return;
    }
    for(int cx=0;cx<g.w;cx++) for(int cy=0;cy<g.h;cy++) {
        unsigned bits=0,votes[SW_CATS]={0};
        for(int half=0;half<2;half++) {
            const int i=AT(cx*2+half);if(i<0) continue;
            for(int j=0;j<4;j++) {
                const int kind=sweep_history_dot(session.n[i],cat_order,dots-1-(cy*4+j),dots,top);
                if(kind>=0) {bits|=bit[j][half];votes[kind]++;}
            }
        }
        if(!bits) continue;
        int best=0;for(int k=1;k<SW_CATS;k++) if(votes[k]>votes[best]) best=k;
        put(sf,g,g.x+cx,g.y+cy,(int16_t)(0x2800|bits),INK(cat_hue[best]|TUI_BRIGHT));
    }
#undef AT
}
/* One contact's last minute, each bucket in the heat it had. */
static void minute_graph(tui_surface *sf,tui_rect g,const ls_sweep_device_t *d,int64_t now) {
    for(int cx=0;cx<g.w;cx++) {
        const int v=ls_sweep_bucket(d,now,23-cx*24/g.w);
        if(v==-128) continue;
        const int dots=(int)ceilf(scale01(v)*g.h*4);
        for(int cy=0;cy<g.h;cy++) {
            const int n=dots-(g.h-1-cy)*4;
            if(n>0) put(sf,g,g.x+cx,g.y+cy,(int16_t)(0x2800|ls_braille_column(n>4?4:n,0)|ls_braille_column(n>4?4:n,1)),zone_ink(zone((float)v),true));
        }
    }
}
static void sq_edge(tui_surface *sf,tui_rect r,int y,bool at_right,const char *s,uint8_t at) {
    char t[64];snprintf(t,sizeof(t)," %.*s ",r.w-8<60?r.w-8:60,s);
    str(sf,r,at_right?r.x+r.w-2-(int)strlen(t):r.x+2,y,(int)strlen(t),t,at);
}
/* Under a list that leaves room: the session so far, stacked by kind, and the loudest contact's last minute; under
   those the receiver's own counters and what it listens to, as when it is quiet. */
static void under_list(tui_surface *sf,tui_rect a,const cols_t *c,int y,int64_t now) {
    if(ls_dui_desk()) return;
    const int room=a.y+a.h-y;
    if(room<6) return;
    char t[64],ago[16],id[16];
    const bool side=c->w>=80,both=room>=13;
    int h=side || !both?room:room>=26?10:room/2;
    if(h>12) h=12;
    tui_rect g=tui_rect_make(c->x,y,side?c->w/2:c->w,h),n=side?tui_rect_make(g.x+g.w,y,c->w-g.w,h):tui_rect_make(c->x,y+h,c->w,both?room-h<h?room-h:h:0);
    fmt_ago(ago,sizeof(ago),now-session.start_us);
    snprintf(t,sizeof(t),"%s, most at once %d",ago,sweep_history_top(&session));
    panel(sf,a,g," THIS SESSION ",t,NOTE);
    session_graph(sf,tui_rect_make(g.x+2,g.y+1,g.w-4,g.h-2));
    if(n.h<5 || !count) return;
    unsigned best=0;for(unsigned i=1;i<count;i++) if(view[i].rssi>view[best].rssi) best=i;
    const ls_sweep_device_t *d=&view[best];ls_sweep_track_id(d,id,sizeof(id));
    panel(sf,a,n," LOUDEST ",NULL,0);
    snprintf(t,sizeof(t),"%s %.20s  %d dBm",id,d->match.label,d->rssi);sq_edge(sf,n,n.y,true,t,category_ink(d->match.category,now-d->seen_us));
    minute_graph(sf,tui_rect_make(n.x+2,n.y+1,n.w-4,n.h-2),d,now);
    if(side) return;
    int yy=n.y+n.h;
    if(yy+7<=a.y+a.h) yy+=boot_box(sf,a,c,yy,now)-1;
    if(yy+10<=a.y+a.h) band_box(sf,a,c,yy,true);
}
static void quiet(tui_surface *sf,tui_rect a,const cols_t *c,int y,const ls_sweep_status_t *st,int64_t now) {
    bool live=st->running;
    /* quiet is said of a receiver that hears senders and knows none of them, never of one that hears nothing */
    const bool hears=live && now-st->last_advert_us<10000000;
    const char *word=hears?"QUIET":st->requested?"WAIT":"OFF";
    char t[64];
    int room=a.y+a.h-y,box_h=10;
    int box_w=c->w<38?c->w:38;
    /* Tall enough: a smaller receiver panel at the top, and under it what
       the last run held, what came in since boot and the band itself. */
    if(!ls_tui_is_wide() && c->w>=40 && room>=box_h+1+7+1+10) {
        const int bottom=a.y+a.h;
        int yy=y+box_h+1;
        /* most telling first: what was there, then the counters, then the plan */
        if(last_run.valid && yy+4+(int)last_run.ntop<=bottom) yy+=last_box(sf,a,c,yy,now);
        if(session.used>9 && yy+8<=bottom) {
            const tui_rect g=tui_rect_make(c->x,yy,c->w,8);char ago[16];
            fmt_ago(ago,sizeof(ago),session.next_us-session.start_us);snprintf(t,sizeof(t),"%s, most at once %d",ago,sweep_history_top(&session));
            panel(sf,a,g,live?" THIS SESSION ":" LAST SESSION ",t,NOTE);
            session_graph(sf,tui_rect_make(g.x+2,g.y+1,g.w-4,6));yy+=9;
        }
        if(yy+7<=bottom) yy+=boot_box(sf,a,c,yy,now);
        if(yy+10<=bottom) yy+=band_box(sf,a,c,yy,live);
        names_box(sf,a,c,yy,bottom-yy<16?bottom-yy:16);
        a.y=y;a.h=box_h;
    }
    /* Sideways: the counters and the band left of the receiver, the names right. */
    if(ls_tui_is_wide() && !ls_tui_compact() && c->w>=100 && room>=17) {
        const int side=(c->w-box_w)/2-1;
        cols_t l=*c,r=*c;
        l.w=r.w=side;r.x=c->x+c->w-side;
        int yy=y;
        if(last_run.valid && 4+(int)last_run.ntop+8<=room) yy+=last_box(sf,a,&l,yy,now);
        yy+=boot_box(sf,a,&l,yy,now);
        if(yy+10<=a.y+a.h) band_box(sf,a,&l,yy,live);
        names_box(sf,a,&r,y,room);
    }
    if(a.y+a.h-y<box_h) box_h=a.y+a.h-y;
    tui_rect box=tui_rect_make(c->x+(c->w-box_w)/2,y+(a.y+a.h-y-box_h)/2,box_w,box_h);
    panel(sf,a,box,live?" RECEIVER ":st->requested?" STARTING ":" STOPPED ",NULL,0);
    int yy=box.y+2,cx=box.x+box.w/2;
    big(sf,a,cx-big_width(word,1)/2,yy,word,1,1,hears?VALUE:NOTE);yy+=6;
    if(hears) snprintf(t,sizeof(t),"hears adverts, knows none of them");
    else if(live) snprintf(t,sizeof(t),"no adverts for %lds",(long)((now-st->last_advert_us)/1000000));
    else snprintf(t,sizeof(t),"%.34s",!st->requested?"receiver stopped":st->status[0]?st->status:"BLE starting / waiting");
    centre(sf,a,box.x+1,box.w-2,yy,t,VALUE);
}
static ls_slide_pick_t list_drag;
static unsigned list_top;
static bool pick_shown;
static void slide_to(int row);
static void draw_list(tui_surface *sf,tui_rect a,const cols_t *c,int y,const ls_sweep_status_t *st,bool fix,int64_t now) {
    if(!count && !st->owner_nearby) {
        if(!st->reader.seen_us || now-st->reader.seen_us>=LS_SWEEP_LIST_US) quiet(sf,a,c,y,st,now);
        return;
    }
    /* Column heads, quiet, over the columns they name. */
    str(sf,a,c->id,y,4,"ID",NOTE);str(sf,a,c->label,y,c->label_w,"CONTACT",NOTE);
    str(sf,a,c->state,y,5,"STATE",NOTE);str(sf,a,c->meter,y,c->segs,c->segs>=12?"SIGNAL":"SIG",NOTE);
    right(sf,a,c->dbm,3,y,"dBm",NOTE);right(sf,a,c->age,3,y,"AGE",NOTE);
    if(c->wide) {str(sf,a,c->strip,y,12,"LAST 60 s",NOTE);str(sf,a,c->sub,y,c->sub_w,"DETAIL",NOTE);}
    y+=2;
    static const char *const sections[]={"WITH YOU","NEW","PASSING"};
    unsigned in[3]={0};bool alarm=false;
    for(unsigned i=0;i<count;i++) {unsigned s=ls_sweep_section(&view[i],now,fix);in[s]++;if(s==SW_WITH_YOU && ls_sweep_alarm(&view[i],fix)) alarm=true;}
    /* A page starts at the selected rank when the list cannot fit, and stays
       while that one is on it. */
    unsigned start=0;if(selected && pick>3) start=pick-3;
    if(selected && pick_shown && list_top<=pick) start=list_top;
    const int top_y=y;
    int bottom=a.y+a.h;
    /* Breathing room between sections only when everything fits; a page
       that cannot show it all keeps its last line for the count. */
    int need=3+(st->owner_nearby?1+(in[SW_PASSING]?1:0):0);
    for(unsigned i=start;i<count;i++) need+=c->wide || ls_sweep_section(&view[i],now,fix)==SW_PASSING?1:2;
    int gap=need+2<=bottom-y?1:0;
    bool paged=start>0 || need>bottom-y;
    pick_shown=false;
    if(paged) bottom--;
    if(st->owner_nearby) bottom--;
    for(unsigned section=0;section<3 && y<bottom;section++) {
        rule(sf,a,c->x,c->w,y++,sections[section],in[section],section==SW_WITH_YOU && alarm);
        for(unsigned i=start;i<count && y<bottom;i++) {
            ls_sweep_device_t *d=&view[i];if(ls_sweep_section(d,now,fix)!=section) continue;
            int need=c->wide || section==SW_PASSING?1:2;
            if(y+need>bottom) {y=bottom;break;}
            int used=draw_row(sf,a,c,d,y,now,fix,section,d->serial==selected && !owner_selected);
            for(int r=0;r<used;r++) if(y+r-a.y>=0 && y+r-a.y<128) row_device[y+r-a.y]=(int)i;
            if(i==pick) pick_shown=true;
            list_shown++;y+=used;
        }
        if(section<2) y+=gap;
    }
    list_top=start;
    int line,step;
    if(y>top_y && ls_slide_lines(&list_drag,tui_rect_make(c->x,top_y,c->w,y-top_y),&line,&step)) {
        slide_to(line);pick_shown=true;
        if(step<0?start>0:step>0 && start+list_shown<count) list_top=start+step;
    }
    if(st->owner_nearby) {
        if(y>bottom) y=bottom;
        char t[64];LS_SNPRINTF(t_ls_sweep_ui_owner_nearby_tags_u, t,sizeof(t),"owner-nearby tags: %u (rotating, not tracked)",st->owner_nearby);
        if(owner_selected) tui_put_char(sf,a,c->x,y,'>',VALUE);
        str(sf,a,c->id,y,c->x+c->w-c->id,t,NOTE);
        if(y-a.y>=0 && y-a.y<128) row_device[y-a.y]=-2;
        bottom++;
    }
    if(!paged) under_list(sf,a,c,y+1,now);
    if(paged && bottom>=a.y) {
        /* The page footer is a rule like the section heads, naming what is
           off the page above and below. */
        unsigned below=count-start-list_shown;char t[48];
        if(start && below) LS_SNPRINTF(t_ls_sweep_ui_u_above_u_below, t,sizeof(t)," %u above  %u below ",start,below);
        else if(start) snprintf(t,sizeof(t)," %u above ",start);
        else snprintf(t,sizeof(t)," %u below ",below);
        for(int i=0;i<c->w;i++) tui_put_char(sf,a,c->x+i,bottom,'-',CHROME);
        centre(sf,a,c->x,c->w,bottom,t,NOTE);
    }
}

/* --------------------------------------------------------------- HUNT -- */

/* Cold-to-hot VFD gauge: 16 segments in four heat zones, the 15 s peak held
   in white, a zone-coloured scale under it. Returns rows used. */
static int gauge(tui_surface *sf,tui_rect a,int x,int w,int y,float value,float peak,bool peak_live) {
    const int segs=16,pitch=w>=46?2:1,span=segs*pitch;
    int gx=x+(w-span)/2;
    str(sf,a,gx-6,y,4,"COLD",zone_ink(0,true));
    str(sf,a,gx+span+2,y,3,"HOT",zone_ink(3,true));
    int lit=(int)ceilf(scale01(value)*segs),held=peak_live?(int)ceilf(scale01(peak)*segs)-1:-1;
    if(!isfinite(value)) lit=0;
    for(int k=0;k<segs;k++) {
        uint8_t at=k<lit?zone_ink(k*4/segs,true):k==held?VALUE:GHOST;
        for(int r=0;r<2;r++) for(int p=0;p<pitch;p++)
            tui_put_char(sf,a,gx+k*pitch+p,y+r,p<pitch-1||pitch==1?LS_TUI_BLOCK_FULL:LS_TUI_BLOCK_LEFT,at);
    }
    /* Zone boundaries: -100 -84 -67 -51 -35, each in the hue it opens. */
    for(int z=0;z<=4;z++) {
        char t[8];snprintf(t,sizeof(t),"%d",-100+z*65/4);
        int n=(int)strlen(t),bx=gx+z*span/4-(z==4?(pitch==2?1:0):0),tx=bx-n/2;
        str(sf,a,tx,y+2,n,t,zone_ink(z>3?3:z,false));
    }
    return 3;
}
/* Two aligned columns of facts about the target: quiet label, bright value. */
static void fact(tui_surface *sf,tui_rect clip,int x,int w,int y,const char *label,const char *value) {
    str(sf,clip,x,y,9,label,NOTE);str(sf,clip,x+10,y,w-10,value,VALUE);
}
static void draw_hunt(tui_surface *sf,tui_rect a,const cols_t *c,int y,const ls_sweep_device_t *d,bool fix,int64_t now) {
    char id[16],t[96];
    if(owner_selected) snprintf(id,sizeof(id),"near-owner");else ls_sweep_track_id(d,id,sizeof(id));
    int64_t age=now-d->seen_us;
    float value=slow?d->slow:d->fast,delta=ls_sweep_hunt_trend(d,now,slow);
    float pk=slow?d->slow_peak:d->peak;bool pk_live=now-(slow?d->slow_peak_us:d->peak_us)<15000000;
    bool near=owner_selected || d->match.state==SW_STATE_NEAR;
    size_t nd=0;const ls_rid_drone_t *drone=NULL;
    if(d->match.category==SW_DRONE && fix) {
        nd=ls_rid_snapshot(drones,LS_RID_MAX,now);
        for(size_t j=0;j<nd;j++) if(!memcmp(drones[j].mac,d->mac,6) && drones[j].address_type==d->address_type) {drone=&drones[j];break;}
    }
    int extra=(near?1:0)+(drone?2:0);
    int bottom=a.y+a.h,avail=bottom-y;
    /* Portrait stacks hero, history and facts; landscape puts the hero on
       the left and the other two in a column on the right. Either way the
       group sits a little above the optical centre of the free space. */
    int sx=c->w>=46?2:1,sy=1;
    tui_rect hero,hist,facts;
    int fh=10+extra;
    if(c->wide) {
        int lw=c->w/2;
        int hh=5*sy+12;if(hh>avail) hh=avail;
        int rh=6+1+fh,gh=hh>rh?hh:rh;if(gh>avail) gh=avail;
        int y0=y+(avail-gh)/3;
        hero=tui_rect_make(c->x,y0,lw,hh);
        hist=tui_rect_make(c->x+lw+1,y0,c->w-lw-1,6);
        /* Spend the gap on target details before clipping a warning. */
        int offset=hist.h+(avail>=hist.h+1+fh);
        facts=tui_rect_make(hist.x,y0+offset,hist.w,hh-offset>fh?hh-offset:fh);
        if(facts.y+facts.h>bottom) facts.h=bottom-facts.y;
    } else {
        int hh=5*sy+12,gh=hh+1+6+1+fh;
        int y0=y+(avail>gh?(avail-gh)/3:0);
        hero=tui_rect_make(c->x,y0,c->w,hh);
        hist=tui_rect_make(c->x,y0+hh+1,c->w,6);
        facts=tui_rect_make(c->x,hist.y+7,c->w,fh);
        if(facts.y+facts.h>bottom) facts.h=bottom-facts.y;
    }
    panel(sf,a,hero," HUNT ",NULL,0);
    {   /* Identity on the top edge, right side, in the category hue. */
        snprintf(t,sizeof(t),"%s  %.20s",id,d->match.label);
        int n=(int)strlen(t);
        if(n+12<hero.w) {
            str(sf,a,hero.x+hero.w-3-n,hero.y,1," ",CHROME);
            str(sf,a,hero.x+hero.w-2-n,hero.y,n,t,category_ink(d->match.category,age));
            str(sf,a,hero.x+hero.w-2,hero.y,1," ",CHROME);
        }
    }
    int ix=hero.x+1,iw=hero.w-2,yy=hero.y+2;
    /* Hero readout in the colour of its heat zone. */
    char num[8];bool have=isfinite(value) && d->adverts;
    if(have) snprintf(num,sizeof(num),"%d",(int)lroundf(value<-99?-99:value>0?0:value));
    else snprintf(num,sizeof(num),"-");
    int bw=big_width(num,sx),bx=ix+(iw-(bw+4))/2;
    big(sf,a,bx,yy,num,sx,sy,have?zone_ink(zone(value),true):NOTE);
    str(sf,a,bx+bw+1,yy+5*sy-1,3,"dBm",NOTE);
    yy+=5*sy+1;
    if(isfinite(delta)) {
        const char *word=delta>3?"^ CLOSER":delta<-3?"v FARTHER":"= STEADY";
        char tail[32];snprintf(tail,sizeof(tail),"%+.0f dB in 10 s",delta);
        int wl=(int)strlen(word),tl=(int)strlen(tail),tx=ix+(iw-(wl+3+tl))/2;
        str(sf,a,tx,yy,wl,word,VALUE);str(sf,a,tx+wl+3,yy,tl,tail,NOTE);
    } else centre(sf,a,ix,iw,yy,"waiting for adverts",NOTE);
    yy+=2;
    yy+=gauge(sf,a,ix,iw,yy,have?value:NAN,pk,pk_live)+1;
    if(pk_live) {
        char p[16];snprintf(p,sizeof(p),"%.0f dBm",pk);
        int pl=(int)strlen(p),tx=ix+(iw-(6+pl+12))/2;
        str(sf,a,tx,yy,4,"PEAK",NOTE);str(sf,a,tx+6,yy,pl,p,VALUE);str(sf,a,tx+6+pl+2,yy,10,"held 15 s",NOTE);
    } else centre(sf,a,ix,iw,yy,"PEAK  --",NOTE);
    /* History: the last minute in the target's own hue, oldest left. */
    if(hist.y+hist.h<=bottom) {
        /* Strip on the left, its summary on the right, as one centred unit. */
        int pitch=hist.w-2>=48+4+14?2:1,sw=24*pitch,unit=sw+4+14,sx0=hist.x+(hist.w-unit)/2;
        panel(sf,a,hist," LAST 60 s ",NULL,0);
        strip_tall(sf,a,sx0,hist.y+2,pitch,d,now,category_ink(d->match.category,age));
        str(sf,a,sx0,hist.y+4,4,"-60s",NOTE);centre(sf,a,sx0,sw,hist.y+4,"-30s",NOTE);right(sf,a,sx0,sw,hist.y+4,"now",NOTE);
        int hi=-128,lo=127,gaps=0;
        for(unsigned b=0;b<24;b++) {int r=ls_sweep_bucket(d,now,b);if(r==-128) {gaps++;continue;}if(r>hi) hi=r;if(r<lo) lo=r;}
        int kx=sx0+sw+4;char v[16];
        str(sf,a,kx,hist.y+2,4,"HIGH",NOTE);snprintf(v,sizeof(v),hi>-128?"%d dBm":"--",hi);right(sf,a,kx+5,9,hist.y+2,v,VALUE);
        str(sf,a,kx,hist.y+3,4,"LOW",NOTE);snprintf(v,sizeof(v),hi>-128?"%d dBm":"--",lo);right(sf,a,kx+5,9,hist.y+3,v,VALUE);
        str(sf,a,kx,hist.y+4,4,"GAPS",NOTE);snprintf(v,sizeof(v),"%d of 24",gaps);right(sf,a,kx+5,9,hist.y+4,v,gaps?VALUE:NOTE);
    }
    if(facts.h<4) return;
    panel(sf,a,facts," TARGET ",NULL,0);
    int fx=facts.x+3,fw=facts.w-5,fy=facts.y+1+(facts.h>=fh),fb=facts.y+facts.h-1;
    /* Reserve the warning row if both a saved name and a maker are known. */
    if(near) --fb;
    char own[LS_BLE_NAMES_LEN],mk[LS_BLE_NAMES_LEN];
    const bool has_mk=maker(d,mk,sizeof(mk));
    const char *v=*d->match.vendor?d->match.vendor:has_mk?mk:ls_sweep_category(d->match.category);
    if(own_name(d,own,sizeof(own)) && fy<fb) fact(sf,a,fx,fw,fy++,"NAME",own);
    if(fy<fb) fact(sf,a,fx,fw,fy++,"VENDOR",v);
    if(has_mk && v!=mk && fy<fb) fact(sf,a,fx,fw,fy++,"MAKER",mk);
    char address[18];ls_sweep_mac_text(address,d);
    snprintf(t,sizeof(t),"%s  %s",address,d->radio?"Wi-Fi":d->address_type&1?"BLE random":"BLE public");
    if(fy<fb) fact(sf,a,fx,fw,fy++,d->radio?"BSSID":"ADDRESS",t);
    if(fy<fb) fact(sf,a,fx,fw,fy++,"STATE",d->match.state==SW_STATE_SEPARATED?"separated from owner":d->match.state==SW_STATE_NEAR?"near its owner":"not reported");
    snprintf(t,sizeof(t),"%lu  (%.1f/s)",(unsigned long)d->adverts,ls_sweep_rate(d,now));
    if(fy<fb) fact(sf,a,fx,fw,fy++,"ADVERTS",t);
    snprintf(t,sizeof(t),"%lds ago",ls_age_q((long)(age/1000000)));
    if(fy<fb) fact(sf,a,fx,fw,fy++,"HEARD",t);
    /* The averaging row is the FAST/SLOW control; a tap toggles it. */
    if(fy<fb) {fact(sf,a,fx,fw,fy,"AVERAGE",slow?"SLOW 8 s":"FAST 2 s");mode_row=fy++;}
    if(near) {
        ++fb;
        const char *w="! owner-nearby: address may change";
        str(sf,a,fx,fy,fw,w,VALUE);tui_put_char(sf,a,fx,fy,'!',INK(TUI_RED|TUI_BRIGHT));fy++;
    }
    if(drone) {
        ls_gps_state_t gps;ls_gps_get(&gps);
        if(drone->position_valid && now-drone->location_us<60000000 && fy<fb) bearing(sf,a,fx,fw,fy++,"AIRCRAFT",drone->lat,drone->lon,&gps);
        if(drone->operator_valid && now-drone->last_us<60000000 && fy<fb) bearing(sf,a,fx,fw,fy++,"OPERATOR",drone->operator_lat,drone->operator_lon,&gps);
    }
}

/* --------------------------------------------------------- ROOM CHECK --
   Stand outside a while, then in the room a while: what is louder in here is
   in here. lap_room holds the two against each other and says "not sure"
   where the readings scatter more than they differ. AGAIN after a result
   adds as much again on both sides, from other spots, to what is there. */
#define ROOM_CAP 48
typedef struct { uint8_t mac[6],radio,type,cat; int64_t last_us; char label[32]; lap_room_t r; } room_one_t;
static EXT_RAM_BSS_ATTR room_one_t room[ROOM_CAP];
static int room_n,room_side=-1,room_first;      /* side: LAP_ROOM_OUT / _IN while it listens, -1 not */
static float room_s[2];                         /* seconds listened on each side */
static bool room_air[2];                        /* any sender at all was heard there */
static int room_pass=1;                         /* how often both sides are listened to */
#define ROOM_PASSES 4
#define ROOM_NEED (LAP_ROOM_QUIET*room_pass)      /* seconds a side, for all passes so far */
static int64_t room_us,room_since;
typedef struct { uint8_t side,half,cat; int8_t dbm; } room_dot_t;   /* one reading, half seconds into its side */
#define ROOM_DOTS 1024
static EXT_RAM_BSS_ATTR room_dot_t room_dot[ROOM_DOTS];
static int room_dots;
static bool room_done(void) {return room_s[0]>=ROOM_NEED && room_s[1]>=ROOM_NEED;}
static void room_pause(void) {
    if(room_side>=0)ls_sweep_temporary(false);
    room_side=-1;
}
static void show_view(sweep_view_t view) {if(view!=VIEW_ROOM)room_pause();screen_view=view;}
static void room_clear(void) {room_pause();room_pass=1;room_n=0;room_dots=0;room_first=0;room_s[0]=room_s[1]=0;room_air[0]=room_air[1]=false;}
static void room_step(const ls_sweep_status_t *st,int64_t now) {
    const int64_t dt=now-room_us;room_us=now;
    if(room_side<0 || !st->running) return;
    if(st->last_advert_us>=room_since && now-st->last_advert_us<2000000) room_air[room_side]=true;
    if(dt>0 && dt<2000000) room_s[room_side]+=dt/1e6f;     /* a gap: nobody was looking */
    for(unsigned i=0;i<count;i++) {
        const ls_sweep_device_t *d=&view[i];int k=0;
        if(d->seen_us<room_since)continue;
        while(k<room_n && (memcmp(room[k].mac,d->mac,6) || room[k].radio!=d->radio || room[k].type!=d->address_type)) k++;
        if(k==room_n) {
            if(room_n==ROOM_CAP) continue;
            room_n++;memset(&room[k],0,sizeof(room[k]));
            memcpy(room[k].mac,d->mac,6);room[k].radio=d->radio;room[k].type=d->address_type;room[k].cat=d->match.category;
            room[k].last_us=d->seen_us-1;fit(room[k].label,sizeof(room[k].label),d->match.label,31);
        }
        if(d->seen_us<=room[k].last_us) continue;
        room[k].last_us=d->seen_us;room_air[room_side]=true;lap_room_put(&room[k].r,room_side,d->rssi);
        if(room_dots<ROOM_DOTS && room_s[room_side]<ROOM_NEED)
            room_dot[room_dots++]=(room_dot_t){(uint8_t)room_side,(uint8_t)(room_s[room_side]*2),(uint8_t)(room[k].cat<SW_CATS?room[k].cat:0),(int8_t)(d->rssi<-127?-127:d->rssi)};
    }
    if(room_s[room_side]>=ROOM_NEED) room_pause();         /* the walk to the other side is on neither */
}
static void room_on(int side) {
    if(room_s[side]>=ROOM_NEED) return;
    if(room_side==side){room_pause();return;}
    room_since=room_us=esp_timer_get_time();room_side=side;
    ls_sweep_temporary(true);
}
/* What the key of a side does now, on the grid and on the square. */
static const char *room_word(int side,bool caps) {
    if(room_s[side]>=ROOM_NEED) return caps?"DONE":"done";
    return room_side==side?caps?"PAUSE":"pause":caps?"LISTEN":"listen";
}
static char key_at[6];      /* what each key of the bar does, 0 for OPTIONS */
static bool again_key;      /* AGAIN has half of the bar for itself (the second slot) */
/* One device on the shared -100..-35 scale: 'o' its middle level outside, '#' in here, and the way between them. */
static void room_line(tui_surface *sf,tui_rect a,int x,int y,int w,const lap_room_say_t *s,uint8_t at) {
    const int o=(int)(scale01(s->out)*(w-1)),i=(int)(scale01(s->in)*(w-1));
    for(int k=0;k<w;k++) tui_put_char(sf,a,x+k,y,(k>o)==(k<i) && k!=o && k!=i?i>o?'>':'<':'.',(k>o)==(k<i)?at:GHOST);
    tui_put_char(sf,a,x+o,y,'o',INK(TUI_CYAN|TUI_BRIGHT));tui_put_char(sf,a,x+i,y,'#',VALUE);
}
/* The two listens as one line of time, outside, the way in, inside: every reading where it came, as high as it was loud. */
static void room_picture(tui_surface *sf,tui_rect a,const ls_sweep_status_t *st) {
    static const char *const NAME[]={"OUTSIDE","INSIDE"};
    const int gap=a.w>=60?12:8,each=(a.w-4-gap)/2,top=a.y+1,ph=a.h-4,foot=top+ph;char t[48];
    for(int k=0;k<3;k++) {snprintf(t,sizeof(t),"%4d",(int)(-35-32.5f*k));str(sf,a,a.x,top+k*(ph-1)/2,4,t,GHOST);}
    for(int s=0;s<2;s++) {
        const int x=a.x+4+s*(each+gap);const bool on=room_side==s,next=room_side<0 && (room_done() || (s?room_s[0]>=ROOM_NEED:room_s[0]<ROOM_NEED));
        const uint8_t hue=s?TUI_WHITE:TUI_CYAN;
        snprintf(t,sizeof(t),on?"WALK %s":"%s %d s",NAME[s],ROOM_NEED);
        str(sf,a,x,a.y,each,t,on || next?INK(hue|TUI_BRIGHT):NOTE);
        const int lit=(int)(room_s[s]/ROOM_NEED*each);
        for(int k=0;k<each;k++) {tui_put_char(sf,a,x+k,foot,'-',CHROME);tui_put_char(sf,a,x+k,foot+1,k<lit?'=':'.',k<lit?INK(hue|TUI_BRIGHT):GHOST);}
        for(int p=1;p<room_pass;p++) tui_put_char(sf,a,x+each*p/room_pass,foot,'|',NOTE);
        int heard=0;for(int k=0;k<room_n;k++) heard+=room[k].r.n[s]>0;
        snprintf(t,sizeof(t),"%d:%02d  %d heard",(int)room_s[s]/60,(int)room_s[s]%60,heard);str(sf,a,x,foot+2,each,t,heard?VALUE:NOTE);
    }
    const uint8_t go=room_side<0 && room_s[0]>=ROOM_NEED && !room_done()?INK(TUI_YELLOW|TUI_BRIGHT):NOTE;
    if(!room_done()) centre(sf,a,a.x+4+each,gap,top+ph/2-1,"WALK IN",go);
    centre(sf,a,a.x+4+each,gap,top+ph/2,"--->",go);
    for(int k=0;k<room_dots;k++) {
        const room_dot_t *d=&room_dot[k];
        tui_put_char(sf,a,a.x+4+d->side*(each+gap)+d->half*each/(2*ROOM_NEED),top+(int)lroundf((1-scale01(d->dbm))*(ph-1)),d->side?'#':'o',INK(cat_hue[d->cat]|TUI_BRIGHT));
    }
    if(room_side>=0 && !st->running) {snprintf(t,sizeof(t)," %.40s ",st->status[0]?st->status:"Starting the receiver");centre(sf,a,a.x,a.w,top+ph/2,t,INK(TUI_YELLOW|TUI_BRIGHT));}
}
/* What a result looks like, in the signs the result uses. */
#define ROOM_LEGEND 6
static void room_legend(tui_surface *sf,tui_rect a,int x,int w,int y) {
    static const struct {const char *line,*name,*why;uint8_t hue;} L[]={
        {"o>>>>>#","IN THIS ROOM","louder inside",TUI_RED},{"  o>#","NOT SURE","it jumps as much",TUI_YELLOW},{"     o#","CAME IN WITH YOU","loud on both",TUI_GREEN},
        {"#<<<<<o","NOT IN HERE","quieter inside",TUI_CYAN},{".......","SILENT NOW","missed",TUI_WHITE}};
    str(sf,a,x,y,1,"o",INK(TUI_CYAN|TUI_BRIGHT));str(sf,a,x+2,y,8,"outside",NOTE);str(sf,a,x+11,y,1,"#",VALUE);str(sf,a,x+13,y,7,"inside",NOTE);
    for(unsigned i=0;i<sizeof(L)/sizeof(L[0]);i++) {
        str(sf,a,x,y+1+(int)i,8,L[i].line,INK(L[i].hue));str(sf,a,x+9,y+1+(int)i,17,L[i].name,INK(L[i].hue|(i<4?TUI_BRIGHT:0)));str(sf,a,x+26,y+1+(int)i,w-26,L[i].why,NOTE);
    }
}
/* Nothing taken down yet: what is on the air now, the loudest first, and with nothing there what can be told at all. */
static EXT_RAM_BSS_ATTR uint16_t sq_order[LS_SWEEP_CAP];
static void room_ahead(tui_surface *sf,tui_rect a,int x,int w,int y,int end,const ls_sweep_status_t *st) {
    int n=0;
    if(st->running) for(unsigned i=0;i<count;i++) {
        int k=n++;
        for(;k && view[sq_order[k-1]].rssi<view[i].rssi;k--) sq_order[k]=sq_order[k-1];
        sq_order[k]=(uint16_t)i;
    }
    const int bw=(w-30)/2;char t[16];
    if(!n) {cols_t c=layout(a);c.x=x-1;c.w=w+2;names_box(sf,a,&c,y,end-y);return;}
    rule(sf,a,x,w,y++,"ON THE AIR NOW",(unsigned)n,false);
    for(int i=0;i<n && y<end;i++,y++) {
        const ls_sweep_device_t *d=&view[sq_order[i]];const unsigned cat=d->match.category<SW_CATS?d->match.category:0;
        const uint8_t hue=INK(cat_hue[cat]|TUI_BRIGHT);const float f=scale01(d->rssi)*bw;
        tui_put_char(sf,a,x,y,cat_letter[cat],hue);
        str(sf,a,x+2,y,w-bw-12,d->match.label,hue);
        for(int k=0;k<bw;k++) tui_put_char(sf,a,x+w-bw-5+k,y,k<f?'=':'.',k<f?INK(cat_hue[cat]):GHOST);
        snprintf(t,sizeof(t),"%d",d->rssi);right(sf,a,x+w-4,4,y,t,VALUE);
    }
}
static void draw_room(tui_surface *sf,tui_rect a,const ls_sweep_status_t *st) {
    static const char *const SIDE[]={"OUTSIDE","INSIDE"};
    static const struct {const char *name;uint8_t hue;} GROUP[]={
        [LAP_ROOM_HERE]={"IN THIS ROOM",TUI_RED},[LAP_ROOM_UNSURE]={"NOT SURE",TUI_YELLOW},[LAP_ROOM_WITH_YOU]={"CAME IN WITH YOU",TUI_GREEN},
        [LAP_ROOM_ELSEWHERE]={"NOT IN HERE",TUI_CYAN},[LAP_ROOM_WAIT]={"TOO FEW READINGS",TUI_WHITE}};
    static const uint8_t ORDER[]={LAP_ROOM_HERE,LAP_ROOM_UNSURE,LAP_ROOM_WITH_YOU,LAP_ROOM_ELSEWHERE,LAP_ROOM_WAIT};
    static EXT_RAM_BSS_ATTR lap_room_say_t say[ROOM_CAP];static EXT_RAM_BSS_ATTR uint8_t verdict[ROOM_CAP];
    char t[64];unsigned in[5]={0};
    for(int k=0;k<room_n;k++) {verdict[k]=(uint8_t)lap_room_judge(&room[k].r,room_s[0],room_s[1],&say[k]);in[verdict[k]]++;}
    int total=0;for(int g=0;g<5;g++) total+=in[ORDER[g]]?1+(int)in[ORDER[g]]*(ORDER[g]==LAP_ROOM_WAIT?1:2):0;
    int x=a.x+1,w=a.w-2,y=a.y+5,end=a.y+a.h;const int half=(w-1)/2;const bool done=room_done(),wide=a.w>=96;
    /* The picture of both listens stays beside or under the result, to hold one against the other. */
    const bool pict=!done || wide || a.h>=34;
    if(pict) {
        const int pw=wide?(w-2)/2:w;int ph=a.h*2/5<10?10:a.h*2/5;
        if(done && !wide && a.h-total-2>ph) ph=a.h-total-2;
        if(wide) ph=a.h-1;
        room_picture(sf,tui_rect_make(x,done && !wide?end-ph:a.y,pw,ph),st);
        if(wide) {x+=pw+2;w-=pw+2;y=a.y+done;} else if(done) {y=a.y+1;end-=ph+1;} else y=a.y+ph+1;
        if(!done && end-y>=(room_pass>1?30:ROOM_LEGEND+3)) {end-=ROOM_LEGEND+1;room_legend(sf,a,x,w,end+1);}
    }
    /* the two sides, how long each was listened to against what "not heard there" takes */
    if(!pict) for(int s=0;s<2;s++) {
        const tui_rect r=tui_rect_make(x+s*(half+1),a.y,half,4);const bool on=room_side==s;
        const uint8_t hue=s?TUI_WHITE:TUI_CYAN;
        panel(sf,a,r,SIDE[s],on?st->running?"LISTENING":"STARTING":NULL,INK(TUI_GREEN|TUI_BRIGHT));
        const int bw=half-14;const float f=room_s[s]/ROOM_NEED;
        tui_put_char(sf,a,r.x+2,r.y+1,'[',NOTE);
        for(int k=0;k<bw;k++) tui_put_char(sf,a,r.x+3+k,r.y+1,k<f*bw?'=':'-',k<f*bw?INK(hue|TUI_BRIGHT):GHOST);
        tui_put_char(sf,a,r.x+3+bw,r.y+1,']',NOTE);
        snprintf(t,sizeof(t),"%d:%02d",(int)room_s[s]/60,(int)room_s[s]%60);right(sf,a,r.x+half-9,7,r.y+1,t,VALUE);
        int heard=0;for(int k=0;k<room_n;k++) heard+=room[k].r.n[s]>0;
        snprintf(t,sizeof(t),"%d heard",heard);str(sf,a,r.x+2,r.y+2,half-4,t,heard?VALUE:NOTE);
    }
    if(done && !(room_air[0] && room_air[1])) centre(sf,a,x,w,y-1,"NO SENDER HEARD AT ALL",INK(TUI_YELLOW|TUI_BRIGHT));
    else if(done) {
        char n[12]="NONE";if(in[LAP_ROOM_HERE]) snprintf(n,sizeof(n),"%u",in[LAP_ROOM_HERE]);
        snprintf(t,sizeof(t),"%s LOUDER IN HERE OF %d THAT SENT",n,room_n);
        centre(sf,a,x,w,y-1,t,in[LAP_ROOM_HERE]?INK(TUI_RED|TUI_BRIGHT):VALUE);
    }
    if(room_first>total-(end-y)) room_first=total>end-y?total-(end-y):0;
    int at=0;
#define SHOWN(rows) (at>=room_first && y+at-room_first+(rows)<=end)
    for(int g=0;g<5;g++) {
        const int v=ORDER[g];if(!in[v]) continue;
        if(SHOWN(1)) rule(sf,a,x,w,y+at-room_first,v==LAP_ROOM_WAIT && !done && room_pass==1?"HEARD SO FAR":GROUP[v].name,in[v],v==LAP_ROOM_HERE);
        at++;
        for(;;) {               /* the clearest difference first */
            int k=-1;
            for(int j=0;j<room_n;j++) if(verdict[j]==v && (k<0 || (isfinite(say[j].by)?fabsf(say[j].by):0)>(isfinite(say[k].by)?fabsf(say[k].by):0))) k=j;
            if(k<0) break;
            const int tall=v==LAP_ROOM_WAIT?1:2;
            if(SHOWN(tall)) {
                const int yy=y+at-room_first;const uint8_t hue=INK(cat_hue[room[k].cat<SW_CATS?room[k].cat:0]|TUI_BRIGHT);
                tui_put_char(sf,a,x,yy,cat_letter[room[k].cat<SW_CATS?room[k].cat:0],hue);
                str(sf,a,x+2,yy,w-22,room[k].label,hue);
                if(isfinite(say[k].by)) snprintf(t,sizeof(t),"%.0f dB %s",fabsf(say[k].by),say[k].by<0?"QUIETER":"LOUDER");
                else snprintf(t,sizeof(t),"%u out, %u in",room[k].r.n[0],room[k].r.n[1]);
                right(sf,a,x,w,yy,t,v==LAP_ROOM_HERE?VALUE:NOTE);
                if(tall>1 && isfinite(say[k].by)) {
                    if(say[k].out>LAP_ROOM_FLOOR) snprintf(t,sizeof(t),"%4.0f",say[k].out);else snprintf(t,sizeof(t)," -- ");
                    str(sf,a,x+2,yy+1,4,t,INK(TUI_CYAN|TUI_BRIGHT));
                    room_line(sf,a,x+7,yy+1,w-22,&say[k],INK(GROUP[v].hue));
                    if(say[k].in>LAP_ROOM_FLOOR) snprintf(t,sizeof(t),"%4.0f",say[k].in);else snprintf(t,sizeof(t)," -- ");
                    str(sf,a,x+w-14,yy+1,4,t,VALUE);
                    snprintf(t,sizeof(t),"+-%.0f dB",say[k].spread);right(sf,a,x+w-9,9,yy+1,t,NOTE);
                }
            }
            at+=tall;verdict[k]|=0x80;
        }
    }
#undef SHOWN
    if(!room_n && !done) room_ahead(sf,a,x,w,y,end,st);
}

/* ------------------------------------------------------- square face --
   480x480 with a finger and nothing else. Stopped: START, over what the last
   session held and its graph from start to end. Running: the same graph on
   top and the contacts under it; a tap on one hunts it, a swipe sideways
   there goes to the next. */
static int sq_first;
static ls_slide_pick_t sq_drag;
static tui_rect sq_list,sq_key_at[4];
static char sq_key_ch[4];

/* This board takes its Bluetooth on an add-on. Asked once a second. */
static bool deaf(int64_t now) {
    static int64_t at;
    if(!at || now-at>1000000 || now<at) {ls_wireless_get(&air);at=now;}
    return air.no_module;
}
static void figures(tui_surface *sf,tui_rect clip,int x,int y,const char *s,int w,int h,uint8_t at) {
    for(;*s;s++,x+=w+1) ls_dui_seg(sf,clip,x,y,w,h,*s,at,0);
}
static void sq_put_key(tui_surface *sf,int i,tui_rect r,const char *name,const char *now_,char ch,uint8_t hue,bool on) {
    square_key(sf,r,name,now_,hue,on);sq_key_at[i]=r;sq_key_ch[i]=ch;
}
static const char *const cat_word[]={"TRACKER","CAMERA","BODYCAM","DRONE","ATTACK"};

/* The five counts, one row. */
static void sq_counts(tui_surface *sf,tui_rect r,int y,const unsigned n[SW_CATS]) {
    ls_sweep_settings_t set;ls_sweep_settings_get(&set);
    for(int j=0;j<5;j++) {
        const unsigned cat=cat_order[j];char t[16];
        if(set.enabled&(1u<<cat)) snprintf(t,sizeof(t),"%s %u",cat_code[j],n[cat]);
        else snprintf(t,sizeof(t),"%s off",cat_code[j]);
        str(sf,r,r.x+j*(r.w+1)/5,y,8,t,n[cat]?INK(cat_hue[cat]|TUI_BRIGHT):NOTE);
    }
}
extern bool ls_scr_subghz_open(int page);        /* 1: its band sweep, 6: the same, sweeping */
static void sq_kinds(tui_surface *sf,tui_rect r,int y) {
    for(int j=0,x=r.x+2;j<5;j++) {str(sf,r,x,y,8,cat_word[j],INK(cat_hue[cat_order[j]]));x+=(int)strlen(cat_word[j])+2;}
}
/* What the band sweep found last, loudest first, or the bands it knows. */
static void sq_bands(tui_surface *sf,tui_rect r,const char *radio) {
    static EXT_RAM_BSS_ATTR rec_scan_bin_t bin[REC_SCAN_BINS];
    const int gx=r.x+2,gw=r.w-4;char t[48];
    sq_kinds(sf,r,r.y+1);
    const int n=radio?rec_watch_scan_result(bin,REC_SCAN_BINS):0;
    ls_panel_box(sf,tui_rect_make(r.x,r.y+2,r.w,r.h-2),NULL,TUI_GREEN);
    sq_edge(sf,r,r.y+2,false,n>0?"LAST BAND SWEEP":"SUB-GHZ BANDS",INK(TUI_GREEN|TUI_BRIGHT));
    if(n>0) {
        snprintf(t,sizeof(t),"%d found",n);sq_edge(sf,r,r.y+2,true,t,VALUE);
        int y=r.y+4;
        for(int i=0;i<n && y<r.y+r.h-1;i++,y+=2) {
            snprintf(t,sizeof(t),"%.3f",bin[i].hz/1e6);str(sf,r,gx,y,8,t,INK(TUI_GREEN|TUI_BRIGHT));
            const int w=gw-20,lit=(int)ceilf(scale01(bin[i].dbm)*w);const uint8_t at=zone_ink(zone(bin[i].dbm),true);
            for(int k=0;k<lit;k++) tui_put_char(sf,r,gx+9+k,y,'=',at);
            snprintf(t,sizeof(t),"%.0f x%lu",bin[i].dbm,(unsigned long)bin[i].seen);right(sf,r,gx+gw-10,10,y,t,VALUE);
        }
        return;
    }
    if(radio) sq_edge(sf,r,r.y+2,true,radio,VALUE);else sq_edge(sf,r,r.y+2,true,"NO RADIO FITTED",INK(TUI_RED|TUI_BRIGHT));
    static const struct {uint16_t mhz;uint8_t up,hue;} M[]={{315,0,TUI_YELLOW},{390,0,TUI_YELLOW},{433,1,TUI_GREEN},{868,0,TUI_CYAN},{915,1,TUI_MAGENTA}};
    const int by=r.y+r.h-3;
    for(int k=0;k<gw;k++) tui_put_char(sf,r,gx+k,by,k%8?'-':'+',CHROME);
    str(sf,r,gx,by+1,8,"300",NOTE);right(sf,r,gx,gw,by+1,"930 MHz",NOTE);
    for(unsigned i=0;i<sizeof(M)/sizeof(M[0]);i++) {
        const int x=gx+(M[i].mhz-300)*(gw-1)/630;const uint8_t at=INK(M[i].hue|(radio?TUI_BRIGHT:0));
        /* a plan, not a reading: every mast as tall as the next */
        const int up=r.h-9;
        for(int k=1;k<=up;k++) tui_put_char(sf,r,x,by-k,k==up?'o':'|',at);
        snprintf(t,sizeof(t),"%u",M[i].mhz);str(sf,r,x-1<gx?gx:x-1,by-up-1-M[i].up,3,t,at);
    }
}
/* No Bluetooth on this board: what its own radios can sweep, as the keys. */
static void sq_no_addon(tui_surface *sf,tui_rect a,const ls_sweep_status_t *st,int64_t now) {
    const bool chip=(ls_lora_caps()&LS_LORA_CAP_CHIP_PROGRAMS)!=0;
    const char *band=!ls_rsel_absent(LS_RSEL_SDR_RTL)?"RTL-SDR":!ls_rsel_absent(LS_RSEL_LORA)?ls_rsel_name(LS_RSEL_LORA):ls_wf_source_w16()?"W16":NULL;
    char t[64];
    const int key_h=band || chip?6:SQUARE_KEY_H,keys=(band!=NULL)+chip;
    const tui_rect r=tui_rect_make(a.x,a.y,a.w,a.h-key_h);
    ls_panel_box(sf,r,NULL,TUI_RED);
    sq_edge(sf,r,r.y,false,"NO WI-FI ADD-ON",INK(TUI_RED|TUI_BRIGHT));
    /* the reader band, 902 to 928 MHz: where a tag reader last was */
    const bool heard=st->reader.seen_us!=0,on=st->requested;
    const int gx=r.x+2,gw=r.w-4;
    if(chip) {
        sq_kinds(sf,r,r.y+1);
        sq_edge(sf,r,r.y,true,!on?"TAG READERS":st->reader_state==SW_READER_LISTEN?"LISTENING":st->reader_state==SW_READER_ERROR?"SCAN FAILED":"BETWEEN SCANS",on?INK(TUI_GREEN|TUI_BRIGHT):NOTE);
        if(heard) snprintf(t,sizeof(t),"%.2f",st->reader.hz/1e6);else snprintf(t,sizeof(t),"---.--");
        for(int i=0,x=gx+2;t[i];i++) {
            if(t[i]=='.') {tui_put_char(sf,r,x,r.y+7,'.',INK(TUI_YELLOW|TUI_BRIGHT));x+=2;continue;}
            char one[2]={t[i],0};figures(sf,r,x,r.y+3,one,5,5,INK(TUI_YELLOW|(heard?TUI_BRIGHT:0)));x+=6;
        }
        str(sf,r,r.x+r.w-6,r.y+7,3,"MHz",NOTE);
        const int by=r.y+r.h-5;
        for(int k=0;k<gw;k++) tui_put_char(sf,r,gx+k,by,k%8?'-':'+',CHROME);
        if(heard) {
            const int m=(int)((st->reader.hz/1e6-902.0)*(gw-1)/26.0);
            for(int j=1;j<=4;j++) tui_put_char(sf,r,gx+(m<0?0:m>=gw?gw-1:m),by-j,'|',INK(TUI_YELLOW|TUI_BRIGHT));
        }
        str(sf,r,gx,by+1,3,"902",NOTE);right(sf,r,gx,gw,by+1,"928 MHz",NOTE);
        if(heard) snprintf(t,sizeof(t),"%s, %u channels, %u of 100, %lds ago",st->reader.hopping?"hopping":"fixed",st->reader.channels,
                           st->reader.confidence,(long)((now-st->reader.seen_us)/1000000));
        else snprintf(t,sizeof(t),"no reader heard");
        str(sf,r,gx,by+3,gw,t,heard?VALUE:NOTE);
    } else sq_bands(sf,r,band);
    int i=0;
    if(chip) {
        const tui_rect k=tui_rect_make(a.x,a.y+a.h-key_h,keys>1?a.w/2:a.w,key_h);
        sq_put_key(sf,i++,k,on?"STOP":"START","tag readers",'s',TUI_YELLOW,on);
    }
    if(band) {
        const tui_rect k=tui_rect_make(keys>1?a.x+a.w/2+1:a.x,a.y+a.h-key_h,keys>1?a.w-a.w/2-1:a.w,key_h);
        snprintf(t,sizeof(t),"%s, SUB-GHZ",band);sq_put_key(sf,i++,k,"BAND SWEEP",t,'w',TUI_GREEN,true);
    }
    if(!i) sq_put_key(sf,0,tui_rect_make(a.x,a.y+a.h-key_h,a.w,key_h),"RADIOS","what is plugged in",'N',TUI_YELLOW,true);
}
static void sq_idle(tui_surface *sf,tui_rect a,const ls_sweep_status_t *st,int64_t now) {
    const int key_h=6;
    char t[64],ago[16];
    a.h-=key_h;
    const int top_h=last_run.valid && last_run.ntop?a.h-2-(int)last_run.ntop:a.h;
    tui_rect r=tui_rect_make(a.x,a.y,a.w,last_run.valid?top_h:8);
    ls_panel_box(sf,r,NULL,TUI_CYAN);
    sq_edge(sf,r,r.y,false,"NOT LISTENING",INK(TUI_CYAN|TUI_BRIGHT));
    if(last_run.valid) {
        fmt_ago(ago,sizeof(ago),now-last_run.end_us);
        snprintf(t,sizeof(t),"%u HEARD, %s AGO",last_run.total,ago);
    } else snprintf(t,sizeof(t),"NOTHING HEARD YET");
    sq_edge(sf,r,r.y,true,t,last_run.valid?VALUE:NOTE);
    ls_sweep_settings_t set;ls_sweep_settings_get(&set);
    for(int j=0;j<5;j++) {
        const unsigned cat=cat_order[j],n=last_run.valid?last_run.n[cat]:0;
        const int x=r.x+2+j*(r.w-3)/5,cw=(r.w-3)/5-1;
        const uint8_t at=INK(cat_hue[cat]|(n?TUI_BRIGHT:0));
        snprintf(t,sizeof(t),"%u",n>99?99:n);
        const int fw=(int)strlen(t)*4-1;
        if(set.enabled&(1u<<cat)) figures(sf,r,x+(cw-fw)/2,r.y+1,t,3,5,at);
        else centre(sf,r,x,cw,r.y+3,"off",NOTE);
        centre(sf,r,x,cw,r.y+6,cat_word[j],at);
    }
    if(!last_run.valid) {
        cols_t c=layout(a);c.x=a.x;c.w=a.w;
        band_box(sf,a,&c,r.y+r.h+1,false);
    } else {
        const tui_rect g=tui_rect_make(r.x+2,r.y+8,r.w-4,r.h-9);
        session_graph(sf,g);
        fmt_ago(ago,sizeof(ago),session.next_us-session.start_us);
        snprintf(t,sizeof(t),"%s session",ago);
        sq_edge(sf,r,r.y+r.h-1,false,t,NOTE);
        snprintf(t,sizeof(t),"most at once %d",sweep_history_top(&session));
        sq_edge(sf,r,r.y+r.h-1,true,t,NOTE);
        if(last_run.ntop) {
            const tui_rect b=tui_rect_make(a.x,r.y+r.h,a.w,2+(int)last_run.ntop);
            ls_panel_box(sf,b,NULL,TUI_CYAN);
            sq_edge(sf,b,b.y,false,"NEAREST",INK(TUI_CYAN|TUI_BRIGHT));
            for(unsigned i=0;i<last_run.ntop;i++) {
                const last_one_t *o=&last_run.top[i];const int y=b.y+1+(int)i;
                const uint8_t hue=o->cat<SW_CATS?cat_hue[o->cat]:TUI_WHITE;
                str(sf,b,b.x+2,y,22,o->label,INK(hue|TUI_BRIGHT));
                const int w=b.w-31,lit=(int)ceilf(scale01(o->rssi)*w);
                for(int k=0;k<lit;k++) tui_put_char(sf,b,b.x+25+k,y,'=',INK(hue));
                snprintf(t,sizeof(t),"%d",o->rssi);right(sf,b,b.x+b.w-6,4,y,t,VALUE);
            }
        }
    }
    const char *what=st->status[0]?st->status:"trackers, cameras, drones";
    sq_put_key(sf,0,tui_rect_make(a.x,a.y+a.h,a.w,key_h),"START",what,'s',TUI_GREEN,true);
}
static void sq_row(tui_surface *sf,tui_rect a,int y,const ls_sweep_device_t *d,int64_t now,bool fix,unsigned section) {
    const int64_t age=now-d->seen_us;const uint8_t hue=category_ink(d->match.category,age);
    char t[64],id[16];ls_sweep_track_id(d,id,sizeof(id));
    const int r=a.x+a.w;
    tui_put_char(sf,a,a.x,y,'|',hue);tui_put_char(sf,a,a.x,y+1,'|',hue);
    str(sf,a,a.x+2,y,4,id,NOTE);
    fit(t,sizeof(t),d->match.label,a.w-24);str(sf,a,a.x+7,y,a.w-24,t,hue);
    if(d->match.state!=SW_STATE_UNKNOWN) str(sf,a,r-16,y,4,d->match.state==SW_STATE_SEPARATED?"lost":"near",NOTE);
    snprintf(t,sizeof(t),"%d",d->rssi<-99?-99:d->rssi);right(sf,a,r-11,4,y,t,age<STALE_US?VALUE:NOTE);
    tui_put_char(sf,a,r-6,y,trend(d,now),VALUE);
    fmt_ago(t,sizeof(t),now-d->first_us);right(sf,a,r-4,4,y,t,NOTE);
    bool badge;sub_text(t,sizeof(t),d,section,now,fix,&badge);
    str(sf,a,a.x+7,y+1,a.w-21,t,NOTE);
    if(badge) str(sf,a,r-22,y,10," WITH YOU ",ALERT);
    strip(sf,a,r-12,y+1,d,now,hue);
}
static void choose(void);
/* A finger moving over the rows: the contact drawn on this line. */
static void slide_to(int row) {
    const int r=row-list_area.y,d=r>=0 && r<128?row_device[r]:-1;
    if(d<0) return;
    owner_selected=false;pick=(unsigned)d;choose();
}
static void sq_live(tui_surface *sf,tui_rect a,const ls_sweep_settings_t *s,const ls_sweep_status_t *st,bool fix,int64_t now) {
    static const char *const SECT[]={"WITH YOU","NEW","PASSING"};
    char t[64],ago[16];
    const int key_h=SQUARE_KEY_H,top_h=count<4?7:9;    /* few: the nearest one gets the rows */
    const tui_rect r=tui_rect_make(a.x,a.y,a.w,top_h);
    ls_panel_box(sf,r,NULL,st->running?TUI_GREEN:TUI_YELLOW);
    sq_edge(sf,r,r.y,false,st->running?"LISTENING":"STARTING",INK((st->running?TUI_GREEN:TUI_YELLOW)|TUI_BRIGHT));
    snprintf(t,sizeof(t),"%.1f adverts/s  GPS %s",st->adverts_s,fix?"FIX":"--");sq_edge(sf,r,r.y,true,t,VALUE);
    unsigned n[SW_CATS]={0};for(unsigned i=0;i<count;i++) if(view[i].match.category<SW_CATS) n[view[i].match.category]++;
    sq_counts(sf,tui_rect_make(r.x+2,r.y+1,r.w-4,1),r.y+1,n);
    session_graph(sf,tui_rect_make(r.x+2,r.y+2,r.w-4,r.h-3));
    fmt_ago(ago,sizeof(ago),now-session.start_us);
    snprintf(t,sizeof(t),"%s, most at once %d",ago,sweep_history_top(&session));sq_edge(sf,r,r.y+r.h-1,false,t,NOTE);
    if(st->flood) str(sf,r,r.x+r.w-9,r.y+r.h-1,7," FLOOD ",ALERT);

    tui_rect l=tui_rect_make(a.x+1,r.y+r.h,a.w-2,a.h-top_h-key_h);
    if(st->reader_state!=SW_READER_OFF && st->reader.seen_us && now-st->reader.seen_us<LS_SWEEP_LIST_US) {
        snprintf(t,sizeof(t),"TAG READER %.2f MHz  %u channels  %lds",st->reader.hz/1e6,st->reader.channels,(long)((now-st->reader.seen_us)/1000000));
        str(sf,l,l.x,l.y,l.w,t,INK(TUI_YELLOW|TUI_BRIGHT));l.y++;l.h--;
    }
    if(count) ls_open_key(sf,&l,"HUNT",TUI_GREEN);
    if(st->owner_nearby) {
        snprintf(t,sizeof(t),"%u tag%s near their own phone",st->owner_nearby,st->owner_nearby==1?"":"s");
        l.h--;str(sf,a,l.x,l.y+l.h,l.w,t,NOTE);
    }
    sq_list=l;
    /* contacts in the order of their sections */
    int total=0;unsigned in[3]={0};bool alarm=false;
    for(unsigned sec=0;sec<3;sec++) for(unsigned i=0;i<count;i++) if((unsigned)ls_sweep_section(&view[i],now,fix)==sec) {
        sq_order[total++]=(uint16_t)i;in[sec]++;if(sec==SW_WITH_YOU && ls_sweep_alarm(&view[i],fix)) alarm=true;
    }
    if(!total) {
        const int64_t quiet_us=now-st->last_advert_us;
        fmt_ago(ago,sizeof(ago),quiet_us<0?0:quiet_us);
        if(st->running) snprintf(t,sizeof(t),st->last_advert_us>=session.start_us?"Nothing matched. Last advert %s ago":"No advert heard yet",ago);
        else snprintf(t,sizeof(t),"%.40s",st->status[0]?st->status:"Starting the receiver");
        centre(sf,l,l.x,l.w,l.y+1,t,NOTE);
        cols_t c=layout(a);c.x=a.x;c.w=a.w;
        if(l.h>=13) band_box(sf,a,&c,l.y+3,st->running);
    }
    const int fits=(l.h-(in[0]>0)-(in[1]>0)-(in[2]>0))/2;
    int near=0;bool rolled;const bool picking=ls_slide_pick(&sq_drag,l,2,&sq_first,total,fits,&near,&rolled);
    if(sq_first>total-fits) sq_first=total>fits?total-fits:0;
    int y=l.y;unsigned last=3;
    for(int i=sq_first;i<total && y+2<=l.y+l.h;i++) {
        const ls_sweep_device_t *d=&view[sq_order[i]];const unsigned sec=ls_sweep_section(d,now,fix);
        if(sec!=last) {
            if(y+3>l.y+l.h) break;
            snprintf(t,sizeof(t),"%s %u",SECT[sec],in[sec]);
            for(int k=0;k<l.w;k++) tui_put_char(sf,l,l.x+k,y,'-',CHROME);
            sq_edge(sf,l,y,false,t,sec==SW_WITH_YOU && alarm?INK(TUI_RED|TUI_BRIGHT):VALUE);
            if(total>fits && last==3) {snprintf(t,sizeof(t),"%d of %d",sq_first+1,total);sq_edge(sf,l,y,true,t,NOTE);}
            y++;last=sec;
        }
        sq_row(sf,l,y,d,now,fix,sec);
        for(int k=0;k<2;k++) {
            if(y+k-a.y>=0 && y+k-a.y<128) row_device[y+k-a.y]=sq_order[i];
            if(!owner_selected && d->serial==selected) tui_put_char(sf,l,l.x,y+k,LS_TUI_BLOCK_FULL,VALUE);
        }
        y+=2;
    }
    if(picking && y>l.y) {              /* the contact the finger is on, whatever heads are between */
        int sc,sr,c,r;ls_tui_touch_held(&sc,&sr,&c,&r);
        slide_to(r<l.y?l.y:r>=y?y-1:r);
    }
    /* rows nobody needs: the strongest contact's last minute */
    if(total && l.y+l.h-y>=3) {
        int best=0;for(int i=1;i<total;i++) if(view[i].rssi>view[best].rssi) best=i;
        const ls_sweep_device_t *d=&view[best];char id[16];ls_sweep_track_id(d,id,sizeof(id));
        const tui_rect b=tui_rect_make(a.x,y,a.w,l.y+l.h-y);
        ls_panel_box(sf,b,NULL,TUI_CYAN);
        snprintf(t,sizeof(t),"NEAREST %s %.20s",id,d->match.label);sq_edge(sf,b,b.y,false,t,category_ink(d->match.category,now-d->seen_us));
        snprintf(t,sizeof(t),"%d dBm, 60 s",d->rssi);sq_edge(sf,b,b.y,true,t,NOTE);
        minute_graph(sf,tui_rect_make(b.x+2,b.y+1,b.w-4,b.h-2),d,now);
    }
    const int ky=a.y+a.h-key_h,w=a.w/4;
    sq_put_key(sf,0,tui_rect_make(a.x,ky,w-1,key_h),"SOUND",s->alerts_muted?"off":"on",'m',s->alerts_muted?TUI_RED:TUI_CYAN,false);
    sq_put_key(sf,1,tui_rect_make(a.x+w,ky,w-1,key_h),"SHOW",filters[s->filter<6?s->filter:0],'x',TUI_YELLOW,s->filter!=0);
    sq_put_key(sf,2,tui_rect_make(a.x+w*2,ky,w-1,key_h),"ROOM","check",'r',TUI_MAGENTA,false);
    snprintf(t,sizeof(t),"%u heard",count);
    sq_put_key(sf,3,tui_rect_make(a.x+w*3,ky,a.w-w*3,key_h),"STOP",t,'s',TUI_GREEN,true);
}
static void sq_hunt(tui_surface *sf,tui_rect a,const ls_sweep_settings_t *s,const ls_sweep_device_t *d,bool fix,int64_t now) {
    char id[16],t[96];
    if(owner_selected) snprintf(id,sizeof(id),"near-owner");else ls_sweep_track_id(d,id,sizeof(id));
    const int64_t age=now-d->seen_us;
    const float value=slow?d->slow:d->fast,delta=ls_sweep_hunt_trend(d,now,slow),pk=slow?d->slow_peak:d->peak;
    const bool held=now-(slow?d->slow_peak_us:d->peak_us)<15000000,have=isfinite(value) && d->adverts;
    const uint8_t hue=d->match.category<SW_CATS?cat_hue[d->match.category]:TUI_WHITE,heat=have?zone_ink(zone(value),true):NOTE;
    const int key_h=SQUARE_KEY_H;
    const tui_rect r=tui_rect_make(a.x,a.y,a.w,a.h-key_h);
    ls_panel_box(sf,r,NULL,hue);
    snprintf(t,sizeof(t),"%s  %.24s",id,d->match.label);sq_edge(sf,r,r.y,false,t,INK(hue|TUI_BRIGHT));
    snprintf(t,sizeof(t),"%lds ago",ls_age_q((long)(age/1000000)));sq_edge(sf,r,r.y,true,t,age<STALE_US?VALUE:INK(TUI_YELLOW|TUI_BRIGHT));
    /* how strong, and which way it is going */
    if(have) snprintf(t,sizeof(t),"%d",(int)lroundf(value<-99?-99:value>0?0:value));else snprintf(t,sizeof(t),"--");
    figures(sf,r,r.x+2,r.y+1,t,5,5,heat);str(sf,r,r.x+21,r.y+5,3,"dBm",NOTE);
    const int tx=r.x+26,tw=r.w-28;
    if(isfinite(delta)) {
        str(sf,r,tx,r.y+2,tw,delta>3?"^ CLOSER":delta<-3?"v FARTHER":"= STEADY",delta>3?INK(TUI_GREEN|TUI_BRIGHT):delta<-3?INK(TUI_RED|TUI_BRIGHT):VALUE);
        snprintf(t,sizeof(t),"%+.0f dB in 10 s",delta);str(sf,r,tx,r.y+3,tw,t,NOTE);
    } else str(sf,r,tx,r.y+2,tw,"= NO TREND YET",NOTE);
    if(held && isfinite(pk)) snprintf(t,sizeof(t),"peak %.0f dBm",pk);else snprintf(t,sizeof(t),"peak --");
    str(sf,r,tx,r.y+4,tw,t,held?VALUE:NOTE);
    /* the heat rule: far to near over the whole width, the peak held on it */
    const int gx=r.x+2,gw=r.w-4,lit=have?(int)ceilf(scale01(value)*gw):0,pm=held && isfinite(pk)?(int)ceilf(scale01(pk)*gw)-1:-1;
    for(int k=0;k<gw;k++) {
        const uint8_t at=zone_ink(k*4/gw,k<lit);
        for(int j=0;j<2;j++) tui_put_char(sf,r,gx+k,r.y+7+j,k==pm?'|':k<lit?'=':'.',k==pm?VALUE:at);
    }
    const int gh=r.h-15;
    const tui_rect g=tui_rect_make(gx,r.y+10,gw,gh);
    minute_graph(sf,g,d,now);
    const int ay=g.y+gh;
    str(sf,r,gx,ay,8,"-60 s",NOTE);right(sf,r,gx,gw,ay,"now",NOTE);
    /* what it is */
    char own[LS_BLE_NAMES_LEN],mk[LS_BLE_NAMES_LEN],mac[18];
    const bool has_mk=maker(d,mk,sizeof(mk)),named=own_name(d,own,sizeof(own));
    const char *who=*d->match.vendor?d->match.vendor:has_mk?mk:ls_sweep_category(d->match.category);
    snprintf(t,sizeof(t),named?"%s  \"%s\"":"%s",who,own);str(sf,r,gx,ay+1,gw,t,VALUE);
    ls_sweep_mac_text(mac,d);
    snprintf(t,sizeof(t),"%s  %s",mac,d->radio?"Wi-Fi":d->address_type&1?"changes address":"fixed address");str(sf,r,gx,ay+2,gw,t,NOTE);
    snprintf(t,sizeof(t),"%lu adverts, %.1f/s  %s",(unsigned long)d->adverts,ls_sweep_rate(d,now),
             d->match.state==SW_STATE_SEPARATED?"away from owner":owner_selected || d->match.state==SW_STATE_NEAR?"near its owner":"");
    const ls_rid_drone_t *drone=NULL;
    if(d->match.category==SW_DRONE && fix) {
        const size_t nd=ls_rid_snapshot(drones,LS_RID_MAX,now);
        for(size_t j=0;j<nd;j++) if(!memcmp(drones[j].mac,d->mac,6) && drones[j].address_type==d->address_type) {drone=&drones[j];break;}
    }
    if(drone && drone->position_valid && now-drone->location_us<60000000) {
        ls_gps_state_t gps;ls_gps_get(&gps);bearing(sf,r,gx,gw,ay+3,"AIRCRAFT",drone->lat,drone->lon,&gps);
    } else str(sf,r,gx,ay+3,gw,t,NOTE);
    const int ky=a.y+a.h-key_h,w=a.w/4;
    sq_put_key(sf,0,tui_rect_make(a.x,ky,w-1,key_h),"SOUND",s->alerts_muted?"off":"clicks",'m',s->alerts_muted?TUI_RED:TUI_CYAN,false);
    sq_put_key(sf,1,tui_rect_make(a.x+w,ky,w-1,key_h),slow?"SLOW":"FAST",slow?"8 s mean":"2 s mean",'b',TUI_YELLOW,false);
    sq_put_key(sf,2,tui_rect_make(a.x+w*2,ky,a.w-w*2,key_h),"FIND","turn for a bearing",'f',TUI_GREEN,true);
}
static void sq_draw(tui_surface *sf,tui_rect a,const ls_sweep_settings_t *s,const ls_sweep_status_t *st,int64_t now) {
    ls_btn_bar_raised_slot(sf,tui_rect_make(a.x,a.y,a.w,0),(ls_btn_t[]){ls_opt_button(&ctx)},1,-1,LS_BTN_SLOT_QUICK);
    memset(sq_key_at,0,sizeof(sq_key_at));
    sq_list=tui_rect_make(0,0,0,0);
    list_area=a;list_shown=0;mode_row=-1;for(unsigned i=0;i<128;i++) row_device[i]=-1;
    ls_gps_state_t gps;ls_gps_get(&gps);const bool fix=gps.fix && now-gps.last_fix_us<5000000;
    if(deaf(now)) {sq_no_addon(sf,a,st,now);return;}
    if(screen_view==VIEW_ROOM) {
        const int ky=a.y+a.h-SQUARE_KEY_H,w=a.w/4;
        a.h-=SQUARE_KEY_H;draw_room(sf,a,st);
        sq_put_key(sf,0,tui_rect_make(a.x,ky,w-1,SQUARE_KEY_H),"LIST","all",'r',TUI_YELLOW,false);
        if(room_done() && room_pass<ROOM_PASSES) sq_put_key(sf,1,tui_rect_make(a.x+w,ky,w*2-1,SQUARE_KEY_H),"AGAIN","from other spots",'a',TUI_CYAN,true);
        else {
            sq_put_key(sf,1,tui_rect_make(a.x+w,ky,w-1,SQUARE_KEY_H),"OUTSIDE",room_word(LAP_ROOM_OUT,false),'1',TUI_CYAN,room_side==LAP_ROOM_OUT);
            sq_put_key(sf,2,tui_rect_make(a.x+w*2,ky,w-1,SQUARE_KEY_H),"INSIDE",room_word(LAP_ROOM_IN,false),'2',TUI_GREEN,room_side==LAP_ROOM_IN);
        }
        sq_put_key(sf,3,tui_rect_make(a.x+w*3,ky,a.w-w*3,SQUARE_KEY_H),"FORGET","start over",'c',TUI_MAGENTA,false);
        return;
    }
    if(!st->requested) {sq_idle(sf,a,st,now);return;}
    if(screen_view==VIEW_HUNT && selected && (count || owner_selected)) {
        ls_sweep_hunt_view_seen(now);
        sq_hunt(sf,a,s,owner_selected?&near_target:&view[pick],fix,now);
        return;
    }
    sq_live(sf,a,s,st,fix,now);
}

static bool key(ls_tk_t k,char c);
static bool swipe(int dx,int dy,int col,int row) {
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    if(wide_active)return true;
#endif

    (void)dy;(void)col;(void)row;
    if(!dx || screen_view!=VIEW_HUNT || !selected) return false;
    return key(LS_TK_CHAR,dx<0?']':'[');
}
#if LS_TUI_HAS_COMPACT
/* ------------------------------------------------------------ desk window --
   A menu bar and one toolbar, the counts as a group of readouts, the list
   in a well (an empty one says so in a line), HUNT in a group box. */
enum {DC_LIST,DC_HUNT};
static const char *const DESK_MENUS[]={"Sweep","View"};
static void desk_cmd(int n) {if((n==DC_HUNT)!=(screen_view==VIEW_HUNT)) key(LS_TK_CHAR,'v');}
static void desk_fill(int which,ls_dui_menu_t *m) {
    ls_sweep_settings_t s;ls_sweep_settings_get(&s);ls_sweep_status_t st;ls_sweep_status(&st,esp_timer_get_time());
    const bool any=count || st.owner_nearby,chosen=selected && (count || owner_selected);
    if(which==0) {
        ls_dui_menu_item(m,st.requested?"Stop receiving":"Start receiving","S",'s',0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Select the next device","H",'h',any?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Previous device","Up",LS_DF_KEY(LS_TK_UP),any?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Next device","Down",LS_DF_KEY(LS_TK_DOWN),any?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Find it (turn for a bearing)","F",'f',chosen?0:LS_DUI_OFF);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Mute the alerts","M",'m',s.alerts_muted?LS_DUI_CHECK:0);
        ls_dui_menu_item(m,"Options...","O",'o',0);
    } else {
        ls_dui_menu_item(m,"List",NULL,LS_DF_CMD+DC_LIST,screen_view==VIEW_LIST?LS_DUI_CHECK:0);
        ls_dui_menu_item(m,"Hunt the chosen device",NULL,LS_DF_CMD+DC_HUNT,(screen_view==VIEW_HUNT?LS_DUI_CHECK:0)|(chosen?0:LS_DUI_OFF));
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Slow averaging (hunt)","B",'b',slow?LS_DUI_CHECK:0);
    }
}
static const ls_df_app_t DESK={DESK_MENUS,2,desk_fill,key,desk_cmd,TUI_GREEN};
static void desk_draw(tui_surface *sf,tui_rect a,const ls_sweep_settings_t *s,const ls_sweep_status_t *st,int64_t now) {
    const bool chosen=selected && (count || owner_selected);
    const tui_rect body=ls_df_begin(sf,a,&DESK,true);
    ls_df_tool(sf,st->requested?"Stop RX":"Start RX",'s',st->requested,false,TUI_GREEN);
    ls_df_gap();
    ls_df_tool(sf,"Select",'h',false,!count && !st->owner_nearby,TUI_CYAN);
    ls_df_tool(sf,"Find",'f',false,!chosen,TUI_YELLOW);
    ls_df_tool(sf,s->alerts_muted?"Muted":"Mute",'m',s->alerts_muted,false,TUI_MAGENTA);
    ls_df_gap();
    ls_df_tool(sf,"List",LS_DF_CMD+DC_LIST,screen_view==VIEW_LIST,false,TUI_CYAN);
    ls_df_tool(sf,"Hunt",LS_DF_CMD+DC_HUNT,screen_view==VIEW_HUNT,!chosen,TUI_CYAN);
    ls_df_gap();
    ls_df_tool(sf,"Options",'o',false,false,TUI_CYAN);
    ls_df_bar_note(sf,st->running?"BLE RX":st->requested?"BLE WAIT":"BLE OFF",st->running?ls_ink(LS_INK_GOOD,INK(TUI_GREEN|TUI_BRIGHT)):NOTE,false);
    if(st->flood) ls_df_bar_note(sf," FLOOD ",ALERT,false);
    ls_tui_status_set(now<note_until?note:st->status[0]?st->status:"Wi-Fi cached / no scan",NULL);
    ls_gps_state_t gps;ls_gps_get(&gps);const bool fix=gps.fix && now-gps.last_fix_us<5000000;
    /* The counts: five categories, then the receiver's two. */
    const int x=body.x+1,w=body.w-2;
    tui_rect in=ls_dui_group(sf,tui_rect_make(x,body.y,w,4),"Nearby");
    unsigned n[SW_CATS]={0};for(unsigned i=0;i<count;i++) if(view[i].match.category<SW_CATS) n[view[i].match.category]++;
    static const unsigned order[]={SW_TRACKER,SW_CAMERA,SW_BODYCAM,SW_DRONE,SW_ATTACK};
    static const char *const name[]={"Trackers","Cameras","Bodycams","Drones","Attacks"};
    const int cw=in.w/7;
    char t[40];
    for(int j=0;j<5;j++) {
        const unsigned cat=order[j];const bool off=cat==SW_ATTACK && !(s->enabled&(1<<SW_ATTACK));
        const int cx=in.x+1+j*cw;
        str(sf,in,cx,in.y,cw-1,name[j],INK(cat_hue[cat]));
        snprintf(t,sizeof(t),"%u",n[cat]);
        str(sf,in,cx,in.y+1,cw-1,off?"off":t,off||!n[cat]?NOTE:ls_ink(LS_INK_STRONG,INK(cat_hue[cat]|TUI_BRIGHT)));
    }
    const int rx=in.x+1+5*cw;
    str(sf,in,rx,in.y,cw-1,"Adverts/s",ls_ink(LS_INK_TEXT,VALUE));
    snprintf(t,sizeof(t),st->adverts_s>=999.5f?"%.0f":"%.1f",st->adverts_s);
    str(sf,in,rx,in.y+1,cw-1,t,ls_ink(LS_INK_STRONG,VALUE));
    str(sf,in,rx+cw,in.y,cw-1,"GPS",ls_ink(LS_INK_TEXT,VALUE));
    str(sf,in,rx+cw,in.y+1,cw-1,fix?"fix":"no fix",fix?ls_ink(LS_INK_GOOD,INK(TUI_GREEN)):NOTE);
    const tui_rect rest=tui_rect_make(x,body.y+4,w,body.h-4);
    list_area=tui_rect_make(0,0,0,0);list_shown=0;mode_row=-1;for(unsigned i=0;i<128;i++) row_device[i]=-1;
    if(screen_view==VIEW_HUNT && chosen) {
        in=ls_dui_group(sf,rest,"Hunt");
        ls_sweep_hunt_view_seen(now);
        list_area=in;
        cols_t c=layout(in);
        LS_DF_ART(sf,in,draw_hunt(sf,in,&c,in.y,owner_selected?&near_target:&view[pick],fix,now));   /* the gauge and bearing: art on glass */
        return;
    }
    snprintf(t,sizeof(t),"Devices (%u)",count);
    in=ls_dui_well(sf,rest,t);
    list_area=in;
    if(!count && !st->owner_nearby) {
        str(sf,in,in.x+1,in.y,in.w-2,st->running?"Quiet: no adverts heard yet.":st->requested?"BLE starting; waiting for the receiver.":"Receiver stopped. Start RX to listen.",ls_ink(LS_INK_TEXT,VALUE));
        if(st->running) {snprintf(t,sizeof(t),"No adverts for %lds.",(long)((now-st->last_advert_us)/1000000));str(sf,in,in.x+1,in.y+1,in.w-2,t,NOTE);}
        return;
    }
    cols_t c=layout(in);
    {const int dx=in.x-c.x;c.x+=dx;c.id+=dx;c.label+=dx;c.state+=dx;c.meter+=dx;c.dbm+=dx;c.trend+=dx;c.age+=dx;c.strip+=dx;c.sub+=dx;}   /* a list reads from the left */
    draw_list(sf,in,&c,in.y,st,fix,now);
}
#endif

/* --------------------------------------------------------------- draw -- */

static void draw(tui_surface *sf,tui_rect a) {
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
#if defined(LSSIM_AIR)
    if(!wide_active && getenv("LSSIM_C6_WIDE"))wide_choose(1);
#endif
    if(wide_active){room_pause();wide_draw(sf,a);return;}
#endif

    int64_t now=esp_timer_get_time();ls_sweep_settings_t s;ls_sweep_status_t st;
    ls_sweep_settings_get(&s);ls_sweep_status(&st,now);
    count=ls_sweep_snapshot(view,LS_SWEEP_CAP,now);
    if(st.requested) last_run_keep(now);
    /* Stable IDs survive rank changes; a target that expires returns to LIST. */
    bool found=owner_selected && st.requested && st.owner_nearby && now-near_target.seen_us<60000000;
    if(owner_selected) {
        pick=count;
        ls_sweep_device_t latest;
        if(ls_sweep_nearby_target(&latest,now) && !memcmp(latest.mac,near_target.mac,6) && latest.address_type==near_target.address_type) near_target=latest;
    }
    for(unsigned i=0;i<count;i++) if(view[i].serial==selected) {pick=i;found=true;break;}
    if(!found) {selected=0;pick=0;owner_selected=false;if(screen_view==VIEW_HUNT) screen_view=VIEW_LIST;if(s.hunt) ls_sweep_hunt(NULL,0,0);}
    session_step(&st,now);if(screen_view==VIEW_ROOM)room_step(&st,now);
    if(a.w<26 || a.h<18) {ls_panel_notice(sf,a,NULL,LS_TEXT(t_ls_sweep_ui_more_screen_space_needed, "More screen space needed"),"Use a smaller font");return;}
#if LS_TUI_HAS_COMPACT
    if(ls_dui_desk() && a.w>=60) {desk_draw(sf,a,&s,&st,now);ls_df_end(sf);return;}
#endif
    if(ls_tui_is_square()) {sq_draw(sf,a,&s,&st,now);return;}
    /* Sideways with the keyboard on, its keys do it and the page has the rows. */
    const bool typed=ls_tui_is_wide() && !ls_tui_compact() && ls_tui_keyboard_mode(),checking=screen_view==VIEW_ROOM;
    int bh=typed?0:ls_tui_compact()?1:ls_tui_is_wide()?4:5;
    /* A tap on a row selects it, so there is no key for that but on the desk. */
    ls_btn_t b[6];int nb=0;
#define KEY(...) b[nb++]=(ls_btn_t){__VA_ARGS__}
    if(checking) {
        if(!room_done()) {
            KEY("OUTSIDE",room_word(LAP_ROOM_OUT,true),'1',room_side==LAP_ROOM_OUT,room_s[LAP_ROOM_OUT]>=ROOM_NEED,false);
            KEY("INSIDE",room_word(LAP_ROOM_IN,true),'2',room_side==LAP_ROOM_IN,room_s[LAP_ROOM_IN]>=ROOM_NEED,false);
        }
        KEY("FORGET",room_done()?"RESULT":"START OVER",'c',false,!room_n && room_s[0]+room_s[1]<1,false);
        KEY("LIST","ALL HEARD",'r',false,false,false);
    } else {
        KEY(st.requested?"STOP":"START","RX",'s',false,false,false);
        if(screen_view==VIEW_HUNT) KEY("FIND","TURN FOR BEARING",'f',false,!count && !st.owner_nearby,false);
        else if(ls_tui_compact()) KEY("SELECT","DEVICE",'h',false,!count && !st.owner_nearby,false);
        KEY(s.alerts_muted?"MUTED":"MUTE","SOUND",'m',s.alerts_muted,false,false);
        KEY("VIEW",view_names[screen_view],'v',false,false,false);
        KEY("ROOM","CHECK",'r',false,false,false);
    }
#undef KEY
    for(int k=0;k<nb;k++) key_at[k]=b[k].key;
    key_at[nb]=0;b[nb++]=ls_opt_button(&ctx);
    if(ls_tui_compact()) {
        /* Desk: the keys are the one toolbar under the menu bar, and the
           state line is the window's status bar. */
        ls_btn_bar_raised_row(sf,tui_rect_make(a.x,a.y,a.w,1),b,nb,-1);
        ls_tui_status_set(now<note_until?note:st.status[0]?st.status:"Wi-Fi cached / no scan",NULL);
        a.y++;a.h--;
    } else {
        /* portrait: the keys share the whole width, thumb wide, not
           each only as wide as its word */
        tui_rect bar=tui_rect_make(a.x,a.y+a.h-bh,a.w,bh);
        again_key=checking && room_done() && room_pass<ROOM_PASSES && !typed;
        const int regular_width=9*nb;
        const int width_needed=regular_width+(again_key?18:0);
        int corner=ls_tui_corner_pad(bar.y+bar.h-1);
        if(!ls_tui_is_wide() && bar.w>=width_needed && bar.w-2*corner<width_needed) {
            /* Only lift the keys if they fit nearby. A fixed inset must
               never push the bar through the status line and list. */
            for(int up=1;up<=bh && a.h-up>=18;up++) {
                int pad=ls_tui_corner_pad(bar.y+bar.h-1-up);
                if(bar.w-2*pad>=width_needed) {
                    bar.y-=up;
                    corner=pad;
                    break;
                }
            }
        }
        if(again_key) {
            const ls_btn_t more={"AGAIN","FROM OTHER SPOTS",'a',true,false,false};
            const int again_w=!ls_tui_is_wide() && bar.w-2*corner>=width_needed?
                              bar.w-corner-regular_width:bar.w/2;
            ls_btn_bar_grid_slot(sf,tui_rect_make(bar.x,bar.y,again_w,bh),&more,1,-1,LS_BTN_SLOT_WATERFALL,1,NULL);
            bar.x+=again_w;bar.w-=again_w;
        }
        if(ls_tui_is_wide()) ls_btn_bar_raised_row(sf,bar,b,typed?0:nb,-1);
        else ls_btn_bar_grid_slot(sf,bar,b,nb,-1,LS_BTN_SLOT_SCREEN,1,NULL);
        str(sf,a,a.x+1,bar.y-1,a.w-2,now<note_until?note:st.status[0]?st.status:"Wi-Fi cached / no scan",VALUE);a.h=bar.y-a.y-1;
    }
    ls_gps_state_t gps;ls_gps_get(&gps);bool fix=gps.fix && now-gps.last_fix_us<5000000;
    cols_t c=layout(a);
    list_area=a;list_shown=0;mode_row=-1;for(unsigned i=0;i<128;i++) row_device[i]=-1;
    int y=header(sf,a,&c,&s,&st,fix,now)+1;
    if(screen_view==VIEW_HUNT && selected && (count || owner_selected)) {
        /* While this is on screen the speaker plays the hunt's clicks only. */
        ls_sweep_hunt_view_seen(now);
        draw_hunt(sf,a,&c,y,owner_selected?&near_target:&view[pick],fix,now);
        return;
    }
    if(checking) draw_room(sf,tui_rect_make(c.x-1,y,c.w+2,a.y+a.h-y),&st);
    else draw_list(sf,a,&c,y,&st,fix,now);
}
static void choose(void) {
    if((owner_selected || !count) && ls_sweep_nearby_target(&near_target,esp_timer_get_time())) {owner_selected=true;pick=count;selected=UINT32_MAX;if(screen_view==VIEW_HUNT) ls_sweep_hunt(near_target.mac,near_target.radio,near_target.address_type);}
    else if(count) {owner_selected=false;if(pick>=count) pick=0;selected=view[pick].serial;if(screen_view==VIEW_HUNT) ls_sweep_hunt(view[pick].mac,view[pick].radio,view[pick].address_type);}
}
/* SELECT DEVICE: the next one each press, and say which. */
static void select_next(void) {
    const int64_t now=esp_timer_get_time();
    ls_sweep_status_t st;ls_sweep_status(&st,now);
    const unsigned ranks=count+(st.owner_nearby?1:0);
    note_until=now+4000000;
    if(!ranks) {snprintf(note,sizeof(note),"%s",st.requested?"Nothing to select: no device seen yet":"Nothing to select: START RX first");return;}
    if(selected) {unsigned rank=owner_selected?count:pick;pick=(rank+1)%ranks;owner_selected=pick==count;}
    choose();
    char id[32]="near-owner";
    if(!owner_selected && count) ls_sweep_track_id(&view[pick],id,sizeof(id));
    LS_SNPRINTF(t_ls_sweep_ui_s_selected_u_of, note,sizeof(note),"%s selected (%u of %u): VIEW hunts it",id,(owner_selected?count:pick)+1,ranks);
}
/* V and F act on the selected device. With none they do H's job first: the
   top device is selected and the status line says so, or why there is none. */
static bool picked(void) {
    if(selected && (count || owner_selected)) return true;
    select_next();return false;
}
static bool key(ls_tk_t k,char c) {
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    if(wide_active)return wide_key(k,c);
#endif

#if LS_TUI_HAS_COMPACT
    if(ls_df_on(&DESK) && ls_df_key(k,c)) return true;
#endif
    if(ls_opt_key(&ctx,c)) return true;
    if(ls_tui_is_square()) {
        if(k==LS_TK_ESC && screen_view==VIEW_HUNT) {screen_view=VIEW_LIST;ls_sweep_hunt(NULL,0,0);return true;}
        if(c=='w' && air.no_module) {(void)ls_scr_subghz_open(ls_tui_is_square()?6:1);return true;}
        if(c=='x') {ls_sweep_settings_t s;ls_sweep_settings_get(&s);s.filter=(uint8_t)((s.filter+1)%6);ls_sweep_settings_set(&s);sq_first=0;return true;}
    }
    if(c=='r' || c=='R') {show_view(screen_view==VIEW_ROOM?VIEW_LIST:VIEW_ROOM);ls_sweep_hunt(NULL,0,0);return true;}
    if(screen_view==VIEW_ROOM) {
        if(k==LS_TK_ESC) {show_view(VIEW_LIST);return true;}
        if(c=='1' || c=='2') {room_on(c=='1'?LAP_ROOM_OUT:LAP_ROOM_IN);return true;}
        if((c=='a' || c=='A') && room_done() && room_pass<ROOM_PASSES) {room_pass++;room_side=-1;return true;}
        if(c=='c' || c=='C') {room_clear();return true;}
        if(k==LS_TK_UP || k==LS_TK_DOWN) {room_first+=k==LS_TK_UP?-2:2;if(room_first<0) room_first=0;return true;}
    }
    if(c=='m' || c=='M') {ls_sweep_settings_t s;ls_sweep_settings_get(&s);s.alerts_muted=!s.alerts_muted;ls_sweep_settings_set(&s);return true;}
    if(c=='v' || c=='V') {show_view(picked()?(screen_view==VIEW_LIST?VIEW_HUNT:VIEW_LIST):VIEW_LIST);ls_sweep_device_t *d=owner_selected?&near_target:count?&view[pick]:NULL;ls_sweep_hunt(screen_view==VIEW_HUNT && d?d->mac:NULL,d?d->radio:0,d?d->address_type:0);return true;}
    if(c=='b' || c=='B') {slow=!slow;return true;}
    if(c=='f' || c=='F') {if(picked()) {ls_sweep_device_t *d=owner_selected?&near_target:&view[pick];ls_sweep_find_target(d->mac,d->radio,d->match.label);}return true;}
    if(c=='s' || c=='S') {ls_sweep_status_t s;ls_sweep_status(&s,esp_timer_get_time());ls_sweep_start(!s.requested);return true;}
    if(c=='h' || c=='H') {select_next();return true;}
    if(k==LS_TK_ENTER) {choose();return true;}
    if(k==LS_TK_UP || k==LS_TK_DOWN || c=='[' || c==']') {
        ls_sweep_status_t st;ls_sweep_status(&st,esp_timer_get_time());
        unsigned ranks=count+(st.owner_nearby?1:0);
        if(!ranks) return false;
        unsigned rank=owner_selected?count:pick;
        pick=(rank+ranks+(k==LS_TK_UP || c=='['?-1:1))%ranks;
        owner_selected=pick==count;choose();return true;
    }
    return false;
}
static bool touch(int x,int y) {
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    if(wide_active)return wide_touch(x,y);
#endif

#if LS_TUI_HAS_COMPACT
    if(ls_df_on(&DESK) && ls_df_touch(x,y)) return true;
    if(ls_df_on(&DESK)) goto body;
#endif
    if(ls_tui_is_square()) {
        if(ls_btn_hit_slot(x,y,LS_BTN_SLOT_QUICK)==0) {ls_opt_open(&ctx);return true;}
        for(int i=0;i<4;i++) if(tui_rect_contains(sq_key_at[i],x,y)) {
            if(sq_key_ch[i]=='N') {square_radios(LS_RSEL_LABS);return true;}
            return key(LS_TK_CHAR,sq_key_ch[i]);
        }
        if(ls_open_key_hit(x,y) && count) {
            if(!selected) {owner_selected=false;pick=sq_order[0];}
            show_view(VIEW_HUNT);choose();return true;
        }
        const int r=y-list_area.y;
        if(!tui_rect_contains(sq_list,x,y) || r<0 || r>=128 || row_device[r]<0 || ls_slide_pick_tap_is_lift(&sq_drag)) return false;
        owner_selected=false;pick=(unsigned)row_device[r];show_view(VIEW_HUNT);choose();return true;
    }
    if(again_key && ls_btn_hit_slot(x,y,LS_BTN_SLOT_WATERFALL)==0) return key(LS_TK_CHAR,'a');
    {const int b=ls_btn_hit(x,y);if(b>=0 && b<6) {if(!key_at[b]) {ls_opt_open(&ctx);return true;}return key(LS_TK_CHAR,key_at[b]);}}
#if LS_TUI_HAS_COMPACT
    body:
#endif
    if(screen_view==VIEW_HUNT && y==mode_row) return key(LS_TK_CHAR,'b');
    int row=y-list_area.y;
    if(screen_view==VIEW_LIST && ls_slide_pick_tap_is_lift(&list_drag)) return true;
    if(screen_view==VIEW_LIST && x>=list_area.x && x<list_area.x+list_area.w && row>=0 && row<128 && row_device[row]!=-1) {
        if(row_device[row]==-2) {if(ls_sweep_nearby_target(&near_target,esp_timer_get_time())) {owner_selected=true;selected=UINT32_MAX;}}
        else {owner_selected=false;pick=row_device[row];choose();}return true;
    }return false;
}
static void leave(void) {
    room_pause();
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    wide_end();
#endif
}
const ls_tui_screen_t ls_scr_sweep={
    .leave=leave,
    .name="SWEEP",.hint="S Start/stop  Up/Down H Select  V List/Hunt  F Find  R Room  A Again  M Mute  B Fast/Slow  O Options",.draw=draw,.key=key,.touch=touch,.swipe=swipe};
