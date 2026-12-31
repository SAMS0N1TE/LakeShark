/* A band swept 200 kHz at a time, one transform a tune: where each tune
   listens and which points of the row its bins paint. Pure, so the bench
   puts carriers through it. */
#ifndef FM_SWEEP_H
#define FM_SWEEP_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define FM_SWEEP_STEP_HZ   200000u   /* what one tune is trusted for         */
/* The dongle listens this far above the middle of its 200 kHz. The bins at
   its own centre are the receiver's, not the air's, and are left out; with
   the middle itself there, they sat on 118.1, 118.3, 118.5 and so on, and a
   carrier on one of those channels was not in the sweep at all. No channel
   raster comes near 1.6 to 4.6 kHz over a multiple of 100 kHz. */
#define FM_SWEEP_ASIDE_HZ  3100
#define FM_SWEEP_DC_GUARD  3         /* bins to either side of the centre    */

static inline int fm_sweep_tunes(uint32_t lo, uint32_t hi)
{
    return hi > lo ? (int)((hi - lo + FM_SWEEP_STEP_HZ - 1) / FM_SWEEP_STEP_HZ) : 1;
}
static inline uint32_t fm_sweep_tune_hz(uint32_t lo, int i)
{
    return lo + FM_SWEEP_STEP_HZ / 2 + (uint32_t)i * FM_SWEEP_STEP_HZ + FM_SWEEP_ASIDE_HZ;
}
/* Points in the row: as many as asked for, none narrower than a bin. */
static inline int fm_sweep_points(uint32_t lo, uint32_t hi, uint32_t rate, int fft, int most)
{
    const uint32_t bin = rate / (uint32_t)fft, fit = hi > lo ? (hi - lo) / (bin ? bin : 1) : 1;
    return fit < 1 ? 1 : fit < (uint32_t)most ? (int)fit : most;
}

/* Tune `i`'s spectrum, `fft` bins of dB with the lowest first, into the row's
   points. A point keeps the loudest bin in it, from this sweep alone: the
   tune a point begins in clears it. The bins of the guard take the line
   between their neighbours, so no column is left empty. `db` is written to.
   The loudest bin comes back in *peak and *peak_hz when it beats *peak. */
static inline void fm_sweep_paint(float *row, int points, uint32_t lo, uint32_t hi, int i,
                                  float *db, int fft, uint32_t rate,
                                  float floor_db, float top_db, float *peak, uint32_t *peak_hz)
{
    if (hi <= lo || points < 1) return;
    const int64_t span = hi - lo, from = (int64_t)i * FM_SWEEP_STEP_HZ, to = from + FM_SWEEP_STEP_HZ;
    for (int b = 0; b < points; b++) {
        const int64_t f = b * span / points;
        if (f >= from && f < to) row[b] = 0.0f;
    }
    const int mid = fft / 2, a = mid - FM_SWEEP_DC_GUARD - 1, z = mid + FM_SWEEP_DC_GUARD + 1;
    for (int j = a + 1; j < z; j++) db[j] = db[a] + (db[z] - db[a]) * (float)(j - a) / (float)(z - a);
    for (int j = 0; j < fft; j++) {
        const int64_t f = from + FM_SWEEP_STEP_HZ / 2 + FM_SWEEP_ASIDE_HZ + ((int64_t)(j - mid) * (int64_t)rate) / fft;
        if (f < from || f >= to || f >= span) continue;
        float v = (db[j] - floor_db) / (top_db - floor_db);
        v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
        const int b = (int)(f * points / span);
        if (v > row[b]) row[b] = v;
        if (v > *peak && (j <= a || j >= z)) { *peak = v; *peak_hz = (uint32_t)(lo + f); }
    }
}
#ifdef __cplusplus
}
#endif
#endif
