#include "ls_observation.h"
#include <stdbool.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

_Static_assert(sizeof(lap_observation_t)<=96, "observation ABI");
static EXT_RAM_BSS_ATTR ls_obs_point queue[LS_OBS_CAP], live[LS_OBS_CAP];
static atomic_flag ingress=ATOMIC_FLAG_INIT, publication=ATOMIC_FLAG_INIT;
static unsigned head, tail, nlive, pending[5];
static atomic_uint revision, accepted, duplicate, invalid, full, unlocated, evicted, late;

ls_obs_stats ls_obs_counts(void)
{
    return (ls_obs_stats){accepted,duplicate,invalid,full,unlocated,evicted,late};
}

int ls_obs_put(const lap_observation_t *r, uint32_t ms)
{
    if(!r || r->size!=sizeof(*r) || r->version!=1 || !r->reporter ||
       r->source<1 || r->source>LAP_OBS_LOCAL || r->metric<1 || r->metric>LAP_OBS_SNR ||
       ((r->flags&LAP_OBS_LOCATED) && (r->lat_e7 < -900000000 || r->lat_e7>900000000 ||
        r->lon_e7 < -1800000000 || r->lon_e7>1800000000))) {
        invalid++;
        return -1;
    }
    if(!atomic_flag_test_and_set(&ingress)) {
        if(head-tail<LS_OBS_CAP && pending[r->source]<LS_OBS_CAP/2) {
            ls_obs_point *p=&queue[head++%LS_OBS_CAP];
            p->sample=*r;
            p->sample.name[sizeof(r->name)-1]=0;
            p->received_ms=ms;
            pending[r->source]++;
            atomic_flag_clear(&ingress);
            return 0;
        }
        atomic_flag_clear(&ingress);
    }
    full++;
    return -4;
}

/* A small sliding identity window also covers non-consecutive relays.
   Neither the receiving radio nor signal strength identifies a packet. */
typedef struct {
    uint64_t reporter;
    uint32_t boot,seq,subject;
    uint8_t source,metric;
} identity;
static EXT_RAM_BSS_ATTR identity seen[128];
static unsigned cursor;
static bool repeated(const ls_obs_point *p)
{
    const lap_observation_t *r=&p->sample;
    identity id={r->reporter,r->boot,r->seq,r->subject,r->source,r->metric};
    if(!id.seq) {
        id.seq=p->received_ms/1000;
        id.subject^=(uint32_t)r->value ^ r->band ^ r->lat_e7 ^ r->lon_e7;
    }
    for(unsigned i=0;i<128;i++) {
        const identity *q=seen+i;
        if(q->reporter==id.reporter && q->boot==id.boot && q->seq==id.seq &&
           q->subject==id.subject && q->source==id.source && q->metric==id.metric) return true;
    }
    seen[cursor++%128]=id;
    return false;
}

/* Single worker. A failed try on either side defers the turn, never
   consumes the sample. No lock spans I/O, callbacks or projection. */
void ls_obs_step(void)
{
    for(int budget=0;budget<16;budget++) {
        if(atomic_flag_test_and_set(&publication)) return;
        if(atomic_flag_test_and_set(&ingress)) { atomic_flag_clear(&publication); return; }
        if(tail==head) { atomic_flag_clear(&ingress); atomic_flag_clear(&publication); return; }
        ls_obs_point p=queue[tail++%LS_OBS_CAP];
        lap_observation_t *r=&p.sample;
        pending[r->source]--;
        atomic_flag_clear(&ingress);
        bool weather=false;
        if(repeated(&p)) duplicate++;
        else {
            unsigned i=0,oldest=0;
            for(;i<nlive;i++) {
                const lap_observation_t *q=&live[i].sample;
                if(q->reporter==r->reporter && q->source==r->source) break;
                if((int32_t)(live[i].received_ms-live[oldest].received_ms)<0) oldest=i;
            }
            const ls_obs_point *prev=i<nlive ? live+i : NULL;
            if(prev && ((r->utc && prev->sample.utc && r->utc<prev->sample.utc) ||
                (int32_t)(p.received_ms-prev->received_ms)<0)) late++;
            else if(!(r->flags&LAP_OBS_LOCATED) ||
                    (!(r->flags&LAP_OBS_FIXED) && (r->fix_age>15 || r->error_m>100))) unlocated++;
            else {
                p.count=prev ? prev->count+1 : 1;
                if(i==LS_OBS_CAP) { i=oldest; evicted++; }
                else if(i==nlive) nlive++;
                live[i]=p;
                revision++;
                accepted++;
                weather=r->source==LAP_OBS_BEAM && r->metric>=LAP_OBS_TEMP && r->metric<=LAP_OBS_PRESSURE;
            }
        }
        atomic_flag_clear(&publication);
        /* Preserve all metrics in a WX1 sample without enlarging a
           directory record. The general view still shows one pin. */
        extern void ls_wx_observation(const ls_obs_point *) __attribute__((weak));
        if(weather && ls_wx_observation) ls_wx_observation(&p);
    }
}

int ls_obs_snapshot(ls_obs_point *out, unsigned *rev)
{
    if(*rev==revision || atomic_flag_test_and_set(&publication)) return -1;
    int count=nlive;
    memcpy(out,live,nlive*sizeof(*live));
    *rev=revision;
    atomic_flag_clear(&publication);
    return count;
}

#if !defined(ESP_PLATFORM) || CONFIG_LS_DEV_CONSOLE
/* Explicit, volatile and excluded from learning. No card, network or radio. */
void ls_obs_replay(unsigned scene,uint32_t ms)
{
    if(!scene || scene>4) return;
    lap_observation_t r={.size=sizeof(r),.version=1,.source=LAP_OBS_BEAM,
        .metric=LAP_OBS_WIFI,.flags=LAP_OBS_LOCATED|LAP_OBS_REPLAY|LAP_OBS_UNVERIFIED,
        .reporter=0x17B1,.seq=ms,.lat_e7=407904000,.lon_e7=-740247000,
        .band=6,.value=-710,.error_m=18,.fix_age=2,.name="T-BEAM 1W2"};
#ifndef ESP_PLATFORM
    if(!getenv("LSSIM_NYC")) {
        r.lat_e7=409417042; r.lon_e7=-737973750;
        if(scene==4) { r.lat_e7=409099535; r.lon_e7=-737793750; scene=2; }
    }
#endif
    if(scene==4) { r.lat_e7=407599000; r.lon_e7=-740067000; scene=2; }
    ls_obs_put(&r,ms-(scene==3?90000:0));
    if(scene==2) {
        r.source=LAP_OBS_MT; r.reporter=0x2102; r.metric=LAP_OBS_TEMP; r.value=1840;
        memcpy(r.name,"PINE MT",8);
        ls_obs_put(&r,ms);
        r.source=LAP_OBS_MC; r.reporter=0x5505; r.metric=LAP_OBS_FIX;
        memcpy(r.name,"RIDGE MC",9);
        ls_obs_put(&r,ms);
    }
    r.reporter=0xFF; r.flags=LAP_OBS_REPLAY;
    memcpy(r.name,"NO FIX",7);
    ls_obs_put(&r,ms);
}
#endif
