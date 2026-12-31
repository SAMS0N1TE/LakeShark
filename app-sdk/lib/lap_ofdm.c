/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A module is built for size; this is all inner loops. */
#pragma GCC optimize("O2")
#include "lap_ofdm.h"
#include <math.h>
#include <string.h>

#define PREFIX 9                        /* blocks of 0.5 us summed: 4.5 of the 4.69 us */
#define USEFUL (1e6f / 15000 * 2)       /* blocks, 133.33 */
#define PERIOD (USEFUL * (1 + 144.f / 2048))
#define RATIO 4.2f                      /* noise alone passes it once in some thousand looks */
#define SHARE .07f
#define OTHER .55f                      /* the most a wrong lag may show of it */

static int blocks_after(int m) { return (int)(m * PERIOD + .5f); }

/* Per block: the sum of x[n] * conj(x[n + lag]). */
static void product(const int16_t *iq, int block, int n, int lag, float *re, float *im)
{
    const int16_t *a = iq, *b = iq + 2 * lag;
    for (int g = 0; g < n; g++) {
        int32_t r = 0, i = 0;
        for (int k = 0; k < block; k++, a += 2, b += 2) {
            r += a[0] * b[0] + a[1] * b[1];
            i += a[1] * b[0] - a[0] * b[1];
        }
        re[g] = (float)r; im[g] = (float)i;
    }
}

typedef struct { float re, im, n; } sum_t;
/* The prefix that begins at block g against its copy, each side's power taken out. */
static sum_t prefix(const lap_ofdm_work_t *w, int g)
{
    float re = 0, im = 0, e1 = 0, e2 = 0;
    for (int k = g; k < g + PREFIX; k++) { re += w->re[k]; im += w->im[k]; e1 += w->e[k]; e2 += w->e[k + (int)USEFUL]; }
    const float n = sqrtf(e1 * e2);
    return n > 0 ? (sum_t){ re / n, im / n, n } : (sum_t){ 0, 0, 0 };
}
static sum_t fold(const lap_ofdm_work_t *w, int start, int n, int *symbols)
{
    sum_t s = { 0, 0, 0 };
    int m = 0;
    for (int g; (g = start + blocks_after(m)) + PREFIX + (int)USEFUL + 1 < n; m++) {
        const sum_t p = prefix(w, g);
        s.re += p.re; s.im += p.im; s.n += p.n;
    }
    *symbols = m;
    if (m) { s.re /= m; s.im /= m; s.n /= m; }
    return s;
}

/* A small transform: the prefix is 64 to 128 samples long. */
static void fft(float *re, float *im, int n)
{
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const float a = -6.2831853f / (float)len, wr = cosf(a), wi = sinf(a);
        for (int i = 0; i < n; i += len) {
            float cr = 1, ci = 0;
            for (int k = i; k < i + len / 2; k++) {
                const int q = k + len / 2;
                const float tr = re[q] * cr - im[q] * ci, ti = re[q] * ci + im[q] * cr;
                re[q] = re[k] - tr; im[q] = im[k] - ti; re[k] += tr; im[k] += ti;
                const float t = cr * wr - ci * wi;
                ci = cr * wi + ci * wr; cr = t;
            }
        }
    }
}

/* A Zadoff-Chu symbol is its own mirror image about its middle, whatever its root. The carrier offset, `turns` of a
 * circle a sample as far as the spectrum tells, makes a slow tone of the product of both halves; the transform finds
 * what is left of it. */
static bool mirrored(const int16_t *iq, int pairs, int from, int useful, int slack, float turns)
{
    enum { BLOCK = 8, POINTS = 64 };
    const int half = BLOCK * POINTS;
    const float cr = cosf(12.566371f * turns), ci = -sinf(12.566371f * turns);
    if (half > useful / 2 - slack) return false;
    for (int d = 0; d <= 4 * slack; d += 2) {
        const int sum = 2 * from + useful - 2 * slack + d, hi = (sum + 1) / 2, lo = sum - hi;
        if (lo - half < 0 || hi + half >= pairs) return false;
        float re[POINTS], im[POINTS], pr = 1, pi = 0, e = 0;
        const int16_t *a = iq + 2 * hi, *b = iq + 2 * lo;
        for (int q = 0; q < POINTS; q++) {
            float r = 0, i = 0;
            for (int k = 0; k < BLOCK; k++, a += 2, b -= 2) {
                const float x = (float)(a[0] * b[0] + a[1] * b[1]), y = (float)(a[1] * b[0] - a[0] * b[1]);
                r += x * pr - y * pi; i += x * pi + y * pr;
                e += (float)(a[0] * a[0] + a[1] * a[1] + b[0] * b[0] + b[1] * b[1]);
                const float t = pr * cr - pi * ci;
                pi = pr * ci + pi * cr; pr = t;
            }
            re[q] = r; im[q] = i;
        }
        fft(re, im, POINTS);
        for (int q = 0; q < POINTS; q++) if (4 * (re[q] * re[q] + im[q] * im[q]) > .16f * e * e) return true;
    }
    return false;
}

bool lap_ofdm_look(lap_ofdm_work_t *w, int16_t *iq, unsigned pairs, uint32_t rate, lap_ofdm_hit_t *out)
{
    memset(out, 0, sizeof(*out));
    out->rate = rate;
    if (!iq || pairs > LAP_OFDM_PAIRS || (rate != 16000000 && rate != 20000000 && rate != 40000000)) return false;
    const int block = (int)(rate / 2000000), lag = (int)((rate + 7500) / 15000), blocks = (int)pairs / block;
    const int n = blocks < LAP_OFDM_BLOCKS ? blocks : LAP_OFDM_BLOCKS;
    const int products = ((int)pairs - lag) / block;
    if (products < 3 * LAP_OFDM_FOLD) return false;

    int32_t mi = 0, mq = 0;
    for (unsigned i = 0; i < pairs; i++) { mi += iq[2 * i]; mq += iq[2 * i + 1]; }
    mi /= (int32_t)pairs; mq /= (int32_t)pairs;
    float all = 0;
    for (int g = 0, i = 0; g < n; g++) {
        int32_t e = 0;
        for (int k = 0; k < block; k++, i += 2) {
            const int32_t a = (iq[i] - mi) >> 3, b = (iq[i + 1] - mq) >> 3;     /* 20 products fit 32 bits */
            iq[i] = (int16_t)a; iq[i + 1] = (int16_t)b;
            e += a * a + b * b;
        }
        w->e[g] = (float)e + 1;
        all += (float)e;
    }
    pairs = (unsigned)(n * block);
    product(iq, block, products < n ? products : n, lag, w->re, w->im);

    int at = 0, m;
    float top = 0;
    for (int b = 0; b < LAP_OFDM_FOLD; b++) {
        const sum_t s = fold(w, b, n, &m);
        w->t2[b] = s.re * s.re + s.im * s.im;
        if (w->t2[b] > top) { top = w->t2[b]; at = b; }
    }
    /* The middle of all places is what chance does with this look's own bandwidth and bursts. */
    memcpy(w->sort, w->t2, sizeof(w->sort));
    for (int i = 0; i <= LAP_OFDM_FOLD / 2; i++) {
        int low = i;
        for (int k = i + 1; k < LAP_OFDM_FOLD; k++) if (w->sort[k] < w->sort[low]) low = k;
        const float t = w->sort[i]; w->sort[i] = w->sort[low]; w->sort[low] = t;
    }
    const float mid = w->sort[LAP_OFDM_FOLD / 2];
    out->share = sqrtf(top);
    out->ratio = mid > 0 ? sqrtf(top / mid) : 0;
    if (out->ratio < RATIO || out->share < SHARE) return true;

    const sum_t s = fold(w, at, n, &m);
    const float cr = s.re / out->share, ci = s.im / out->share;
    out->power = out->share * s.n / (float)(PREFIX * block) * 64.f / 1073741824.f;
    out->turn = atan2f(-s.im, s.re) / 6.2831853f;       /* x[n] conj(x[n+lag]) turns by minus the offset */
    if (out->turn < 0) out->turn += 1;

    /* Which symbols have it, and the spectrum of what the two ends share: noise and everybody else average out. */
    const int bins = rate == 40000000 ? 128 : 64, skip = (PREFIX * block - bins) / 2;
    float xr[LAP_OFDM_BINS], xi[LAP_OFDM_BINS], yr[LAP_OFDM_BINS], yi[LAP_OFDM_BINS];
    unsigned have = 0;
    out->bins = (uint8_t)bins;
    for (int k = 0; k < m && k < 32; k++) {
        const int g = at + blocks_after(k), from = g * block + skip;
        const sum_t p = prefix(w, g);
        if (p.re * cr + p.im * ci > .5f * out->share) { have |= 1u << k; out->symbols++; }
        for (int i = 0; i < bins; i++) {
            const int16_t *a = iq + 2 * (from + i), *b = a + 2 * lag;
            xr[i] = a[0]; xi[i] = a[1]; yr[i] = b[0]; yi[i] = b[1];
        }
        fft(xr, xi, bins); fft(yr, yi, bins);
        const float scale = p.n > 0 ? 1 / (p.n * (float)m) : 0;
        for (int i = 0; i < bins; i++) {
            const float r = xr[i] * yr[i] + xi[i] * yi[i], j = xi[i] * yr[i] - xr[i] * yi[i];
            out->spec[(i + bins / 2) % bins] += scale * (r * cr + j * ci);
        }
    }
    /* A narrow signal is like itself at every lag, a wide one only at the right one. */
    static const int8_t WRONG[] = { -40, -9, 9, 40 };
    for (int i = 0; i < 4; i++) {
        product(iq, block, products - 40 < n ? products - 40 : n, lag + WRONG[i], w->re, w->im);
        int c;
        const sum_t o = fold(w, at, n - 40, &c);
        if (o.re * o.re + o.im * o.im > OTHER * OTHER * top) return true;
    }
    out->found = true;
    if (out->symbols >= 6 && out->symbols <= 10 && out->share > .12f) {
        float at_bin = 0, sum = 0, peak = 0;
        int marks = 0;
        for (int i = 0; i < bins; i++) if (out->spec[i] > peak) peak = out->spec[i];
        for (int i = 0; i < bins; i++) if (out->spec[i] > peak / 3) { sum += 1; at_bin += (float)(i - bins / 2); }
        for (int k = 0; k < m && k < 32; k++)
            if (have >> k & 1) marks += mirrored(iq, (int)pairs, (at + blocks_after(k)) * block + PREFIX * block, lag, 2 * block,
                                                          at_bin / sum / (float)bins);
        out->sync = marks >= 2;
    }
    return true;
}

void lap_ofdm_visit_begin(lap_ofdm_visit_t *v) { memset(v, 0, sizeof(*v)); }

void lap_ofdm_visit_add(lap_ofdm_visit_t *v, const lap_ofdm_hit_t *h, uint32_t centre_hz, int64_t us)
{
    if (v->looks && (v->rate != h->rate || v->centre_hz != centre_hz)) lap_ofdm_visit_begin(v);
    if (v->looks >= LAP_OFDM_LOOKS) return;
    if (!v->looks) { v->rate = h->rate; v->centre_hz = centre_hz; v->first_us = us; }
    const unsigned i = v->looks++;
    v->last_us = us;
    v->good[i] = h->found;
    if (!h->found) return;
    v->turn[i] = h->turn; v->power[i] = h->power;
    v->hits++; v->syncs += h->sync;
    v->bins = h->bins;
    for (int k = 0; k < h->bins; k++) v->spec[k] += h->spec[k];
}

static float apart(float a, float b) { const float d = fabsf(a - b); return d > .5f ? 1 - d : d; }

bool lap_ofdm_visit_says(const lap_ofdm_visit_t *v, lap_ofdm_say_t *out)
{
    memset(out, 0, sizeof(*out));
    out->looks = v->looks;
    if (v->hits < LAP_OFDM_AGREE) return false;
    unsigned most = 0;
    float power = 0, p[LAP_OFDM_LOOKS];
    for (unsigned i = 0; i < v->looks; i++) {
        unsigned n = 0;
        for (unsigned k = 0; v->good[i] && k < v->looks; k++)
            if (v->good[k] && apart(v->turn[i], v->turn[k]) < .1f) {
                unsigned at = n++;
                for (; at && p[at - 1] > v->power[k]; at--) p[at] = p[at - 1];
                p[at] = v->power[k];
            }
        if (n > most) { most = n; power = p[n / 2]; }      /* the middle one: a frame of Wi-Fi on top lifts a few by 10 dB */
    }
    out->hits = most;
    out->db = power > 0 ? 10 * log10f(power) : -200;
    /* Chance spreads its offsets: a sender has one. */
    if (most < LAP_OFDM_AGREE || most * 4 < v->hits * 3) return false;

    float s[LAP_OFDM_BINS], top = 0;
    const int n = v->bins;
    for (int i = 0; i < n; i++) {
        float a = 0;
        int c = 0;
        for (int k = i - 1; k <= i + 1; k++) if (k >= 0 && k < n && k != n / 2) { a += v->spec[k]; c++; }     /* the middle: DC */
        s[i] = a / (float)c;
        if (s[i] > top) top = s[i];
    }
    /* Its level is the mean of what is over a third of the top; the sides are at half of that. */
    float mean = 0;
    int c = 0;
    for (int i = 0; i < n; i++) if (s[i] > top / 3) { mean += s[i]; c++; }
    mean /= (float)c;
    int best = 0, lo = 0, hi = -1;
    for (int i = 0; i < n; i++) {
        if (s[i] < mean / 2) continue;
        int end = i, holes = 0, had = 0;
        for (int k = i; k < n && holes <= 2; k++) {
            if (s[k] >= mean / 2) { end = k; holes = 0; had++; }
            else holes++;
        }
        if (had > best) { best = had; lo = i; hi = end; }
        i = end;
    }
    const float bin = (float)v->rate / 1e6f / (float)n;
    out->width = (float)(hi - lo + 1) * bin;
    out->mhz = (float)(v->centre_hz / 1e6) + ((float)(lo + hi) / 2 - (float)n / 2) * bin;
    out->cut = lo <= 1 || hi >= n - 2;
    out->burst = v->syncs * 2 > v->hits;
    return out->width >= LAP_OFDM_NARROW;
}
