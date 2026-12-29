/* SPDX-License-Identifier: GPL-3.0-only
 * SX1262 raw RSSI is a positive magnitude in quarter-dB steps x50.
 * At 15625 samples/s, 256 samples fit inside one mobile DMR burst.
 * Delay the slicer by this much to estimate the carrier from the first
 * burst without letting a single RSSI spike set the level for a call. */
#pragma once
#include <stdint.h>

typedef struct {
    int16_t history[512];
    unsigned at;
    int sum, low, quiet;
} star_dmr_edge_t;

static int16_t star_dmr_edge_sample(star_dmr_edge_t *f, int raw)
{
    const unsigned at = f->at++ & 511;
    const unsigned center = (at + 256) & 511;
    f->history[at] = raw / 50;
    f->sum += f->history[at] - f->history[center];
    if (!(at & 15) && f->at >= 256) {
        const int mean = (f->sum + 128) / 256;
        /* Hold the strongest window across 30 ms gaps. Reacquire after
         * about 66 ms of weaker signal, including when the call ends. */
        if (!f->low || mean < f->low || f->quiet >= 64) f->low = mean;
        f->quiet = mean > f->low + 32 ? f->quiet + 1 : 0;
    }
    if (f->at < 264 || f->low > 460 || f->history[center] > f->low + 80) return 0;

    /* Quadratic equalizer fitted to the SX filter response at two input
     * levels. The strongest window averages about 1.5 dB above center. */
    static const float a[] = {
        .0058f, .2636f, .1999f, -.2965f, -.6527f, -1.0475f,
        -.6778f, -.2245f, .1398f, .2529f, -.0072f
    };
    static const float b[] = {
        -.0218f, -.0675f, -.0569f, -.0108f, .0873f, .1687f,
        .0769f, .0093f, -.0518f, -.0380f, -.0063f
    };
    float y = .2220f;
    for (unsigned j = 0; j < 11; j++) {
        float x = (f->history[(center - 5 + j) & 511] - f->low - 6) * .05f;
        x = x < -1.75f ? -1.75f : x > 3.f ? 3.f : x;
        y += x * (a[j] + x * b[j]);
    }
    return (int16_t)(648.f * (y > 5.5f ? 5.5f : y < -5.5f ? -5.5f : y));
}
