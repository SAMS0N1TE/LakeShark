/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A module is built for size; this is all inner loops. */
#pragma GCC optimize("O2")
#include "ls_c6_wf.h"

#include <math.h>
#include <string.h>

static const uint32_t RATE[3] = { 16000000u, 40000000u, 80000000u };

static uint32_t whole_khz(uint64_t hz) { return (uint32_t)((hz + 500u) / 1000u * 1000u); }

static uint16_t columns_for(int columns, uint32_t covered, uint32_t bin_hz)
{
    /* Never more columns than the FFT has bins in the range: a column that
       repeats its neighbour is not detail. */
    const uint32_t real = covered / bin_hz;
    if (columns < 32) columns = 32;
    if (columns > LS_C6_WF_BINS) columns = LS_C6_WF_BINS;
    return (uint16_t)((uint32_t)columns > real && real >= 32 ? real : (uint32_t)columns);
}

bool ls_c6_wf_live(uint32_t centre, uint32_t span, int columns, ls_c6_wf_plan_t *out, const char **why)
{
    if (centre < LS_C6_WF_MIN || centre > LS_C6_WF_MAX) {
        if (why) *why = "the C6 takes 1950 to 2700 MHz";
        return false;
    }
    int r = 0;
    while (r < 2 && span > RATE[r]) r++;
    *out = (ls_c6_wf_plan_t){ .rate = RATE[r], .centre = whole_khz(centre), .steps = 1 };
    out->lo = out->centre - out->rate / 2;
    out->hi = out->centre + out->rate / 2;
    out->fft = columns > 512 ? 1024 : 512;
    out->bins = columns_for(columns, out->rate, out->rate / out->fft);
    return true;
}

bool ls_c6_wf_sweep(uint32_t lo, uint32_t hi, int columns, ls_c6_wf_plan_t *out, const char **why)
{
    if (lo > hi) { const uint32_t t = lo; lo = hi; hi = t; }
    if (lo < LS_C6_WF_MIN || hi > LS_C6_WF_MAX) {
        if (why) *why = "the C6 takes 1950 to 2700 MHz";
        return false;
    }
    if (hi - lo < 1000000u) {
        if (why) *why = "a C6 sweep is at least 1 MHz wide";
        return false;
    }
    /* 35 parts in 100 of a look: 28 MHz of 80, where the picture is flat. */
    int r = 0;
    while (r < 2 && (uint64_t)(hi - lo) > (uint64_t)RATE[r] * 35 / 100 * 3) r++;
    const uint32_t use = RATE[r] / 100 * 35;
    const uint32_t steps = (hi - lo + use - 1) / use;
    if (steps > LS_C6_WF_STEPS) {
        if (why) *why = "a C6 sweep is at most 168 MHz wide";
        return false;
    }
    *out = (ls_c6_wf_plan_t){ .sweep = true, .lo = lo, .hi = hi, .rate = RATE[r], .steps = (uint16_t)steps, .fft = 1024 };
    /* Steps share the range evenly, so none hangs past its end. */
    out->step = steps > 1 ? whole_khz((hi - lo) / steps) : 0;
    out->centre = whole_khz(lo + (hi - lo) / (2 * steps));
    out->bins = columns_for(columns, hi - lo, out->rate / out->fft);
    return true;
}

static void tables(ls_c6_wf_t *w, int n)
{
    if (w->table == n) return;
    w->table = (uint16_t)n;
    /* Blackman-Harris: a router at -20 dB must not lift the floor beside it
       over a Bluetooth beacon at -80. Hann's skirts do. */
    for (int i = 0; i < n; i++) {
        const double a = 2 * M_PI * i / n;
        w->win[i] = (float)(0.35875 - 0.48829 * cos(a) + 0.14128 * cos(2 * a) - 0.01168 * cos(3 * a));
    }
    for (int i = 0; i < n * 3 / 4; i++) {
        w->cs[i] = (float)cos(2 * M_PI * i / n);
        w->sn[i] = (float)-sin(2 * M_PI * i / n);
    }
}

static void fft(ls_c6_wf_t *w, int n)
{
    float *re = w->re, *im = w->im;
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    int q = 1;                           /* the size of the transforms already done */
    if (__builtin_ctz((unsigned)n) & 1) {
        for (int i = 0; i < n; i += 2) {
            const float r = re[i + 1], m = im[i + 1];
            re[i + 1] = re[i] - r; im[i + 1] = im[i] - m;
            re[i] += r; im[i] += m;
        }
        q = 2;
    }
    /* Two passes in one: three turns for four points instead of four, and
       each point fetched and stored half as often. */
    for (; q < n; q *= 4) {
        const int step = n / (4 * q);
        for (int k = 0; k < q; k++) {
            const float c1 = w->cs[k * step], s1 = w->sn[k * step], c2 = w->cs[2 * k * step], s2 = w->sn[2 * k * step],
                        c3 = w->cs[3 * k * step], s3 = w->sn[3 * k * step];
            for (int a = k; a < n; a += 4 * q) {
                const int b = a + q, c = b + q, d = c + q;     /* bit reversed: b is the even half's odd half */
                const float br = re[b] * c2 - im[b] * s2, bi = re[b] * s2 + im[b] * c2;
                const float cr = re[c] * c1 - im[c] * s1, ci = re[c] * s1 + im[c] * c1;
                const float dr = re[d] * c3 - im[d] * s3, di = re[d] * s3 + im[d] * c3;
                const float er = re[a] + br, ei = im[a] + bi, fr = re[a] - br, fi = im[a] - bi;
                const float gr = cr + dr, gi = ci + di, hr = cr - dr, hi = ci - di;
                re[a] = er + gr; im[a] = ei + gi;
                re[c] = er - gr; im[c] = ei - gi;
                re[b] = fr + hi; im[b] = fi - hr;
                re[d] = fr - hi; im[d] = fi + hr;
            }
        }
    }
}

void ls_c6_wf_begin(ls_c6_wf_t *w, const ls_c6_wf_plan_t *plan)
{
    w->plan = *plan;
    w->next = w->number = w->lost = w->looks = 0;
    w->started = w->row_us = 0;
    w->clipped = w->clip_row = false;
    tables(w, plan->fft);
    for (int i = 0; i < LS_C6_WF_BINS; i++) w->row[i] = -120;
}

/* The columns [from, to) of the row whose middles this look answers for. */
static void columns_of(const ls_c6_wf_plan_t *p, unsigned step, int *from, int *to)
{
    *from = (int)((uint64_t)step * p->bins / p->steps);
    *to = (int)((uint64_t)(step + 1) * p->bins / p->steps);
}

bool ls_c6_wf_look(ls_c6_wf_t *w, const lap_c6_look_t *l)
{
    const ls_c6_wf_plan_t *p = &w->plan;
    const int n = p->fft;
    if (!n || l->step >= p->steps || l->rate_hz != p->rate || l->pairs < n || l->pairs > LAP_C6_PAIRS ||
        l->center_hz != p->centre + l->step * p->step) return false;      /* the plan before this one */
    if (!l->step) { w->next = 0; w->clipped = false; }
    /* A row is one walk: a look that went missing drops it, not joins two. */
    if (w->next != l->step || (l->step && l->number != w->number + 1)) return false;
    if (!l->step) {
        if (w->started) w->row_us = l->device_us - w->started;
        w->started = l->device_us;
    }
    w->number = l->number;
    w->lost = l->lost;
    w->gain = l->gain;
    w->filter = l->filter_hz;
    w->clipped |= l->clipped != 0;
    w->looks++;

    /* The mixer leaks into its own middle; its mean is not a signal. */
    int64_t mi = 0, mq = 0;
    for (int i = 0; i < l->pairs; i++) { mi += w->iq[2 * i]; mq += w->iq[2 * i + 1]; }
    const float di = (float)mi / l->pairs, dq = (float)mq / l->pairs;
    memset(w->acc, 0, sizeof(float) * (size_t)n);
    int frames = 0;
    for (int at = 0; at + n <= l->pairs; at += n, frames++) {
        if (atomic_load_explicit(&w->cancel, memory_order_relaxed)) { w->next = 0; return false; }
        for (int i = 0; i < n; i++) {
            const float g = w->win[i] / 32768.f;
            w->re[i] = (w->iq[2 * (at + i)] - di) * g;
            w->im[i] = (w->iq[2 * (at + i) + 1] - dq) * g;
        }
        fft(w, n);
        for (int i = 0; i < n; i++) w->acc[i] += w->re[i] * w->re[i] + w->im[i] * w->im[i];
    }
    const float scale = 1.f / (frames * (0.35875f * n) * (0.35875f * n));   /* a full tone reads 0 dB */

    int from, to;
    columns_of(p, l->step, &from, &to);
    const double span = p->hi - p->lo, bin = (double)p->rate / n, first = (double)l->center_hz - p->rate / 2.0;
    for (int c = from; c < to; c++) {
        const double a = p->lo + span * c / p->bins, b = p->lo + span * (c + 1) / p->bins;
        int k0 = (int)ceil((a - first) / bin), k1 = (int)ceil((b - first) / bin);
        if (k1 <= k0) k1 = k0 + 1;
        float top = 0;
        for (int k = k0; k < k1; k++) {
            if (k < 0 || k >= n) continue;
            const float v = w->acc[(k + n / 2) & (n - 1)];
            if (v > top) top = v;
        }
        const float db = top > 0 ? 10.f * log10f(top * scale) : -120.f;
        w->row[c] = db < -120.f ? -120.f : db;
    }
    if (++w->next < p->steps) return false;
    w->next = 0;
    w->clip_row = w->clipped;
    return true;
}

const char *ls_c6_mark_name(ls_c6_mark_t k)
{
    static const char *const N[LS_C6_MARK__COUNT] = { "off", "Wi-Fi", "Zigbee", "BLE adv" };
    return N[(unsigned)k < LS_C6_MARK__COUNT ? k : 0];
}

int ls_c6_mark_count(ls_c6_mark_t k)
{
    return k == LS_C6_MARK_WIFI ? 13 : k == LS_C6_MARK_ZIGBEE ? 16 : k == LS_C6_MARK_BLE ? 3 : 0;
}

bool ls_c6_mark_at(ls_c6_mark_t k, int i, int *channel, uint32_t *hz, uint32_t *width)
{
    if (i < 0 || i >= ls_c6_mark_count(k)) return false;
    static const uint16_t ADV[3] = { 2402, 2426, 2480 };
    const int ch = k == LS_C6_MARK_WIFI ? i + 1 : k == LS_C6_MARK_ZIGBEE ? i + 11 : 37 + i;
    const uint32_t mhz = k == LS_C6_MARK_WIFI ? 2412u + 5u * i : k == LS_C6_MARK_ZIGBEE ? 2405u + 5u * i : ADV[i];
    if (channel) *channel = ch;
    if (hz) *hz = mhz * 1000000u;
    if (width) *width = k == LS_C6_MARK_WIFI ? 20000000u : 2000000u;
    return true;
}
