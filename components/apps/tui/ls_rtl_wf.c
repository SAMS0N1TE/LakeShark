/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_rtl_wf.h"

#include <math.h>
#include <string.h>

#define PI2 6.2831853f
#define STAGES LS_RTL_STAGES
#define RATE_MAX 2560000u                /* more than this and the dongle loses samples */

uint32_t ls_rtl_tune(const ls_rtl_plan_t *p, int k)
{
    const uint64_t span = p->hi - p->lo;
    if (p->steps == 1) return p->lo + (uint32_t)(span / 2) - (uint32_t)p->shift;
    const int64_t points = (int64_t)p->cols * p->per, mid = points * (2 * k + 1) / (2 * p->steps);
    return p->lo + (uint32_t)(span * (uint64_t)(2 * mid + 1) / (uint64_t)(2 * points));
}
static int64_t first_of(const ls_rtl_plan_t *p, int k) { return (int64_t)p->cols * p->per * k / p->steps; }
static int64_t mid_of(const ls_rtl_plan_t *p, int k) { return (int64_t)p->cols * p->per * (2 * k + 1) / (2 * p->steps); }

bool ls_rtl_plan(ls_rtl_plan_t *p, uint32_t lo, uint32_t hi, int cols)
{
    if (hi <= lo || cols < 64 || cols > LS_RTL_COLS) return false;
    const uint32_t span = hi - lo;
    *p = (ls_rtl_plan_t){ .lo = lo, .hi = hi, .cols = cols, .steps = 1, .r = 1 };
    if (span <= LS_RTL_LIVE_MAX) {
        p->rate = span <= 1000000 ? 1200000 : span <= 2000000 ? 2400000 : RATE_MAX;
        /* At most half of what is left is shown: the rest is where the filter folds. */
        p->r = (int)(p->rate / (2 * span));
        p->r = p->r < 1 ? 1 : p->r > 16 ? 16 : p->r;
        p->n = (uint64_t)span * 1024u * (unsigned)p->r / p->rate >= (unsigned)cols ? 1024 : 2048;
        if ((uint64_t)span * 3u <= p->rate) p->shift = (int32_t)(p->rate / 4);
        return true;
    }
    uint32_t best = 0;
    for (int n = 512; n <= 2048; n *= 2) {
        const uint64_t full = (uint64_t)span * (unsigned)n;
        uint64_t per = (full + (uint64_t)cols * RATE_MAX - 1) / ((uint64_t)cols * RATE_MAX);
        if (!per) per = 1;
        const uint32_t rate = (uint32_t)((full + per * (unsigned)cols / 2) / (per * (unsigned)cols));
        /* A finer transform costs more: only for a rate that is worth it, or
           for as many points as there are columns. */
        if (rate <= best + best / 50 && p->per > 1) continue;
        best = rate;
        p->rate = rate; p->n = n; p->per = (int)per;
    }
    if (best < 1000000) return false;
    const int used = p->n * 4 / 5;
    p->steps = (int)(((int64_t)cols * p->per + used - 1) / used);
    if (p->steps < 2) p->steps = 2;
    return true;
}

static void tables(ls_rtl_wf_t *w)
{
    const int n = w->p.n;
    if (w->tables == n) return;
    w->tables = n;
    for (int i = 0; i < n; i++) {
        const double a = 6.283185307179586 * i / n;
        w->cw[i] = (float)cos(a);
        w->sw[i] = (float)-sin(a);
        w->win[i] = 0.5f - 0.5f * w->cw[i];
        int at = 0, len = n, k = i;
        for (; len >= 4; k /= 4) { len /= 4; at += (k & 3) * len; }
        w->at[i] = (uint16_t)(at + (len == 2 ? (k & 1) : 0));
    }
}

/* Four at a time, and one stage of two where n is no power of four. */
void ls_rtl_fft(ls_rtl_wf_t *w)
{
    const int n = w->p.n;
    float *restrict re = w->re, *restrict im = w->im;
    const float *cw = w->cw, *sw = w->sw;
    int len = n;
    for (; len >= 4; len /= 4) {
        const int q = len / 4, step = n / len;
        for (int b = 0; b < n; b += len) {
            float *ar = re + b, *ai = im + b, *br = ar + q, *bi = ai + q, *cr = br + q, *ci = bi + q, *dr = cr + q, *di = ci + q;
            for (int j = 0, t = 0; j < q; j++, t += step) {
                const float t0r = ar[j] + cr[j], t0i = ai[j] + ci[j], t1r = ar[j] - cr[j], t1i = ai[j] - ci[j];
                const float t2r = br[j] + dr[j], t2i = bi[j] + di[j], t3r = bi[j] - di[j], t3i = dr[j] - br[j];
                ar[j] = t0r + t2r; ai[j] = t0i + t2i;
                const float y1r = t1r + t3r, y1i = t1i + t3i, y2r = t0r - t2r, y2i = t0i - t2i, y3r = t1r - t3r, y3i = t1i - t3i;
                const float c1 = cw[t], s1 = sw[t], c2 = cw[2 * t], s2 = sw[2 * t], c3 = cw[3 * t], s3 = sw[3 * t];
                br[j] = y1r * c1 - y1i * s1; bi[j] = y1r * s1 + y1i * c1;
                cr[j] = y2r * c2 - y2i * s2; ci[j] = y2r * s2 + y2i * c2;
                dr[j] = y3r * c3 - y3i * s3; di[j] = y3r * s3 + y3i * c3;
            }
        }
    }
    if (len == 2) for (int b = 0; b < n; b += 2) {
        const float r = re[b + 1], i = im[b + 1];
        re[b + 1] = re[b] - r; im[b + 1] = im[b] - i;
        re[b] += r; im[b] += i;
    }
}

static void add(ls_rtl_wf_t *w)
{
    const int n = w->p.n;
    ls_rtl_fft(w);
    for (int i = 0; i < n; i++) w->acc[i] += w->re[i] * w->re[i] + w->im[i] * w->im[i];
    w->looks++;
}
static void clear(ls_rtl_wf_t *w) { memset(w->acc, 0, sizeof(w->acc)); w->looks = 0; }

void ls_rtl_broken(ls_rtl_wf_t *w)
{
    memset(w->ir, 0, sizeof(w->ir)); memset(w->ii, 0, sizeof(w->ii));
    memset(w->cr, 0, sizeof(w->cr)); memset(w->ci, 0, sizeof(w->ci));
    w->got = -STAGES;                         /* the filter fills first */
    w->wait = w->p.r;
}

void ls_rtl_begin(ls_rtl_wf_t *w, const ls_rtl_plan_t *p)
{
    w->p = *p;
    tables(w);
    clear(w);
    ls_rtl_broken(w);
    memset(w->col, 0, sizeof(w->col));
    if (!w->dc_seen) w->dc_i = w->dc_q = 127.5f;
}

static void narrow(ls_rtl_wf_t *w, const uint8_t *iq, int pairs)
{
    const int n = w->p.n, r = w->p.r;
    const bool turned = w->p.shift != 0;
    const float scale = 1.0f / ((float)r * r * r * r * r) / 1024.0f;
    /* The converter's zero, in the same units: 8 to one of the samples. */
    const int zi = (int)lrintf(w->dc_i * 8.0f), zq = (int)lrintf(w->dc_q * 8.0f);
    for (int k = 0; k < pairs; k++) {
        const int xi = iq[2 * k] * 8 - zi, xq = iq[2 * k + 1] * 8 - zq;
        int yr = xi, yi = xq;
        /* What was tuned a quarter of the rate too low comes down by as much. */
        if (turned) switch (w->turn++ & 3) {
        case 1: yr = xq; yi = -xi; break;
        case 2: yr = -xi; yi = -xq; break;
        case 3: yr = -xq; yi = xi; break;
        default: break;
        }
        if (r == 1) {
            if (w->got < 0) { w->got++; continue; }
            w->zr[w->got] = (float)yr / 1024.0f; w->zi[w->got++] = (float)yi / 1024.0f;
        } else {
            /* Whole numbers that wrap and come back right: 11 bits of sample
               and five stages of 16 are 31. */
            w->ir[0] += (uint32_t)yr; w->ir[1] += w->ir[0]; w->ir[2] += w->ir[1]; w->ir[3] += w->ir[2]; w->ir[4] += w->ir[3];
            w->ii[0] += (uint32_t)yi; w->ii[1] += w->ii[0]; w->ii[2] += w->ii[1]; w->ii[3] += w->ii[2]; w->ii[4] += w->ii[3];
            if (--w->wait) continue;
            w->wait = r;
            uint32_t a = w->ir[4], b = w->ii[4];
            for (int s = 0; s < STAGES; s++) {
                const uint32_t da = a - w->cr[s], db = b - w->ci[s];
                w->cr[s] = a; w->ci[s] = b;
                a = da; b = db;
            }
            if (w->got < 0) { w->got++; continue; }
            w->zr[w->got] = (float)(int32_t)a * scale; w->zi[w->got++] = (float)(int32_t)b * scale;
        }
        if (w->got < n) continue;
        for (int i = 0; i < n; i++) { w->re[i] = w->zr[i] * w->win[i]; w->im[i] = w->zi[i] * w->win[i]; }
        add(w);
        /* The next look has half of this one's samples. */
        memmove(w->zr, w->zr + n / 2, (size_t)n / 2 * sizeof(float));
        memmove(w->zi, w->zi + n / 2, (size_t)n / 2 * sizeof(float));
        w->got = n / 2;
    }
}

void ls_rtl_feed(ls_rtl_wf_t *w, const uint8_t *iq, int pairs, int most)
{
    const int n = w->p.n;
    if (pairs < 1) return;
    /* The converter's zero is the same in every tune, so it is followed over
       many: a carrier in the middle of one is not taken for it. */
    uint32_t si = 0, sq = 0;
    int m = 0;
    for (int k = 0; k + 1 < pairs; k += 2, m++) { si += iq[2 * k]; sq += iq[2 * k + 1]; }
    const float mi = m ? (float)si / m : 127.5f, mq = m ? (float)sq / m : 127.5f;
    const float by = w->dc_seen < 16 ? 1.0f / (float)(4 + w->dc_seen++) : 0.05f;
    w->dc_i += (mi - w->dc_i) * by; w->dc_q += (mq - w->dc_q) * by;
    if (w->p.r > 1 || w->p.shift) { narrow(w, iq, pairs); return; }
    const int can = pairs / n, looks = can < most ? can : most;
    for (int l = 0; l < looks; l++) {
        const uint8_t *x = iq + 2 * (int)((int64_t)(pairs - n) * l / (looks > 1 ? looks - 1 : 1));
        const float s = 1.0f / 128.0f;
        for (int i = 0; i < n; i++) {
            const float g = w->win[i] * s;
            w->re[i] = ((float)x[2 * i] - w->dc_i) * g;
            w->im[i] = ((float)x[2 * i + 1] - w->dc_q) * g;
        }
        add(w);
    }
}

static float db_of(float p) { return p > 1e-20f ? 10.0f * log10f(p) : -200.0f; }

/* What the CIC stages take off at `x` of the transform's width, as power. */
static float cic_gain(float x, int r)
{
    if (r <= 1 || fabsf(x) < 1e-6f) return 1;
    const float a = 3.14159265f * x, h = sinf(a) / ((float)r * sinf(a / (float)r)), h2 = h * h;
    return 1.0f / (h2 * h2 * h2 * h2 * h2);
}

/* How far under its middle the dongle's filter is, dB, at |f| / rate from 0 in
   sixteenths: the start of what a sweep learns, and all a live view has, which
   cannot tell the filter from the band. */
static float edge(float x)
{
    static const float DB[9] = { 0, 0, 0, 0, 0, 0, -0.7f, -3.3f, -6.9f };   /* measured at 2.56 MS/s */
    const float at = fabsf(x) * 16.0f;
    const int i = at >= 7.999f ? 7 : (int)at;
    return DB[i] + (DB[i + 1] - DB[i]) * (at - (float)i);
}

bool ls_rtl_live_row(ls_rtl_wf_t *w, float gain_db, float *db)
{
    const ls_rtl_plan_t *p = &w->p;
    if (!w->looks) return false;
    const int n = p->n;
    const float width = (float)((double)(p->hi - p->lo) * n * p->r / p->rate / p->cols);   /* points to a column */
    const float scale = 4.0f / ((float)n * (float)n) / (float)w->looks;
    const bool wide = p->r == 1 && !p->shift;
    for (int c = 0; c < p->cols; c++) {
        const float a = (float)n / 2 + 0.5f + ((float)c - (float)p->cols / 2) * width, b = a + width;
        float sum = 0;
        for (int i = (int)a; i < b && i < n; i++) {
            if (i < 0) continue;
            const float from = i > a ? (float)i : a, to = i + 1 < b ? (float)(i + 1) : b;
            sum += (to - from) * w->acc[w->at[(i + n / 2) & (n - 1)]];
        }
        const float x = ((a + b) / 2 - (float)n / 2 - 0.5f) / (float)n;
        db[c] = db_of(sum / width * scale * cic_gain(x, p->r)) - gain_db - (wide ? edge(x) : 0);
    }
    clear(w);
    return true;
}

/* A middle value of v, which is put in order. */
static float middle(float *v, int n, int pct)
{
    for (int i = 1; i < n; i++) {
        const float x = v[i];
        int j = i;
        for (; j && v[j - 1] > x; j--) v[j] = v[j - 1];
        v[j] = x;
    }
    return v[(n - 1) * pct / 100];
}

bool ls_rtl_step(ls_rtl_wf_t *w, int k, float gain_db, float *db)
{
    const ls_rtl_plan_t *p = &w->p;
    if (k == 0) memset(w->col, 0, sizeof(w->col));
    if (!w->looks) return false;
    const int n = p->n, group = n / LS_RTL_GROUPS;
    const int64_t a = first_of(p, k), e = first_of(p, k + 1), mid = mid_of(p, k);
    const int from = (int)(a - mid) + n / 2, to = (int)(e - mid) + n / 2;     /* places, low to high */
    const float scale = 4.0f / ((float)n * (float)n) / (float)w->looks;

    if (!w->seen) for (int g = 0; g < LS_RTL_GROUPS; g++) w->shape[g] = edge(((float)g + 0.5f) / LS_RTL_GROUPS - 0.5f);
    float level[LS_RTL_GROUPS], have[LS_RTL_GROUPS], t[LS_RTL_N_MAX / LS_RTL_GROUPS];
    int many = 0;
    for (int g = 0; g < LS_RTL_GROUPS; g++) {
        level[g] = 1000;
        if (g * group < from || (g + 1) * group > to) continue;
        for (int i = 0; i < group; i++) t[i] = w->acc[w->at[(g * group + i + n / 2) & (n - 1)]];
        level[g] = db_of(middle(t, group, 40) * scale) - w->shape[g];
        have[many++] = level[g];
    }
    if (many > 8) {
        const float quiet = middle(have, many, 40), by = 0.03f + 2.0f / (float)(8 + w->seen);
        float sum = 0;
        for (int g = 0; g < LS_RTL_GROUPS; g++) {
            if (level[g] > 999) continue;
            const float off = level[g] - quiet;
            w->shape[g] += off > 0.3f ? by * 0.8f : off < -0.3f ? -by * 1.2f : off * by;
            w->shape[g] = w->shape[g] > 4 ? 4 : w->shape[g] < -20 ? -20 : w->shape[g];
            sum += w->shape[g];
        }
        /* The slope only: the level stays the band's. The ends that no tune
           uses go on as the last place that is. */
        sum /= (float)many;
        int lo = 0, hi = LS_RTL_GROUPS - 1;
        while (level[lo] > 999) lo++;
        while (level[hi] > 999) hi--;
        for (int g = lo; g <= hi; g++) w->shape[g] -= sum;
        for (int g = 0; g < lo; g++) w->shape[g] = w->shape[lo];
        for (int g = hi + 1; g < LS_RTL_GROUPS; g++) w->shape[g] = w->shape[hi];
        w->seen++;
    }

    float slope = 0, up = 1;
    for (int i = from; i < to; i++) {
        if (i == from || i % 8 == 0) {
            /* Between the middles of two groups, eight points at a time. */
            const float x = ((float)i + 4) / (float)group - 0.5f;
            const int g = x < 0 ? 0 : x >= LS_RTL_GROUPS - 1 ? LS_RTL_GROUPS - 2 : (int)x;
            slope = w->shape[g] + (w->shape[g + 1] - w->shape[g]) * (x - (float)g);
            up = powf(10.0f, -0.1f * slope);
        }
        const float v = w->acc[w->at[(i + n / 2) & (n - 1)]] * up;
        const int c = (int)((mid + i - n / 2) / p->per);
        if (c >= 0 && c < p->cols && v * scale > w->col[c]) w->col[c] = v * scale;
    }
    const int c0 = (int)(a / p->per), c1 = (int)((e - 1) / p->per);
    for (int c = c0; c <= c1 && c < p->cols; c++) db[c] = db_of(w->col[c]) - gain_db;
    clear(w);
    return true;
}

static const int16_t GAINS[] = { 0, 87, 144, 207, 254, 297, 338, 386, 421, 445, 480 };
#define GAIN_N ((int)(sizeof(GAINS) / sizeof(GAINS[0])))
int ls_rtl_agc_tenths(const ls_rtl_agc_t *a) { return GAINS[a->at]; }
void ls_rtl_agc_reset(ls_rtl_agc_t *a) { *a = (ls_rtl_agc_t){ .at = 7 }; }
bool ls_rtl_agc_row(ls_rtl_agc_t *a, int peak, int clip_pm)
{
    if (a->hold) a->hold--;
    if (clip_pm > 1) {
        a->row = 0;
        if (!a->at) return false;
        a->at -= clip_pm > 50 && a->at > 2 ? 3 : 1;
        a->hold = 100;
        return true;
    }
    if (peak > 50) { a->row = 0; return false; }
    if (a->hold || ++a->row < 10 || a->at >= GAIN_N - 1) return false;
    a->row = 0;
    a->at++;
    return true;
}
int ls_rtl_peak(const uint8_t *iq, int pairs, int *clip_pm)
{
    int most = 0, clipped = 0, seen = 0;
    for (int i = 0; i + 1 < 2 * pairs; i += 5, seen++) {       /* I and Q in turn */
        int v = iq[i] - 128;
        if (v < 0) v = -v - 1;
        if (v > most) most = v;
        clipped += v >= 127;
    }
    if (clip_pm) *clip_pm = seen ? clipped * 1000 / seen : 0;
    return most;
}
