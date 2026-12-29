/* SPDX-License-Identifier: GPL-3.0-only
 * SX1262 experimental sign I/Q. One byte is four complex samples at
 * 62.5 kHz, oldest in the low bits. A 5.5 kHz tuning offset moves
 * most of the limiter harmonics away from the DMR baseband. */
#pragma once
#include <stdint.h>
#include <math.h>

typedef struct {
    int8_t re[64], im[64];
    unsigned head;
    float prev_i, prev_q, hz1, hz2;
} star_dmr_iq_t;

static int16_t star_dmr_iq_sample(star_dmr_iq_t *s, unsigned packed)
{
    /* Hamming lowpass, 3800 Hz cutoff, translated to +5500 Hz.
     * Compute only the decimated outputs, one every four inputs. */
    static const float taps[][2] = {
        { 0.00007790f,  0.00123819f},
        {-0.00055754f,  0.00104506f},
        {-0.00087285f,  0.00050883f},
        {-0.00050895f, -0.00001279f},
        { 0.00047425f,  0.00030940f},
        { 0.00101593f,  0.00215895f},
        {-0.00055498f,  0.00488617f},
        {-0.00483521f,  0.00615330f},
        {-0.00979661f,  0.00359669f},
        {-0.01154682f, -0.00235343f},
        {-0.00784186f, -0.00736400f},
        {-0.00164499f, -0.00608817f},
        {-0.00065830f,  0.00221386f},
        {-0.01141253f,  0.01018965f},
        {-0.03169267f,  0.00563391f},
        {-0.04815457f, -0.01906574f},
        {-0.04323260f, -0.05795874f},
        {-0.00804350f, -0.09120424f},
        { 0.04811788f, -0.09592187f},
        { 0.10011494f, -0.06178398f},
        { 0.12124222f,  0.00000000f},
        { 0.10011494f,  0.06178398f},
        { 0.04811788f,  0.09592187f},
        {-0.00804350f,  0.09120424f},
        {-0.04323260f,  0.05795874f},
        {-0.04815457f,  0.01906574f},
        {-0.03169267f, -0.00563391f},
        {-0.01141253f, -0.01018965f},
        {-0.00065830f, -0.00221386f},
        {-0.00164499f,  0.00608817f},
        {-0.00784186f,  0.00736400f},
        {-0.01154682f,  0.00235343f},
        {-0.00979661f, -0.00359669f},
        {-0.00483521f, -0.00615330f},
        {-0.00055498f, -0.00488617f},
        { 0.00101593f, -0.00215895f},
        { 0.00047425f, -0.00030940f},
        {-0.00050895f,  0.00001279f},
        {-0.00087285f, -0.00050883f},
        {-0.00055754f, -0.00104506f},
        { 0.00007790f, -0.00123819f},
    };
    for(unsigned k=0;k<4;k++,packed>>=2) {
        unsigned at=s->head++ & 63;
        s->re[at]=(packed&1)?1:-1;
        s->im[at]=(packed&2)?1:-1;
    }
    float i=0,q=0;
    for(unsigned k=0;k<sizeof(taps)/sizeof(taps[0]);k++) {
        unsigned at=(s->head-1-k)&63;
        float re=s->re[at],im=s->im[at];
        i+=re*taps[k][0]-im*taps[k][1];
        q+=re*taps[k][1]+im*taps[k][0];
    }
    float cross=q*s->prev_i-i*s->prev_q;
    float dot=i*s->prev_i+q*s->prev_q;
    s->prev_i=i; s->prev_q=q;
    /* De-rotate by 5500 / 15625 turns per output sample. */
    float x=-0.59790498f*dot+0.80156698f*cross;
    float y=-0.59790498f*cross-0.80156698f*dot;
    float hz=x==0 && y==0 ? 0 : 2486.796f*atan2f(y,x);
    /* Smooth the discriminator after the wider complex filter so
     * individual sign errors do not move an inner symbol across a cut. */
    float filtered=0.2f*(hz+s->hz2)+0.6f*s->hz1;
    s->hz2=s->hz1;
    s->hz1=hz;
    return (int16_t)filtered;
}
