/* SPDX-License-Identifier: GPL-3.0-only
 * Channel FIR and polar discriminator from apps/fm/fm_lr_dsp.c. Clock the
 * slicers at the actual decimated rate, including non-integer symbol ratios. */
#include "decoder.h"
#include <math.h>
#include <string.h>

enum { TAPS = 81, RING = 128, AUDIO_BLOCK = 128 };
static struct {
    float taps[TAPS], i[RING], q[RING], prev_i, prev_q, dc_i, dc_q, dc_gain;
    unsigned pos, phase, step;
    int mode;
} fe;

void pager_decoder_reset(unsigned rate, int mode, pager_sink_fn sink, void *user)
{
    memset(&fe, 0, sizeof(fe));
    if (rate < 16000) return;
    fe.step = rate / 31250;
    if (!fe.step) fe.step = 1;
    fe.mode = mode;
    fe.dc_gain = 16.0f / rate;
    const float fc = fminf(8000.0f / rate, 0.42f);
    const float pi = 3.14159265f;
    float sum = 0;
    for (int k = 0; k < TAPS; ++k) {
        int n = k - TAPS/2;
        float v = n ? sinf(2*pi*fc*n)/(pi*n) : 2*fc;
        fe.taps[k] = v * (0.54f - 0.46f*cosf(2*pi*k/(TAPS-1)));
        sum += fe.taps[k];
    }
    for (int k = 0; k < TAPS; ++k) fe.taps[k] /= sum;
    float audio_rate = (float)rate / fe.step;
    pager_poc_reset(audio_rate, sink, user);
    pager_flex_reset(audio_rate, sink, user);
}

static bool decode(const float *audio, int n)
{
    bool activity = pager_poc_feed(audio, n, fe.mode);
    return pager_flex_feed(audio, n, fe.mode) || activity;
}

bool pager_decoder_iq(const int16_t *iq, int pairs)
{
    if (!fe.step) return false;
    float audio[AUDIO_BLOCK];
    int n = 0;
    bool activity = false;
    for (int p = 0; p < pairs; ++p) {
        float re = iq[2*p], im = iq[2*p+1];
        fe.dc_i += (re - fe.dc_i) * fe.dc_gain;
        fe.dc_q += (im - fe.dc_q) * fe.dc_gain;
        fe.i[fe.pos] = re - fe.dc_i;
        fe.q[fe.pos] = im - fe.dc_q;
        fe.pos = (fe.pos + 1) & (RING-1);
        if (++fe.phase < fe.step) continue;
        fe.phase = 0;
        re = im = 0;
        unsigned j = fe.pos;
        for (int k = 0; k < TAPS; ++k) {
            j = (j - 1) & (RING-1);
            re += fe.taps[k] * fe.i[j];
            im += fe.taps[k] * fe.q[j];
        }
        audio[n++] = atan2f(im*fe.prev_i - re*fe.prev_q, re*fe.prev_i + im*fe.prev_q);
        fe.prev_i = re;
        fe.prev_q = im;
        if (n == AUDIO_BLOCK) {
            activity |= decode(audio, n);
            n = 0;
        }
    }
    return decode(audio, n) || activity;
}
