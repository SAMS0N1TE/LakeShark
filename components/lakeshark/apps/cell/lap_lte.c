/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../../../app-sdk/lib/lap_lte.h"
#include "lte_resample.h"
#include <math.h>

#define NARROW 1920000u
#define ROOM 1966u
static size_t scratch(void)
{
    size_t sync=lte_looks_workspace_size(),filter=lte_resample_workspace_size();
    return sync>filter?sync:filter;
}
size_t lap_lte_workspace_size(void){return scratch()+2*ROOM;}

typedef struct { lte_sync_yield_fn fn; void *arg; bool stopped; } stop_t;
static bool cancelled(void *arg)
{
    stop_t *s=arg;
    if(s->fn && s->fn(s->arg))s->stopped=true;
    return s->stopped;
}

bool lap_lte_recording(lte_looks_t *out,const uint8_t *iq,size_t pairs,uint32_t rate,
                       void *workspace,size_t bytes,lte_sync_yield_fn cancel,void *arg)
{
    if(!out)return false;
    lte_looks_begin(out);
    if(!iq || !workspace || bytes<lap_lte_workspace_size() || pairs>2000000 ||
       (rate!=NARROW && (rate<2000000 || rate>20000000)))return false;
    /* Cut before filtering. Each burst has its own DC, gain and margins.
       At 16 MS/s this is exactly 16380 pairs. Vary the gap so a periodic
       frame never falls on the same cut throughout a short recording. */
    const size_t chunk=(uint64_t)rate*16380/16000000;
    if(pairs<2*chunk)return false;
    uint8_t *converted=(uint8_t *)workspace+scratch();
    uint32_t seed=71;
    stop_t stop={cancel,arg,false};
    for(size_t at=0;at+chunk<=pairs;) {
        const uint8_t *raw=iq+2*at;
        size_t n=chunk;
        double first=at;
        float gain_db=0;
        if(rate!=NARROW) {
            n=lte_resample_u8(raw,chunk,rate,converted,ROOM,workspace,cancelled,&stop);
            if(!n)goto failed;
            gain_db=20*log10f(lte_resample_scale(workspace));
            first+=lte_resample_input_position(0,rate);
            raw=converted;
        }
        lte_looks_add(out,raw,n,first*1e6/rate,workspace,LTE_SYNC_FDD|LTE_SYNC_TDD,0,40000,cancelled,&stop);
        if(stop.stopped)goto failed;
        for(unsigned i=0;i<out->n;i++)
            if(out->cell[i].last==out->looks)out->cell[i].sss_dbfs-=gain_db;
        seed=1664525u*seed+1013904223u;
        at+=chunk;
        size_t gap=(uint64_t)(seed>>25)*rate/1000000u;
        if(at+gap+chunk<=pairs)at+=gap;
    }
    return true;
failed:
    lte_looks_begin(out);
    return false;
}
