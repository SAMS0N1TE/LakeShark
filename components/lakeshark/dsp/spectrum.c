/**/
/* Power spectrum over the IQ the receiver is already delivering.
   See spectrum.h for why this exists and why it does not use esp-dsp. */

#include "spectrum.h"

#include <math.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif
#include "ls_cold.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Independent callers keep their context in PSRAM. */
static EXT_RAM_BSS_ATTR spectrum_t s_default;

LS_COLD void spectrum_context_init(spectrum_t *s)
{
    if (s->ready) return;

    for (int k = 0; k < SPEC_FFT_N / 2; k++) {
        double a = -2.0 * M_PI * (double)k / (double)SPEC_FFT_N;
        s->tw_re[k] = (float)cos(a);
        s->tw_im[k] = (float)sin(a);
    }
    /* Hann. A rectangular window smears a strong carrier across the whole
       span in sidelobes, which on a finder reads as signal everywhere. */
    for (int i = 0; i < SPEC_FFT_N; i++)
        s->win[i] = 0.5f - 0.5f * (float)cos(2.0 * M_PI * (double)i /
                                            (double)(SPEC_FFT_N - 1));

    memset(s->acc, 0, sizeof(s->acc));
    s->navg  = 0;
    s->ready = true;
}

void spectrum_context_fft(spectrum_t *s, int n)
{
    float *re = s->re, *im = s->im;

    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t;
            t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }

    for (int len = 2; len <= n; len <<= 1) {
        int half = len >> 1;
        int step = SPEC_FFT_N / len;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < half; k++) {
                int   t  = k * step;
                float cr = s->tw_re[t], ci = s->tw_im[t];
                int   a  = i + k, b = i + k + half;
                float br = re[b] * cr - im[b] * ci;
                float bi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - br; im[b] = im[a] - bi;
                re[a] = re[a] + br; im[a] = im[a] + bi;
            }
        }
    }
}

void spectrum_accum(const uint8_t *iq, int len)
{
    spectrum_t *s = &s_default;
    if (!s->ready || !iq) return;

    int nsamp = len / 2;
    if (nsamp < SPEC_FFT_N) return;

    /* u8 IQ from the RTL is offset binary centred on 127.5. */
    for (int i = 0; i < SPEC_FFT_N; i++) {
        float w = s->win[i];
        s->re[i] = ((float)iq[2 * i]     - 127.5f) * (1.0f / 127.5f) * w;
        s->im[i] = ((float)iq[2 * i + 1] - 127.5f) * (1.0f / 127.5f) * w;
    }

    spectrum_context_accum(s);
}

void spectrum_context_accum(spectrum_t *s)
{
    spectrum_context_fft(s, SPEC_FFT_N);

    for (int i = 0; i < SPEC_FFT_N; i++)
        s->acc[i] += s->re[i] * s->re[i] + s->im[i] * s->im[i];

    s->navg++;
}

void spectrum_context_reset(spectrum_t *s)
{
    if (!s->ready) return;
    memset(s->acc, 0, sizeof(s->acc));
    s->navg = 0;
}

int spectrum_navg(void) { return s_default.navg; }

bool spectrum_context_read_db(spectrum_t *s, float *out, int n)
{
    if (!s->ready || !out || n < 1 || s->navg <= 0) return false;

    const int   N     = SPEC_FFT_N;
    const float inv   = 1.0f / (float)s->navg;
    /* Normalise by N so the numbers do not move when SPEC_FFT_N changes, and
       by the Hann coherent gain (0.5) so a full-scale tone reads near 0 dB. */
    const float scale = inv / ((float)N * 0.5f) / ((float)N * 0.5f);

    for (int o = 0; o < n; o++) {
        /* Group o covers this slice of the SHIFTED spectrum. */
        int lo = (int)(((int64_t)o       * N) / n);
        int hi = (int)(((int64_t)(o + 1) * N) / n);
        if (hi <= lo) hi = lo + 1;
        if (hi > N)   hi = N;

        float pk = 0.0f;
        for (int i = lo; i < hi; i++) {
            /* fftshift: shifted index i maps to raw bin i+N/2 (mod N), so
               out[0] is centre-rate/2 and out[n-1] is centre+rate/2. */
            int raw = (i + N / 2) & (N - 1);
            float p = s->acc[raw];
            if (p > pk) pk = p;
        }

        float p = pk * scale;
        if (p < 1e-12f) p = 1e-12f;
        out[o] = 10.0f * log10f(p);      /* negative dBFS */
    }
    return true;
}

LS_COLD void spectrum_init(void) { spectrum_context_init(&s_default); }
void spectrum_reset(void) { spectrum_context_reset(&s_default); }
bool spectrum_read_db(float *out, int n)
{ return spectrum_context_read_db(&s_default, out, n); }

/* ---- the closer look ---- */
EXT_RAM_BSS_ATTR spectrum_zoom_t spectrum_zoom_dongle;
bool spectrum_zoom_ok(unsigned f) { return f && f <= SPEC_ZOOM_MAX && !(f & (f - 1)); }

int32_t spectrum_zoom_offset(unsigned factor, uint32_t center, uint32_t rate, uint32_t view)
{
    const int64_t off = view ? (int64_t)view - (int64_t)center : 0;
    const int64_t reach = (int64_t)rate / 2 - (int64_t)rate / factor / 2;
    return off > reach || off < -reach ? 0 : (int32_t)off;
}

bool spectrum_zoom_begin(spectrum_zoom_t *z, unsigned factor, int32_t offset, uint32_t rate, int pairs)
{
    const int r = (int)factor / 2;                /* 1 at 2x: no decimation */
    int want = factor >= SPEC_ZOOM_MAX ? SPEC_FFT_N : SPEC_ZOOM_N;
    if (pairs && pairs / r < want) want = pairs / r;
    if (factor < 2 || want < SPEC_FFT_N) return false;
    if (!z->fft.ready) spectrum_context_init(&z->fft);
    spectrum_context_reset(&z->fft);
    /* The mixer at -offset, kept on the unit circle as it turns. */
    const double w = -2.0 * M_PI * (double)offset / (double)rate;
    z->sr = (float)sin(w); z->cr = (float)cos(w);
    z->pr = 1.0f; z->pi = 0.0f;
    z->i1r = z->i1i = z->i2r = z->i2i = z->i3r = z->i3i = 0;
    z->c1r = z->c1i = z->c2r = z->c2i = z->c3r = z->c3i = 0;
    z->gain = 1.0f / ((float)r * r * r) / 131072.0f;
    z->rate = rate; z->turned = 0;
    z->r = z->wait = r; z->got = 0; z->want = want;
    return true;
}

static inline __attribute__((always_inline)) void zoom_one(spectrum_zoom_t *z, float xr, float xi)
{
    const float yr = xr * z->pr - xi * z->pi, yi = xr * z->pi + xi * z->pr;
    const float npr = z->pr * z->cr - z->pi * z->sr, npi = z->pr * z->sr + z->pi * z->cr;
    z->pr = npr; z->pi = npi;
    if ((++z->turned & 255) == 0) { const float m = 1.0f / sqrtf(npr * npr + npi * npi); z->pr *= m; z->pi *= m; }
    if (z->r == 1) { z->zre[z->got] = yr; z->zim[z->got++] = yi; return; }
    /* The CIC in whole numbers, which wrap and come back right: 17 bits under
       full scale and r^3 = 4096 on top of it stay inside 32. */
    z->i1r += (uint32_t)(int32_t)(yr * 131072.0f); z->i1i += (uint32_t)(int32_t)(yi * 131072.0f);
    z->i2r += z->i1r; z->i2i += z->i1i; z->i3r += z->i2r; z->i3i += z->i2i;
    if (--z->wait) return;
    z->wait = z->r;
    const uint32_t d1r = z->i3r - z->c1r, d1i = z->i3i - z->c1i; z->c1r = z->i3r; z->c1i = z->i3i;
    const uint32_t d2r = d1r - z->c2r, d2i = d1i - z->c2i; z->c2r = d1r; z->c2i = d1i;
    const uint32_t d3r = d2r - z->c3r, d3i = d2i - z->c3i; z->c3r = d2r; z->c3i = d2i;
    z->zre[z->got] = (float)(int32_t)d3r * z->gain;
    z->zim[z->got++] = (float)(int32_t)d3i * z->gain;
}

bool spectrum_zoom_u8(spectrum_zoom_t *z, const uint8_t *iq, int pairs)
{
    const int left = (z->want - z->got) * z->r - (z->r - z->wait), n = left < pairs ? left : pairs;
    if (n < 1) return z->got >= z->want;
    /* Remove receiver bias before mixing. The demodulator still gets the
       original carrier samples. */
    int sum_i = 0, sum_q = 0;
    for (int k = 0; k < n; k++) { sum_i += iq[2 * k]; sum_q += iq[2 * k + 1]; }
    const float dc_i = (float)sum_i / n, dc_q = (float)sum_q / n;
    for (int k = 0; k < n; k++)
        zoom_one(z, ((float)iq[2 * k] - dc_i) * (1.0f / 127.5f), ((float)iq[2 * k + 1] - dc_q) * (1.0f / 127.5f));
    return z->got >= z->want;
}

bool spectrum_zoom_s16(spectrum_zoom_t *z, const uint8_t *le, int pairs)
{
    for (int k = 0; k < pairs && z->got < z->want; k++, le += 4)
        zoom_one(z, (int16_t)(le[0] | le[1] << 8) * (1.0f / 32768.0f), (int16_t)(le[2] | le[3] << 8) * (1.0f / 32768.0f));
    return z->got >= z->want;
}

/* The CIC's response at f (Hz) for decimation r at input rate fs, as power
   in dB: |h|^3 in amplitude, squared. */
static float cic_db(float f, int r, float fs)
{
    if (r <= 1 || f == 0) return 0;
    const float x = (float)M_PI * f / fs;
    const float h = sinf(x * r) / (r * sinf(x));
    return 60.0f * log10f(fabsf(h) > 1e-6f ? fabsf(h) : 1e-6f);
}

/* Every second sample from `odd`, transformed in the context's own arrays. */
static void half_fft(spectrum_zoom_t *z, int odd)
{
    for (int k = 0; k < SPEC_FFT_N; ++k) {
        z->fft.re[k] = z->zre[2 * k + odd];
        z->fft.im[k] = z->zim[2 * k + odd];
    }
    spectrum_context_fft(&z->fft, SPEC_FFT_N);
}

void spectrum_zoom_read(spectrum_zoom_t *z, float *out)
{
    const int got = z->got;
    /* The Hann window by a turning cosine: no table for four lengths. */
    const float step = 2.0f * (float)M_PI / (float)(got - 1);
    const float cs = cosf(step), sn = sinf(step);
    float c = 1.0f, s = 0.0f;
    for (int k = 0; k < got; ++k) {
        const float w = 0.5f - 0.5f * c, next = c * cs - s * sn;
        z->zre[k] *= w; z->zim[k] *= w;
        s = c * sn + s * cs; c = next;
    }
    for (int k = got; k < SPEC_ZOOM_N; ++k) z->zre[k] = z->zim[k] = 0;
    half_fft(z, 0);
    memcpy(z->ere, z->fft.re, sizeof(z->ere));
    memcpy(z->eim, z->fft.im, sizeof(z->eim));
    half_fft(z, 1);
    const float scale = 4.0f / ((float)got * (float)got);
    const float bin_hz = (float)z->rate / (float)z->r / SPEC_ZOOM_N;
    const float tc = cosf((float)M_PI / SPEC_FFT_N), ts = -sinf((float)M_PI / SPEC_FFT_N);
    for (int i = 0; i < SPEC_FFT_N; ++i) {
        /* Bins below the centre are the transform's top quarter, which the
           two halves give as a difference; those above it are the sum. */
        const int bin = i - SPEC_FFT_N / 2, k = bin & (SPEC_FFT_N - 1);
        float wr = z->fft.tw_re[k / 2], wi = z->fft.tw_im[k / 2];
        if (k & 1) { const float t = wr * tc - wi * ts; wi = wr * ts + wi * tc; wr = t; }
        const float sign = bin < 0 ? -1.0f : 1.0f;
        const float re = z->ere[k] + sign * (z->fft.re[k] * wr - z->fft.im[k] * wi);
        const float im = z->eim[k] + sign * (z->fft.re[k] * wi + z->fft.im[k] * wr);
        float p = (re * re + im * im) * scale;
        if (p < 1e-12f) p = 1e-12f;
        out[i] = 10.0f * log10f(p) - cic_db(bin * bin_hz, z->r, (float)z->rate);
    }
    z->got = 0;
}
