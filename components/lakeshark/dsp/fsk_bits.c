/* See fsk_bits.h. */
#include "fsk_bits.h"
#include <math.h>
#include <string.h>
#define PI_F 3.14159265f

bool fsk_bits_init(fsk_bits_t *s, uint32_t rate, uint32_t bitrate, uint32_t dev,
                   uint32_t sync, fsk_bits_fn out, void *ctx)
{
    memset(s, 0, sizeof(*s));
    if (!bitrate || rate < bitrate * 5 / 2 || rate > bitrate * 20) return false;
    /* Carson's half width and a little for the crystals, inside the stream. */
    float cut = 1.2f * ((float)dev + bitrate * 0.5f) + 2000.0f;
    if (cut > rate * 0.45f) cut = rate * 0.45f;
    float sum = 0;
    for (int k = 0; k < FSK_BITS_TAPS; ++k) {
        const int x = k - FSK_BITS_TAPS / 2;
        const float w = 0.54f - 0.46f * cosf(2 * PI_F * k / (FSK_BITS_TAPS - 1));
        s->fir[k] = w * (x ? sinf(2 * PI_F * cut * x / rate) / (PI_F * x) : 2 * cut / rate);
        sum += s->fir[k];
    }
    for (int k = 0; k < FSK_BITS_TAPS; ++k) s->fir[k] /= sum;
    s->box_n = (unsigned)(0.8f * rate / bitrate + 0.5f);
    if (!s->box_n) s->box_n = 1;
    if (s->box_n > FSK_BITS_BOX) s->box_n = FSK_BITS_BOX;
    s->step = (float)bitrate / rate;
    s->slow = s->step / 48;                       /* the offset settles over some 48 bits */
    s->sync = sync; s->out = out; s->ctx = ctx;
    return true;
}

void fsk_bits_reset(fsk_bits_t *s)
{
    memset(s->i, 0, sizeof(s->i)); memset(s->q, 0, sizeof(s->q)); memset(s->box, 0, sizeof(s->box));
    s->sum = s->prev_i = s->prev_q = s->last = s->phase = 0;
    s->at = s->box_at = s->warm = 0;
    s->shift = 0; s->bits = s->byte = 0;
    s->taken = s->framed = false;
}

static void bit(fsk_bits_t *s, bool one)
{
    s->shift = (s->shift << 1) | one;
    const int off = __builtin_popcount(s->shift ^ s->sync);
    if (off <= 1 || off >= 31) {
        s->inverted = off >= 31;
        s->framed = s->first = true;
        s->bits = 0; s->byte = 0;
        return;
    }
    if (!s->framed) return;
    s->byte = (uint8_t)(s->byte << 1 | one);
    if (++s->bits < 8) return;
    s->bits = 0;
    s->out(s->ctx, s->byte, s->first, s->inverted);
    s->first = false;
}

void fsk_bits_feed(fsk_bits_t *s, const int16_t *pairs, int n)
{
    enum { HALF = FSK_BITS_TAPS / 2 };
    for (int j = 0; j < n; ++j) {
        s->i[s->at] = s->i[s->at + FSK_BITS_TAPS] = pairs[2 * j];
        s->q[s->at] = s->q[s->at + FSK_BITS_TAPS] = pairs[2 * j + 1];
        if (++s->at == FSK_BITS_TAPS) s->at = 0;
        const float *xi = s->i + s->at, *xq = s->q + s->at;
        float a = s->fir[HALF] * xi[HALF], b = s->fir[HALF] * xq[HALF];
        for (int k = 0; k < HALF; ++k) {
            a += s->fir[k] * (xi[k] + xi[FSK_BITS_TAPS - 1 - k]);
            b += s->fir[k] * (xq[k] + xq[FSK_BITS_TAPS - 1 - k]);
        }
        const float d = atan2f(s->prev_i * b - s->prev_q * a, s->prev_i * a + s->prev_q * b);
        s->prev_i = a; s->prev_q = b;
        /* Summed over most of a bit; the ring's total is made afresh once a turn. */
        s->sum += d - s->box[s->box_at];
        s->box[s->box_at] = d;
        if (++s->box_at == s->box_n) {
            s->box_at = 0; s->sum = 0;
            for (unsigned k = 0; k < s->box_n; ++k) s->sum += s->box[k];
        }
        const float level = s->sum / s->box_n;
        s->mean += (s->framed ? s->slow / 4 : s->slow) * (level - s->mean);
        const float v = level - s->mean;
        /* The clock follows where the signal crossed zero between two samples. */
        if ((v >= 0) != (s->last >= 0)) {
            const float back = v / (v - s->last);              /* samples since the crossing */
            float err = s->phase - back * s->step;
            if (err > 0.5f) err -= 1;
            s->phase -= (s->framed ? 0.06f : 0.2f) * err;
        }
        s->last = v;
        s->phase += s->step;
        if (s->phase >= 1) { s->phase -= 1; s->taken = false; }
        if (!s->taken && s->phase >= 0.5f) { s->taken = true; bit(s, v >= 0); }
    }
}

float fsk_bits_offset(const fsk_bits_t *s, uint32_t rate) { return s->mean * rate / (2 * PI_F); }
