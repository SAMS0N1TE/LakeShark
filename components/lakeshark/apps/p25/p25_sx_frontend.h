/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
/* SX1262 I/Q at 31250 S/s to the decoder's 48 kHz discriminator input. */
enum { P25_SX_TAPS = 33 };
typedef struct {
    float taps[P25_SX_TAPS], i[2*P25_SX_TAPS], q[2*P25_SX_TAPS];
    float last_i,last_q,box[5],hiss[3],noise,prev;
    unsigned at,box_at;
    int phase;
} p25_sx_frontend_t;
static inline void p25_sx_init(p25_sx_frontend_t *f) {
    *f=(p25_sx_frontend_t){.noise=1.0e8f};
    float sum=0;
    for(int k=0;k<P25_SX_TAPS;k++) {
        float t=k-(P25_SX_TAPS-1)/2,x=6.2831853f*5800.f/31250.f*t;
        f->taps[k]=(.54f-.46f*cosf(6.2831853f*k/(P25_SX_TAPS-1)))*(t==0?1.f:sinf(x)/x);
        sum+=f->taps[k];
    }
    for(int k=0;k<P25_SX_TAPS;k++)f->taps[k]/=sum;
}
/* 0 to 1 from the hiss above the channel: 0 is noise, 1 is full quieting. */
static inline float p25_sx_level(const p25_sx_frontend_t *f) {
    float db=82.f-4.3429448f*logf(f->noise+1.f);
    return db<=0 ? 0 : db>=40.f ? 1 : db/40.f;
}
static inline int p25_sx_demod(p25_sx_frontend_t *f,int raw_i,int raw_q,int16_t out[4]) {
    unsigned at=f->at;
    f->i[at]=f->i[at+P25_SX_TAPS]=raw_i;
    f->q[at]=f->q[at+P25_SX_TAPS]=raw_q;
    at=f->at=at+1u==P25_SX_TAPS?0u:at+1u;
    float i=0,q=0;
    for(int k=0;k<P25_SX_TAPS;k++) { i+=f->taps[k]*f->i[at+k];q+=f->taps[k]*f->q[at+k]; }
    float cross=f->last_i*q-f->last_q*i,dot=f->last_i*i+f->last_q*q;
    f->last_i=i;f->last_q=q;
    float hz=cross==0 && dot==0 ? 0 : 4973.592f*atan2f(cross,dot);
    float bend=hz-3*f->hiss[0]+3*f->hiss[1]-f->hiss[2];
    f->hiss[2]=f->hiss[1];f->hiss[1]=f->hiss[0];f->hiss[0]=hz;
    f->noise+=.0016f*(bend*bend-f->noise);
    f->box[f->box_at]=hz<-5000?-5000:hz>5000?5000:hz;
    f->box_at=(f->box_at+1)%5;
    float cur=(f->box[0]+f->box[1]+f->box[2]+f->box[3]+f->box[4])*.4f;
    int n=0;
    /* 48000 / 31250 = 192 / 125, exact across reads. */
    while(f->phase<192) {
        out[n++]=(int16_t)(f->prev+(cur-f->prev)*f->phase*(1.f/192.f));
        f->phase+=125;
    }
    f->phase-=192;f->prev=cur;
    return n;
}
