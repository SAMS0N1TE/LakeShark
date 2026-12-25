/* See lap_fft.h. */
#include "lap_fft.h"
#include <math.h>

bool lap_fft_init(lap_fft_t *f, int n)
{
    f->n = 0;
    if (n < 8 || n > LAP_FFT_MAX || (n & (n - 1))) return false;
    for (int i = 0; i < n / 2; i++) {
        f->c[i] = cosf(6.2831853f * (float)i / (float)n);
        f->s[i] = -sinf(6.2831853f * (float)i / (float)n);
    }
    for (int i = 0; i < n; i++) f->window[i] = (1.0f - cosf(6.2831853f * (float)i / (float)n)) / (float)n / 32768.0f;
    f->n = n;
    return true;
}
void lap_fft_run(const lap_fft_t *f, float *re, float *im)
{
    const int n = f->n;
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j |= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int half = 1; half < n; half <<= 1) {
        const int step = n / 2 / half;
        for (int k = 0; k < half; k++) {
            const float wr = f->c[k * step], wi = f->s[k * step];
            for (int a = k; a < n; a += 2 * half) {
                const int b = a + half;
                const float tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr; im[b] = im[a] - ti;
                re[a] += tr; im[a] += ti;
            }
        }
    }
}
void lap_fft_power(lap_fft_t *f, const int16_t *iq, float *power)
{
    const int n = f->n;
    for (int i = 0; i < n; i++) {
        f->re[i] = (float)iq[2 * i] * f->window[i];
        f->im[i] = (float)iq[2 * i + 1] * f->window[i];
    }
    lap_fft_run(f, f->re, f->im);
    for (int i = 0; i < n; i++) {
        const int k = (i + n / 2) & (n - 1);
        power[i] = f->re[k] * f->re[k] + f->im[k] * f->im[k];
    }
}
float lap_fft_top(const float *p, int n, int at)
{
    if (at < 1 || at >= n - 1) return (float)at;
    const float a = logf(p[at - 1] + 1e-20f), b = logf(p[at] + 1e-20f), c = logf(p[at + 1] + 1e-20f), d = a - 2 * b + c;
    if (d >= 0) return (float)at;
    const float off = 0.5f * (a - c) / d;
    return (float)at + (off > 0.5f ? 0.5f : off < -0.5f ? -0.5f : off);
}
float lap_fft_db(float power) { return power > 1e-20f ? 4.3429448f * logf(power) : -200.0f; }
