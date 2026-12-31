/* RF-only Drone Watch. Evidence is not protocol identity. The LR sweeps are
 * sequential, so wide occupancy is only kept for the page. No RX payload
 * calls, TX calls, operator fields, or video demodulation belong here.
 * Public ELRS parameters: ExpressLRS/ExpressLRS tag 3.5.3,
 * src/lib/FHSS/FHSS.cpp and src/src/common.cpp. ISM2G4 80 centres:
 * 2400.4..2479.4 MHz. LR2021 supports SF5..8/BW812500, but its ordinary
 * coding/interleaving is not an SX1280 ELRS decoder. Activity only. */
#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_drone_watch.h"
#include "ls_dronelink.h"
#include "ls_sweep_app.h"
#include "board/lr2021_survey.h"
#include "ls_seen.h"
#include "ls_rid.h"
#include "ls_wireless.h"
#include "ls_df.h"
#include "ls_mesh.h"
#include "board/ls_lora.h"
#include "radio/radio_endpoint.h"
#include "core/settings.h"
#include "core/settings_schema.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ls_textpack.h"

typedef struct {
    unsigned version, gate_db, min_dbm, ttl_s, alert_s, approach_db10s,
        slice_ms, hopper_channels, hopper_hits, cadence_percent, video_percent;
    unsigned fpv_mhz[40];
} config_t;
static EXT_RAM_BSS_ATTR config_t cfg;
typedef struct {
    ls_drone_watch_entry_t pub;
    int64_t notice_us, rate_start;
    unsigned rate_hits;
    bool announced, approach_announced;
} track_t;
static EXT_RAM_BSS_ATTR track_t tracks[LS_DW_ENTRIES];
LS_PLAIN_STATIC(tracks);
static EXT_RAM_BSS_ATTR ls_drone_watch_status_t view;
LS_PLAIN_STATIC(view);
static StaticSemaphore_t mutex_mem;
static SemaphoreHandle_t mutex;
static unsigned once;
static ls_drone_watch_notice_fn notice_fn;
static void *notice_ctx;
static bool legacy;
static void init(void) {
    unsigned e=0;
    if(__atomic_compare_exchange_n(&once,&e,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED)) {
        mutex=xSemaphoreCreateMutexStatic(&mutex_mem);
        __atomic_store_n(&once,2,__ATOMIC_RELEASE);
    } else while(__atomic_load_n(&once,__ATOMIC_ACQUIRE)!=2)vTaskDelay(1);
}
static void lock(void) {init();xSemaphoreTake(mutex,portMAX_DELAY);}
/* Scan cursor: written by the RF worker, read by the UI without the lock.
   Plain words; a torn read only shows one stale position for a frame. */
static volatile uint32_t cur_lo[LS_DW_SOURCES], cur_hi[LS_DW_SOURCES];
static volatile int64_t cur_us[LS_DW_SOURCES];
static volatile unsigned live_count;
static void cursor(ls_dw_source_t s, uint64_t lo_hz, uint64_t hi_hz, int64_t us)
{
    if ((unsigned)s >= LS_DW_SOURCES) return;
    cur_lo[s] = (uint32_t)(lo_hz / 1000000u); cur_hi[s] = (uint32_t)(hi_hz / 1000000u); cur_us[s] = us;
}
void ls_drone_watch_cursor(ls_dw_cursor_t out[LS_DW_SOURCES])
{
    for (unsigned i = 0; i < LS_DW_SOURCES; i++)
        out[i] = (ls_dw_cursor_t){ cur_lo[i], cur_hi[i], cur_us[i] };
}
unsigned ls_drone_watch_count(void) { return live_count; }
static void unlock(void) {xSemaphoreGive(mutex);}
static bool trylock(void) {return __atomic_load_n(&once,__ATOMIC_ACQUIRE)==2 && xSemaphoreTake(mutex,0);}
static bool valid_level(float v) {return isfinite(v) && v>=-160 && v<=0;}
const char *ls_drone_watch_source(ls_dw_source_t s) {
    static const char *const names[]={"elrs900","elrs24","hopper900","wide24","analog58","rid"};
    return (unsigned)s<LS_DW_SOURCES?names[s]:s==LS_DW_VIDEO24?"video24":"unknown";
}
const char *ls_drone_watch_label(ls_dw_source_t s) {
    static const char *const names[]={"ELRS 868/915 LoRa activity","ELRS 2.4 LoRa activity",
        "900 MHz hopper","2.4 GHz wide signal","5.8 GHz analog FPV (likely)","BLE Remote ID"};
    return (unsigned)s<LS_DW_SOURCES?names[s]:s==LS_DW_VIDEO24?"Digital video (likely)":"unknown";
}
static uint32_t prefs(void) {return settings_get_drone_watch();}
static bool enabled(ls_dw_source_t s) {uint32_t p=prefs();return (p&1) && (s==LS_DW_VIDEO24 || (p&(4u<<s)));}
bool ls_drone_watch_enable(bool on) {return settings_set_drone_watch((prefs()&~1u)|(on?1:0));}
bool ls_drone_watch_alerts(bool on) {return settings_set_drone_watch((prefs()&~2u)|(on?2:0));}
bool ls_drone_watch_source_enable(ls_dw_source_t s,bool on) {
    if((unsigned)s>=LS_DW_SOURCES)return false;
    return settings_set_drone_watch((prefs()&~(4u<<s))|(on?(4u<<s):0));
}
void ls_drone_watch_legacy(bool on) {__atomic_store_n(&legacy,on,__ATOMIC_RELEASE);}
void ls_drone_watch_notice_hook(ls_drone_watch_notice_fn fn,void *ctx) {lock();notice_fn=fn;notice_ctx=ctx;unlock();}

/* Numeric, closed schema: every key required once, no coercion, unknown keys,
 * trailing input, duplicate keys, partial arrays, or integer overflow. */
static void space(const char **p,const char *end) {while(*p<end && isspace((unsigned char)**p))++*p;}
static bool ch(const char **p,const char *end,char c) {space(p,end);if(*p==end || **p!=c)return false;++*p;return true;}
static bool integer(const char **p,const char *end,unsigned *v) {
    space(p,end);if(*p==end || !isdigit((unsigned char)**p))return false;
    bool zero=**p=='0';unsigned n=0,x=0;
    while(*p<end && isdigit((unsigned char)**p)) {
        if(++n>9 || (zero && n>1))return false;
        x=x*10+(unsigned)(*(*p)++-'0');
    } *v=x;return true;
}
bool ls_drone_watch_configure(const char *json,size_t len) {
    if(!json || len>4096)return false;
    const char *p=json,*end=json+len;
    config_t c={0};unsigned seen=0;
    static const char *const keys[]={"version","gate_db","min_dbm","ttl_s","alert_s",
        "approach_db10s","slice_ms","hopper_channels","hopper_hits","cadence_percent",
        "video_percent","fpv_mhz","wide_mhz","wide_hits","wifi_tolerance_us"};   /* the last three: read by 3.7.0 and before */
    unsigned old;
    unsigned *values[]={&c.version,&c.gate_db,&c.min_dbm,&c.ttl_s,&c.alert_s,&c.approach_db10s,
        &c.slice_ms,&c.hopper_channels,&c.hopper_hits,&c.cadence_percent,&c.video_percent,&old,&old,&old,&old};
    if(!ch(&p,end,'{'))return false;
    do {
        char key[32];unsigned n=0,k=15;
        if(!ch(&p,end,'"'))return false;
        while(p<end && *p!='"') {if(n==sizeof(key)-1)return false;key[n++]=*p++;}key[n]=0;
        if(!ch(&p,end,'"') || !ch(&p,end,':'))return false;
        for(unsigned i=0;i<15;i++)if(!strcmp(key,keys[i]))k=i;
        if(k==15 || (seen&(1u<<k)))return false;
        seen|=1u<<k;
        if(k==11) {
            if(!ch(&p,end,'['))return false;
            for(unsigned i=0;i<40;i++) {
                if(i && !ch(&p,end,','))return false;
                if(!integer(&p,end,&c.fpv_mhz[i]) || c.fpv_mhz[i]<5645 || c.fpv_mhz[i]>5945)return false;
            }
            if(!ch(&p,end,']'))return false;
        } else if(!integer(&p,end,values[k]))return false;
    }while(ch(&p,end,','));
    if(!ch(&p,end,'}'))return false;
    space(&p,end);
    if(p!=end || (seen&4095)!=4095 || c.hopper_hits<c.hopper_channels)return false;
    static const uint16_t range[][2]={{1,1},{6,40},{30,140},{10,600},{5,3600},{1,20},{500,10000},{4,16},{4,32},{5,40},{10,80}};
    for(unsigned i=0;i<11;i++)if(*values[i]<range[i][0] || *values[i]>range[i][1])return false;
    lock();cfg=c;LS_SNPUTS(t_ls_drone_watch_v1_configuration_loaded, view.config, sizeof(view.config), "v1 configuration loaded");
    for(unsigned i=0;i<LS_DW_SOURCES;i++)if(!view.reason[i][0])LS_SNPUTS(t_ls_drone_watch_waiting_for_source_slice, view.reason[i], sizeof(view.reason[i]), "waiting for source slice");
    unlock();return true;
}
size_t ls_drone_watch_snapshot(ls_drone_watch_entry_t *out,size_t cap) {
    if(!out && cap)return SIZE_MAX;
    if(!trylock())return SIZE_MAX;
    size_t n=0;for(unsigned i=0;i<LS_DW_ENTRIES && n<cap;i++)if(tracks[i].pub.id)out[n++]=tracks[i].pub;
    unlock();return n;
}
bool ls_drone_watch_read(uint64_t id,ls_drone_watch_entry_t *out) {
    if(!out || !trylock())return false;
    bool found=false;for(unsigned i=0;i<LS_DW_ENTRIES;i++)if(id && tracks[i].pub.id==id) {*out=tracks[i].pub;found=true;break;}
    unlock();return found;
}
bool ls_drone_watch_status(ls_drone_watch_status_t *out) {
    if(!out || !trylock())return false;
    *out=view;uint32_t p=prefs();out->enabled=p&1;out->alerts=p&2;out->sources=(p>>2)&63;
    unlock();return true;
}
static void state(ls_dw_source_t s,bool running,const char *why) {
    lock();view.running[s]=running;snprintf(view.reason[s],sizeof(view.reason[s]),"%s",why);unlock();
}
/* Hop evidence for ELRS: hits on many channels in a short window. A single
   LoRa node (a mesh neighbour) or one burst of Wi-Fi sits on one channel and
   never qualifies. Worker only, like every producer. */
#define HOP_RING 24
typedef struct { int64_t us[HOP_RING]; uint32_t ch[HOP_RING]; float dbm[HOP_RING]; uint8_t sf[HOP_RING]; unsigned w; } hops_t;
static EXT_RAM_BSS_ATTR hops_t hops;
static unsigned hop_distinct;   /* set just before observe() for an ELRS source */
static bool hop_evidence(hops_t *h,uint32_t ch,unsigned sf,float dbm,int64_t now,float *best) {
    h->us[h->w%HOP_RING]=now;h->ch[h->w%HOP_RING]=ch;h->dbm[h->w%HOP_RING]=dbm;h->sf[h->w%HOP_RING]=sf;h->w++;
    uint32_t seen[HOP_RING];unsigned n=0;*best=-200;
    for(unsigned i=0;i<HOP_RING && i<h->w;i++) {
        if(now<h->us[i] || now-h->us[i]>3000000 || (ch<8800)!=(h->ch[i]<8800))continue;
        if(h->dbm[i]>*best)*best=h->dbm[i];
        bool dup=false;for(unsigned k=0;k<n;k++)dup|=seen[k]==h->ch[i];
        if(!dup)seen[n++]=h->ch[i];
    }
    hop_distinct=n;
    if(n>=3 && *best>=-90.0f)return true;
    /* Slow, weak packets can be several radio turns apart. Require
       four similar readings on one band and spreading factor. */
    if(dbm>=-90 || dbm< -108)return false;
    n=0;
    unsigned samples=0;
    *best=dbm;
    for(unsigned i=0;i<HOP_RING && i<h->w;i++) {
        if(h->sf[i]!=sf || now<h->us[i] || now-h->us[i]>30000000 ||
           (ch<8800)!=(h->ch[i]<8800) || fabsf(dbm-h->dbm[i])>5)continue;
        samples++;
        if(h->dbm[i]>*best)*best=h->dbm[i];
        unsigned k=0;
        while(k<n && seen[k]!=h->ch[i])k++;
        if(k==n)seen[n++]=h->ch[i];
    }
    hop_distinct=n;
    return n>=3 && samples>=4;
}
static void update_strength(track_t *t,float level,int64_t now) {
    ls_drone_watch_entry_t *e=&t->pub;
    /* At most one point per second; use the latest measured level within it. */
    unsigned n=e->history_count;
    if(n && now/1000000==e->history[n-1].us/1000000)e->history[n-1]=(ls_dw_rssi_t){now,level};
    else {
        if(n==LS_DW_HISTORY) {memmove(e->history,e->history+1,(n-1)*sizeof(e->history[0]));n--;}
        e->history[n++]=(ls_dw_rssi_t){now,level};e->history_count=n;
    }
    /* Least-squares slope over the most recent 10 seconds, after >=3 s.
     * EWMA smooths the slope, not a timer animation or an inferred distance. */
    double sx=0,sy=0,sxx=0,sxy=0;unsigned points=0;
    for(unsigned i=0;i<n;i++)if(now-e->history[i].us<=10000000) {
        double x=(e->history[i].us-now)/1e6,y=e->history[i].dbm;
        sx+=x;sy+=y;sxx+=x*x;sxy+=x*y;points++;
    }
    if(points>=4) {
        double den=points*sxx-sx*sx;
        if(den>1) {float slope=(float)(10*(points*sxy-sx*sy)/den);e->db_per_10s=.65f*e->db_per_10s+.35f*slope;}
    }
    e->trend=e->db_per_10s>=cfg.approach_db10s?LS_DW_APPROACHING:
             e->db_per_10s<=-(float)cfg.approach_db10s?LS_DW_RECEDING:LS_DW_STEADY;
    int64_t dt=now-t->rate_start;
    t->rate_hits++;
    if(dt>=1000000) {e->hits_per_second=t->rate_hits*1e6f/(float)dt;t->rate_hits=0;t->rate_start=now;}
}
static void observe(ls_dw_source_t source,uint64_t key,uint64_t hz,float level,
                    bool calibrated,const char *channel,const char *identity,int64_t now,const lr_link_window_t *link) {
    if(!cfg.version || (!link && !valid_level(level)) || now<0 || !enabled(source))return;
    /* Source namespace plus canonical frequency or RID's stable serial. */
    uint64_t id=((uint64_t)(source+1)<<56)|(key&UINT64_C(0x00ffffffffffffff));
    lock();track_t *t=NULL,*oldest=&tracks[0];
    for(unsigned i=0;i<LS_DW_ENTRIES;i++) {
        if(tracks[i].pub.id==id) {t=&tracks[i];break;}
        if(!tracks[i].pub.id && !t)t=&tracks[i];
        if(tracks[i].pub.last_us<oldest->pub.last_us)oldest=&tracks[i];
    }
    if(!t) {t=oldest;view.dropped++;}
    bool fresh=t->pub.id!=id;
    if(fresh) {memset(t,0,sizeof(*t));t->pub.id=id;t->pub.first_us=now;t->pub.peak_dbm=level;t->rate_start=now;}
    ls_drone_watch_entry_t *e=&t->pub;
    if(!fresh && now<=e->last_us) {unlock();return;}
    e->source=source;e->centre_hz=hz;e->band_mhz=source==LS_DW_RID?2400:hz<1000000000?900:hz<3000000000?2400:5800;
    if(source==LS_DW_ELRS900)e->band_mhz=hz<880000000?868:915;
    e->rssi_dbm=level;if(level>e->peak_dbm)e->peak_dbm=level;
    e->calibrated=calibrated;e->last_us=now;
    /* A location can arrive before the Basic ID on either transport. */
    e->confidence=source==LS_DW_RID?(identity && identity[0]?LS_DW_CONFIRMED:LS_DW_SEEN):
        source==LS_DW_ANALOG58 || source==LS_DW_VIDEO24 || (source<=LS_DW_ELRS24 && hop_distinct>=6)?LS_DW_LIKELY:LS_DW_POSSIBLE;
    if(channel)snprintf(e->channel,sizeof(e->channel),"%s",channel);
    if(identity)snprintf(e->identity,sizeof(e->identity),"%.40s",identity);
    if(link) {
        e->link_rate_hz=link->result.rate_hz;
        e->link_score=link->result.confidence;
        e->cadence_percent=link->result.cadence_percent;
        e->link_channels=link->result.channels;
        e->link_hits=link->result.hits;
        e->channel_hits=link->channel_hits;
        e->confidence=link->result.type==LR_LINK_ELRS_CAD && e->link_score>=70?LS_DW_LIKELY:LS_DW_POSSIBLE;
    } else update_strength(t,level,now);
    /* A board in a house with Wi-Fi had an ELRS 2.4 entry in every reading, so that one counts from LIKELY on. */
    if(source==LS_DW_ELRS24 && e->confidence<LS_DW_LIKELY)e->confidence=LS_DW_SEEN;
    bool approaching=e->trend==LS_DW_APPROACHING;
    if(!approaching)t->approach_announced=false;
    bool alert=(prefs()&2) && e->confidence!=LS_DW_SEEN && (!t->announced || (approaching && !t->approach_announced)) &&
        (!t->announced || now-t->notice_us>=(int64_t)cfg.alert_s*1000000);
    ls_drone_watch_notice_fn fn=notice_fn;void *ctx=notice_ctx;
    /* Queue-only call. No sinks, disk, sound or slow work under this lock. */
    if(alert && ls_seen_drone_watch(id,link?INT8_MIN:(int)level,calibrated,e->band_mhz,approaching,now)) {
        t->notice_us=now;t->announced=true;t->approach_announced=approaching;
    } else {if(alert)view.dropped++;alert=false;}
    unlock();if(alert && fn)fn(id,approaching,ctx);
}
void ls_drone_watch_video24(unsigned key,uint64_t hz,float db,const char *channel,int64_t us) {
    observe(LS_DW_VIDEO24,key,hz,db,false,channel,NULL,us,NULL);
}
void ls_drone_watch_lora900(unsigned band,unsigned channel,unsigned sf,float dbm,int64_t us) {
    uint64_t hz=band==915?903500000u+channel*600000u:865275000u+(uint64_t)channel*4300000u/12;
    float best;
    if(!hop_evidence(&hops,(uint32_t)(hz/100000u),sf,dbm,us,&best))return;
    /* One link per band, whatever channel this hop landed on. */
    observe(LS_DW_ELRS900,band==915?915:868,hz,best,true,NULL,NULL,us,NULL);
}
/* Sample all four factors equally. Rotate the assignment after each band
 * pass so a busy channel cannot look like a preferred factor. Count a dwell
 * only once, even if the detector fires on every poll. */
static unsigned elrs_channel,elrs_sf;
static struct {
    unsigned looks, hits[4], streak, last_sf, n, trains, consecutive[4];
    uint8_t recent[4];
    unsigned focus, until;
    int64_t us;
    uint8_t channels[12];
    struct { int64_t us; uint8_t ch,sf; int8_t dbm; } train[32];
} elrs;
static struct {
    int64_t last;
    float level, peak;
    unsigned run, pulses;
    int8_t levels[64];
} burst24;

/* Four transmissions per hop. At a 5 ms poll interval a fast link can
 * occupy adjacent polls. Slower links leave gaps. Keep the level of the
 * cluster separately from the loudest unrelated hit in the dwell. */
static void pulse24(float level,int64_t now) {
    static const int period[] = {2000,4000,10000,20000};
    if(burst24.pulses<64)burst24.levels[burst24.pulses++]=(int8_t)level;
    int64_t dt=now-burst24.last;
    int step=period[elrs_sf];
    if(burst24.run && dt<step-5000)return; /* same preamble still present */
    if(dt>0 && dt<=step+5000 && dt>=step-5000 && fabsf(level-burst24.level)<=5)
        burst24.run++;
    else burst24.run=1;
    burst24.last=now;burst24.level=level;
    if(burst24.run>=(elrs_sf==1?3:4) && elrs_sf)burst24.peak=level;
}
void ls_drone_watch_elrs24(uint64_t hz,unsigned sf,float dbm,int64_t us) {
    if(hz<2400400000u || hz>2479400000u || sf>3)return;
    if(us-elrs.us>60000000 || us<elrs.us)memset(&elrs,0,sizeof(elrs));
    elrs.us=us;
    const unsigned ch=(hz-2400400000u)/1000000u;
    const bool train=burst24.peak<0 && burst24.peak>=-(float)cfg.min_dbm;
    unsigned near=0;
    for(unsigned i=0;i<burst24.pulses;i++)near+=fabsf(burst24.levels[i]-burst24.peak)<=5;
    const bool sparse=near<=(sf==1?4:8) && burst24.pulses<64;
    if(train)dbm=burst24.peak;
    burst24=(typeof(burst24)){0};
    elrs_channel=(elrs_channel+33)%80;
    /* Give a sparse slow train extra looks, interleaving controls. */
    if(train && sparse && sf==3) {elrs.focus=sf;elrs.until=elrs.looks+96;}
    if(elrs.looks<elrs.until)elrs_sf=(elrs.looks&1)?elrs.looks/2%3:elrs.focus;
    else elrs_sf=(elrs.looks+1+elrs.looks/80)%4;
    elrs.looks++;
    if(!(dbm<0 && (train || dbm>=-90))) {elrs.consecutive[sf]=0;return;}
    elrs.consecutive[sf]++;
    elrs.hits[sf]++;
    if(sf!=elrs.last_sf)elrs.streak=0;
    elrs.last_sf=sf;
    elrs.channels[elrs.streak++%12]=ch;
    unsigned unique=0;
    for(unsigned i=0;i<12 && i<elrs.streak;i++) {
        unsigned j=0;
        while(j<i && elrs.channels[j]!=elrs.channels[i])j++;
        unique+=j==i;
    }
    /* Isolated preambles need a clean run on many different channels.
     * For trains compare against other factors in the same strength
     * range. Never borrow a train from another frequency as a new hit. */
    bool link=unique>=10 && (elrs.streak>=16 || (elrs.streak>=12 && elrs.consecutive[sf]>=12));
    if(train && sparse) {
        unsigned k=elrs.trains++%32;
        elrs.train[k]=(typeof(elrs.train[0])){us,ch,sf,(int8_t)dbm};
        uint8_t used[80]={0};
        unsigned match=0,other=0,lo=80,hi=0;
        for(unsigned i=0;i<32;i++) {
            const typeof(elrs.train[0]) *h=&elrs.train[i];
            if(!h->us || us-h->us>240000000 || fabsf(h->dbm-dbm)>4)continue;
            if(h->sf!=sf)other++;
            else if(!used[h->ch]) {used[h->ch]=1;match++;if(h->ch<lo)lo=h->ch;if(h->ch>hi)hi=h->ch;}
        }
        link |= match>=(sf==3?3:6) && match>=3*other && hi-lo>=32;
    }
    elrs.recent[elrs.n++%4]=ch;
    if(elrs.n<4)return;
    if(elrs.recent[0]==ch && elrs.recent[1]==ch && elrs.recent[2]==ch && elrs.recent[3]==ch)return;
    hop_distinct=link?6:0;
    observe(LS_DW_ELRS24,2400,hz,dbm,true,NULL,NULL,us,NULL);
}

typedef struct { unsigned hits, used, channels[16]; int64_t last, period; float dbm; } bursts_t;
typedef struct {
    float floor[96];
    unsigned learned, was;          /* where the last sweep was busy, counted from 2; 0 for nowhere */
    bursts_t by[3];                 /* of senders of different levels */
} evidence_t;
static EXT_RAM_BSS_ATTR evidence_t evidence[2];
/* The wide source keeps its last sweeps, a few seconds of them at a time. Which shapes they make, and
 * whether Wi-Fi can have them, ls_drone_wide.c says: they are no alert, so nobody needs to know with DRONES closed. */
static EXT_RAM_BSS_ATTR lap_wide_t wide;
static unsigned wide_round;
static int64_t wide_us;
unsigned ls_drone_watch_wide(lap_wide_t *out,int64_t *last_us) {
    lock();*out=wide;*last_us=wide_us;const unsigned r=wide_round;unlock();return r;
}
static void wide_row(const float *dbm,size_t n,int64_t us) {
    lock();
    if(wide.rows>=LS_DW_WIDE_FULL || (wide.rows>=LS_DW_WIDE_ROWS && us-wide_us>1000000)) {wide.bins=0;wide_round++;}
    if(wide.bins!=n)lap_wide_begin(&wide,(unsigned)n);
    lap_wide_row(&wide,dbm);wide_us=us;unlock();
}
void ls_drone_watch_spectrum(ls_dw_source_t source,const float *dbm,size_t n,uint32_t lo,uint32_t hi,int64_t us) {
    if(!cfg.version || (unsigned)source>=LS_DW_SOURCES || !enabled(source) || !dbm || n<16 || n>96 || hi<=lo || us<0)return;
    if(source!=LS_DW_HOPPER900 && source!=LS_DW_WIDE24 && source!=LS_DW_ELRS24)return;
    if((source==LS_DW_HOPPER900 && (lo<860000000u || hi>930000000u)) ||
       (source!=LS_DW_HOPPER900 && (lo<2400000000u || hi>2483500000u)))return;
    cursor(source,lo,hi,us);
    evidence_t *v=&evidence[source!=LS_DW_HOPPER900];
    for(size_t i=0;i<n;i++)if(!valid_level(dbm[i]))return;
    if(source==LS_DW_WIDE24) {wide_row(dbm,n,us);return;}
    if(!v->learned) {for(size_t i=0;i<n;i++)v->floor[i]=dbm[i];v->learned=1;return;}
    unsigned hot=0,peak=0;
    for(size_t i=0;i<n;i++) {
        bool high=dbm[i]>=-(float)cfg.min_dbm && dbm[i]-v->floor[i]>=cfg.gate_db;
        if(high) {hot++;if(dbm[i]>dbm[peak])peak=(unsigned)i;}
        /* Down at once, up slowly: a burst in the first row is gone with the next quiet one. */
        else v->floor[i]=dbm[i]<v->floor[i]?dbm[i]:v->floor[i]+(dbm[i]-v->floor[i])*.08f;
    }
    uint32_t hz=lo+(uint32_t)((uint64_t)(hi-lo)*peak/(n-1));
    const unsigned was=v->was;
    v->was=hot && hot<=3?peak+2:0;
    /* Repeated high rows of a steady node/occupied channel are not bursts.
     * Retuning through a wide signal cannot satisfy the narrow-hop test. */
    if(!v->was || was-v->was+1<=2)return;
    /* One sender's bursts are about as loud as each other. Those of another level are somebody else's and are counted
     * apart, so that a street full of meters neither adds up to a hopper nor hides one (test_drone_false.c). */
    bursts_t *b=v->by;
    for(unsigned i=0;i<3;i++) {
        bursts_t *o=&v->by[i];
        if(us-o->last<=2000000 && fabsf(o->dbm-dbm[peak])<8) {b=o;break;}
        if(o->last<b->last)b=o;
        if(i==2)*b=(bursts_t){.dbm=dbm[peak]};
    }
    const int64_t delta=us-b->last;
    if(delta<=0)return;
    if(b->last) {
        if(b->period && llabs(delta-b->period)*100>b->period*cfg.cadence_percent && source==LS_DW_HOPPER900) {
            b->hits=b->used=0;
        }
        b->period=b->period?(b->period*3+delta)/4:delta;
    }
    b->dbm+=(dbm[peak]-b->dbm)/4;
    b->last=us;b->hits++;
    bool known=false;for(unsigned i=0;i<b->used;i++)if(b->channels[i]==hz)known=true;
    if(!known && b->used<16)b->channels[b->used++]=hz;
    if(source==LS_DW_HOPPER900) {
        if(b->hits>=cfg.hopper_hits && b->used>=cfg.hopper_channels)
            observe(source,900, hz,dbm[peak],true,NULL,NULL,us,NULL);
    } else {
        /* Unsupported packet parameters: RSSI bursts are not ELRS identity. */
        if(b->hits>=cfg.hopper_hits && b->used>=cfg.hopper_channels) {
            hop_distinct=0;
            observe(source,2400,hz,dbm[peak],true,"RSSI fallback",NULL,us,NULL);
        }
    }
}
bool ls_drone_watch_video(const float *p,size_t n,uint32_t rate) {
    if(!p || n<256 || n>8192 || rate<100000 || rate>2000000 || (uint64_t)n*1000<2*rate)return false;
    float mean=0,var=0;
    for(size_t i=0;i<n;i++) {if(!isfinite(p[i]) || p[i]<0)return false;mean+=p[i];}mean/=n;
    for(size_t i=0;i<n;i++) {float d=p[i]-mean;var+=d*d;}
    if(mean<=0 || var/n<mean*mean*.0001)return false; /* CW is not video */
    /* Normalized line-rate spectral prominence, bounded direct DFT at two
     * public PAL/NTSC line rates plus flanking controls. No pixel recovery. */
    const float f[]={15625,15734,13000,18000};float power[4];
    for(unsigned k=0;k<4;k++) {
        float re=0,im=0,w=6.283185307f*f[k]/rate;
        float cr=cosf(w),ci=sinf(w),xr=1,xi=0;
        for(size_t i=0;i<n;i++) {float d=p[i]-mean;re+=d*xr;im+=d*xi;float nr=xr*cr-xi*ci;xi=xr*ci+xi*cr;xr=nr;}
        power[k]=(re*re+im*im)/(var*n);
    }
    float peak=fmaxf(power[0],power[1]);
    return peak*100>cfg.video_percent && peak>4*fmaxf(power[2],power[3]);
}
void ls_drone_watch_analog(unsigned channel,const float *p,size_t n,uint32_t rate,float level,bool calibrated,int64_t us) {
    if(channel>=40 || !cfg.version || !ls_drone_watch_video(p,n,rate))return;
    char name[16];snprintf(name,sizeof(name),"%c%u %u","ABEFR"[channel/8],channel%8+1,cfg.fpv_mhz[channel]);
    uint64_t hz=(uint64_t)cfg.fpv_mhz[channel]*1000000;
    observe(LS_DW_ANALOG58,hz,hz,level,calibrated,name,NULL,us,NULL);
}

/* All state below belongs exclusively to the RF worker. */
static unsigned turn=LS_DW_SOURCES, fpv_channel;
static float elrs_level;    /* the strongest answer in this look, 0 none */
static int64_t turn_at, cycle_at, rid_at, elrs_hop_at, legacy_poll_at;
static bool held, scan, packet, fallback;
static ls_lora_cfg_t saved;
static bool saved_rx;
static int drone_gain = 160;
int *ls_drone_gain(void) { return &drone_gain; }
static ls_radio_session_t *sdr;
static unsigned flush;
static size_t iq_bytes;
static EXT_RAM_BSS_ATTR uint8_t iq[8192*2];
static EXT_RAM_BSS_ATTR float envelope[8192], row[84];
LS_PLAIN_STATIC(envelope);
static EXT_RAM_BSS_ATTR ls_rid_drone_t rid[LS_RID_MAX];
LS_PLAIN_STATIC(rid);
static volatile bool on_screen;
static bool waiting;   /* hold_bg refused once; stays registered so the mesh can hand over */
void ls_drone_watch_foreground(bool on) {on_screen=on;ls_dronelink_may_pause_mesh(on);}
bool ls_drone_watch_borrows(const char *screen,uint32_t lora_caps) {
    return screen && !strcmp(screen,"DRONES") &&
           (lora_caps&(LS_LORA_CAP_LORA|LS_LORA_CAP_RSSI_INST|LS_LORA_CAP_CHIP_PROGRAMS));
}
static bool hf_source(unsigned s) {return s==LS_DW_ELRS24 || s==LS_DW_WIDE24;}
/* On, or ELRS 900 for whoever asked for it before there was a DRONES page. */
static __attribute__((noinline)) bool on(unsigned s) {return enabled(s) || (s==LS_DW_ELRS900 && __atomic_load_n(&legacy,__ATOMIC_ACQUIRE));}
static __attribute__((noinline)) bool fits(unsigned s) {
    if(s==LS_DW_ANALOG58)return true;
    if(ls_lora_chip()==LS_LORA_CHIP_NONE || !ls_lora_present())return false;
    const uint32_t caps=ls_lora_caps();
    if(s==LS_DW_HOPPER900)return caps&LS_LORA_CAP_RSSI_INST;
    if(hf_source(s))return (caps&LS_LORA_CAP_RSSI_INST) && (caps&LS_LORA_CAP_BAND_1G5_2G5) &&
                           ls_lora_rx_range_ok(caps,2400000000u,2483500000u);
    return true;
}
static const char *unfit(unsigned s) {return ls_lora_chip()==LS_LORA_CHIP_NONE?"no LoRa radio fitted":hf_source(s)?"LR2021 HF RSSI input unavailable":"RSSI_INST unavailable";}
static void release(void) {
    if(scan) {ls_lora_scan_end();scan=false;}
    if(packet) {ls_lora_configure(&saved);if(saved_rx)ls_lora_receive();packet=false;}
    if(held || waiting) {ls_mesh_radio_hold_bg(false);held=false;waiting=false;}
    if(sdr) {ls_radio_iq_stop(sdr);ls_radio_release(sdr);sdr=NULL;}
    iq_bytes=0;
    ls_dronelink_suspend();
}
/* The step has seen that no foreground app wants the radio and that DRONES is open or MeshCore off. Another background
   holder (FM, P25 on the LR2021) is left alone. */
static bool claim(int64_t now) {
    if(held)return true;
    if(!waiting && ls_mesh_radio_bg()) {state(turn,false,"another app holds the radio");return false;}
    held=ls_mesh_radio_hold_bg(true);
    /* Refused: the request stays registered and the mesh task pauses and
       hands over; withdrawing here would restart that handshake forever.
       That takes milliseconds, so nothing is said about it at first. */
    waiting=!held;
    if(waiting && now-turn_at>=250000)state(turn,false,"radio lease busy");
    return held;
}
static EXT_RAM_BSS_ATTR lr_link_detect_t link_evidence;
static lr_link_cursor_t link_cursor;
static int64_t link_retry_us;

static bool link_keep(void) {
    return on(LS_DW_ELRS900) && !ls_mesh_radio_wanted() && (on_screen || !ls_mesh_running());
}

static void link_step(int64_t now) {
    /* Leave time for the final CAD pass, reset and mesh RX restore. */
    int64_t end=turn_at+(int64_t)cfg.slice_ms*1000-150000;
    if(now+150000>end || now<link_retry_us) {
        if(held || waiting) release();
        return;
    }
    if(!claim(now))return;
    if(end>now+500000) end=now+500000;
    /* Said before the window, which blocks for half a second; the radio stays here until the slice is over. */
    state(turn,true,link_cursor.profile==5?"LR2021 burst cadence":"LR2021 LoRa CAD");
    lr_link_window_t w={0};
    esp_err_t err=lr20xx_link_window(&link_evidence,&link_cursor,end,link_keep,&w);
    if(err!=ESP_OK) {
        release();
        link_retry_us=esp_timer_get_time()+1000000;
        state(turn,false,"LR2021 link survey failed");
        return;
    }
    if(w.lo_hz) cursor(turn,w.lo_hz,w.hi_hz,esp_timer_get_time());
    if(w.result.kind!=LR_LINK_HOPPING) return;
    bool crossfire=w.result.type==LR_LINK_CROSSFIRE_BURST;
    const char *label=crossfire?"Crossfire-like":"ELRS-like";
    if(__atomic_load_n(&legacy,__ATOMIC_ACQUIRE))
        ls_seen_drone(w.band_mhz,w.channel,w.result.rate_hz,INT8_MIN,w.channel_hits,w.seen_us);
    observe(LS_DW_ELRS900,w.band_mhz,w.hz,NAN,false,label,NULL,w.seen_us,&w);
}
static bool tune_elrs(void) {
    elrs_level=0;burst24=(typeof(burst24)){0};
    ls_lora_cfg_t c={.freq_hz=2400400000u+elrs_channel*1000000u,.sf=5+elrs_sf,
        .bw_hz=812500,.cr=6,.preamble=12,.sync_word=0x12,.implicit_rx_bytes=8,
        .cal_min_mhz=2400,.cal_max_mhz=2480};
    if(ls_lora_configure(&c)!=ESP_OK)return false;
    cursor(LS_DW_ELRS24,c.freq_hz-406250u,c.freq_hz+406250u,esp_timer_get_time());
    const ls_lora_cfg_t *actual=ls_lora_cfg();
    return actual && actual->bw_hz==812500 && actual->sf==c.sf && ls_lora_receive()==ESP_OK;
}
static void rid_pass(int64_t now) {
#ifdef ESP_PLATFORM
    ls_wireless_drone_rid(enabled(LS_DW_RID));
#endif
    if(!enabled(LS_DW_RID)) {state(LS_DW_RID,false,"disabled");return;}
    /* Reuse the passive BLE receiver. Never enable connections or TX.
     * Empty cache does not prove the co-processor is scanning. */
    size_t n=ls_rid_snapshot(rid,LS_RID_MAX,now);
#ifdef ESP_PLATFORM
    ls_rid_rx_t status=ls_wireless_rid_status();
    static const char *const reasons[]={"BLE receiver off","BLE hardware unavailable","BLE receiver starting",
        "BLE receiver failed","BLE receiver paused","passive BLE RID listening",
        "paused: Wi-Fi chip used as receiver"};
    state(LS_DW_RID,status==LS_RID_RX_LISTENING,reasons[status]);
#else
    state(LS_DW_RID,n!=0,n?"passive RID cache; aircraft identity only":"no fresh RID; requires passive BLE scan");
#endif
    for(size_t i=0;i<n;i++)observe(LS_DW_RID,rid[i].serial,0,rid[i].rssi,true,NULL,rid[i].uas_id,rid[i].last_us,NULL);
}
static void sdr_step(int64_t now) {
    static int applied;
    int setting = __atomic_load_n(&drone_gain,__ATOMIC_ACQUIRE);
    uint64_t hz=(uint64_t)cfg.fpv_mhz[fpv_channel]*1000000;
    if(!sdr) {
        ls_radio_requirements_t req={.required_caps=LS_RADIO_RX_IQ_U8,.min_hz=hz-200000,.max_hz=hz,
            .sample_rate_hz=2000000,.iq_format=LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
            .preferred_endpoint_id=LS_RADIO_ENDPOINT_HACKRF_USB};
        ls_radio_err_t err=ls_radio_acquire("drone-watch",&req,&sdr);
        if(err!=LS_RADIO_OK) {
            sdr=NULL;state(LS_DW_ANALOG58,false,ls_radio_err_name(err));
            /* No HackRF: the slice goes to the next source, if there is one. */
            for(unsigned i=0;i<LS_DW_ANALOG58;i++)if(on(i) && fits(i))turn_at=0;
            return;
        }
        ls_radio_iq_config_t c={.center_hz=hz-200000,.sample_rate_hz=2000000,.bandwidth_hz=2000000,
            .gain_mode=setting ? LS_RADIO_GAIN_MANUAL : LS_RADIO_GAIN_AUTO,.gain_tenths_db=setting},actual;
        if(ls_radio_iq_configure(sdr,&c,&actual)!=LS_RADIO_OK || actual.center_hz!=hz-200000 ||
           actual.sample_rate_hz!=2000000 || ls_radio_iq_start(sdr)!=LS_RADIO_OK) {
            release();state(LS_DW_ANALOG58,false,LS_TEXT(t_ls_drone_watch_hackrf_configure_start_failed, "HackRF configure/start failed"));return;
        }
        applied=setting;
        flush=2;iq_bytes=0;
    }
    if (setting!=applied) {
        int got;
        if (ls_radio_iq_set_gain(sdr,setting ? LS_RADIO_GAIN_MANUAL : LS_RADIO_GAIN_AUTO,setting,&got)==LS_RADIO_OK) {
            applied=setting;
            flush=2;iq_bytes=0;
        }
    }
    size_t got=0;
    ls_radio_err_t err=ls_radio_iq_read(sdr,iq+iq_bytes,sizeof(iq)-iq_bytes,5,&got);
    if(got>sizeof(iq)-iq_bytes || (got&1) || (err!=LS_RADIO_OK && err!=LS_RADIO_ERR_TIMEOUT)) {
        release();state(LS_DW_ANALOG58,false,LS_TEXT(t_ls_drone_watch_hackrf_disconnected_read_failed, "HackRF disconnected/read failed"));return;
    }
    iq_bytes+=got;if(iq_bytes<sizeof(iq))return;iq_bytes=0;
    if(flush) {flush--;return;}
    cursor(LS_DW_ANALOG58,hz-4000000u,hz+4000000u,now);
    float mean=0;unsigned rails=0;
    for(unsigned i=0;i<8192;i++) {
        float a=iq[2*i]-127.5f,b=iq[2*i+1]-127.5f;
        envelope[i]=a*a+b*b;mean+=envelope[i];
        rails+=iq[2*i]==0 || iq[2*i]==255 || iq[2*i+1]==0 || iq[2*i+1]==255;
    }
    mean/=8192;
    /* Strong centre carrier plus line structure. Full-scale power and a
     * centre carrier are measured, never calibrated to pretend RF dBm. */
    float level=mean>0?10*log10f((float)mean/(2*127.5f*127.5f)):-160;
    /* Shared FIND spectral helper removes DC and measures the carrier
     * 200 kHz off the tuner centre. A DC spike must never qualify as RF. */
    float carrier=ls_df_iq_band_db(iq,2048,2000000,200000,25000);
    if(rails<82 && level>-45 && carrier>-40)
        ls_drone_watch_analog(fpv_channel,envelope,8192,2000000,level,false,now);
    state(LS_DW_ANALOG58,true,LS_TEXT(t_ls_drone_watch_hackrf_rx_carrier_line, "HackRF RX: carrier/line-rate evidence; relative dB"));
    fpv_channel=(fpv_channel+1)%40;
    uint64_t actual=0;hz=(uint64_t)cfg.fpv_mhz[fpv_channel]*1000000;
    if(ls_radio_iq_retune(sdr,hz-200000,true,&actual)!=LS_RADIO_OK || actual!=hz-200000) {
        release();state(LS_DW_ANALOG58,false,LS_TEXT(t_ls_drone_watch_hackrf_retune_failed, "HackRF retune failed"));return;
    }
    flush=2;
}
void ls_drone_watch_step(int64_t now) {
    if(!cfg.version || now<0)return;
    for(unsigned i=0;i<5;i++)if(!on(i))state(i,false,"disabled");
    if(now-rid_at>=250000) {rid_at=now;rid_pass(now);}
    unsigned live=0;lock();
    for(track_t *t=tracks;t<tracks+LS_DW_ENTRIES;t++)if(t->pub.id) {
        if(now-t->pub.last_us>(int64_t)cfg.ttl_s*1000000)memset(t,0,sizeof(*t));
        else live+=t->pub.confidence!=LS_DW_SEEN;
    }
    live_count=live;unlock();
    bool old=__atomic_load_n(&legacy,__ATOMIC_ACQUIRE);
    if(!enabled(LS_DW_ELRS900) && !old) link_cursor.evidence_since_us=0;
    const uint32_t p=prefs();
    if(!old && (!(p&1) || !(p&0x7cu))) {
        release();ls_sweep_reader_step();turn=LS_DW_SOURCES;
        for(unsigned i=0;i<LS_DW_SOURCES && !(p&1);i++)state(i,false,"watch off");
        return;
    }
    if(turn==LS_DW_SOURCES || now-turn_at>=(int64_t)cfg.slice_ms*1000 ||
       !on(turn)) {
        if(turn<LS_DW_SOURCES && fits(turn) && (turn!=LS_DW_ANALOG58 || sdr))state(turn,false,LS_TEXT(t_ls_drone_watch_waiting_for_round_robin, "waiting for round-robin slice"));
        release();
        ls_sweep_reader_step();
        int64_t resumed=esp_timer_get_time();
        if(resumed>now) now=resumed;
        unsigned previous=turn;
        unsigned next=turn==LS_DW_SOURCES?0:(turn+1)%5;
        for(unsigned i=0;i<5;i++,next=(next+1)%5) {
            if(!on(next))continue;
            if(fits(next))break;
            state(next,false,unfit(next));
        }
        turn=next;turn_at=now;
        if(previous==LS_DW_SOURCES || turn<=previous) {lock();view.cycle_ms=cycle_at?(uint32_t)((now-cycle_at)/1000):0;unlock();cycle_at=now;}
    }
    if(!on(turn)) {state(turn,false,"disabled");return;}
    if(turn==LS_DW_ANALOG58) {sdr_step(now);return;}
    if(!fits(turn)) {release();state(turn,false,unfit(turn));return;}
    if(ls_mesh_radio_wanted() || (!on_screen && ls_mesh_running()) ||
       (!held && !waiting && ls_mesh_radio_bg() && turn!=LS_DW_ELRS900)) {
        release();state(turn,false,on_screen?"another app holds the radio":"waiting for MeshCore (open DRONES to scan now)");return;
    }
    if(turn==LS_DW_ELRS900) {
        if(ls_lora_caps() & LS_LORA_CAP_CHIP_PROGRAMS) {link_step(now);return;}
        if(ls_lora_chip()==LS_LORA_CHIP_LR20XX && (ls_lora_caps() & LS_LORA_CAP_RX_EXT)) {
            state(turn,false,"LR2021 CAD firmware unsupported");return;
        }
        if(now>=legacy_poll_at) {ls_dronelink_tick(true,now);legacy_poll_at=now+125000;}
        const uint32_t hz=ls_dronelink_hz();
        if(hz)cursor(LS_DW_ELRS900,hz-250000u,hz+250000u,now);
        state(turn,ls_dronelink_pending(),ls_dronelink_status());return;
    }
    const bool hf=hf_source(turn);
    if(!claim(now))return;
    if(turn==LS_DW_ELRS24 && !scan) {
        if(!packet && !fallback) {
            const ls_lora_cfg_t *c=ls_lora_cfg();if(c)saved=*c;else ls_lora_cfg_default(&saved);
            saved_rx=ls_lora_is_receiving();packet=true;fallback=!tune_elrs();
            if(fallback) {ls_lora_configure(&saved);if(saved_rx)ls_lora_receive();packet=false;}
            else {elrs_hop_at=now+250000;state(turn,true,LS_TEXT(t_ls_drone_watch_sf5_8_bw812_5k, "SF5..8/BW812.5k preamble only; coding differs from SX1280"));return;}
        }
        if(packet) {
            float level;int flags=ls_lora_activity(&level);
            if(flags<0) {release();state(turn,false,LS_TEXT(t_ls_drone_watch_hf_activity_read_failed, "HF activity read failed"));return;}
            if((flags&3) && valid_level(level)) {
                pulse24(level,now);
                if(!elrs_level || level>elrs_level)elrs_level=level;
            }
            if(now>=elrs_hop_at) {
                ls_drone_watch_elrs24(2400400000u+elrs_channel*1000000u,elrs_sf,elrs_level,now);
                elrs_hop_at=now+250000;
                if(!tune_elrs()) {release();state(turn,false,LS_TEXT(t_ls_drone_watch_hf_parameters_unsupported_retry, "HF parameters unsupported; retry RSSI next slice"));fallback=true;}
            }
            return;
        }
    }
    if(!scan) {
        uint32_t lo=hf?2400000000u:860000000u,hi=hf?2483500000u:930000000u;
        if(ls_lora_scan_begin(lo,hi)!=ESP_OK) {release();state(turn,false,LS_TEXT(t_ls_drone_watch_rssi_sweep_unavailable, "RSSI sweep unavailable"));return;}
        scan=true;
    }
    bool done=false;unsigned n=hf?84:71;
    if(!ls_lora_scan_pass(row,n,&done)) {release();state(turn,false,"RSSI sweep failed");return;}
    state(turn,true,turn==LS_DW_ELRS24?"parameters unsupported; RSSI-burst fallback (not ELRS identity)":
        turn==LS_DW_WIDE24?"sequential RSSI; shapes Wi-Fi cannot have":"RSSI narrow bursts/hop cadence");
    if(done)ls_drone_watch_spectrum(turn,row,n,hf?2400000000u:860000000u,hf?2483500000u:930000000u,esp_timer_get_time());
}

#ifdef ESP_PLATFORM
extern const char _binary_defaults_json_start[],_binary_defaults_json_end[];
static EXT_RAM_BSS_ATTR StackType_t worker_stack[6144/sizeof(StackType_t)];
static StaticTask_t worker_tcb;
static TaskHandle_t worker_task;
static void worker(void *arg) {
    (void)arg;
    bool ok=ls_drone_watch_configure(_binary_defaults_json_start,
        (size_t)(_binary_defaults_json_end-_binary_defaults_json_start)-1);
    if(!ok) {state(LS_DW_ELRS900,false,LS_TEXT(t_ls_drone_watch_embedded_configuration_invalid, "embedded configuration invalid"));vTaskDelete(NULL);return;}
    /* Boot-only SD read, on RF worker, never on render/console tasks. */
    static EXT_RAM_BSS_ATTR char json[4097];
    FILE *f=fopen("/sdcard/drone-watch/settings.json","rb");
    if(f) {size_t n=fread(json,1,sizeof(json),f);bool read_ok=!ferror(f);fclose(f);
        if(!read_ok || !ls_drone_watch_configure(json,n)) {lock();LS_SNPUTS(t_ls_drone_watch_sd_schema_rejected_embedded, view.config, sizeof(view.config), "SD schema rejected; embedded v1 retained");unlock();}}
    for(;;) {
        ls_drone_watch_step(esp_timer_get_time());
        uint32_t p=prefs();bool active=((p&1) && (p&0x7c)) || __atomic_load_n(&legacy,__ATOMIC_ACQUIRE);
        vTaskDelay(pdMS_TO_TICKS(active?5:200));
    }
}
#endif
bool ls_drone_watch_start(void) {
    init();
#ifdef ESP_PLATFORM
    lock();
    if(!worker_task)worker_task=xTaskCreateStaticPinnedToCore(worker,"drone-watch",sizeof(worker_stack),NULL,1,worker_stack,&worker_tcb,0);
    unlock();
    if(worker_task)ls_wireless_wake();
    return worker_task!=NULL;
#else
    return true;
#endif
}
int ls_drone_watch_command(int argc,char **argv) {
    if(argc==2 && (!strcmp(argv[1],"on") || !strcmp(argv[1],"off")))return ls_drone_watch_enable(!strcmp(argv[1],"on"))?0:1;
    if(argc==4 && !strcmp(argv[1],"src")) {
        if(strcmp(argv[3],"on") && strcmp(argv[3],"off"))return 1;
        for(unsigned i=0;i<LS_DW_SOURCES;i++)if(!strcmp(argv[2],ls_drone_watch_source(i)))return ls_drone_watch_source_enable(i,!strcmp(argv[3],"on"))?0:1;
        return 1;
    }
    if(argc>2 || (argc==2 && strcmp(argv[1],"list")))return 1;
    if(argc==2) {
        /* One bounded entry at a time; don't put a 32-entry snapshot on the
         * console's internal stack or hold the lock across console output. */
        for(unsigned i=0;i<LS_DW_ENTRIES;i++) {
            lock();ls_drone_watch_entry_t e=tracks[i].pub;unlock();if(!e.id)continue;
            if(e.link_rate_hz) {
                printf("%s %s %.3f MHz %u Hz %u channels %u hits confidence %u/100\n",
                       ls_drone_watch_source(e.source),e.channel,e.centre_hz/1e6,e.link_rate_hz,
                       e.link_channels,e.link_hits,e.link_score);
                continue;
            }
            LS_PRINTF(t_ls_drone_watch_016llx_s_s_3f, "%016llx %s %s %.3f MHz %.1f %s peak %.1f trend %+.1f dB/10s %.2f hits/s confidence %u\n",
                (unsigned long long)e.id,ls_drone_watch_source(e.source),e.channel,e.centre_hz/1e6,
                e.rssi_dbm,e.calibrated?"dBm":"dB relative",e.peak_dbm,e.db_per_10s,e.hits_per_second,(unsigned)e.confidence);
        }
        printf("elrs24 answers in %u looks",elrs.looks);
        for(unsigned i=0;i<4;i++)printf(" SF%u %u",5+i,elrs.hits[i]);
        lock();const unsigned rows=wide.rows,bins=wide.bins;
        char held[LAP_WIDE_BINS+1];for(unsigned i=0;i<bins;i++)held[i]=(char)('z'+lap_wide_held(&wide,i,LAP_WIDE_BUSY)/4);
        unlock();held[bins]=0;printf("\nwide24 from 2400 MHz, z 0 dBm, a letter 4 dB, %u sweeps: %s\n",rows,held);
    } else {
        ls_drone_watch_status_t s;if(!ls_drone_watch_status(&s))return 1;
        LS_PRINTF(t_ls_drone_watch_drone_watch_s_alerts, "DRONE WATCH %s alerts %s cycle %lu ms; %s\n",s.enabled?"ON":"OFF",s.alerts?"ON":"OFF",(unsigned long)s.cycle_ms,s.config);
        for(unsigned i=0;i<LS_DW_SOURCES;i++)printf("%s: %s %s\n",ls_drone_watch_source(i),s.running[i]?"RUN":"SKIP",s.reason[i]);
    }
    return 0;
}
