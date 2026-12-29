/* Receive centre is a transient view request. Only the IQ worker owns
   the tuner and oscillator. Nothing here persists a dial or changes mode. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <math.h>

typedef struct { float re, im; } fm_rotor_t;

static inline bool fm_in_band(int64_t offset, unsigned rate)
{
    return offset >= -(int64_t)rate/2 && offset < (int64_t)rate/2;
}

static inline int fm_limit_sample(int v, int scale)
{
    return v < -scale ? -scale : v >= scale ? scale-1 : v;
}

/* Rotate the carrier to zero before the original channel filter. One
   sin/cos pair per block. Keep phase across reads, including short reads. */
static inline void fm_translate_block(fm_rotor_t *osc, uint8_t *out, const uint8_t *in,
                                size_t len, int offset, unsigned rate, bool signed16, bool signed8)
{
    const float a = -6.28318530718f * offset / rate;
    const float c = cosf(a), s = sinf(a);
    float x = osc->re, y = osc->im;
    if (x == 0 && y == 0) x = 1;
    const size_t step = signed16 ? 4 : 2;
    for (size_t j=0; j+step<=len; j+=step) {
        const float i = signed16 ? (int16_t)(in[j] | in[j+1]<<8) : signed8 ? (int8_t)in[j] : in[j]-127.5f;
        const float q = signed16 ? (int16_t)(in[j+2] | in[j+3]<<8) : signed8 ? (int8_t)in[j+1] : in[j+1]-127.5f;
        const float u = i*x-q*y, v = i*y+q*x;
        if (signed16) {
            int re = fm_limit_sample((int)u,32768), im = fm_limit_sample((int)v,32768);
            out[j] = re; out[j+1] = re>>8; out[j+2] = im; out[j+3] = im>>8;
        } else if (signed8) {
            out[j] = (uint8_t)fm_limit_sample((int)u,128);
            out[j+1] = (uint8_t)fm_limit_sample((int)v,128);
        } else {
            out[j] = fm_limit_sample((int)(u+128)-128,128)+128;
            out[j+1] = fm_limit_sample((int)(v+128)-128,128)+128;
        }
        float next = x*c-y*s;
        y = y*c+x*s;
        x = next;
        if (!(j & 511)) {
            float k = 1.5f - .5f*(x*x+y*y);
            x *= k; y *= k;
        }
    }
    osc->re=x; osc->im=y;
}

static inline void fm_translate(fm_rotor_t *osc, uint8_t *out, const uint8_t *in,
                                size_t len, int offset, unsigned rate, bool signed16)
{
    fm_translate_block(osc,out,in,len,offset,rate,signed16,false);
}

#if defined(ESP_PLATFORM) || defined(LSSIM_AIR) || defined(FM_PAN_WORKER)
bool fm_pan_request(uint32_t dial, int offset, bool moving);
#else
static inline bool fm_pan_request(uint32_t dial, int offset, bool moving)
{
    (void)dial; (void)offset; (void)moving;
    return false;
}
#endif
