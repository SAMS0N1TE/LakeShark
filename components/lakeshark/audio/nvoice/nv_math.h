#ifndef NV_MATH_H
#define NV_MATH_H
#include <math.h>
#include <stdint.h>
#include <string.h>

/* Single precision and inline: the library's functions cost several times as
   much, and an app does not have all of them. exp, log and sin after Cephes
   (Stephen L. Moshier), good to about 1e-7 of the result. */

static inline float nv_bits(int32_t i) { float f; memcpy(&f, &i, 4); return f; }
static inline int32_t nv_lrint(float x)     /* half to even */
{
#ifdef __riscv
    int32_t i;
    __asm__("fcvt.w.s %0, %1, rne" : "=r"(i) : "f"(x));
    return i;
#else
    return (int32_t)lrintf(x);
#endif
}
static inline float nv_max(float a, float b)
{
#ifdef __riscv
    float r;
    __asm__("fmax.s %0, %1, %2" : "=f"(r) : "f"(a), "f"(b));
    return r;
#else
    return a > b ? a : b;
#endif
}
static inline float nv_exp(float x)
{
    if (x < -87.0f) return 0;
    if (x > 88.0f) x = 88.0f;
    const int32_t n = nv_lrint(x * 1.44269504f);
    x -= (float)n * 0.693359375f;
    x += (float)n * 2.12194440e-4f;
    const float p = 1.0f + x + x * x * (0.5f + x * (1.6666665459e-1f + x * (4.1665795894e-2f + x * (8.3334519073e-3f + x * (1.3981999507e-3f + x * 1.9875691500e-4f)))));
    return n > 127 ? p * 2 * nv_bits((n + 126) << 23) : p * nv_bits((n + 127) << 23);
}
static inline float nv_log(float x)         /* x a normal number above 0 */
{
    int32_t i;
    memcpy(&i, &x, 4);
    int e = (i >> 23) - 126;
    float m = nv_bits((i & 0x7FFFFF) | 0x3F000000);
    if (m < 0.70710678f) { e--; m += m; }
    m -= 1.0f;
    const float z = m * m, k = (float)e;
    float p = 7.0376836292e-2f;
    p = p * m - 1.1514610310e-1f;
    p = p * m + 1.1676998740e-1f;
    p = p * m - 1.2420140846e-1f;
    p = p * m + 1.4249322787e-1f;
    p = p * m - 1.6668057665e-1f;
    p = p * m + 2.0000714765e-1f;
    p = p * m - 2.4999993993e-1f;
    p = p * m + 3.3333331174e-1f;
    return m + (p * m * z - k * 2.12194440e-4f - 0.5f * z) + k * 0.693359375f;
}
/* Of an angle in whole turns. */
static inline void nv_turn(float t, float *s, float *c)
{
    const int32_t q = nv_lrint(t * 4.0f);
    const float x = (t - (float)q * 0.25f) * 6.28318530718f, z = x * x;
    const float a = x + x * z * (-1.6666654611e-1f + z * (8.3321608736e-3f - z * 1.9515295891e-4f));
    const float b = 1.0f - 0.5f * z + z * z * (4.166664568298827e-2f + z * (-1.388731625493765e-3f + z * 2.443315711809948e-5f));
    const float u = q & 1 ? b : a, v = q & 1 ? a : b;
    *s = q & 2 ? -u : u;
    *c = (q + 1) & 2 ? -v : v;
}

static inline float nv_log1p(float x)
{
    return x > -0.01f && x < 0.01f ? x * (1.0f - x * (0.5f - x * (1.0f / 3.0f))) : nv_log(1.0f + x);
}
/* x * (1 + erf(x / sqrt 2)) / 2, off by less than 1e-6 (Abramowitz and Stegun 7.1.26). */
static inline float nv_gelu(float x)
{
    const float a = fabsf(x) * 0.70710678f;
    if (a > 4.0f) return x > 0 ? x : 0;
    const float t = 1.0f / (1.0f + 0.3275911f * a);
    const float q = 0.5f * nv_exp(-a * a) * t * (0.254829592f + t * (-0.284496736f + t * (1.421413741f + t * (-1.453152027f + t * 1.061405429f))));
    return x > 0 ? x - x * q : x * q;
}
static inline float nv_round(float x) { return (float)nv_lrint(x); }    /* half to even */
#endif
