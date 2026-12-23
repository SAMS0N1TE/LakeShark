#ifndef AUDIO_VOICE_UP_H
#define AUDIO_VOICE_UP_H

/* Digital voice, 8 kHz from the vocoder, to the player's 16 kHz.

   Every other output sample is a sample of the voice as it was. The one
   between two of them comes from the 31 on either side (sin x / x, Hamming
   window). The straight line it replaces left the voice mirrored above
   4 kHz, only 10 dB down for what is at 3 kHz, and that is heard as a
   metallic edge; this takes it down by more than 40 dB. The voice comes out
   30 samples, 3.8 ms, later. */

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_VOICE_UP_HALF 31
#define AUDIO_VOICE_UP_TAPS (2 * AUDIO_VOICE_UP_HALF)
#define AUDIO_VOICE_UP_MAX  512          /* samples taken in one call */

typedef struct {
    int16_t x[AUDIO_VOICE_UP_TAPS + AUDIO_VOICE_UP_MAX];
} audio_voice_up_t;

/* The first half of the filter; the second is the same, backwards. */
static const float AUDIO_VOICE_UP_H_[AUDIO_VOICE_UP_HALF] = {
    0.000841073f, -0.000920450f, 0.001057509f, -0.001257428f, 0.001525604f,
    -0.001867713f, 0.002289793f, -0.002798355f, 0.003400521f, -0.004104223f,
    0.004918448f, -0.005853577f, 0.006921829f, -0.008137868f, 0.009519637f,
    -0.011089506f, 0.012875908f, -0.014915702f, 0.017257668f, -0.019967820f,
    0.023137761f, -0.026898304f, 0.031442701f, -0.037068446f, 0.044257652f,
    -0.053845090f, 0.067410259f, -0.088341541f, 0.125454263f, -0.211080926f,
    0.636243908f
};

/* n samples in, at most AUDIO_VOICE_UP_MAX; 2 * n out. A zeroed state is
   silence before the first sample. */
static inline void audio_voice_up(audio_voice_up_t *s, const int16_t *in, int n, int16_t *out)
{
    memcpy(s->x + AUDIO_VOICE_UP_TAPS, in, (size_t)n * sizeof(in[0]));
    for (int k = 0; k < n; k++) {
        const int16_t *a = s->x + k + 1, *b = a + AUDIO_VOICE_UP_TAPS - 1;
        float v = 0.0f;
        for (int j = 0; j < AUDIO_VOICE_UP_HALF; j++)
            v += AUDIO_VOICE_UP_H_[j] * (float)(a[j] + b[-j]);
        out[2 * k] = (int16_t)lrintf(v > 32767.0f ? 32767.0f : v < -32768.0f ? -32768.0f : v);
        out[2 * k + 1] = a[AUDIO_VOICE_UP_HALF];
    }
    memmove(s->x, s->x + n, AUDIO_VOICE_UP_TAPS * sizeof(s->x[0]));
}

#ifdef __cplusplus
}
#endif

#endif
