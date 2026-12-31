/* DECT bursts for tests and pictures: a slot's bits as EN 300 175 lays them
   out, and a GFSK path with noise and a carrier that is off, sliced back to
   the hard bits a receiver chip hands over. The B-field is random filler. */
#ifndef DECT_MAKE_H
#define DECT_MAKE_H
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "ls_dect.h"

static uint32_t dm_rnd_s = 0x1234567u;
static inline uint32_t dm_rnd(void) { dm_rnd_s ^= dm_rnd_s << 13; dm_rnd_s ^= dm_rnd_s >> 17; dm_rnd_s ^= dm_rnd_s << 5; return dm_rnd_s; }
static inline float dm_gauss(void)
{
    const float u = ((float)(dm_rnd() >> 8) + 1) / 16777217.0f, v = (float)(dm_rnd() >> 8) / 16777216.0f;
    return sqrtf(-2 * logf(u)) * cosf(6.2831853f * v);
}

/* Header with this TA, the tail, the CRC. */
static inline uint64_t dm_afield(unsigned ta, uint64_t tail)
{
    const uint64_t a48 = ((uint64_t)((ta << 5) | (1u << 1)) << 40) | (tail & 0xFFFFFFFFFFull);
    return (a48 << 16) | ls_dect_rcrc(a48);
}
static inline uint64_t dm_static(int slot, unsigned cars, int cn)
{
    return ((uint64_t)(slot / 12) << 36) | ((uint64_t)(slot % 12) << 32) | ((uint64_t)cars << 16) | ((uint64_t)cn << 8);
}
static inline uint64_t dm_caps(uint16_t hlc) { return (3ull << 36) | (0x10800ull << 16) | hlc; }

/* One bit a byte. */
#define DM_BURST 420
static inline void dm_burst(uint8_t bit[DM_BURST], bool pp, uint64_t a)
{
    const uint32_t s = pp ? LS_DECT_S_PP : LS_DECT_S_RFP;
    for (int i = 0; i < 32; i++) bit[i] = (s >> (31 - i)) & 1;
    for (int i = 0; i < 64; i++) bit[32 + i] = (a >> (63 - i)) & 1;
    for (int i = 96; i < DM_BURST; i++) bit[i] = dm_rnd() & 1;
}

/* Through the air and a frequency discriminator: `n` bits at `dev` Hz with the
   Gaussian filter of BT 0.5, the carrier off by `off` Hz, noise of `cn` dB
   below the carrier in the receiver's 1.5 MHz, sampled 8 times a bit, `late` of
   a bit off the middle. Slices in place. */
static inline void dm_air(uint8_t *bit, int n, float dev, float off, float cn, float late)
{
    enum { SPS = 8, SPAN = 3 * SPS };
    const float fs = (float)LS_DECT_BPS * SPS, sig = sqrtf(logf(2)) / (6.2831853f * 0.5f) * SPS;
    float g[2 * SPAN + 1], sum = 0;
    for (int i = -SPAN; i <= SPAN; i++) sum += g[i + SPAN] = expf(-0.5f * i * i / (sig * sig));
    const int m = n * SPS;
    float *f = calloc((size_t)m, sizeof(float)), *re = malloc((size_t)m * sizeof(float)), *im = malloc((size_t)m * sizeof(float));
    for (int i = 0; i < m; i++) {
        float a = 0;
        for (int k = -SPAN; k <= SPAN; k++) { const int j = i + k; a += g[k + SPAN] * (bit[(j < 0 ? 0 : j >= m ? m - 1 : j) / SPS] ? 1 : -1); }
        f[i] = a / sum;
    }
    /* noise over all of fs, so that a 1.5 MHz filter (here seven samples' mean) leaves `cn` */
    const float nz = powf(10, -cn / 20) * sqrtf(0.5f * fs / 1.5e6f);
    double ph = 0;
    for (int i = 0; i < m; i++) { ph += 6.283185307 * (f[i] * dev + off) / fs; re[i] = (float)cos(ph) + nz * dm_gauss(); im[i] = (float)sin(ph) + nz * dm_gauss(); }
    float pr = 0, pi = 0;
    for (int i = 0; i < m; i++) {                    /* f: the angle from sample to sample after the filter */
        float r = 0, q = 0;
        for (int k = 0; k < 7; k++) { const int j = i - k + 3; if (j >= 0 && j < m) { r += re[j]; q += im[j]; } }
        f[i] = atan2f(q * pr - r * pi, r * pr + q * pi);
        pr = r; pi = q;
    }
    for (int i = 0; i < n; i++) {
        float s = 0;
        for (int k = -2; k <= 3; k++) { const int j = i * SPS + SPS / 2 + k + (int)lroundf(late * SPS); if (j >= 0 && j < m) s += f[j]; }
        bit[i] = s > 0;
    }
    free(f); free(re); free(im);
}

/* Bits into a stream of bytes at bit `at`, the first bit on the air on top. */
static inline void dm_place(uint8_t *d, size_t at, const uint8_t *bit, int n)
{
    for (int i = 0; i < n; i++, at++) d[at >> 3] = (uint8_t)((d[at >> 3] & ~(0x80u >> (at & 7))) | (bit[i] ? 0x80u >> (at & 7) : 0));
}
#endif
