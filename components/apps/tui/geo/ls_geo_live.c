#include "ls_geo_live.h"
#include "esp_timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "ls_gps.h"
#include "ls_sdcard.h"
#include "ls_time.h"
#include <time.h>
#else
#define EXT_RAM_BSS_ATTR
#endif

/* The hot cache retains hourly leaves. Parent coordinates are derived from
 * the same leaf, never added back to their children. Site is a local alias. */
enum { LEAVES=448, QUEUE=64 };
typedef struct {
    uint32_t x,y,series,site,last,n;
    int32_t sum;
    int16_t peak;
} leaf;
static EXT_RAM_BSS_ATTR leaf leaves[LEAVES];
static EXT_RAM_BSS_ATTR geo_sample q[QUEUE];
static EXT_RAM_BSS_ATTR heat_view front,work;
static EXT_RAM_BSS_ATTR float weight[HEAT_BINS],weighted[HEAT_BINS];
static atomic_flag inbox=ATOMIC_FLAG_INIT,publication=ATOMIC_FLAG_INIT;
static atomic_uint dropped,revision,scene_request;
static unsigned head,tail,pending[GEO_COUNT],size,replace,scene;
static bool dirty;
atomic_uint heat_choice;
const uint32_t heat_span[4]={3600,86400,604800,2592000};

unsigned heat_mode(int k,int period,int z)
{
    return k | period<<8 | (z>=14?15:z>=11?12:8)<<16;
}

void heat_feed(const geo_sample *p)
{
    unsigned k=GEO_KIND(p->series);
    if(!geo_valid(p) || atomic_flag_test_and_set(&inbox)) { dropped++; return; }
    if(head-tail<QUEUE && pending[k]<QUEUE/2) {
        q[head++%QUEUE]=*p;
        pending[k]++;
    } else dropped++;
    atomic_flag_clear(&inbox);
}

static void learn(leaf r)
{
    for(unsigned i=0;i<size;i++) {
        leaf *l=leaves+i;
        if(l->series!=r.series || l->site!=r.site || l->x!=r.x || l->y!=r.y ||
           l->last/3600!=r.last/3600) continue;
        int32_t sum;
        if(UINT32_MAX-l->n<r.n || __builtin_add_overflow(l->sum,r.sum,&sum)) { dropped++; return; }
        l->sum=sum;
        l->n+=r.n;
        if(r.peak>l->peak) l->peak=r.peak;
        if(r.last>l->last) l->last=r.last;
        dirty=true;
        return;
    }
    if(size==LEAVES) { leaves[replace++%LEAVES]=r; dropped++; }
    else leaves[size++]=r;
    dirty=true;
}

static void accept(geo_sample p,uint32_t now)
{
    int value=p.value;
#ifdef ESP_PLATFORM
    if(p.flags&(GEO_LISTENER|GEO_TARGET)) {
        static EXT_RAM_BSS_ATTR ls_gps_state_t fix;
        ls_gps_get(&fix);
        int64_t age=esp_timer_get_time()-fix.last_fix_us;
        if(!fix.fix || !fix.last_fix_us || age<0 || age>15000000 ||
           !(fabs(fix.lat_deg)<=85 && fabs(fix.lon_deg)<=180)) return;
        int32_t lat=(int32_t)(fix.lat_deg*1e7),lon=(int32_t)(fix.lon_deg*1e7);
        if(p.flags&GEO_TARGET) {
            static double base_lat,base_lon;
            static unsigned alias;
            double dx=remainder(fix.lon_deg-base_lon,360)*cos(fix.lat_deg*.01745329252);
            if(!alias || hypot(fix.lat_deg-base_lat,dx)*111195>1609) {
                base_lat=fix.lat_deg; base_lon=fix.lon_deg;
                alias++;
            }
            double y=(p.lat_e7/1e7-base_lat);
            double x=remainder(p.lon_e7/1e7-base_lon,360)*cos(base_lat*.01745329252);
            unsigned sector=(int)(atan2(x,y)*5.72957795+36.5)%36;
            value=(int)fmin(32000,hypot(x,y)*600);
            p.site=alias;
            p.series=(p.series&0xff00ffffu)|sector<<16;
        } else { p.lat_e7=lat; p.lon_e7=lon; }
    }
#endif
    uint64_t key=geo_key(p.lat_e7,p.lon_e7,15);
    learn((leaf){(key>>24)&0xffffff,key&0xffffff,p.series,p.site,now,1,value,value});
}

static void publish(unsigned choice,uint32_t now)
{
    unsigned k=choice&255,span=heat_span[(choice>>8)&3],z=(choice>>16)&255;
    unsigned band=choice>>24;
    work.count=0;
    work.choice=choice;
    work.drops=dropped;
    /* Newest samples take precedence when more bins exist than fit. */
    for(unsigned j=0;j<size;j++) {
        leaf *r=&leaves[(size-1+replace%LEAVES-j)%size];
        unsigned age=now-r->last;
        if(GEO_KIND(r->series)!=k || age>span) continue;
        if(band) {
            unsigned freq=r->series&65535;
            if(k==GEO_WIFI) {
                if(freq!=1+(band-1)*5) continue;
            } else if(band==1 ? (freq<4200 || freq>4500) :
                      band==2 ? (freq<8600 || freq>8800) : (freq<9020 || freq>9280)) continue;
        }
        uint32_t x=r->x>>(15-z),y=r->y>>(15-z);
        int i=0;
        while(i<work.count && (work.bin[i].x!=x || work.bin[i].y!=y)) i++;
        if(i==work.count) {
            if(i==HEAT_BINS) { work.drops++; continue; }
            work.bin[i]=(heat_bin){x,y,age,0,0,r->peak};
            weighted[i]=weight[i]=0;
            work.count++;
        }
        heat_bin *b=&work.bin[i];
        if(UINT32_MAX-b->n<r->n) continue;
        float w=exp2f(-(float)age/604800);
        weighted[i]+=w*r->sum;
        weight[i]+=w*r->n;
        b->n+=r->n;
        if(b->age>age) b->age=age;
        if(b->peak<r->peak) b->peak=r->peak;
    }
    for(int i=0;i<work.count;i++) work.bin[i].mean=lroundf(weighted[i]/weight[i]);
    if(atomic_flag_test_and_set(&publication)) { dirty=true; return; }
    work.revision=revision+1;
    memcpy(&front,&work,offsetof(heat_view,bin)+work.count*sizeof(heat_bin));
    revision=work.revision;
    atomic_flag_clear(&publication);
    dirty=false;
}

atomic_uint heat_have[GEO_COUNT][2];
static struct { _Atomic uint64_t want; uint64_t key; int n; geo_here at[4]; } here;

/* The readings within a square of about a mile of the asked place. */
static void here_step(void)
{
    static const struct { uint8_t kind; const char *name,*unit; } K[]={
        {GEO_WIFI,"WI-FI","dBm"},{GEO_BLE,"BLE","dBm"},{GEO_LORA,"LORA","dBm"},{GEO_MESH,"MESH","dBm"},
        {GEO_SUB,"SUB-GHZ","dBm"},{GEO_SURVEY,"SURVEY","dBm"},{GEO_DBFS,"NOISE","dBFS"}};
    uint64_t want=here.want;
    if(!want || (want==here.key && !dirty) || atomic_flag_test_and_set(&publication)) return;
    int x=(want>>24)&0xffffff,y=want&0xffffff;
    here.n=0;
    for(unsigned k=0;k<sizeof K/sizeof *K;k++) {
        int64_t sum=0;
        int peak=-32768;
        unsigned n=0;
        for(unsigned i=0;i<size;i++) {
            const leaf *l=leaves+i;
            if(GEO_KIND(l->series)!=K[k].kind || abs((int)l->x-x)>12 || abs((int)l->y-y)>12) continue;
            sum+=l->sum; n+=l->n;
            if(l->peak>peak) peak=l->peak;
        }
        if(!n) continue;
        geo_here h={K[k].name,K[k].unit,(int)(sum/(int64_t)n),peak,(int)n};
        int at=here.n<4?here.n++:h.n>here.at[3].n?3:-1;
        for(;at>0 && here.at[at-1].n<h.n;at--) here.at[at]=here.at[at-1];
        if(at>=0) here.at[at]=h;
    }
    here.key=want;
    atomic_flag_clear(&publication);
}

int heat_here(double lat,double lon,geo_here *out,int max)
{
    if(!(fabs(lat)<=85 && fabs(lon)<=180)) return 0;
    uint64_t key=geo_key((int32_t)(lat*1e7),(int32_t)(lon*1e7),15);
    here.want=key;
    if(here.key!=key || atomic_flag_test_and_set(&publication)) return 0;
    int n=here.key==key ? here.n<max?here.n:max : 0;
    memcpy(out,here.at,n*sizeof *out);
    atomic_flag_clear(&publication);
    return n;
}

static void count_step(void)
{
    static unsigned at,n[GEO_COUNT],squares[GEO_COUNT];
    for(int i=0;i<32 && at<size;i++,at++) {
        unsigned k=GEO_KIND(leaves[at].series);
        if(k<GEO_COUNT) { n[k]+=leaves[at].n; squares[k]++; }
    }
    if(at<size) return;
    for(int k=0;k<GEO_COUNT;k++) { heat_have[k][0]=n[k]; heat_have[k][1]=squares[k]; n[k]=squares[k]=0; }
    at=0;
}

bool heat_copy(heat_view *view)
{
    if(view->revision==revision || atomic_flag_test_and_set(&publication)) return false;
    memcpy(view,&front,offsetof(heat_view,bin)+front.count*sizeof(heat_bin));
    atomic_flag_clear(&publication);
    return true;
}

#if !defined(ESP_PLATFORM) || CONFIG_LS_DEV_CONSOLE
/* Offline route replay in world cells. Measurements are sparse on the
 * outer road. The north-east sector deliberately received no targets. */
#ifndef ESP_PLATFORM
/* Preserve the frozen pre-NYC host regression vectors. */
static void baseline(int id,uint32_t now)
{
    size=replace=0;
    dirty=true;
    uint64_t key=geo_key(409047486,-737566750,12);
    int cx=(key>>24)&0xffffff,cy=key&0xffffff;
    for(int road=0;road<5;road++) for(int i=-18;i<=18;i++) {
        int x=i,y=(int)round(3*sin(.31*i)+.32*i)-3;
        if(road==1) { x=(int)round(3*sin(i*.32))-4; y=i; }
        if(road==2) { y=(int)round(2*cos(.37*i)-.28*i)+5; }
        if(road==3) { x=6+(int)round(2*cos(.3*i)); y=i; }
        if(road==4) { x=i; y=(int)round(.23*i)-8; }
        int v=-420-(int)(30*hypot(x-4,y+4))+((i+18)%4)*12;
        int age=road<2 ? 300+abs(i)*240 : 86400*(road==4?6:road-1)+abs(i)*900;
        unsigned n=road==4?2:6;
        leaf r={(cx+x)*8+4,(cy+y)*8+4,GEO_SERIES(GEO_WIFI,0,6),1,now-age,n,v*(int)n,v+20};
        learn(r);
        if(road<3) {
            r.series=GEO_SERIES(GEO_LORA,0,9150);
            r.sum=(-810+(int)(220*cos(i*.3)))*n;
            r.peak=r.sum/(int)n+15;
            r.x+=8; r.y+=16;
            learn(r);
        }
    }
    for(int i=6;i<35;i++) {
        double a=i*.1745329252;
        int d=8+(int)round(2*cos(i*.5));
        for(int radius=d-3;radius<=d;radius++) {
            int x=lround(sin(a)*radius),y=lround(-cos(a)*radius);
            learn((leaf){(cx+x)*8+4,(cy+y)*8+4,GEO_SERIES(GEO_AIR,i,1090),1,
                         now-600-i*120,5,radius*6,radius+2});
        }
    }
    (void)id;
}
#endif
static void preload(int id,uint32_t now)
{
    size=replace=0;
    dirty=true;
#ifndef ESP_PLATFORM
    if(!getenv("LSSIM_NYC")) { baseline(id,now); return; }
#endif
    uint64_t key=geo_key(407549000,-739840000,12);
    if(id!=3) {
        /* Fixed replay ranges are checked by the generator. Keep the
           raw sums and exact seconds, including for multi-visit bins. */
        static const struct __attribute__((packed)) {
            uint16_t x,y;
            unsigned k:2, last:31, n:7;
            signed sum:18, peak:12;
        } route[] = {
#include "../../../../bench/nyc_drive.inc"
        };
        for(unsigned i=0;i<sizeof route/sizeof *route;i++) {
            int k=route[i].k;
            if(k!=(id==4?GEO_LORA:id==5?GEO_BLE:GEO_WIFI)) continue;
            learn((leaf){route[i].x*8+4,route[i].y*8+4,GEO_SERIES(k,0,k==GEO_WIFI?6:k==GEO_BLE?0:9150),1,
                         route[i].last,route[i].n,route[i].sum,route[i].peak});
        }
        return;
    }
    int cx=(key>>24)&0xffffff,cy=key&0xffffff;
    for(int i=6;i<35;i++) {
        double a=i*.1745329252;
        int d=8+(int)round(2*cos(i*.5));
        for(int radius=d-3;radius<=d;radius++) {
            int x=lround(sin(a)*radius),y=lround(-cos(a)*radius);
            learn((leaf){(cx+x)*8+4,(cy+y)*8+4,GEO_SERIES(GEO_AIR,i,1090),1,
                         now-600-i*120,5,radius*6,radius+2});
        }
    }
    (void)id;
}
#endif

void heat_replay(int id)
{
#if !defined(ESP_PLATFORM) || CONFIG_LS_DEV_CONSOLE
    if(id>=0 && id<=5) {
        scene_request=id+1;
        heat_choice=id ? heat_mode(id==5?GEO_BLE:id==4?GEO_LORA:id==3?GEO_AIR:GEO_WIFI,id==1?1:2,12) | (id==4 ? 3u<<24 : 0) : 0;
    }
#else
    (void)id;
#endif
}

#ifdef ESP_PLATFORM
/* Read one preloaded history page per idle turn. No SD writer on device. */
static void history_step(uint32_t now)
{
    static EXT_RAM_BSS_ATTR geo_page page;
    static uint32_t day,seq;
    if(now<1577836800 || day>now/86400 || !ls_sdcard_mounted()) return;
    if(!day) day=now/86400-29;
    char path[64];
    snprintf(path,sizeof(path),"/sdcard/lakeshark/geo/v1/%05u.geo",(unsigned)day);
    FILE *f=fopen(path,"rb");
    bool ok=f && seq<GEO_LIMIT && !fseek(f,seq*GEO_PAGE,SEEK_SET) &&
            fread(&page,1,GEO_PAGE,f)==GEO_PAGE;
    if(f) fclose(f);
    if(!ok) { day++; seq=0; return; }
    if(geo_page_read(&page,day,seq)) for(unsigned i=0;i<page.used;i++) {
        const geo_row *r=page.rows+i;
        if((r->key>>56)!=15 || r->sum>INT32_MAX || r->sum<INT32_MIN) continue;
        learn((leaf){(r->key>>24)&0xffffff,r->key&0xffffff,r->series,r->site,
                     r->last,r->n,r->sum,r->peak});
    }
    seq++;
}
#endif

void heat_tick(void)
{
    static unsigned minute;
    unsigned ms=esp_timer_get_time()/1000;
    uint32_t now=ms/1000;
    unsigned command=atomic_exchange(&scene_request,0);
    if(command) {
        scene=command-1;
#if !defined(ESP_PLATFORM) || CONFIG_LS_DEV_CONSOLE
        if(scene) preload(scene,1800000000);
        else { size=replace=0; dirty=true; }
#endif
    }
    if(scene) now=1800000000;
#ifdef ESP_PLATFORM
    else if(ls_time_is_synced()) {
        now=(uint32_t)time(NULL);
        /* Defer SD prefetch while MAP is panning or opening a picture. */
        extern bool ls_map_render_busy(void);
        if(!ls_map_render_busy()) history_step(now);
    }
#endif
    for(int i=0;i<16;i++) {
        if(atomic_flag_test_and_set(&inbox)) break;
        if(head==tail) { atomic_flag_clear(&inbox); break; }
        geo_sample p=q[tail++%QUEUE];
        pending[GEO_KIND(p.series)]--;
        atomic_flag_clear(&inbox);
        if(!scene && ms-p.utc<=15000) accept(p,now-(ms-p.utc)/1000);
    }
    here_step();
    count_step();
    unsigned choice=heat_choice;
    if(choice && (dirty || minute!=now/60 || work.choice!=choice)) {
        publish(choice,now);
        minute=now/60;
    }
}
