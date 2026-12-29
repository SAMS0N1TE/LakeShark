#include "voice_fx.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#define RATE  16000.0f
#define BANDS 18
#define DELAY 2048                      /* 128 ms */
/* The steady tones: none of their harmonics lies within 25 Hz of 853, 960 or
   1050 Hz, which belong to real alerts (110: 880, 990, 1100; 165: 825, 990). */
#define TONE   110.0f
#define SECOND 165.0f

typedef struct { float b0, b1, b2, a1, a2, x1, x2, y1, y2; } bi_t;
struct voice_fx {
    voice_fx_t kind;
    bi_t in[4], ana[BANDS][2], car[BANDS][2];
    float env[BANDS], airy[BANDS], follow, gain, loud, hiss, damp;
    float osc, osc2, ring;              /* turns */
    float delay[DELAY];
    int at;
    uint32_t rnd;
};
unsigned voice_fx_bytes(void) { return sizeof(voice_fx_state_t); }
int voice_fx_tail(voice_fx_t k) { return k == VOICE_FX_BROADCAST_HARD ? 3200 : k == VOICE_FX_NONE ? 0 : 640; }

/* The usual second order sections (R. Bristow-Johnson's formulas). kind 0 low, 1 high, 2 band. */
static void set(bi_t *f, int kind, float hz, float q)
{
    const float w = 6.2831853f * hz / RATE, c = cosf(w), al = sinf(w) / (2 * q), a0 = 1 / (1 + al);
    memset(f, 0, sizeof(*f));
    if (kind == 2) { f->b0 = al * a0; f->b2 = -f->b0; }
    else { const float s = kind ? -1.0f : 1.0f; f->b1 = s * (1 - s * c) * a0; f->b0 = f->b2 = s * f->b1 / 2; }
    f->a1 = -2 * c * a0;
    f->a2 = (1 - al) * a0;
}
static inline float go(bi_t *f, float x)
{
    const float y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;
    f->x2 = f->x1; f->x1 = x; f->y2 = f->y1; f->y1 = y;
    return y;
}
static inline float noise(voice_fx_state_t *s) { s->rnd = s->rnd * 1664525u + 1013904223u; return (float)(int32_t)s->rnd * (1.0f / 2147483648.0f); }
/* Straight for small sounds, never above 1. */
static inline float bend(float x) { const float a = fabsf(x); return a < 0.5f ? x : (x < 0 ? -1.0f : 1.0f) * (1.0f - 0.25f / a); }

void voice_fx_begin(voice_fx_state_t *s, voice_fx_t kind)
{
    memset(s, 0, sizeof(*s));
    s->kind = kind;
    s->rnd = 1;
    s->gain = 1;
    if (kind == VOICE_FX_ROBOT || kind == VOICE_FX_ROBOT_HARD)
        for (int b = 0; b < BANDS; b++) {
            const float hz = 170.0f * powf(6600.0f / 170.0f, (float)b / (BANDS - 1));
            for (int i = 0; i < 2; i++) { set(&s->ana[b][i], 2, hz, 4.3f); set(&s->car[b][i], 2, hz, 4.3f); }
            s->airy[b] = hz < 1800 ? 0.04f : hz > 4200 ? 1.0f : 0.04f + 0.96f * (hz - 1800) / 2400;
        }
    if (kind >= VOICE_FX_BROADCAST) {
        const bool hard = kind == VOICE_FX_BROADCAST_HARD;
        set(&s->in[0], 1, hard ? 420 : 300, 0.54f); set(&s->in[1], 1, hard ? 420 : 300, 1.31f);
        set(&s->in[2], 0, hard ? 2700 : 3100, 0.54f); set(&s->in[3], 0, hard ? 2700 : 3100, 1.31f);
    }
}

static float vocoder(voice_fx_state_t *s, float x, bool hard)
{
    /* A pulse per turn is flat over frequency, so every band gets its share. */
    float pulse = 0;
    if ((s->osc += TONE / RATE) >= 1) { s->osc -= 1; pulse = 9.0f; }
    if (hard && (s->osc2 += SECOND / RATE) >= 1) { s->osc2 -= 1; pulse += 6.0f; }
    const float hiss = noise(s) * 1.6f;
    float y = 0;
    for (int b = 0; b < BANDS; b++) {
        const float a = fabsf(go(&s->ana[b][1], go(&s->ana[b][0], x)));
        s->env[b] += (a - s->env[b]) * (a > s->env[b] ? 0.03f : 0.008f);
        const float c = go(&s->car[b][1], go(&s->car[b][0], pulse * (1 - s->airy[b]) + hiss * s->airy[b]));
        y += c * s->env[b];
    }
    return y * 7.0f;
}
/* Delayed copies of the sound: comb for the robots, loudspeaker for the broadcast. */
static inline float past(const voice_fx_state_t *s, int n) { return s->delay[(unsigned)(s->at - n) & (DELAY - 1)]; }

void voice_fx_run(voice_fx_state_t *s, int16_t *pcm, int n)
{
    const voice_fx_t k = s->kind;
    if (k == VOICE_FX_NONE) return;
    for (int i = 0; i < n; i++) {
        const float x = (float)pcm[i] * (1.0f / 32768.0f);
        float y;
        if (k <= VOICE_FX_ROBOT_HARD) {
            if (k == VOICE_FX_ROBOT_LIGHT) {
                if ((s->ring += 47.0f / RATE) >= 1) s->ring -= 1;
                const float tri = 4 * fabsf(s->ring - 0.5f) - 1;
                y = x * (0.55f + 0.62f * tri);
                s->delay[s->at & (DELAY - 1)] = y + 0.45f * past(s, 101);
                y = 0.8f * s->delay[s->at & (DELAY - 1)] + 0.35f * past(s, 53);
            } else {
                y = vocoder(s, x, k == VOICE_FX_ROBOT_HARD);
                if (k == VOICE_FX_ROBOT_HARD) {
                    if ((s->ring += 31.0f / RATE) >= 1) s->ring -= 1;
                    y *= s->ring < 0.5f ? 1.0f : 0.72f;
                    s->delay[s->at & (DELAY - 1)] = y + 0.5f * past(s, 73);
                    y = 0.8f * s->delay[s->at & (DELAY - 1)];
                }
                y += 0.10f * x;         /* a little of the voice itself keeps the consonants */
            }
        } else {
            const bool hard = k == VOICE_FX_BROADCAST_HARD;
            y = x;
            for (int f = 0; f < 4; f++) y = go(&s->in[f], y);
            /* Quiet parts come up to the loud ones: 6 to 1 and 10 to 1 above -36 dB. */
            const float a = fabsf(y);
            s->follow += (a - s->follow) * (a > s->follow ? 0.06f : 0.0009f);
            const float over = s->follow / 0.016f, want = over > 1 ? powf(over, hard ? -0.90f : -0.80f) : 1.0f;
            s->gain += (want - s->gain) * 0.05f;
            y = bend(y * s->gain * (hard ? 26.0f : 16.0f));
            if (hard) {
                s->hiss += ((s->follow > 0.004f ? 1.0f : 0.0f) - s->hiss) * 0.002f;
                s->damp += (noise(s) - s->damp) * 0.5f;
                y += 0.022f * s->hiss * s->damp;
                const float back = 0.34f * past(s, 611) + 0.26f * past(s, 1103) + 0.20f * past(s, 1789);
                s->delay[s->at & (DELAY - 1)] = y * 0.62f + back * 0.55f;
                y = y * 0.8f + back * 0.42f;
            }
            y *= 0.62f;
        }
        s->at++;
        y = bend(y) * 0.88f;
        pcm[i] = (int16_t)(y * 32767.0f);
    }
}
