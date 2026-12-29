/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "../../../../app-sdk/include/lap_p25_sx.h"
/* StarLight's SX meter spans -128 to -32 dBm. */
static inline float p25_sx_level(float dbm) {
    return dbm<=-128 ? 0 : dbm>=-32 ? 1 : (dbm+128)/96;
}
/* The P25 decoder takes 10 samples/symbol. Keep exact rational phase
 * across arbitrary SPI batches: 48000 / 15625 = 384 / 125. */
typedef struct {
    lap_p25_sx_t edge;
    int z1,z2,prev,phase;
} p25_sx_frontend_t;
static inline int p25_sx_demod(p25_sx_frontend_t *f,int raw,int16_t out[4]) {
    int y=lap_p25_sx_sample(&f->edge,raw);
    int cur=(y+f->z1+f->z2)*2/5;
    f->z2=f->z1;f->z1=y;
    int n=0;
    while(f->phase<384) {
        out[n++]=f->prev+(cur-f->prev)*f->phase/384;
        f->phase+=125;
    }
    f->phase-=384;f->prev=cur;
    return n;
}
