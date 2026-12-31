/* A NARROW BAND FROM ONE CAPTURE OF THE LR2021, transformed here.
 *
 * The chip brings every capture to the same strength in 6 bits: a carrier in
 * a look pulls the noise beside it down, by 4 to 8 dB on the bench, and a
 * band made of three looks showed three grounds with hard edges. So a band
 * that fits into one capture is heard whole in each: 4096 samples, windowed
 * blocks of 1024 or 2048 half over each other, one point to a column. How far
 * the noise was pulled down says by how much the row has to go up again.
 *
 * Two tunings in turn, ten points apart, so what the converter leaves at zero
 * is under another column each time and never shown.
 *
 * Pure arithmetic: no I/O, no ESP-IDF. */
#ifndef LR_FINE_H
#define LR_FINE_H
#include "lr_wide.h"
#include <stdlib.h>

#define LR_FINE_SAMPLES 4096          /* the capture bank whole: 8 KB of I/Q */
#define LR_FINE_MAX     2048
#define LR_FINE_OFF     5             /* points either side of the middle */
/* Noise alone in such a capture, counts squared a sample: gain step 13,
   the same at every rate from 125 k to 3.3 M. */
#define LR_FINE_QUIET   72.0f

typedef struct {
    lr_wide_plan_t p;
    int n, shots;
    bool ready;
    float re[LR_FINE_MAX], im[LR_FINE_MAX], c[LR_FINE_MAX / 2], s[LR_FINE_MAX / 2];
    float one[LR_WIDE_COLS], bin[LR_FINE_MAX], acc[LR_WIDE_COLS];
    uint8_t got[LR_WIDE_COLS];
} lr_fine_run_t;

static inline bool lr_fine_plan(lr_fine_run_t *r, uint32_t lo, uint32_t hi, int cols)
{
    if (hi <= lo || cols < 64 || cols > LR_WIDE_COLS) return false;
    const float span = (float)(hi - lo);
    for (int n = LR_FINE_MAX; n >= 1024; n /= 2) {
        const float rate = span * (float)n / (float)cols;
        if (rate > (n == LR_FINE_MAX ? 1500000.0f : (float)LR_WIDE_RATE_MAX) || rate < 65000) continue;
        /* The narrowest filter the band fits into with room at its slopes, and
           the rate still above its width. */
        uint8_t code = 0;
        float best = rate;
        for (int c = 0; c < 256; c++) {
            const int d = (c >> 3) & 7, e = c & 7;
            if (d > 4 || (e && d < 2)) continue;
            const float w = lr_wide_filter_hz((uint8_t)c), off = fabsf(rate / 1.12f - w);
            if (w > rate || w < span * 1.2f || off >= best) continue;
            best = off; code = (uint8_t)c;
        }
        if (best >= rate) continue;
        r->p = (lr_wide_plan_t){ .lo = lo, .hi = hi, .rate = (uint32_t)(rate + 0.5f), .cols = cols, .per = 1, .looks = 1, .code = code };
        r->n = n;
        return true;
    }
    return false;
}
static inline void lr_fine_row(lr_fine_run_t *r)
{
    r->shots = 0;
    memset(r->acc, 0, sizeof(r->acc)); memset(r->got, 0, sizeof(r->got));
}
static inline void lr_fine_start(lr_fine_run_t *r)
{
    for (int i = 0; i < r->n / 2; i++) {
        r->c[i] = cosf(6.2831853f * (float)i / (float)r->n);
        r->s[i] = -sinf(6.2831853f * (float)i / (float)r->n);
    }
    lr_fine_row(r);
}
/* The column the next capture is tuned to, and its frequency. */
static inline int lr_fine_mid(const lr_fine_run_t *r, unsigned shot)
{ return r->p.cols / 2 + (shot & 1 ? LR_FINE_OFF : -LR_FINE_OFF); }
static inline uint32_t lr_fine_hz(const lr_fine_run_t *r, unsigned shot)
{ return r->p.lo + (uint32_t)(((uint64_t)(r->p.hi - r->p.lo) * (2u * (unsigned)lr_fine_mid(r, shot) + 1u)) / (2u * (unsigned)r->p.cols)); }

static inline void lr_fine_fft(lr_fine_run_t *r)
{
    float *re = r->re, *im = r->im;
    const int n = r->n;
    for (int half = 1, step = n / 2; half < n; half *= 2, step /= 2)
        for (int k = 0; k < half; k++) {
            const float c = r->c[k * step], s = r->s[k * step];
            for (int a = k; a < n; a += 2 * half) {
                const int b = a + half;
                const float x = re[b] * c - im[b] * s, y = re[b] * s + im[b] * c;
                re[b] = re[a] - x; im[b] = im[a] - y; re[a] += x; im[a] += y;
            }
        }
}
/* One capture, tuned as lr_fine_hz(shot) said, into the row. */
static inline void lr_fine_add(lr_fine_run_t *r, unsigned shot, const int8_t *iq)
{
    const int n = r->n, blocks = 2 * LR_FINE_SAMPLES / n - 1, mid = lr_fine_mid(r, shot), cols = r->p.cols;
    int bits = 0;
    while ((1 << bits) < n) bits++;
    memset(r->bin, 0, (size_t)n * sizeof(float));
    for (int b = 0; b < blocks; b++) {
        const int8_t *x = iq + b * n;
        for (int i = 0, j = 0; i < n; i++) {
            const float w = 0.5f - 0.5f * (i < n / 2 ? r->c[i] : -r->c[i - n / 2]);
            r->re[j] = w * x[2 * i]; r->im[j] = w * x[2 * i + 1];
            int bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j |= bit;
        }
        lr_fine_fft(r);
        for (int i = 0; i < n; i++) r->bin[i] += r->re[i] * r->re[i] + r->im[i] * r->im[i];
    }
    /* A low rank of all that passes the filter, the band's neighbours too:
       with noise alone it is where the quiet capture has it. */
    float low[96];
    const float reach = lr_wide_filter_hz(r->p.code) * 0.42f / (float)r->p.rate * (float)n;
    for (int i = 0; i < 96; i++) low[i] = r->bin[(int)((float)i * reach / 47.5f - reach) & (n - 1)];
    const float floor = lr_wide_rank(low, 96, 1, 25);
    const float quiet = LR_FINE_QUIET * 0.375f * (float)n * (float)blocks * (blocks < 5 ? 0.62f : 0.74f);
    const float up = floor > 0 && floor < quiet ? quiet / floor : 1;
    const float scale = (up < 1000 ? up : 1000) / (0.25f * (float)n * (float)n * (float)blocks);
    for (int i = 0; i < cols; i++) {
        if (abs(i - mid) <= 2 || r->got[i] == 255) continue;
        r->acc[i] += r->bin[(i - mid) & (n - 1)] * scale;
        r->got[i]++;
    }
    r->shots++;
}
/* The row in dBm for a carrier: `scale` is what one count squared stands for. */
static inline void lr_fine_dbm(const lr_fine_run_t *r, float scale, float *dbm)
{
    for (int i = 0; i < r->p.cols; i++)
        if (r->got[i] && r->acc[i] > 0) dbm[i] = 10.0f * log10f(r->acc[i] / (float)r->got[i]) + scale;
}
#endif
