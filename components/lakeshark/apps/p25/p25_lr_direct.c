#include "p25_lr_direct.h"
#include "ls_cold.h"
#include <math.h>
#include <string.h>

#define KEEP (P25_LR_DIRECT_TAPS - 1)
#define P25_LR_DIRECT_LEVEL 1.02f

/* Output m (48 kHz) is the low-pass over 240 kHz samples 5m+4 down to
   5m-26. 240 kHz sample j lies 25j/48 input samples in: between inputs
   n-1 and n, n = ceil(25j/48), weight p/48 on n, p = 25j - 48(n-1). The
   newest input output m needs is therefore ceil((125m+100)/48). */
LS_COLD bool p25_lr_direct_design(p25_lr_direct_t *s, const p25_lr_frontend_t *front,
                                  const float lpf[P25_LR_DIRECT_LPF])
{
    uint64_t step;
    if (!s || !front || !lpf) return false;
    memcpy(&step, &front->step, sizeof(step));
    if (step << 1) { s->taps = 0; return false; }
    const bool filtered = front->filtered;
    const unsigned taps = filtered ? P25_LR_DIRECT_TAPS : 18;
    for (unsigned r = 0; r < P25_LR_DIRECT_PHASES; ++r) {
        /* Any output of this phase past the start has the same weights;
           the second round keeps every index positive. */
        const unsigned m = r + P25_LR_DIRECT_PHASES;
        const unsigned newest = (125 * m + 100 + 47) / 48;
        /* w[k]: the weight on (filtered) input newest-17+k. */
        float w[18] = {0};
        for (unsigned t = 0; t < P25_LR_DIRECT_LPF; ++t) {
            const unsigned j = 5 * m + 4 - t, n = (25 * j + 47) / 48;
            const float f = (float)(25 * j - 48 * (n - 1)) / 48.0f;
            const unsigned k = n + 17 - newest;
            w[k] += lpf[t] * f;
            w[k - 1] += lpf[t] * (1 - f);
        }
        /* Stored oldest input first, so the sum walks memory forwards. */
        float *c = s->coef[r];
        for (unsigned d = 0; d < taps; ++d) {
            float sum = 0;
            if (!filtered) sum = w[17 - d];
            else for (unsigned k = 0; k < 18; ++k) {
                const unsigned tap = k + d - 17;       /* wraps below 0: skipped */
                if (tap < P25_LR_FRONTEND_TAPS) sum += w[k] * front->taps[tap];
            }
            c[taps - 1 - d] = (float)sum;
        }
    }
    /* The one place the stream's start differs from the sum: the low-pass
       starts on zeros, but the interpolated sample before the first one is
       23/48 of the first. Outputs 0 to 5 reach back that far. */
    for (unsigned m = 0; m < 6; ++m)
        s->fix[m] = lpf[5 * m + 5] * (23 / 48.0f) * (filtered ? front->taps[0] : 1.0f);
    s->taps = taps;
    s->filtered = filtered;
    p25_lr_direct_reset(s);
    return true;
}
void p25_lr_direct_reset(p25_lr_direct_t *s)
{
    if (!s) return;
    memset(s->hist, 0, KEEP * 2 * sizeof(float));
    s->pos = KEEP + 3; s->rem = 3;         /* output 0 needs input 3: 147 = 3*48 + 3 */
    s->phase = s->started = 0;
    s->have_first = false;
}
size_t p25_lr_direct_process(p25_lr_direct_t *s, const uint8_t *iq, size_t bytes,
                             float *out, size_t capacity_pairs, float *peak)
{
    if (!s || !s->taps || !iq || !out || bytes % 4 || bytes > 125256) return SIZE_MAX;
    /* Output k from here needs history index (48*pos + rem + 125k) / 48. */
    const uint32_t have = 48 * (uint32_t)(KEEP + bytes / 4), next = 48 * s->pos + s->rem;
    if (next < have && (have - 1 - next) / 125 + 1 > capacity_pairs) return SIZE_MAX;
    const unsigned taps = s->taps;
    size_t written = 0;
    float in_peak = 0, out_peak = 0;
    while (bytes) {
        const unsigned n = bytes / 4 > P25_LR_DIRECT_BLOCK ? P25_LR_DIRECT_BLOCK : (unsigned)(bytes / 4);
        float *h = s->hist + 2 * KEEP;
        for (unsigned k = 0; k < 2 * n; ++k)
            h[k] = (int16_t)(iq[2 * k] | (unsigned)iq[2 * k + 1] << 8) * (1 / 32768.0f);
        /* No channel filter: the level is the input's, read as the old
           meter read it, at points between the samples (it looked at every
           other 240 kHz sample, which is one a 125 kHz sample, 2/48 of a
           sample further on each time). */
        if (peak && !s->filtered) {
            unsigned p = 0;
            for (const float *x = h - 2; x < h + 2 * n - 2; x += 2) {
                const float f = (float)p * (1 / 48.0f);
                const float i = x[0] + f * (x[2] - x[0]), q = x[1] + f * (x[3] - x[1]);
                const float big = fmaxf(fabsf(i), fabsf(q));
                if (big > in_peak) in_peak = big;
                p = p == 46 ? 0 : p + 2;
            }
        }
        if (!s->have_first) { s->first[0] = h[0]; s->first[1] = h[1]; s->have_first = true; }
        const unsigned fill = KEEP + n;
        while (s->pos < fill) {
            const float *c = s->coef[s->phase], *const end = c + taps;
            const float *x = s->hist + 2 * (s->pos + 1 - taps);
            /* The loop the whole file is for: 3.9 million taps a second.
               Two taps a turn (the count is even), one pointer compared
               against its end: thirteen instructions on the P4 at -Os as at
               -O2 (six loads, four multiply-adds, two adds, the branch), so
               the file is built for size (CMakeLists.txt). */
            float a0 = 0, a1 = 0, b0 = 0, b1 = 0;
            do {
                a0 += c[0] * x[0]; a1 += c[0] * x[1];
                b0 += c[1] * x[2]; b1 += c[1] * x[3];
                c += 2; x += 4;
            } while (c != end);
            a0 += b0; a1 += b1;
            if (s->started < 6) {
                a0 -= s->fix[s->started] * s->first[0];
                a1 -= s->fix[s->started] * s->first[1];
                s->started++;
            }
            out[2 * written] = a0; out[2 * written + 1] = a1; written++;
            const float big = fmaxf(fabsf(a0), fabsf(a1));
            if (big > out_peak) out_peak = big;
            /* The next output is 125/48 inputs on: 2, and 29/48 carried. */
            s->pos += 2; s->rem += 29;
            if (s->rem >= 48) { s->rem -= 48; s->pos++; }
            if (++s->phase == P25_LR_DIRECT_PHASES) s->phase = 0;
        }
        memmove(s->hist, s->hist + 2 * n, KEEP * 2 * sizeof(float));
        s->pos -= n;
        iq += 4 * (size_t)n; bytes -= 4 * (size_t)n;
    }
    /* With the channel filter the level is the output's. That is also past
       the low-pass, which the old meter was not: a P25 carrier reads 2%
       lower there (measured), so it is put back. */
    if (peak) *peak = s->filtered ? out_peak * P25_LR_DIRECT_LEVEL : in_peak;
    return written;
}
