/* SPDX-License-Identifier: GPL-3.0-only
 * Keeps the sample count honest while a receiver hops. Samples stop for a
 * moment at every move, and how many are missing can only be told by the
 * clock: a block cannot arrive before its last sample was taken, so the
 * earliest arrivals show where the count stands. Counting always goes back to
 * the clock, so an error of one move never adds to the next. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef struct { double rate,low,last,ref,settle; int64_t base,window; uint64_t n; bool have,hopping; } hop_clock_t;
#define HOP_CLOCK_NONE 1e18
static inline void hop_clock_start(hop_clock_t *c,double rate,int64_t now) {
    *c=(hop_clock_t){.rate=rate,.low=HOP_CLOCK_NONE,.last=HOP_CLOCK_NONE,.settle=250,.base=now,.window=now};
}
static inline void hop_clock_samples(hop_clock_t *c,int64_t now,unsigned pairs) {
    c->n+=pairs;
    const double lag=(double)(now-c->base)-(double)c->n*1e6/c->rate;
    if(lag<c->low) c->low=lag;
    if(!c->hopping && now-c->window>=60000) {c->last=c->low;c->low=HOP_CLOCK_NONE;c->window=now;c->have=true;}
}
/* The receiver runs again since now: how many samples to fill in. */
static inline unsigned hop_clock_moved(hop_clock_t *c,int64_t now) {
    if(!c->hopping) {
        c->ref=c->have && c->last<c->low?c->last:c->low;c->hopping=true;
        if(c->ref>=HOP_CLOCK_NONE) {c->ref=(double)(now-c->base)-(double)c->n*1e6/c->rate;}
    } else if(c->low<HOP_CLOCK_NONE) {
        const double e=c->low-c->ref;
        if(e>-3000 && e<3000) c->settle+=.7*e;
    }
    c->low=HOP_CLOCK_NONE;
    const double due=((double)(now-c->base)+c->settle-c->ref)*c->rate*1e-6-(double)c->n;
    const unsigned fill=due<=0?0:due>c->rate?(unsigned)c->rate:(unsigned)(due+.5);
    c->n+=fill;
    return fill;
}
/* The call is over and the receiver stays where it is. */
static inline void hop_clock_rest(hop_clock_t *c,int64_t now) {
    c->hopping=c->have=false;c->low=c->last=HOP_CLOCK_NONE;c->window=now;
}
