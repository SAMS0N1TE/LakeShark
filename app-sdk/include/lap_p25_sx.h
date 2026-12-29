/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>
enum { LAP_P25_SX_BW=29300, LAP_P25_SX_EDGE=15515, LAP_P25_SX_RATE=15625 };
typedef struct { float dc,older,last; int jump; } lap_p25_sx_t;
/* SX direct RSSI slope, in 0.5 dB steps x100. A one-symbol quadratic
 * equalizer compensates curvature near the filter edge and loss at
 * transitions. Coefficients fitted to measured LR C4FM levels, with
 * one sample lookahead. The shared decoder estimates the final offset
 * and gain independently for each sync. */
static inline int16_t lap_p25_sx_sample(lap_p25_sx_t *f,int raw) {
    if(!raw)return 0;
    if(!f->dc)f->dc=raw;
    float diff=raw-f->dc;
    f->jump=(diff>2000.f || diff< -2000.f)?f->jump+1:0;
    if(f->jump>=12) {
        f->dc=raw;f->jump=0;f->last=f->older=diff=0;
    }
    f->dc+=diff*.0006f;
    float a=f->older,z=f->last,b=diff*.001f;
    b=b< -2.5f?-2.5f:b>2.5f?2.5f:b;
    f->older=z;f->last=b;
    float v=b*(-.95f-.40f*b+.28f*z-.17f*a)+z*(4.83f+.92f*z+.41f*a)
           -a*(1.08f+.58f*a)-.22f;
    return (int16_t)(600.f*(v>6.f?6.f:v< -6.f?-6.f:v));
}
