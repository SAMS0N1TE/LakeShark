/* Made samples (IQ8, an app's or bits_mod.c's) as frequency steps. A recording
   off the air goes through rec_lr_iq_steps instead, which knows about noise. */
#include "ls_freq_tx.h"
#include <math.h>

size_t ls_freq_from_iq8(const int8_t *iq, size_t pairs, uint32_t rate, int16_t *out, size_t cap, const char **why)
{
    static const char *const REFUSED[] = { "no samples", "this radio sends a steady level only: FSK, GFSK or FM, not on/off or AM",
                                           "wider than this radio sends (60 kHz to either side)" };
    const char *unused;
    if (!why) why = &unused;
    *why = REFUSED[0];
    if (!iq || !out || pairs < 2 || rate < 4800 || rate > 1000000) return 0;
    /* Zeros at both ends are padding. */
    size_t first = 0, last = pairs;
    while (first < last && !iq[2 * first] && !iq[2 * first + 1]) first++;
    while (last > first && !iq[2 * last - 2] && !iq[2 * last - 1]) last--;
    if (last - first < 2) return 0;
    int least = INT32_MAX, most = 0;
    for (size_t i = first; i < last; i++) {
        const int p = iq[2 * i] * iq[2 * i] + iq[2 * i + 1] * iq[2 * i + 1];
        if (p < least) least = p;
        if (p > most) most = p;
    }
    /* 2 dB of level, or the steps small samples are rounded to. */
    const float lo = sqrtf((float)least), hi = sqrtf((float)most);
    *why = REFUSED[1];
    if (lo < hi * 0.79f && hi - lo > 2) return 0;
    *why = REFUSED[2];
    const double each = (double)rate / LS_FREQ_TX_RATE, turn = 6.283185307179586;
    size_t m = (size_t)((double)(last - first) / each), at = first;
    if (m > cap) m = cap;
    double phase = 0, before = 0, step = 0;      /* phase of sample `at`, and what the next one adds */
    double carry = 0;
    for (size_t k = 0; k < m; k++) {
        const double p = first + (k + 1) * each;
        for (;;) {
            if (at + 1 < last) {
                const float x = iq[2 * at], y = iq[2 * at + 1], nx = iq[2 * at + 2], ny = iq[2 * at + 3];
                step = atan2f(x * ny - y * nx, x * nx + y * ny);
            }
            if ((double)at + 1 > p) break;
            phase += step; at++;
        }
        const double now = phase + (p - (double)at) * step;
        /* What rounding leaves over goes into the next one: the phase stays right. */
        const double want = (now - before) / turn * LS_FREQ_TX_RATE / LS_FREQ_TX_HZ + carry;
        before = now;
        const double v = rint(want);
        if (fabs(v) > LS_FREQ_TX_MAX) return 0;
        carry = want - v;
        out[k] = (int16_t)v;
    }
    if (!m) *why = REFUSED[0]; else *why = NULL;
    return m;
}
