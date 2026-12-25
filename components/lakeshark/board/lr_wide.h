/* A WIDE BAND FROM THE LR2021'S OWN FFT, several looks side by side.
 *
 * The chip's program (lr2021_pram_image.h, entry 9) turns 256 samples into 256
 * half-dB bytes. At 8,000,000 samples a second one look is 32 us of air and
 * 8 MHz across in 31.25 kHz bins. Outside the middle 5.2 MHz the bins fold in
 * what lies beyond, and at -2.667 MHz the converter's own zero stands up to
 * 28 dB out of the noise, so a band is a row of 5.2 MHz looks. A look takes
 * about 2.2 ms, most of it the chip computing: 902 to 928 MHz is seen whole
 * every dozen milliseconds, and what is shorter than that can be missed.
 *
 * Pure arithmetic: no I/O, no ESP-IDF. */
#ifndef LR_WIDE_H
#define LR_WIDE_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#define LR_WIDE_RATE     8000000u
#define LR_WIDE_BIN_HZ   31250u
#define LR_WIDE_LOOK_HZ  5200000u
#define LR_WIDE_LOOKS    17          /* 88 MHz: 2.4 GHz whole, on one front-end calibration */
#define LR_WIDE_MIN_HZ   5000000u    /* a narrower band is better swept */

static inline int lr_wide_looks(uint32_t lo, uint32_t hi)
{
    if (hi <= lo || hi - lo < LR_WIDE_MIN_HZ) return 0;
    const uint32_t n = (hi - lo + LR_WIDE_LOOK_HZ - 1) / LR_WIDE_LOOK_HZ;
    return n <= LR_WIDE_LOOKS ? (int)n : 0;
}
/* Where look k is tuned: the looks stand edge to edge round the middle. */
static inline uint32_t lr_wide_look_hz(uint32_t lo, uint32_t hi, int looks, int k)
{
    return (uint32_t)((int64_t)lo + (hi - lo) / 2 + (2LL * k - looks + 1) * (int64_t)(LR_WIDE_LOOK_HZ / 2));
}
/* Column i of n, spaced as a swept row is: the first on lo, the last on hi. */
static inline uint32_t lr_wide_col_hz(uint32_t lo, uint32_t hi, int n, int i)
{ return lo + (uint32_t)((uint64_t)(hi - lo) * (uint32_t)i / (uint32_t)(n - 1)); }

/* One look's 256 half-dB bytes (FFT order: 0 the middle, 128.. below it) into
 * the columns it covers: acc[i] gets the mean power of the bins under it. */
static inline void lr_wide_add(float *acc, int n, uint32_t lo, uint32_t hi, int looks, int k, const uint8_t *half_db,
                               const float *power)
{
    const int64_t mid = lr_wide_look_hz(lo, hi, looks, k), half = LR_WIDE_LOOK_HZ / 2;
    const int64_t reach = (int64_t)(hi - lo) / (n - 1) / 2;      /* half a column */
    for (int i = 0; i < n; i++) {
        const int64_t off = (int64_t)lr_wide_col_hz(lo, hi, n, i) - mid;
        /* The edge between two looks belongs to the upper one. */
        if (off < (k ? -half : -half - reach) || off >= (k < looks - 1 ? half : half + reach + 1)) continue;
        int a = (int)floor((double)(off - reach) / LR_WIDE_BIN_HZ + 0.5), b = (int)floor((double)(off + reach) / LR_WIDE_BIN_HZ + 0.5);
        if (b > a) b--;                                          /* the next column starts there */
        if (a <= -84) a = -83;
        if (b < a) b = a;
        float p = 0;
        for (int j = a; j <= b; j++) p += power[half_db[j & 255]];
        acc[i] += p / (float)(b - a + 1);
    }
}
#endif
