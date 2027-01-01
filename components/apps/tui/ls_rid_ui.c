#include "ls_rid_ui.h"
#include "ls_i18n.h"
#include "ls_rid.h"
#include "ls_rid_wifi.h"
#include "ls_wireless.h"
#pragma weak ls_wireless_rid_request
#pragma weak ls_wireless_rid_status
extern bool ls_drone_video_holds(void) __attribute__((weak));
#include "ls_rid_lent.h"
#include "ls_options.h"
#include "ls_field.h"
#include "ls_bearing.h"
#include "ls_calls.h"
#include "ls_compass_art.h"
#include "ls_dist.h"
#include "ls_slide.h"
#include "ls_drag_scroll.h"
#include "../../../app-sdk/lib/lap_sky.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"
#define INK(c) ls_ink_hue(TUI_ATTR((c),TUI_BLACK))
#define WHITE INK(TUI_WHITE|TUI_BRIGHT)
#define CYAN INK(TUI_CYAN|TUI_BRIGHT)
static EXT_RAM_BSS_ATTR ls_rid_drone_t view[LS_RID_MAX], selected;
static EXT_RAM_BSS_ATTR ls_dot_t dots[160*120];
/* What the page works out for a drone: where it is from here, and its pilot. */
typedef struct {
    float deg, m, angle, angle_err, pilot_deg, pilot_m;
    int way;                            /* LAP_SKY_* */
    lap_sky_pass_t pass;
} sky_t;
static EXT_RAM_BSS_ATTR sky_t sky[LS_RID_MAX];
/* Where each was, a point a second while the page is up: metres east and north of the first fix, and height. */
#define TRAIL 32
typedef struct { uint32_t serial; int n; int64_t last_us; lap_sky_point_t p[TRAIL]; float up[TRAIL]; } trail_t;
static EXT_RAM_BSS_ATTR trail_t trails[LS_RID_MAX];
static double from_lat, from_lon;       /* the trails' own origin */
static bool from_set, placed;           /* placed: this board knows where it is */
static float me_e, me_n, turn;          /* here in the trails' metres; turn: degrees the top of the pictures points to */
static ls_brg_live_t live;
static bool compass;                    /* the heading is good enough to turn the pictures with */
static int order[LS_RID_MAX], count, pick, sort, alert, rows=1;
enum { BY_BT=1, BY_WIFI=2 };
static uint8_t heard_by[LS_RID_MAX];
static bool plan_shown;                 /* a square face has room for one of the two pictures */
static tui_rect sky_area, ear_area;
static uint32_t selected_serial, notice_generation;
static bool detail, rx_requested;
static ls_rid_rx_t receiver(void) {
    const ls_rid_rx_t s=ls_wireless_rid_status?ls_wireless_rid_status():LS_RID_RX_UNAVAILABLE;
    /* DRONES' own search takes turns with it: nobody has taken the chip away. */
    return s==LS_RID_RX_LENT && ls_drone_video_holds && ls_drone_video_holds()?LS_RID_RX_LISTENING:s;
}
static const char *receiver_name(void) {
    static const char *const names[]={"OFF","UNAVAILABLE","STARTING","START FAILED","PAUSED / CONNECTING","LISTENING","NOT LISTENING"};
    return ls_tr(names[receiver()]);
}
static void receive_start(const ls_opt_t *o) {
    (void)o; if(ls_wireless_rid_request) {rx_requested=true;ls_wireless_rid_request(true);}
}
static void receive_stop(const ls_opt_t *o) {
    (void)o; if(ls_wireless_rid_request) ls_wireless_rid_request(false); rx_requested=false;
}
static tui_rect list_area;
static int get(const ls_opt_t *o) { return o->arg==0?sort:o->arg==3?ls_rid_wifi_wanted():alert; }
static void set(const ls_opt_t *o,int v) {
    if(o->arg==0) sort=v;
    else if(o->arg==3) ls_rid_wifi_want(v);
    else { alert=v; notice_generation=ls_rid_generation(); }
}
static void clear(const ls_opt_t *o) { (void)o; ls_rid_clear(); detail=false; pick=0; }
static const char *const SORT[]={"DISTANCE","RSSI","AGE"};
static const ls_opt_t OPTIONS[]={
    {.label="SORT",.kind=LS_OPT_CYCLE,.arg=0,.names=SORT,.n=3,.get=get,.set=set},
    {.label="NEW DRONE ALERT",.kind=LS_OPT_TOGGLE,.arg=2,.get=get,.set=set},
    {.label="WI-FI REMOTE ID",.kind=LS_OPT_TOGGLE,.arg=3,.get=get,.set=set},
    {.label="CLEAR TABLE",.kind=LS_OPT_ACTION, .mark = LS_OPT_ERASES,.act=clear},
    {.label="START BLE RX",.kind=LS_OPT_ACTION,.act=receive_start},
    {.label="RELEASE BLE RX",.kind=LS_OPT_ACTION,.act=receive_stop},
};
static const ls_opt_ctx_t CTX={.name="DRONES",.job=-1,.radio=LS_RSEL_NONE,LS_OPT_ROWS(OPTIONS)};
static void line(tui_surface *sf,tui_rect a,int r,const char *s,uint8_t ink) {
    ls_safe_line(sf,a,a.y+r,ls_tr(s),ink);
}
static void measure(char *out,size_t n,double m) {
    if(!isfinite(m)) snprintf(out,n,"--"); else ls_dist_text(out,n,m);
}
static bool before(int a,int b) {
    if(sort==0 && isfinite(sky[a].m)+isfinite(sky[b].m)) return isfinite(sky[a].m) && (!isfinite(sky[b].m) || sky[a].m<sky[b].m);
    if(sort==2 && view[a].last_us!=view[b].last_us) return view[a].last_us>view[b].last_us;
    return view[a].rssi>view[b].rssi;
}
/* One letter and one colour a drone, the same in every picture and in the list. Never red: alerts own it. */
static char letter(const ls_rid_drone_t *d) { return (char)('A'+(d->serial-1)%26); }
static uint8_t hue(const ls_rid_drone_t *d) {
    static const uint8_t H[]={TUI_YELLOW,TUI_CYAN,TUI_MAGENTA,TUI_GREEN,TUI_BLUE};
    return H[(d->serial-1)%5]|TUI_BRIGHT;
}
static float half(float d) { d=fmodf(d,360); return d>180?d-360:d<=-180?d+360:d; }
static void metres(double lat,double lon,float *e,float *n) {
    float deg,m; lap_sky_to(from_lat,from_lon,lat,lon,&deg,&m);
    *e=m*sinf(deg*.0174533f); *n=m*cosf(deg*.0174533f);
}
static trail_t *trail_of(uint32_t serial) {
    for(int i=0;i<LS_RID_MAX;i++) if(trails[i].serial==serial) return &trails[i];
    return NULL;
}
static void trail_step(const ls_rid_drone_t *d) {
    trail_t *k=trail_of(d->serial);
    if(!k) {
        k=trails;
        for(int i=1;i<LS_RID_MAX;i++) if(trails[i].last_us<k->last_us) k=&trails[i];
        memset(k,0,sizeof(*k)); k->serial=d->serial;
    }
    if(d->location_us<=k->last_us || (k->n && d->location_us-k->last_us<900000)) return;
    if(k->n==TRAIL) { memmove(k->p,k->p+1,sizeof(k->p)-sizeof(k->p[0])); memmove(k->up,k->up+1,sizeof(k->up)-sizeof(k->up[0])); k->n--; }
    k->p[k->n].t=d->location_us/1e6; metres(d->lat,d->lon,&k->p[k->n].e,&k->p[k->n].n);
    k->up[k->n++]=d->height_m; k->last_us=d->location_us;
}
static void look(const ls_rid_drone_t *d,sky_t *k,const ls_field_sample_t *fix,int64_t now) {
    k->deg=k->m=k->angle=k->angle_err=k->pilot_deg=k->pilot_m=NAN;
    k->way=lap_sky_pass(NULL,0,0,0,&k->pass);
    if(!d->position_valid || !ls_rid_fresh(d,1,now)) return;
    const bool pilot=d->operator_valid && ls_rid_fresh(d,4,now);
    if(placed) {
        lap_sky_to(fix->lat,fix->lon,d->lat,d->lon,&k->deg,&k->m);
        if(pilot) lap_sky_to(fix->lat,fix->lon,d->operator_lat,d->operator_lon,&k->pilot_deg,&k->pilot_m);
        /* Height over the ground there, or over the take-off point. Its height above the sea is no use here: this
           board's own is not on the same scale (Remote ID counts from the ellipsoid, GPS from the geoid, about 100 ft
           apart in Florida). The pilot's place stands for the take-off point; a live one may have walked from it. */
        lap_sky_up_t up={d->height_m,d->height_agl?LAP_SKY_GROUND:LAP_SKY_TAKEOFF,k->pilot_m+(d->operator_location_type?100:0)};
        if(!isfinite(up.up)) { up.up=d->geo_m-d->operator_geo_m; up.from=LAP_SKY_TAKEOFF; }
        k->angle=lap_sky_angle(&up,k->m,&k->angle_err);
    } else if(pilot) lap_sky_to(d->operator_lat,d->operator_lon,d->lat,d->lon,&k->pilot_deg,&k->pilot_m);
    const trail_t *t=trail_of(d->serial);
    if(!t) return;
    static EXT_RAM_BSS_ATTR lap_sky_point_t p[TRAIL];
    for(int i=0;i<t->n;i++) p[i]=(lap_sky_point_t){t->p[i].t,t->p[i].e-me_e,t->p[i].n-me_n};
    k->way=lap_sky_pass(p,t->n,now/1e6,5,&k->pass);
}
/* One drone may send over both radios, with an address on each. The same number is one drone: it keeps the older entry's
 * letter and trail and takes what was heard last. */
static void join(void) {
    for(int i=0;i<count;i++) heard_by[i]=view[i].address_type==LS_RID_WIFI?BY_WIFI:BY_BT;
    for(int i=0;i<count;i++) for(int j=i+1;j<count;j++) {
        if(heard_by[i]&heard_by[j] || !view[i].uas_id[0] || view[i].id_type!=view[j].id_type || strcmp(view[i].uas_id,view[j].uas_id)) continue;
        const uint32_t serial=view[i].serial<view[j].serial?view[i].serial:view[j].serial;
        const int64_t last=view[i].last_us>view[j].last_us?view[i].last_us:view[j].last_us;
        if(view[j].location_us>view[i].location_us) view[i]=view[j];
        view[i].serial=serial; view[i].last_us=last; heard_by[i]=BY_BT|BY_WIFI;
        view[j]=view[--count]; heard_by[j]=heard_by[count]; j--;
    }
}
static const char *radio_of(int i) { return heard_by[i]==BY_WIFI?"Wi-Fi":heard_by[i]==BY_BT?"Bluetooth":"both radios"; }
static void refresh(int64_t now) {
    count=(int)ls_rid_snapshot(view,LS_RID_MAX,now);
    join();
    ls_field_sample_t fix; ls_field_sample_snapshot(&fix);
    ls_brg_live(&live);
    placed=fix.gps_valid; compass=placed && LS_BRG_HEAD_USABLE(live.head.state) && isfinite(live.head.deg);
    turn=compass?live.head.deg:0;
    if(placed) { if(!from_set) { from_lat=fix.lat; from_lon=fix.lon; from_set=true; } metres(fix.lat,fix.lon,&me_e,&me_n); }
    for(int i=0;i<count;i++) {
        order[i]=i;
        if(!view[i].position_valid || !(view[i].messages&2)) continue;
        if(!from_set) { from_lat=view[i].lat; from_lon=view[i].lon; from_set=true; }
        trail_step(&view[i]);
    }
    for(int i=0;i<count;i++) look(&view[i],&sky[i],&fix,now);
    for(int i=1;i<count;i++) { int v=order[i],j=i; while(j>0 && before(v,order[j-1])) {order[j]=order[j-1];j--;} order[j]=v; }
    if(pick>=count) pick=count?count-1:0;
    if(selected_serial && !detail) for(int i=0;i<count;i++) if(view[order[i]].serial==selected_serial) {pick=i;break;}
    if(count && !detail) selected_serial=view[order[pick]].serial;
    if(detail) for(int i=0;i<count;i++) if(view[i].serial==selected_serial) selected=view[i];
}
/* ------------------------------------------------------------ pictures */
static int pw,ph;
static void dot(int x,int y,uint8_t colour) { if(x>=0 && y>=0 && x<pw && y<ph) dots[y*pw+x]=(ls_dot_t){colour,true}; }
static bool picture(tui_rect r) {
    pw=r.w*2; ph=r.h*3;
    if(pw<8 || ph<8 || pw*ph>160*120) return false;
    memset(dots,0,(size_t)pw*ph*sizeof(*dots)); return true;
}
static void put(tui_surface *sf,tui_rect a,int x,int y,const char *s,uint8_t ink) { tui_put_str(sf,a,x,y,s,ink); }
static void put_right(tui_surface *sf,tui_rect a,int y,const char *s,uint8_t ink) { put(sf,a,a.x+a.w-2-(int)strlen(s),y,s,ink); }
static void quad(int x,int y,uint8_t ink,bool big) {
    const int r=big?2:1;
    for(int i=-r;i<=r;i++) { dot(x+i,y+i,ink); dot(x+i,y-i,ink); }
    if(big) { dot(x-3,y-2,ink); dot(x+3,y-2,ink); dot(x-3,y+2,ink); dot(x+3,y+2,ink); dot(x,y-1,ink); dot(x,y+1,ink); }
}
/* The sky as it stands over the horizon: the third of it the board points at, or, with no compass to turn it with, all
   the way round from north. A drone whose height over you cannot be known is a line up from its direction. */
static void horizon(tui_surface *sf,tui_rect a) {
    const tui_rect pic=tui_rect_make(a.x,a.y,a.w,a.h-1);
    if(!picture(pic)) return;
    const float wide=compass?120:360,mid=compass?turn:180;
    float top=45;
    for(int i=0;i<count;i++) if(sky[i].angle>40) top=90;
#define AX(deg) (pw/2+(int)lroundf(half((deg)-mid)/wide*pw))
#define AY(deg) (ph-1-(int)lroundf((deg)/top*(ph-1)))
    for(int x=0;x<pw;x++) dot(x,ph-1,TUI_GREEN);
    for(int d=15;d<top;d+=15) for(int x=0;x<pw;x+=d%30?8:4) dot(x,AY(d),d%30?TUI_BLACK|TUI_BRIGHT:TUI_BLUE);
    if(compass) for(int y=0;y<ph;y+=3) dot(pw/2,y,TUI_GREEN);
    for(int pass=0;pass<2;pass++) for(int o=0;o<count;o++) {
        const int i=order[o]; const bool mine=o==pick;
        if(mine!=(pass==1) || !isfinite(sky[i].deg)) continue;
        const uint8_t ink=hue(&view[i]); const int x=AX(sky[i].deg);
        if(!isfinite(sky[i].angle)) { for(int y=0;y<ph;y+=2) dot(x,y,ink); continue; }
        const int y=AY(sky[i].angle);
        const trail_t *t=trail_of(view[i].serial);
        for(int k=0;t && k<t->n-1;k++) {
            const float e=t->p[k].e-me_e,n=t->p[k].n-me_n;
            if(isfinite(t->up[k])) dot(AX(atan2f(e,n)*57.29578f),AY(atan2f(t->up[k],hypotf(e,n))*57.29578f),ink&7);
        }
        if(mine) {
            /* The corners of where it may be: the compass, two places and a height, each with its error. */
            const float side=hypotf(compass?live.head.sigma:0,atan2f(7,sky[i].m)*57.29578f);
            const int bx=(int)fmaxf(5,side/wide*pw),by=(int)fmaxf(4,sky[i].angle_err/top*ph);
            for(int k=0;k<3;k++) for(int sx=-1;sx<=1;sx+=2) for(int sy=-1;sy<=1;sy+=2) { dot(x+sx*(bx-k),y+sy*by,TUI_WHITE|TUI_BRIGHT); dot(x+sx*bx,y+sy*(by-k),TUI_WHITE|TUI_BRIGHT); }
        }
        quad(x,y,ink,mine);
    }
    ls_dots_blit(sf,pic,dots,pw);
    char s[8];
    for(int d=30;d<top;d+=30) { snprintf(s,sizeof(s),"%d",d); put(sf,a,a.x,pic.y+AY(d)/3,s,LS_ATTR_DIM); }
    uint64_t used[2]={0,0};             /* rows of the edges that hold a letter: two drones on one row stand one over the other */
    for(int pass=0;pass<2;pass++) for(int o=0;o<count;o++) {
        const int i=order[o]; if((o==pick)!=(pass==0) || !isfinite(sky[i].deg)) continue;
        const float off=half(sky[i].deg-mid);
        int row=pic.y+(isfinite(sky[i].angle)?AY(sky[i].angle):ph/2)/3;
        const uint8_t ink=INK(hue(&view[i]));
        s[0]=letter(&view[i]); s[1]=0;
        if(compass && fabsf(off)>58) { 
            snprintf(s,sizeof(s),off<0?"<%c":"%c>",letter(&view[i]));
            while(row<pic.y+pic.h-1 && used[off>0]>>(row-pic.y)&1) row++;
            used[off>0]|=1ULL<<(row-pic.y);
            put(sf,a,off<0?a.x:a.x+a.w-2,row,s,ink); continue;
        }
        put(sf,a,pic.x+AX(sky[i].deg)/2+(o==pick?3:2),row,s,ink);
    }
    static const char *const P[]={"N","NE","E","SE","S","SW","W","NW"};
    for(int d=0;d<360;d+=15) {
        const float off=half(d-mid); if(fabsf(off)>wide/2) continue;
        const int x=a.x+AX((float)d)/2;
        if(d%45) put(sf,a,x,a.y+a.h-1,"'",LS_ATTR_DIM);
        else put(sf,a,x-(d%90?1:0),a.y+a.h-1,P[d/45],d?INK(TUI_CYAN|TUI_BRIGHT):INK(TUI_RED|TUI_BRIGHT));
    }
    if(!compass) put(sf,a,a.x,a.y+a.h-1,"N",INK(TUI_RED|TUI_BRIGHT));
}
static void figure(tui_surface *sf,tui_rect a,const char *name,const char *value,uint8_t ink) {
    put(sf,a,a.x,a.y,ls_tr(name),LS_ATTR_DIM);
    if(ls_calls_big_width(value)<=a.w) ls_calls_big_text(sf,a,a.x,a.y+1,value,ink); else put(sf,a,a.x,a.y+2,value,ink);
}
/* Where to look for the picked drone, in figures: turn this way, look up this far, this far away. */
static void look_figures(tui_surface *sf,tui_rect a,int i) {
    const sky_t *k=&sky[i]; char s[32],v[16]; const uint8_t ink=INK(hue(&view[i]));
    const int w=a.w/3; tui_rect c=tui_rect_make(a.x,a.y,w-1,4);
    if(compass) {
        const float off=half(k->deg-turn);
        snprintf(v,sizeof(v),"%.0f",fabsf(off));
        snprintf(s,sizeof(s),"%s +-%.0f",ls_tr(off<0?"LEFT":"RIGHT"),live.head.sigma);
    } else { snprintf(v,sizeof(v),"%.0f",k->deg); snprintf(s,sizeof(s),"%s %s",ls_tr("LOOK"),ls_brg_point(k->deg)); }
    figure(sf,c,s,v,ink);
    c.x+=w;
    if(isfinite(k->angle)) { snprintf(v,sizeof(v),"%.0f",k->angle); snprintf(s,sizeof(s),"%s +-%.0f",ls_tr("UP"),k->angle_err); figure(sf,c,s,v,ink); }
    else { figure(sf,c,"UP","",ink); put(sf,c,c.x,c.y+2,ls_tr("not known"),LS_ATTR_DIM); }
    c.x+=w; c.w=a.x+a.w-c.x;
    measure(s,sizeof(s),k->m);
    char *unit=strchr(s,' '); if(unit) *unit++=0;
    figure(sf,c,unit?unit:"",s,ink);
}
/* From above: this board in the middle, its top ahead when the compass can say so, north up when not. Without a place of
   its own the pilot is in the middle. */
static void plan(tui_surface *sf,tui_rect a,int i) {
    if(!picture(a) || i<0) return;
    const ls_rid_drone_t *d=&view[i]; const sky_t *k=&sky[i]; const trail_t *t=trail_of(d->serial);
    if(!t || !t->n) return;
    int cw=10,ch=17; ls_tui_geometry(NULL,NULL,&cw,&ch);
    float ce=me_e,cn=me_n,pe=0,pn=0;
    const bool pilot=isfinite(k->pilot_m);
    if(pilot) metres(d->operator_lat,d->operator_lon,&pe,&pn);
    if(!placed) { ce=pilot?pe:t->p[t->n-1].e; cn=pilot?pn:t->p[t->n-1].n; }
    const float c=cosf(turn*.0174533f),s=sinf(turn*.0174533f);
    /* as large as lets the drone, its pilot and the place where it passes in */
    float wide=50,tall=50,at[3][2]={{t->p[t->n-1].e-ce,t->p[t->n-1].n-cn},{pilot?pe-ce:0,pilot?pn-cn:0},{0,0}};
    if(placed && k->way==LAP_SKY_COMING && isfinite(k->pass.near_m)) { at[2][0]=k->pass.near_m*sinf(k->pass.near_deg*.0174533f); at[2][1]=k->pass.near_m*cosf(k->pass.near_deg*.0174533f); }
    for(int z=0;z<3;z++) { wide=fmaxf(wide,fabsf(at[z][0]*c-at[z][1]*s)); tall=fmaxf(tall,fabsf(at[z][0]*s+at[z][1]*c)); }
    const float px=fminf((a.w-4)*cw*.5f/wide,(a.h-2)*ch*.5f/tall),sx=px*2/cw,sy=px*3/ch,reach=fminf(a.w*cw,a.h*ch)*.5f/px;
#define PX(e,n) (pw/2+(int)lroundf((((e)-ce)*c-((n)-cn)*s)*sx))
#define PY(e,n) (ph/2-(int)lroundf((((e)-ce)*s+((n)-cn)*c)*sy))
    char name[16]; const float ring=(float)ls_dist_round(reach*.98,name,sizeof(name));
    for(int r=1;r<=2;r++) for(int g=0;g<360;g+=r==2?2:4) dot(PX(ce+ring*r/2*sinf(g*.0174533f),cn+ring*r/2*cosf(g*.0174533f)),PY(ce+ring*r/2*sinf(g*.0174533f),cn+ring*r/2*cosf(g*.0174533f)),r==2?TUI_GREEN:TUI_BLACK|TUI_BRIGHT);
    if(compass) for(int side=-1;side<=1;side+=2) for(int r=4;r<40;r++) { const float g=(turn+side*60)*.0174533f,m=reach*r/40; dot(PX(ce+m*sinf(g),cn+m*cosf(g)),PY(ce+m*sinf(g),cn+m*cosf(g)),TUI_BLACK|TUI_BRIGHT); }
    for(int o=count-1;o>=0;o--) {
        const int j=order[o]; const trail_t *q=trail_of(view[j].serial); const uint8_t ink=hue(&view[j]);
        if(!q || !q->n || !ls_rid_fresh(&view[j],1,view[j].last_us)) continue;
        for(int z=0;z<q->n-1;z++) dot(PX(q->p[z].e,q->p[z].n),PY(q->p[z].e,q->p[z].n),ink&7);
        quad(PX(q->p[q->n-1].e,q->p[q->n-1].n),PY(q->p[q->n-1].e,q->p[q->n-1].n),ink,j==i);
    }
    const float le=t->p[t->n-1].e,ln=t->p[t->n-1].n;
    const bool ahead=k->way==LAP_SKY_COMING || k->way==LAP_SKY_LEAVING;
    if(ahead) for(int z=1;z<=12;z++) {      /* half a minute on, a dot every 2.5 s */
        const float m=k->pass.speed*z*2.5f,g=k->pass.deg*.0174533f;
        dot(PX(le+m*sinf(g),ln+m*cosf(g)),PY(le+m*sinf(g),ln+m*cosf(g)),TUI_WHITE|TUI_BRIGHT);
    }
    ls_dots_blit(sf,a,dots,pw);
#define CELL(e,n) a.x+PX(e,n)/2,a.y+PY(e,n)/3
    put(sf,a,CELL(ce+ring*sinf(0),cn+ring),"N",INK(TUI_RED|TUI_BRIGHT));
    { const float g=(turn+135)*.0174533f; put(sf,a,CELL(ce+ring*sinf(g),cn+ring*cosf(g)),name,INK(TUI_GREEN)); }
    if(placed) put(sf,a,a.x+pw/4,a.y+ph/6,"@",WHITE);
    if(pilot) put(sf,a,CELL(pe,pn),"P",INK(hue(d)));
    if(placed && k->way==LAP_SKY_COMING && isfinite(k->pass.near_m)) {
        const float g=k->pass.near_deg*.0174533f;
        put(sf,a,CELL(ce+k->pass.near_m*sinf(g),cn+k->pass.near_m*cosf(g)),"x",WHITE);
    }
    for(int o=0;o<count;o++) {
        const trail_t *q=trail_of(view[order[o]].serial); if(!q || !q->n) continue;
        const char l[2]={letter(&view[order[o]]),0};
        put(sf,a,a.x+PX(q->p[q->n-1].e,q->p[q->n-1].n)/2+(o==pick?2:1),a.y+PY(q->p[q->n-1].e,q->p[q->n-1].n)/3,l,INK(hue(&view[order[o]])));
    }
}
static void speed_text(char *out,size_t n,float mps) {
    if(!isfinite(mps)) snprintf(out,n,"--");
    else snprintf(out,n,"%.0f %s",mps*(ls_units_imperial()?2.23694:3.6),ls_units_imperial()?"mph":"km/h");
}
/* Is it coming, how close, how soon; then its height and its pilot. */
static int course(tui_surface *sf,tui_rect a,int i) {
    const ls_rid_drone_t *d=&view[i]; const sky_t *k=&sky[i]; char s[96],x[24],y[24],z[24]; int r=0;
    speed_text(x,sizeof(x),isfinite(k->pass.speed)?k->pass.speed:d->speed_mps);
    const char *to=ls_brg_point(k->pass.deg);
    uint8_t ink=INK(hue(d));
    if(k->way==LAP_SKY_FEW) { const trail_t *t=trail_of(d->serial); snprintf(s,sizeof(s),"%s  course after %d more places",x,LAP_SKY_POINTS-(t && t->n<LAP_SKY_POINTS?t->n:LAP_SKY_POINTS-1)); ink=LS_ATTR_DIM; }
    else if(k->way==LAP_SKY_HOVERS) snprintf(s,sizeof(s),"HOVERS");
    else if(k->way==LAP_SKY_TURNS) snprintf(s,sizeof(s),"TURNS  %s",x);
    else if(!placed) snprintf(s,sizeof(s),"FLIES %s  %s",to,x);
    else snprintf(s,sizeof(s),"%s  %s to the %s",k->way==LAP_SKY_COMING?"COMES NEARER":"LEAVES",x,to);
    put(sf,a,a.x,a.y+r++,s,k->way==LAP_SKY_COMING && placed?INK(TUI_YELLOW|TUI_BRIGHT):ink);
    if(placed && k->way==LAP_SKY_COMING) {
        const int at=(int)k->pass.in_s;
        measure(x,sizeof(x),k->pass.near_m); measure(y,sizeof(y),k->pass.near_err);
        if(!isfinite(k->pass.near_m)) snprintf(s,sizeof(s),"nearest in over 5 min");
        else if(k->pass.near_m<k->pass.near_err*1.5f) snprintf(s,sizeof(s),"right over you, +-%s, in %d:%02d +-%.0f s",y,at/60,at%60,k->pass.in_err);
        else snprintf(s,sizeof(s),"passes %s %s, +-%s, in %d:%02d +-%.0f s",x,ls_brg_point(k->pass.near_deg),y,at/60,at%60,k->pass.in_err);
        put(sf,a,a.x,a.y+r++,s,WHITE);
    }
    if(a.h>r) {
        measure(z,sizeof(z),d->height_m);
        if(isfinite(d->height_m)) snprintf(s,sizeof(s),"%s above %s",z,d->height_agl?"the ground":"take-off"); else snprintf(s,sizeof(s),"height not sent");
        put(sf,a,a.x,a.y+r++,s,INK(TUI_CYAN|TUI_BRIGHT));
    }
    if(a.h>r) {
        measure(z,sizeof(z),k->pilot_m);
        if(!isfinite(k->pilot_m)) snprintf(s,sizeof(s),"pilot's place not sent");
        else if(placed) snprintf(s,sizeof(s),"%s %s %s of you",d->operator_location_type==1?"pilot":"take-off",z,ls_brg_point(k->pilot_deg));
        else snprintf(s,sizeof(s),"%s %s of its pilot",z,ls_brg_point(k->pilot_deg));
        put(sf,a,a.x,a.y+r++,s,INK(TUI_CYAN|TUI_BRIGHT));
    }
    return r;
}
static const char *status_name(unsigned status) {
    static const char *const names[]={"UNDECLARED","ON GROUND","AIRBORNE","EMERGENCY","RID FAILURE"};
    return status<5?names[status]:"RESERVED";
}
/* The square has room for all 22 rows but only 23 columns per half. */
static bool detail_columns(tui_rect a) { return ls_tui_is_wide() && a.w >= 88; }
static void detail_line(tui_surface *sf,tui_rect a,int r,const char *s,uint8_t ink) {
    s=ls_tr(s);
    if(detail_columns(a)) {
        int half=a.w/2;
        if(r>=13) {a.x+=half;a.w-=half;r-=11;} else a.w=half;
    }
    line(sf,a,r,s,ink);
}
static void show_detail(tui_surface *sf,tui_rect a,int64_t now) {
    ls_rid_drone_t *d=&selected; char s[160],x[24],y[24],z[24];
    bool flight=ls_rid_fresh(d,1,now), system=ls_rid_fresh(d,4,now), operator=ls_rid_fresh(d,5,now);
    uint8_t flight_ink=flight?WHITE:LS_ATTR_DIM, system_ink=system?WHITE:LS_ATTR_DIM;
    const char *history=flight?"":" / STALE";
    ls_panel_box(sf,a,LS_TEXT(t_ls_rid_ui_drone_detail_unverified, "DRONE DETAIL / UNVERIFIED"),TUI_CYAN);
    if(detail_columns(a)) ls_panel_box(sf,tui_rect_make(a.x+a.w/2,a.y,a.w-a.w/2,a.h),"OPERATOR / SYSTEM",TUI_CYAN);
    detail_line(sf,a,2,d->uas_id[0]?d->uas_id:"Awaiting Basic ID",WHITE);
    LS_SNPRINTF(t_ls_rid_ui_02x_02x_02x_02x, s,sizeof(s),"%02X:%02X:%02X:%02X:%02X:%02X / %s %d dBm",d->mac[5],d->mac[4],d->mac[3],d->mac[2],d->mac[1],d->mac[0],d->address_type==LS_RID_WIFI?"Wi-Fi":"Bluetooth",d->rssi); detail_line(sf,a,4,s,CYAN);
    LS_SNPRINTF(t_ls_rid_ui_seen_0fs_ago_s, s,sizeof(s),"Seen %.0fs ago / %s%s",(now-d->last_us)/1e6,(d->messages&2)?(flight?status_name(d->status):"FLIGHT STALE"):"FLIGHT --",now-d->last_us>=60000000LL?" / EXPIRED":""); detail_line(sf,a,5,s,WHITE);
    snprintf(s,sizeof(s),"UA %s %.5f, %.5f%s",d->position_valid?"GPS":"--",d->lat,d->lon,history); detail_line(sf,a,7,s,flight_ink);
    measure(x,sizeof(x),d->geo_m); measure(y,sizeof(y),d->baro_m);
    snprintf(s,sizeof(s),"GEO %s / BARO %s%s",x,y,history); detail_line(sf,a,8,s,flight_ink);
    measure(x,sizeof(x),d->height_m); snprintf(s,sizeof(s),"HEIGHT %s / %s%s",x,d->height_agl?"AGL":"ABOVE TAKEOFF",history); detail_line(sf,a,9,s,flight_ink);
    LS_SNPRINTF(t_ls_rid_ui_speed_1f_s_track, s,sizeof(s),"Speed %.1f %s / track %.0f deg%s",d->speed_mps*(ls_units_imperial()?2.23694:1),ls_units_imperial()?"mph":"m/s",d->track_deg,history); detail_line(sf,a,10,s,flight_ink);
    LS_SNPRINTF(t_ls_rid_ui_vertical_1f_s_fix, s,sizeof(s),"Vertical %.1f %s / fix age %.0fs%s",d->vertical_mps*(ls_units_imperial()?3.28084:1),ls_units_imperial()?"ft/s":"m/s",(d->messages&2)?(now-d->location_us)/1e6:NAN,history); detail_line(sf,a,11,s,LS_ATTR_DIM);
    LS_SNPRINTF(t_ls_rid_ui_operator_s_5f_5f, s,sizeof(s),"Operator %s %.5f, %.5f%s",d->operator_valid?"GPS":"--",d->operator_lat,d->operator_lon,system?"":" / STALE"); detail_line(sf,a,13,s,system_ink);
    const char *type=d->operator_location_type==0?"TAKEOFF":d->operator_location_type==1?"LIVE GNSS":d->operator_location_type==2?"FIXED":"UNKNOWN";
    measure(x,sizeof(x),d->operator_geo_m);
    if(d->messages&16) LS_SNPRINTF(t_ls_rid_ui_s_geo_s_system, s,sizeof(s),"%s / GEO %s / System %.0fs%s",type,x,(now-d->system_us)/1e6,system?"":" STALE");
    else snprintf(s,sizeof(s),"System -- / GEO --");
    detail_line(sf,a,14,s,LS_ATTR_DIM);
    if(d->messages&32) LS_SNPRINTF(t_ls_rid_ui_operator_id_s_0fs, s,sizeof(s),"Operator ID: %s / %.0fs%s",d->operator_id[0]?d->operator_id:"--",(now-d->operator_us)/1e6,operator?"":" STALE");
    else snprintf(s,sizeof(s),"Operator ID: --");
    detail_line(sf,a,15,s,operator?WHITE:LS_ATTR_DIM);
    measure(x,sizeof(x),d->area_radius_m); LS_SNPRINTF(t_ls_rid_ui_area_u_aircraft_radius, s,sizeof(s),"Area: %u aircraft / radius %s",d->area_count,x); detail_line(sf,a,17,s,system_ink);
    measure(y,sizeof(y),d->area_floor_m); measure(z,sizeof(z),d->area_ceiling_m); LS_SNPRINTF(t_ls_rid_ui_floor_s_ceiling_s, s,sizeof(s),"Floor %s / ceiling %s",y,z); detail_line(sf,a,18,s,system_ink);
    if(d->system_version) LS_SNPRINTF(t_ls_rid_ui_class_type_u_category, s,sizeof(s),"Class type %u / category %u / class %u",d->classification_type,d->category,d->class_id);
    else LS_SNPRINTF(t_ls_rid_ui_class_type_u_category_2, s,sizeof(s),"Class type %u / category -- / class --",d->classification_type);
    detail_line(sf,a,19,s,system_ink);
    snprintf(s,sizeof(s),"Self ID: %s",d->self_id[0]?d->self_id:"--"); detail_line(sf,a,21,s,WHITE);
    LS_SNPRINTF(t_ls_rid_ui_auth_s_type_u, s,sizeof(s),"Auth %s / type %u page %u",d->messages&4?"SEEN, UNVERIFIED":"ABSENT",d->auth_type,d->auth_page); detail_line(sf,a,22,s,LS_ATTR_DIM);
}
static void draw_body(tui_surface *sf,tui_rect a,int64_t now);
void ls_rid_draw_body(tui_surface *sf,tui_rect a) {
    int64_t now=esp_timer_get_time(); refresh(now);
    if(a.w<26 || a.h<12) { ls_panel_notice(sf,a,NULL,LS_TEXT(t_ls_rid_ui_more_screen_space_needed, "More screen space needed"),"Use a smaller font"); return; }
    draw_body(sf,a,now);
}
bool ls_rid_in_detail(void) { return detail; }
void ls_rid_close_detail(void) { detail=false; }
static void compass_text(char *s,size_t n) {
    if(!placed) snprintf(s,n,"NO GPS FIX");
    else if(compass) snprintf(s,n,"COMPASS +-%.0f",live.head.sigma);
    else {
        /* Why the pictures stand north up and the bearings are degrees. */
        const char *why=live.head.state==LS_BRG_HEAD_NOCAL?"COMPASS NOT CALIBRATED":live.head.state==LS_BRG_HEAD_BENT?"COMPASS DISTURBED":live.head.why && live.head.why[0]?live.head.why:"NO COMPASS";
        snprintf(s,n,"%s",why);
    }
}
static ls_slide_pick_t slide;
static int start;
static void list(tui_surface *sf,tui_rect a,int64_t now) {
    ls_open_key(sf,&a,"DETAILS",TUI_GREEN);
    list_area=a;
    rows=a.h/2; if(rows<1) rows=1;
    if(ls_slide_view(&slide,a,2,&start,count,rows,&pick)) selected_serial=view[order[pick]].serial;
    for(int o=start;o<count && o<start+rows;o++) {
        const int i=order[o]; const ls_rid_drone_t *d=&view[i]; const sky_t *k=&sky[i];
        const int y=a.y+(o-start)*2; const bool mine=o==pick,old=now-d->last_us>10000000LL;
        char s[80],x[24],l[4]={' ',letter(d),' ',0};
        put(sf,a,a.x,y,l,TUI_ATTR(TUI_BLACK,hue(d)&7));
        if(mine) put(sf,a,a.x+3,y,">",WHITE);
        put(sf,a,a.x+4,y,d->uas_id[0]?d->uas_id:ls_tr("Awaiting ID"),mine?WHITE:old?LS_ATTR_DIM:INK(hue(d)));
        if(isfinite(k->m)) { measure(x,sizeof(x),k->m); snprintf(s,sizeof(s),"%s %s",x,ls_brg_point(k->deg)); } else snprintf(s,sizeof(s),"%d dBm",d->rssi);
        put_right(sf,a,y,s,mine?WHITE:LS_ATTR_DIM);
        static const char *const WAY[]={"","HOVERS","TURNS","COMES NEARER","LEAVES"};
        measure(x,sizeof(x),d->height_m);
        char v[16]; speed_text(v,sizeof(v),d->speed_mps);
        if(old) snprintf(s,sizeof(s),"%.0f s ago",(now-d->last_us)/1e6);
        else snprintf(s,sizeof(s),"%s up  %s  %s",x,v,placed || k->way<LAP_SKY_COMING?WAY[k->way]:"");
        if(a.w>=46) { char q[32]; snprintf(q,sizeof(q),isfinite(k->m)?"%s  %d dBm":"%s",ls_tr(radio_of(i)),d->rssi); put_right(sf,a,y+1,q,LS_ATTR_DIM); }
        put(sf,a,a.x+4,y+1,s,old?LS_ATTR_DIM:k->way==LAP_SKY_COMING && placed?INK(TUI_YELLOW|TUI_BRIGHT):INK(TUI_WHITE));
        if(ls_rid_fresh(d,1,now) && d->status==3) put_right(sf,a,y+1,"EMERGENCY",INK(TUI_RED|TUI_BRIGHT));
    }
}
static tui_rect inside(tui_rect r) { return tui_rect_make(r.x+1,r.y+1,r.w-2,r.h-2); }
static void sky_box(tui_surface *sf,tui_rect r,int i) {
    char s[64]; compass_text(s,sizeof(s));
    ls_panel_box(sf,r,"WHERE TO LOOK",TUI_CYAN);
    if((int)strlen(s)+20<r.w) put(sf,r,r.x+r.w-3-(int)strlen(s),r.y,s,compass?INK(TUI_GREEN):INK(TUI_YELLOW|TUI_BRIGHT));
    const tui_rect in=inside(r);
    if(!isfinite(sky[i].deg)) { ls_safe_line(sf,in,in.y+1,ls_tr("It has not sent where it is"),LS_ATTR_DIM); return; }
    look_figures(sf,tui_rect_make(in.x+1,in.y,in.w-2,4),i);
    if(in.h>7) horizon(sf,tui_rect_make(in.x,in.y+4,in.w,in.h-4));
}
static void plan_box(tui_surface *sf,tui_rect r,int i) {
    ls_panel_box(sf,r,placed?"FROM ABOVE":"AROUND ITS PILOT",TUI_GREEN);
    const char *up=ls_tr(compass?"AHEAD UP":"NORTH UP");
    if((int)strlen(up)+18<r.w) put(sf,r,r.x+r.w-3-(int)strlen(up),r.y,up,INK(TUI_GREEN));
    plan(sf,inside(r),i);
}
bool ls_rid_lent_page(void) { return !detail && !count && receiver()==LS_RID_RX_LENT; }
/* Three touch keys: how many and in what order, and the two radios that hear them. */
static void ears(tui_surface *sf,tui_rect a) {
    static const char *const BY[][2]={{"NEAREST FIRST","NEAREST"},{"LOUDEST FIRST","LOUDEST"},{"NEWEST FIRST","NEWEST"}};
    const ls_rid_rx_t bt=receiver(); int channel; const ls_rid_wifi_t wifi=ls_rid_wifi_state(&channel);
    char n[24],w[24]; snprintf(n,sizeof(n),ls_tr("%d HEARD"),count);
    snprintf(w,sizeof(w),ls_tr(wifi==LS_RID_WIFI_ON || wifi==LS_RID_WIFI_HOME?"CHANNEL %d":wifi==LS_RID_WIFI_OLD_C6?"C6 TOO OLD":
        wifi==LS_RID_WIFI_BUSY?"IN USE":wifi==LS_RID_WIFI_NONE?"NO RADIO":"OFF"),channel);
    const uint8_t good=INK(TUI_GREEN|TUI_BRIGHT),half_=INK(TUI_YELLOW|TUI_BRIGHT);
    const char *const text[3][2]={{n,ls_tr(BY[sort][a.w/3-3<13])},{"BLUETOOTH",receiver_name()},{"WI-FI",w}};
    const uint8_t ink[3]={count?CYAN:LS_ATTR_DIM,bt==LS_RID_RX_LISTENING?good:bt<=LS_RID_RX_UNAVAILABLE?LS_ATTR_DIM:half_,
        wifi==LS_RID_WIFI_ON?good:wifi==LS_RID_WIFI_OFF || wifi==LS_RID_WIFI_NONE?LS_ATTR_DIM:half_};
    ear_area=a;
    for(int i=0;i<3;i++) {
        const tui_rect c=tui_rect_make(a.x+1+i*a.w/3,a.y,a.w/3-1,2);
        for(int r=0;r<2;r++) {
            const tui_rect row=tui_rect_make(c.x,c.y+r,c.w,1);
            const uint8_t face=TUI_ATTR(TUI_BLACK,(i ? i==1 ? TUI_CYAN : TUI_GREEN : TUI_YELLOW) | TUI_BRIGHT);
            tui_fill(sf,row,' ',r ? ink[i] : face);
            put(sf,c,c.x+1,c.y+r,text[i][r],r ? ink[i] : face);
        }
    }
}
static void draw_body(tui_surface *sf,tui_rect a,int64_t now) {
    ear_area=tui_rect_make(0,0,0,0);
    if(detail) { show_detail(sf,a,now); return; }
    char s[96];
    sky_area=tui_rect_make(0,0,0,0);
    ears(sf,tui_rect_make(a.x,a.y,a.w,2));
    a.y+=2; a.h-=2;
    if(!count) {
        int channel; const ls_rid_wifi_t wifi=ls_rid_wifi_state(&channel);
        const bool on=receiver()==LS_RID_RX_LISTENING || wifi==LS_RID_WIFI_ON || wifi==LS_RID_WIFI_HOME;
        static int64_t since; if(!on || !since) since=now;
        list_area=a;
        if(receiver()==LS_RID_RX_LENT) {
            a.h=LS_RID_LENT_ROWS-1; list_area=tui_rect_make(0,0,0,0);    /* nothing to tap */
            ls_panel_box(sf,a,"REMOTE ID",TUI_YELLOW);
            const tui_rect in=inside(a);
            char t[28]; const int sec=ls_rid_lent_text(s,sizeof(s));
            snprintf(t,sizeof(t),"for %d:%02d",sec/60,sec%60);
            put(sf,in,in.x+1,in.y,receiver_name(),INK(TUI_YELLOW|TUI_BRIGHT)); put_right(sf,in,in.y,t,WHITE);
            put(sf,in,in.x+1,in.y+1,s,WHITE);
            put(sf,in,in.x+1,in.y+3,ls_tr("Listens again when it is done."),LS_ATTR_DIM);
            return;
        }
        ls_panel_box(sf,a,"REMOTE ID",TUI_CYAN);
        if(!on) {
            line(sf,a,3,receiver_name(),WHITE);
            /* a tap here starts it (touch below), as R does */
            if(receiver()!=LS_RID_RX_UNAVAILABLE) line(sf,a,5,"Tap here to receive",INK(TUI_YELLOW|TUI_BRIGHT));
            return;
        }
        /* An empty sky, over the way the board points: only drones that say who they are can stand in it. */
        const tui_rect in=inside(a); const int sec=(int)((now-since)/1000000);
        snprintf(s,sizeof(s),ls_tr("Nothing heard for %d:%02d"),sec/60,sec%60);
        put(sf,in,in.x+1,in.y,s,WHITE);
        if(wifi==LS_RID_WIFI_HOME && channel!=6) snprintf(s,sizeof(s),ls_tr("Wi-Fi stays on %d, your network's. Drones call on 6."),channel);
        else snprintf(s,sizeof(s),"%s",ls_tr(wifi==LS_RID_WIFI_ON?"The board joins no network while it hears Wi-Fi.":
            wifi==LS_RID_WIFI_OLD_C6?"Wi-Fi needs new C6 firmware: SYSTEM > UPDATE > C6.":"Hears drones that say who they are."));
        ls_safe_line(sf,tui_rect_make(in.x+1,in.y,in.w-1,in.h),in.y+1,s,LS_ATTR_DIM);
        compass_text(s,sizeof(s)); put_right(sf,in,in.y+2,s,compass?INK(TUI_GREEN):INK(TUI_YELLOW|TUI_BRIGHT));
        if(in.h>8) horizon(sf,tui_rect_make(in.x,in.y+3,in.w,in.h-3));
        return;
    }
    const int i=order[pick]; const bool wide=ls_tui_is_wide();
    tui_rect left=a,right=a;
    if(wide) { left.w=a.w*11/20; right.x+=left.w; right.w-=left.w; }
    if(ls_tui_is_square()) {
        sky_area=tui_rect_make(a.x,a.y,a.w,a.h*3/5);
        if(plan_shown || !placed) plan_box(sf,sky_area,i); else sky_box(sf,sky_area,i);
        const int used=course(sf,tui_rect_make(a.x+1,a.y+sky_area.h,a.w-2,2),i);
        const int y=a.y+sky_area.h+used;
        list(sf,tui_rect_make(a.x+1,y,a.w-2,a.y+a.h-y),now);
        return;
    }
    if(wide) {
        const int ch=6,ph_=right.h*11/20;
        if(placed) sky_box(sf,tui_rect_make(left.x,left.y,left.w,left.h-ch),i); else plan_box(sf,tui_rect_make(left.x,left.y,left.w,left.h-ch),i);
        const tui_rect c=tui_rect_make(left.x,left.y+left.h-ch,left.w,ch);
        ls_panel_box(sf,c,"ITS COURSE",TUI_YELLOW); course(sf,tui_rect_make(c.x+2,c.y+1,c.w-4,4),i);
        if(placed) plan_box(sf,tui_rect_make(right.x,right.y,right.w,ph_),i);
        const int y=right.y+(placed?ph_:0);
        list(sf,tui_rect_make(right.x+1,y,right.w-2,right.y+right.h-y),now);
        return;
    }
    const int want=count*2<10?count*2:10,room=a.h-6-want,sh=placed?room*11/20:0;
    if(placed) sky_box(sf,tui_rect_make(a.x,a.y,a.w,sh),i);
    plan_box(sf,tui_rect_make(a.x,a.y+sh,a.w,room-sh),i);
    const tui_rect c=tui_rect_make(a.x,a.y+room,a.w,6);
    ls_panel_box(sf,c,"ITS COURSE",TUI_YELLOW); course(sf,tui_rect_make(c.x+2,c.y+1,c.w-4,4),i);
    list(sf,tui_rect_make(a.x+1,a.y+room+6,a.w-2,want),now);
}
static void open_detail(void) {
    if(!count) return;
    selected=view[order[pick]]; selected_serial=selected.serial; detail=true;
}
bool ls_rid_key(ls_tk_t k,char ch) {
    if(ls_opt_key(&CTX,ch)) return true;
    if(k==LS_TK_ESC || ch=='b' || ch=='B') {
        if(detail) {detail=false;return true;}
        if(k==LS_TK_ESC) return false;
        ls_tui_screen_show(0);return true;
    }
    if(ch=='r' || ch=='R') {receive_start(NULL);return true;}
    if(ch=='s' || ch=='S') {sort=(sort+1)%3;return true;}
    if(ch=='n' || ch=='N') {ls_rid_wifi_want(!ls_rid_wifi_wanted());return true;}
    if(k==LS_TK_ENTER || ch=='d' || ch=='D') {open_detail();return true;}
    if(!detail && (k==LS_TK_UP || k==LS_TK_DOWN || ch=='[' || ch==']') && count) {
        pick=(pick+count+(k==LS_TK_UP || ch=='['?-1:1))%count; selected_serial=view[order[pick]].serial;return true;
    }
    return false;
}
bool ls_rid_touch_body(int x,int y) {
    if(detail) return false;
    if(tui_rect_contains(ear_area,x,y)) {
        const int k=(x-ear_area.x)*3/ear_area.w;
        if(k==2) ls_rid_wifi_want(!ls_rid_wifi_wanted()); else if(k==1) receive_start(NULL); else sort=(sort+1)%3;
        return true;
    }
    if(tui_rect_contains(sky_area,x,y)) { plan_shown=!plan_shown; return true; }
    if(ls_open_key_hit(x,y)) { open_detail(); return true; }
    if(ls_slide_pick_tap_is_lift(&slide)) return true;
    if(x<list_area.x || x>=list_area.x+list_area.w || y<list_area.y || y>=list_area.y+list_area.h) return false;
    /* Empty and not listening: the box says "Tap here to receive". */
    if(!count) { if(receiver()!=LS_RID_RX_LISTENING) receive_start(NULL); return true; }
    const int i=start+(y-list_area.y)/2;
    /* The picked one again opens all it says. */
    if(i<count) { if(i==pick) open_detail(); else { pick=i; selected_serial=view[order[pick]].serial; } }
    return true;
}
bool ls_rid_notice(ls_notice_t *out) {
    uint32_t g=ls_rid_generation(); if(g==notice_generation) return false;
    uint32_t added=g-notice_generation; notice_generation=g;
    if(!alert) return false;
    snprintf(out->title,sizeof(out->title),"DRONES");
    /* Ukrainian says the count after a colon, which needs no plural ending. */
    snprintf(out->body,sizeof(out->body),ls_tr("%lu new Remote ID source%s"),(unsigned long)added,
             ls_i18n_lang()!=LS_LANG_EN||added==1?"":"s");
    out->screen=ls_tui_screen_index_of(&ls_scr_drones); out->hue=TUI_CYAN; out->accent=TUI_CYAN; out->notify_visible=true;
    return true;
}
/* The DRONES screen (ls_drone_ui.c) carries Remote ID as one of its pages. */
void ls_rid_leave(void) {detail=false; ls_rid_wifi_want(false); if(rx_requested) receive_stop(NULL);}
