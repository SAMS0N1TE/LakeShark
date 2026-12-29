/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "../include/lakeshark_app.h"
#include <math.h>
/* 512 complex samples at 16 MS/s per point. Require a real transition,
 * reject clipping, and discard the incomplete tail rather than pad it. */
static inline bool lap_c6_envelope(lap_c6_tx_t *p, const int16_t *iq,
                                   const lap_c6_look_t *l,float *span)
{
    if(!p || !p->channel || p->channel>13 || !iq || !l || l->clipped || l->rate_hz!=16000000 || l->pairs!=LAP_C6_PAIRS ||
       l->center_hz!=(2407u+5u*p->channel)*1000000u)return false;
    float db[31],lo=100,hi=-200;
    for(int i=0;i<31;i++){
        uint64_t sum=0;
        for(int j=0;j<1024;j++,iq++)sum+=(uint32_t)((int)*iq * *iq);
        db[i]=4.3429448f*logf(1+(float)sum);
        if(db[i]>hi)hi=db[i];
        if(db[i]<lo)lo=db[i];
    }
    if(hi-lo<10)return false;
    for(int i=0;i<31;i++)p->envelope[i]=(uint8_t)fminf(24,hi-db[i]+0.5f);
    p->steps=1;
    p->packet_bytes=p->power_dbm=0;
    p->count=31;
    p->dwell_us=992;
    if(span)*span=hi-lo;
    return true;
}
