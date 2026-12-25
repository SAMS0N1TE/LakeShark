/* The cartography worker owns all station joins and projections. A producer
 * publishes one complete back buffer and waits for the next UI poll. No UI wait or heap work. */
#include "ls_wx_layer.h"
#include "apps/fm/aprs_store.h"
#include "apps/fm/same_store.h"
#include "apps/rec/rec_ism.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "ls_time.h"
#include <time.h>
#endif

atomic_uint wx_choice;
#if CONFIG_LS_DEV_CONSOLE
static atomic_uint work_max,worker_sum,worker_ticks;
static atomic_uint shown,stale,kept,excluded;
#endif
static atomic_bool synthetic;
/* The producer alone needs block and raster storage. Neither belongs
   in a published view. Link before reserving working space on handhelds. */
typedef struct {
    wx_view view[2];
    uat_weather_block_t cache[UAT_WX_BLOCK_SLOTS];
    uint8_t pixel[WX_HEIGHT][WX_WIDTH/2];
} wx_buffers;
#if CONFIG_LS_APP_MODULES
#include "esp_heap_caps.h"
static _Atomic(wx_buffers *) pool;
static wx_buffers *work;
#else
static EXT_RAM_BSS_ATTR wx_buffers storage;
#define pool (&storage)
#define work (&storage)
#endif
#define views (pool->view)
static uat_weather_block_t *blocks;
_Static_assert(sizeof(wx_buffers)<=26*1024,"weather workspace exceeded");
static int front;
static bool pending;
static wx_camera request;
static atomic_flag exchange=ATOMIC_FLAG_INIT;
static EXT_RAM_BSS_ATTR wx_site beams[10],home[2];
static EXT_RAM_BSS_ATTR wx_home pins[2];
static EXT_RAM_BSS_ATTR rec_ism_msg_t recent[2];
static bool dirty[2];
static EXT_RAM_BSS_ATTR wx_reference refs[8];
static atomic_flag radio=ATOMIC_FLAG_INIT;

static int nblocks;
static uint32_t generation;
static const double rad=.017453292519943295;

static double latitude(double y) { return atan(sinh((.5-y)*6.283185307179586))/rad; }
static double merc(double lat) { return .5-asinh(tan(lat*rad))/6.283185307179586; }
static int column(wx_camera c,double lon)
{
    double d=.5+lon/360-c.x;
    return lround(c.w*.5+(d>.5?d-1:d<-.5?d+1:d)/c.sx);
}
static int row(wx_camera c,double lat)
{
    return lround(c.h*.5+(merc(lat)-c.y)/c.sy);
}

const wx_view *wx_front(const wx_camera *camera)
{
    if(!atomic_flag_test_and_set(&exchange)) {
        request=*camera;
        if(pending) { front^=1; pending=false; }
        atomic_flag_clear(&exchange);
    }
#if CONFIG_LS_APP_MODULES
    if(!pool)return NULL;
#endif
    const wx_view *v=views+front;
    int64_t now=esp_timer_get_time();
    if(v->mode!=wx_choice || v->replay!=synthetic || v->expires<=now ||
       memcmp(&v->camera,camera,sizeof *camera))return NULL;
#if CONFIG_LS_DEV_CONSOLE
    if(v->blocks) {
        shown++;
        if(v->oldest>1200 || (!v->replay && v->oldest+(now-v->now)/1000000>1200))stale++;
    }
#endif
    return v;
}

void wx_offer(const ls_obs_point *p)
{
    int64_t now=esp_timer_get_time();
    uint32_t elapsed=(uint32_t)(now/1000)-p->received_ms;
    if(elapsed>600000) return;
    int k=0;
    for(int i=0;i<10;i++) {
        if(beams[i].site==p->sample.reporter) { k=i;break; }
        if(beams[i].received<beams[k].received) k=i;
    }
    wx_beam(beams+k,&p->sample,now-1000LL*elapsed);
}

static void receive(const rec_ism_msg_t *m,void *unused)
{
    (void)unused;
    if(m->m.proto<LR433_P_ACURITE_TOWER || m->m.proto>LR433_P_FINEOFFSET_WH24 ||
       !m->m.id[0] || !m->m.model[0] || atomic_flag_test_and_set(&radio)) return;
    int i=m->hz>800000000;
    if(!pins[i].assigned || (pins[i].channel==m->m.channel &&
       !strncmp(pins[i].id,m->m.id,sizeof pins[i].id) &&
       !strncmp(pins[i].model,m->m.model,sizeof pins[i].model))) {
        recent[i]=*m; dirty[i]=true;
    }
    atomic_flag_clear(&radio);
}

/* RAM-only association. A radio ID never provides a location on its own. */
void wx_pair(int band,char detail[40],bool toggle)
{
    snprintf(detail,40,"Waiting for device");
    if(atomic_flag_test_and_set(&radio))return;
    lr433_msg_t m=recent[band].m;
    wx_camera c={0};
#if CONFIG_LS_APP_MODULES
    if(pool)
#endif
        c=views[front].camera;
    static EXT_RAM_BSS_ATTR lr433_msg_t displayed[2];
    if(toggle && m.id[0] && m.channel==displayed[band].channel &&
       !strncmp(m.model,displayed[band].model,sizeof m.model) &&
       !strncmp(m.id,displayed[band].id,sizeof m.id)) {
        if(pins[band].assigned) {
            pins[band]=(wx_home){0};
            home[band]=(wx_site){0};
        } else if(c.w && !synthetic && wx_choice) {
            wx_home *p=pins+band;
            p->assigned=true; p->lat=latitude(c.y);p->lon=(c.x-.5)*360;
            p->channel=m.channel;
            memcpy(p->model,m.model,sizeof p->model);
            memcpy(p->id,m.id,sizeof p->id);
        }
    }
    displayed[band]=m;
    bool set=pins[band].assigned;
    atomic_flag_clear(&radio);
    if(m.id[0] && !(set || (c.w && !synthetic && wx_choice)))
        snprintf(detail,40,"Open live weather first");
    else if(m.id[0])snprintf(detail,40,"%s %.10s %.15s ch%d",set?"Unpin":"Pin",m.model,m.id,m.channel);
}

void wx_approve(const wx_site *s,char detail[40],bool toggle)
{
    strcpy(detail,"Select a live APRS site");
    if(!s || s->source!=WX_APRS || !s->name[0] || atomic_flag_test_and_set(&radio))return;
    int match=-1,empty=-1;
    for(int i=0;i<8;i++) {
        if(wx_matches(refs+i,s))match=i;
        if(!refs[i].call[0])empty=i;
    }
    if(toggle) {
        if(match>=0) refs[match]=(wx_reference){0};
        else if(empty>=0) {
            refs[empty]=(wx_reference){.lat=s->lat,.lon=s->lon};
            memcpy(refs[empty].call,s->name,sizeof s->name);
        }
    }
    atomic_flag_clear(&radio);
    if(empty<0 && match<0)strcpy(detail,"Eight sites assigned");
    else snprintf(detail,40,"%s %s for session",match>=0?"Remove":"Trust",s->name);
}

static void add(wx_view *v,const wx_site *s)
{
    if(!s->flags || v->count>=WX_SITES || v->now<s->received ||
       v->now-s->received>WX_TTL*1000000LL) return;
    int i=v->count++;
    v->site[i]=*s;
    int x=column(v->camera,s->lon),y=row(v->camera,s->lat);
    v->x[i]=x< -32000?-32000:x>32000?32000:x;
    v->y[i]=y< -32000?-32000:y>32000?32000:y;
    char *label=v->reading[i];
    if(v->mode==WX_PRESS) {
        if(s->msl && (s->flags&WX_P))wx_barometer(label,16,s->pa,v->camera.imperial);
    } else if(s->flags&WX_T) {
        wx_reading(label,14,wx_degrees(s->temp,v->camera.imperial));
        strcat(label,v->camera.imperial?" F":" C");
    } else if(s->flags&WX_H)snprintf(label,16,"%d%% RH",s->rh/100);
    else if(s->flags&WX_P) {
        wx_barometer(label,10,s->pa,v->camera.imperial);
        strcat(label,v->camera.imperial?" inHg":" hPa");
    }
    int64_t limit=s->received+WX_TTL*1000000LL;
    if(!v->replay && limit<v->expires)v->expires=limit;
}

static void alert(wx_view *v,const same_alert_t *msg)
{
    for(int k=0;k<msg->location_count && v->alerts<WX_ALERTS;k++) {
        wx_alert a;
        if(!wx_same(&a,msg,k,v->utc)) continue;
        int i=0;
        for(;i<v->alerts;i++) {
            wx_alert *old=v->alert+i;
            if(old->code==a.code && !strcmp(old->event,a.event)) {
                if(a.expires>old->expires) *old=a;
                break;
            }
        }
        if(i==v->alerts) v->alert[v->alerts++]=a;
        int64_t limit=v->now+(a.expires-v->utc)*1000000LL;
        if(!v->replay && limit<v->expires) v->expires=limit;
    }
}

static void live(wx_view *v)
{
#ifdef ESP_PLATFORM
    if(ls_time_is_synced())v->utc=time(NULL);
#endif
    if(v->mode==WX_WARN) {
        same_alert_t msg;
        for(int i=0;i<SAME_HISTORY && same_store_get(i,&msg);i++)alert(v,&msg);
    } else if(v->mode==WX_RADAR || v->mode==WX_RANGE) {
        int n=uat_weather_snapshot(&generation,blocks);
        if(n>=0) nblocks=n;
        else if(n==-2) nblocks=0; /* Racing update, retry next tick. */
    } else {
        for(int i=0;i<10;i++) add(v,beams+i);
        if(!atomic_flag_test_and_set(&radio)) {
            for(int i=0;i<2;i++) {
                if(dirty[i]) {
                    wx_sensor(home+i,pins+i,&recent[i].m,recent[i].hz,v->now);
                    dirty[i]=false;
                }
            }
            wx_site a=home[0],b=home[1];
            atomic_flag_clear(&radio);
            add(v,&a); add(v,&b);
        }
        /* Read one copy at a time. A concurrent APRS update can shift
           indices between reads. Never count the same call twice. */
        aprs_packet_t packet;
        for(int i=0;i<APRS_STATIONS && v->count<WX_SITES;i++) {
            wx_site s;
            if(!aprs_store_get(i,v->now,&packet)) break;
            if(!wx_aprs(&s,&packet,v->now))continue;
            int j=0;
            while(j<v->count && (v->site[j].source!=WX_APRS || strcmp(v->site[j].name,s.name)))j++;
            if(j!=v->count)continue;
            if(!atomic_flag_test_and_set(&radio)) {
                for(int k=0;k<8;k++) if(wx_matches(refs+k,&s))s.trusted=true;
                atomic_flag_clear(&radio);
            }
            add(v,&s);
        }
    }
}

#if !defined(ESP_PLATFORM) || CONFIG_LS_DEV_CONSOLE
static void fixture(wx_view *v)
{
    static const struct { char name[8]; int32_t lat,lon,temp,rh,pa; } sites[]={
#include "../../../../bench/nyc_sites.inc"
    };
    static const uint8_t product[][81]={
#include "../../../../bench/nyc_radar.inc"
    };
    v->utc=1797534600;
    v->now=900000000;
    if(v->mode==WX_WARN) {
        same_alert_t msg;
        if(same_parse("ZCZC-WXR-SVR-036061+0030-3511900-KOKX/NWS-",&msg)) {
            alert(v,&msg);
            msg.ended=true;
            alert(v,&msg);
        }
    } else if(v->mode==WX_RADAR || v->mode==WX_RANGE) {
        generation=0;nblocks=0;
        for(unsigned i=0;i<sizeof(product)/sizeof(*product);i++) {
            const uint8_t *p=product[i];
            if(uat_weather_fixture(p+1,p[0],v->now-60000000,blocks+nblocks))nblocks++;
        }
    } else for(int i=0;i<13;i++) {
        double lat=sites[i].lat/1e7,lon=sites[i].lon/1e7;
        int64_t now=v->now-(75+i*12)*1000000LL;
        wx_site s={0};
        if(i<5) {
            lap_observation_t p={.source=LAP_OBS_BEAM,.flags=LAP_OBS_LOCATED|LAP_OBS_UNVERIFIED,
                .reporter=i+1,.seq=1,.lat_e7=sites[i].lat,.lon_e7=sites[i].lon};
            for(int j=0;j<3;j++) {
                p.metric=LAP_OBS_TEMP+j;
                p.value=j==0?sites[i].temp:j==1?sites[i].rh:sites[i].pa;
                wx_beam(&s,&p,now);
            }
            snprintf(s.name,sizeof s.name,"BEAM%02d",i+1);
        } else if(i<11) {
            aprs_packet_t a={.weather=true,.position=true,.lat=lat,.lon=lon,.heard_us=now,.position_us=now,
                .temperature_valid=true,.temperature_f=lroundf(32+sites[i].temp*.018f),
                .pressure_valid=true,.pressure_tenths_hpa=sites[i].pa/10,
                .humidity_valid=true,.humidity=sites[i].rh/100,.wind_valid=true,.wind_mph=11};
            snprintf(a.call,sizeof a.call,"NYWX%02d",i-4);
            wx_aprs(&s,&a,v->now);
            s.trusted=true; /* Owner-listed synthetic sites only. */
        } else {
            wx_home pin={.lat=lat,.lon=lon,.assigned=true,.id="NY",.model="Home",.channel=1};
            lr433_msg_t r={.id="NY",.channel=1,.model="Home",.temp_c=sites[i].temp*.01f,
                .humidity=sites[i].rh*.01f,.wind_ms=NAN,.rain_mm=NAN,
                .proto=i==11?LR433_P_LACROSSE_TX141:LR433_P_FINEOFFSET_WH24};
            wx_sensor(&s,&pin,&r,i==11?433920000:915000000,now);
        }
        add(v,&s);
    }
}
#endif

void wx_replay(int id)
{
#if !defined(ESP_PLATFORM) || CONFIG_LS_DEV_CONSOLE
    if(id>=0 && id<WX_MODES) {
        synthetic=id!=0;
        wx_choice=id;
    }
#else
    (void)id;
#endif
}

/* A single mode owns the plane. Fields reuse the five lightest radar
   codes. Even columns live in the low nibble. */
static inline unsigned wx_pixel(int x,int y)
{
    return (work->pixel[y][x>>1]>>((x&1)*4))&15;
}
static inline void wx_plot(int x,int y,unsigned value)
{
    uint8_t *p=&work->pixel[y][x>>1];
    unsigned shift=(x&1)*4;
    *p=(*p & ~(15u<<shift)) | (value<<shift);
}
// Project each block once. Coarser products go down first, including
// explicit clears. Unreceived stripes between valid rows stay unknown.
static void radar(wx_view *v)
{
    wx_camera c=v->camera;
    int top=c.h,bottom=0,left=c.w,right=0;
    v->nearest=-1;
    for(int product=64;product>=63;product--) for(int scale=2;scale>=0;scale--) {
        for(int i=0;i<nblocks;i++) {
            const uat_weather_block_t *b=blocks+i;
            if(b->product!=product || b->scale!=scale)continue;
            int age=wx_radar_age(b,v->utc,v->now);
            if(age<0) { v->rejected++;continue; }
            int x0=column(c,b->west),x1=x0+lround(b->width/(360*c.sx));
            int y0=row(c,b->north),y1=row(c,b->north-b->height);
            if(x1<=0 || x0>=c.w || y1<=0 || y0>=c.h || x0==x1 || y0==y1)continue;
            v->blocks++;
            if(age>v->oldest)v->oldest=age;
            if(!v->replay) {
                int64_t end=b->received_us+UAT_RADAR_MAX_AGE_US;
                int64_t issue=v->now+(1200-age)*1000000LL;
                if(end<v->expires)v->expires=end;
                if(issue<v->expires)v->expires=issue;
            }
            if(x0<left)left=x0<0?0:x0;
            if(x1>right)right=x1>c.w?c.w:x1;
            if(y0<top)top=y0<0?0:y0;
            if(y1>bottom)bottom=y1>c.h?c.h:y1;
            for(int y=y0<0?0:y0;y<y1 && y<c.h;y++) {
                int by=(y-y0)*4/(y1-y0);
                for(int x=x0<0?0:x0;x<x1 && x<c.w;x++)
                    wx_plot(x,y,WX_CLEAR+b->pixels[by*32+(x-x0)*32/(x1-x0)]);
            }
        }
    }
    for(int y=top;y<bottom;y++) for(int x=left;x<right;x++)
        if(!wx_pixel(x,y))wx_plot(x,y,WX_GAP);
    if(v->mode!=WX_RANGE || !v->blocks)return;
    /* Rings and the nearest echo count miles or kilometres. */
    float scale=(c.imperial?24901:40075)*cos(latitude(c.y)*rad),sx=scale*c.sx,sy=scale*c.sy;
    float nearest=1e20f;
    for(int y=0;y<c.h;y++) for(int x=0;x<c.w;x++) {
        float dx=(x-c.w*.5f)*sx,dy=(y-c.h*.5f)*sy,d2=dx*dx+dy*dy;
        int p=wx_pixel(x,y);
        if(p>=WX_CLEAR+2 && p<WX_GAP && d2<nearest)nearest=d2;
        float r=sqrtf(d2),tol=sy*.42f;
        if((fabsf(r-5)<tol || fabsf(r-10)<tol || fabsf(r-20)<tol) &&
           p!=WX_GAP && (p<=WX_CLEAR || (x+y)%2))wx_plot(x,y,WX_RING);
    }
    if(nearest<1e20f)v->nearest=nearest<=25?5:nearest<=100?10:nearest<=400?20:0;
}

/* Only non-empty samples cross the UI boundary. Keep a weighted sample
   in screen order when a close zoom fills the viewport. The reader gets
   at most WX_MARKS glass writes, regardless of the size of the grid. */
static void stipple(wx_view *v)
{
    wx_mark *list=v->ink;
    int width=v->camera.w,height=v->camera.h;
    int total=0,weight=0;
    for(int y=0;y<height;y++)for(int x=0;x<width;x++) {
        int k=wx_pixel(x,y);
        if(!k || (k==WX_CLEAR && ((x+y)&7))) continue;
        weight+=k==WX_CLEAR?1:k==WX_GAP?2:4;
        if(total<WX_MARKS)list[total]=(wx_mark){x,y,k};
        total++;
    }
    if(total<=WX_MARKS) { v->marks=total;return; }
    /* Echoes and rings weigh twice a gap and four times a clear bin:
       what was measured must stand out, and gaps must stay in sight. */
    int phase=0;
    for(int y=0;y<height;y++)for(int x=0;x<width;x++) {
        int k=wx_pixel(x,y);
        if(!k || (k==WX_CLEAR && ((x+y)&7))) continue;
        int step=WX_MARKS*(k==WX_CLEAR?1:k==WX_GAP?2:4);
        phase+=step>weight?weight:step;
        if(phase>=weight) {
            phase-=weight;
            list[v->marks++]=(wx_mark){x,y,k};
        }
    }
}

static void field(wx_view *v)
{
    wx_camera c=v->camera;
    int l=c.w,r=0,t=c.h,b=0;
    bool pressure=v->mode==WX_PRESS,found=false;
    for(int i=0;i<v->count;i++) {
        if(!v->site[i].trusted || (pressure && !v->site[i].msl))continue;
        if(v->x[i]<l)l=v->x[i];
        if(v->x[i]>r)r=v->x[i];
        if(v->y[i]<t)t=v->y[i];
        if(v->y[i]>b)b=v->y[i];
        int reading=pressure?v->site[i].pa:v->site[i].temp;
        if(!pressure && !(v->site[i].flags&WX_T))continue;
        if(!found || reading<v->low)v->low=reading;
        if(!found || reading>v->high)v->high=reading;
        found=true;
    }
    /* The colours span what the stations read. A small spread keeps
       a scale of one degree or 1 hPa, so noise does not fill it. */
    if(v->high-v->low<100) {
        v->low=(v->low+v->high)/2-50;
        v->high=v->low+100;
    }
    if(l<0)l=0;
    if(r>=c.w)r=c.w-1;
    if(t<0)t=0;
    if(b>=c.h)b=c.h-1;
    v->estimated=wx_estimate_at(v->site,v->count,v->now,latitude(c.y),
                                (c.x-.5)*360,pressure,&v->estimate);
    if(l>r || t>b)return;
    /* Sample at most 192 sites on a staggered lattice. The centre above
       and every displayed dot independently pass the triangle test. */
    int dx=1,dy=1;
    while(((r-l)/dx+1)*((b-t)/dy+1)>192) {
        if(dx<2*dy)dx++;
        else dy++;
    }
    for(int y=t;y<=b;y+=dy) {
        double lat=latitude(c.y+(y+.5-c.h*.5)*c.sy);
        for(int x=l+(((y-t)/dy)&1)*(dx/2);x<=r;x+=dx) {
            wx_estimate e;
            double lon=(c.x-.5+(x+.5-c.w*.5)*c.sx)*360;
            if(!wx_estimate_at(v->site,v->count,v->now,lat,lon,pressure,&e))continue;
            int level=(e.value-v->low)*5/(v->high-v->low);
            wx_plot(x,y,WX_FIELD+(level<0?0:level>4?4:level));
        }
    }
}

static void county(wx_view *v)
{
    /* Synthetic NYC illustration only. Never attribute a training outline
       to a received alert. Without an installed polygon the code is shown. */
#if !defined(ESP_PLATFORM) || CONFIG_LS_DEV_CONSOLE
    if(!v->replay || !v->alerts || v->alert[0].code!=36061)return;
    static const float shore[][2]={{40.700,-74.016},{40.753,-74.01},{40.88,-73.933},
        {40.872,-73.911},{40.807,-73.934},{40.779,-73.943},{40.738,-73.973},{40.709,-73.974}};
    wx_camera c=v->camera;
    for(int y=0;y<c.h;y++) {
        double lat=latitude(c.y+(y+.5-c.h*.5)*c.sy);
        int left=c.w,right=0;
        for(int i=0,j=7;i<8;j=i++) {
            const float *a=shore[i],*b=shore[j];
            if((a[0]>lat)==(b[0]>lat))continue;
            int x=column(c,a[1]+(lat-a[0])*(b[1]-a[1])/(b[0]-a[0]));
            if(x<left)left=x;
            if(x>right)right=x;
        }
        for(int x=left<0?0:left;x<right && x<c.w;x++)wx_plot(x,y,WX_AREA);
    }
#else
    (void)v;
#endif
}

#if CONFIG_LS_DEV_CONSOLE
static void account(int64_t start)
{
    static int64_t since;
    if(start-since>=1000000) { since=start;worker_sum=0; }
    unsigned sum=(worker_sum+=(unsigned)(esp_timer_get_time()-start));
    if(sum>work_max)work_max=sum;
    worker_ticks++;
}
#endif
void wx_cost(void)
{
#if CONFIG_LS_DEV_CONSOLE
    printf("weather ticks=%u peak=%u us/s shown=%u blocks=%u rejected=%u stale=%u\n",
           worker_ticks,work_max,shown,kept,excluded,stale);
#endif
}

void wx_tick(void)
{
    static bool subscribed;
    static int64_t refresh;
    static unsigned last;
    static bool simulated;
    if(!subscribed)subscribed=rec_ism_subscribe(receive,NULL);
    unsigned mode=wx_choice;
    if(!mode) { last=0; return; }
    int64_t start=esp_timer_get_time();
#if CONFIG_LS_APP_MODULES
    if(!pool) {
        if(start<refresh)return;
        work=heap_caps_calloc(1,sizeof(wx_buffers),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!work) { refresh=start+1000000;return; }
        pool=work;
    }
#endif
    if(atomic_flag_test_and_set(&exchange))return;
    /* An unconsumed back buffer is immutable until the next paint. */
    if(pending) { atomic_flag_clear(&exchange);return; }
    wx_view *v=&work->view[front^1];
    wx_camera c=request;
    atomic_flag_clear(&exchange);
    bool replay=synthetic;
    static wx_camera prior;
    if(!c.w || !c.h || c.w>WX_WIDTH || c.h>WX_HEIGHT || !(c.sx>0 && c.sy>0))return;
    if(last==mode && simulated==replay && !memcmp(&prior,&c,sizeof c) && start<refresh) {
#if CONFIG_LS_DEV_CONSOLE
        account(start);
#endif
        return;
    }
    memset(v,0,sizeof *v);
    if(mode!=WX_POINTS)memset(work->pixel,0,sizeof work->pixel);
    blocks=work->cache;
    v->camera=c;
    v->mode=mode;v->now=start;v->expires=INT64_MAX;v->replay=replay;
#if !defined(ESP_PLATFORM) || CONFIG_LS_DEV_CONSOLE
    if(replay) fixture(v);
    else
#endif
        live(v);
    if(mode==WX_PRESS || mode==WX_TEMP) field(v);
    if(mode==WX_RADAR || mode==WX_RANGE) radar(v);
    if(mode==WX_WARN) county(v);
    if(mode!=WX_POINTS)stipple(v);
#if CONFIG_LS_DEV_CONSOLE
    kept=v->blocks; excluded=v->rejected;
#endif
    refresh=replay?INT64_MAX:start+1000000;
    if(v->expires<refresh)refresh=v->expires;
    if(!atomic_flag_test_and_set(&exchange)) {
        pending=true;
        last=mode;simulated=replay;prior=c;
        atomic_flag_clear(&exchange);
    } else last=0;
#if CONFIG_LS_DEV_CONSOLE
    account(start);
#endif
}
