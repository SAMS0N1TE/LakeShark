#ifndef STAR_DSP_H
#define STAR_DSP_H

#include "star_rx.h"
#include <math.h>

#define STAR_TAU 6.28318530717958647692f
#define STAR_DCS_BITS 23u
#define STAR_DCS_MASK 0x7fffffu
#define STAR_DCS_PHASE_STEP 1344u

static inline star_filter_coeff_t star_filter_coeff(float cutoff, float rate, float q, bool highpass)
{
    float angle = STAR_TAU * cutoff / rate;
    float cosine = cosf(angle);
    float alpha = sinf(angle) / (2.0f * q);
    float norm = 1.0f / (1.0f + alpha);
    float edge = highpass ? (1.0f + cosine) : (1.0f - cosine);
    return (star_filter_coeff_t) {
        .b0 = edge * 0.5f * norm,
        .b1 = (highpass ? -edge : edge) * norm,
        .a1 = -2.0f * cosine * norm,
        .a2 = (1.0f - alpha) * norm,
    };
}

static inline float star_filter(const star_filter_coeff_t *coeff, star_filter_state_t *state, float x)
{
    float y = coeff->b0 * x + state->one;
    state->one = coeff->b1 * x - coeff->a1 * y + state->two;
    state->two = coeff->b0 * x - coeff->a2 * y;
    return y;
}

static inline float star_limit(float x, float ceiling)
{
    if (x > ceiling)
        return ceiling;
    if (x < -ceiling)
        return -ceiling;
    return x;
}

static inline float star_voice_limit(float sample, float ceiling, float *peak)
{
    /* Hold gain through waveform crossings, then restore it over about 50 ms
       at 16 kHz. Apply the soft knee to the envelope instead of each sample. */
    float envelope = *peak * 0.99875f;
    float magnitude = fabsf(sample);
    if (magnitude > envelope)
        envelope = magnitude;
    *peak = envelope;

    float knee = 0.88f * ceiling;
    if (envelope <= knee)
        return sample;
    float room = ceiling - knee;
    float over = envelope - knee;
    float limited = knee + room * over / (room + over);
    return sample * (limited / envelope);
}

static inline uint32_t star_selected_dcs_word(uint16_t selection)
{
    unsigned index = selection - (STAR_CTCSS_COUNT + 1u);
    bool inverted = index >= STAR_DCS_COUNT;
    if (inverted)
        index -= STAR_DCS_COUNT;
    return star_dcs_word(star_dcs_octal[index]) ^ (inverted ? STAR_DCS_MASK : 0u);
}

#endif
