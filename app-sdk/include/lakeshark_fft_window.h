/* Two adjacent power sums give a 50% overlap without subtracting loud
 * bins from a running float sum. Keep a zeroed window per receiver and
 * clear it when tuning. All times are monotonic microseconds. */
#ifndef LAKESHARK_FFT_WINDOW_H
#define LAKESHARK_FFT_WINDOW_H
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

typedef struct {
    float power[2][256];
    uint32_t count[2];
    unsigned current;
    int64_t start;
} lap_fft_window_t;

/* Feed one FFT in natural bin order. lut converts the instrument's 8-bit
 * codes to linear power. On true, copy the sum before the next call. */
static inline bool lap_fft_feed(lap_fft_window_t *w, const uint8_t codes[256],
                                const float lut[256], int64_t us, uint32_t hop_us)
{
    unsigned i = w->current;
    if (!w->count[i] && !w->count[i ^ 1]) w->start = us;
    if (!w->count[i]) memset(w->power[i], 0, sizeof(w->power[i]));
    for (unsigned k = 0; k < 256; ++k) w->power[i][k] += lut[codes[k]];
    ++w->count[i];
    if (us - w->start < hop_us) return false;
    w->start = us;
    w->current ^= 1;
    return w->count[i ^ 1] != 0;
}

/* Finish a hop even if a busy reader has to skip this picture. */
static inline uint32_t lap_fft_sum(lap_fft_window_t *w, float *sum)
{
    if (sum) for (unsigned k = 0; k < 256; ++k)
        sum[k] = w->power[0][k] + w->power[1][k];
    uint32_t frames = w->count[0] + w->count[1];
    w->count[w->current] = 0;
    return frames;
}

/* Convert a private copy in place to low frequency first, 0..1 over
 * the 100 dB below full scale. Each frame sums segments powers. */
static inline void lap_fft_levels(float sum[256], uint32_t frames, unsigned segments, float full_db)
{
    for (unsigned k = 0; k < 128; ++k) {
        float pair[2] = {sum[k + 128], sum[k]};
        for (unsigned j = 0; j < 2; ++j) {
            float p = pair[j] / ((float)frames * segments);
            float v = (10.0f * log10f(p > 1e-3f ? p : 1e-3f) - full_db + 100.0f) / 100.0f;
            sum[k + j * 128] = v < 0 ? 0 : v > 1 ? 1 : v;
        }
    }
}
#endif
