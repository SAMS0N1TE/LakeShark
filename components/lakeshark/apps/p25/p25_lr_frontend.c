#include "p25_lr_frontend.h"
#include "ls_cold.h"
#include <math.h>
#include <string.h>

#define PI 3.14159265358979323846
LS_COLD bool p25_lr_frontend_init(p25_lr_frontend_t *s, float center_hz, bool filtered)
{
    if (!s || !isfinite(center_hz) || fabsf(center_hz) > 50000) return false;
    memset(s, 0, sizeof(*s));
    s->filtered = filtered;
    s->step = 2 * PI * center_hz / 125000;
    double sum = 0, fc = 6500.0 / 125000;
    for (unsigned k = 0; k < P25_LR_FRONTEND_TAPS; ++k) {
        int d = (int)k - 32;
        double sinc = d ? sin(2 * PI * fc * d) / (PI * d) : 2 * fc;
        s->taps[k] = (float)(sinc * (0.54 - 0.46 * cos(2 * PI * k / 64)));
        sum += s->taps[k];
    }
    for (unsigned k = 0; k < P25_LR_FRONTEND_TAPS; ++k) s->taps[k] /= (float)sum;
    return true;
}
void p25_lr_frontend_reset(p25_lr_frontend_t *s)
{
    if (!s) return;
    memset(s->history, 0, sizeof(s->history));
    memset(s->previous, 0, sizeof(s->previous));
    s->angle = 0;
    s->index = s->phase = 0;
    s->have_previous = false;
}
size_t p25_lr_frontend_needed(const p25_lr_frontend_t *s, size_t bytes)
{
    if (!s || bytes % 4 || bytes > 125256) return SIZE_MAX;
    size_t pairs = bytes / 4;
    if (!pairs) return 0;
    size_t first = !s->have_previous;
    size_t units = 48 * (pairs - first);
    unsigned phase = first ? 25 : s->phase;
    return first + (units >= phase ? (units - phase) / 25 + 1 : 0);
}
static float read_sample(const uint8_t *p)
{
    int v = p[0] | (unsigned)p[1] << 8;
    return (v < 32768 ? v : v - 65536) / 32768.0f;
}
size_t p25_lr_frontend_process(p25_lr_frontend_t *s, const uint8_t *iq,
                             size_t bytes, float *out, size_t capacity_pairs)
{
    size_t need = p25_lr_frontend_needed(s, bytes);
    if (need == SIZE_MAX || need > capacity_pairs ||
        (bytes && !iq) || (need && !out)) return SIZE_MAX;
    size_t written = 0;
    /* Decided once a call on the bits of step (+-0 is no mixing): step is a
       double, the P4 compares doubles in software, and the compiler put
       `step != 0` back inside the loop, 125,000 calls a second. */
    uint64_t step_bits;
    memcpy(&step_bits, &s->step, sizeof(step_bits));
    const bool mix = (step_bits << 1) != 0;
    /* phase / 48 for every phase the resampler reaches, from the same
       division, so the output is unchanged. */
    static float weight[49];
    if (weight[48] == 0) for (unsigned p = 0; p <= 48; ++p) weight[p] = p / 48.0f;
    for (size_t k = 0; k < bytes; k += 4) {
        float i = read_sample(iq+k), q = read_sample(iq+k+2), v[2];
        if (mix) {
            float c = (float)cos(s->angle), sn = (float)sin(s->angle);
            float rotated = i*c + q*sn;
            q = q*c - i*sn; i = rotated;
            s->angle += s->step;
            if (s->angle > PI) s->angle -= 2*PI;
            if (s->angle < -PI) s->angle += 2*PI;
        }
        if (s->filtered) {
            s->history[s->index][0] = i; s->history[s->index][1] = q;
            /* The newest sample back to the oldest, in two straight runs
               (index down to 0, then the top of the ring down): the same
               products in the same order as one wrapping walk, so the output
               is bit for bit the same, without a wrap test on every tap.
               This filter was most of P25's front end on an LR2021. */
            const float *tap = s->taps;
            const float (*h)[2] = s->history;
            float a0 = 0, a1 = 0;
            for (int pos = (int)s->index; pos >= 0; --pos, ++tap) {
                a0 += *tap * h[pos][0];
                a1 += *tap * h[pos][1];
            }
            for (int pos = P25_LR_FRONTEND_TAPS - 1; pos > (int)s->index; --pos, ++tap) {
                a0 += *tap * h[pos][0];
                a1 += *tap * h[pos][1];
            }
            v[0] = a0; v[1] = a1;
            s->index = s->index + 1 < P25_LR_FRONTEND_TAPS ? s->index + 1 : 0;
        } else { v[0] = i; v[1] = q; }
        if (!s->have_previous) {
            out[2*written] = v[0]; out[2*written+1] = v[1]; written++;
            s->phase = 25; s->have_previous = true;
        } else {
            while (s->phase <= 48) {
                float f = weight[s->phase];
                for (unsigned c = 0; c < 2; ++c)
                    out[2*written+c] = s->previous[c] + f*(v[c]-s->previous[c]);
                written++; s->phase += 25;
            }
            s->phase -= 48;
        }
        s->previous[0] = v[0]; s->previous[1] = v[1];
    }
    return written;
}
