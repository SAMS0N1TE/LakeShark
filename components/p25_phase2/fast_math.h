#pragma once
#include <stdint.h>

/* The firmware and host link mbelib.c and ambe.c as separate objects. The
 * NXDN module includes both in one translation unit and keeps a private copy. */
#ifdef LS_MODULE_BUILD
static const float p25p2_cos_table[513] = {
#include "fast_cos_table.inc"
};
#else
extern const float p25p2_cos_table[513];
#endif

/* Synthesis phases are bounded before reaching this interpolation table. */
static inline float p25p2_phase(float x)
{
    const float tau = 6.283185307179586f;
    int32_t turns = (int32_t)(x * 0.159154943091895f);
    float phase = x - turns * tau;
    return phase < 0 ? phase + tau : phase;
}

static inline float p25p2_cos(float x)
{
    float p = p25p2_phase(x) * 81.48733086305042f;
    unsigned i = (unsigned)p;
    if (i >= 512) return 1.0f;
    return p25p2_cos_table[i] + (p - i) * (p25p2_cos_table[i + 1] - p25p2_cos_table[i]);
}
