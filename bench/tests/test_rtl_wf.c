/* The RTL-SDR's wide picture: where a carrier lands, that the tunes of a sweep
   join, that the receiver's own slope and zero are not in it, and the gain. */
#include "ls_test.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "ls_rtl_wf.h"

static ls_rtl_wf_t *W;
static uint8_t IQ[2 * 65536];
static float ROW[LS_RTL_COLS];
static uint32_t g_seed = 7;
static float gauss(void)
{
    float s = 0;
    for (int i = 0; i < 6; i++) { g_seed = g_seed * 1664525u + 1013904223u; s += (float)(g_seed >> 8) / 16777216.f; }
    return (s - 3) * 1.41f;
}
typedef struct { double hz; float amp; } sig_t;
static double g_at;                      /* samples since the start, for the phase */
/* What the dongle gives tuned to `mid`: noise and carriers behind a filter
   that falls to its ends, and the converter's zero a little off. */
static void air(uint32_t mid, uint32_t rate, int pairs, const sig_t *s, int n, float noise, float droop, float zero)
{
    static float x[2 * 65536];
    float lr = 0, li = 0;
    for (int i = 0; i < pairs; i++) {
        /* The slope: a part of the sample before, more of it is a softer filter. */
        const float gr = noise * gauss(), gi = noise * gauss();
        x[2 * i] = gr + droop * lr; x[2 * i + 1] = gi + droop * li;
        lr = gr; li = gi;
    }
    for (int k = 0; k < n; k++) {
        const double off = s[k].hz - mid;
        if (fabs(off) > rate / 2.0) continue;
        for (int i = 0; i < pairs; i++) {
            const double a = 2 * M_PI * fmod(off * (g_at + i) / rate, 1.0);
            x[2 * i] += s[k].amp * (float)cos(a); x[2 * i + 1] += s[k].amp * (float)sin(a);
        }
    }
    g_at += pairs;
    for (int i = 0; i < 2 * pairs; i++) {
        const float v = x[i] + 127.5f + zero;
        IQ[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : lrintf(v));
    }
}
static void fresh(void)
{
    if (!W) W = malloc(sizeof(*W));
    memset(W, 0, sizeof(*W));
    for (int i = 0; i < LS_RTL_COLS; i++) ROW[i] = LS_RTL_EMPTY;
}
static float rank(const float *v, int n, int pct)
{
    static float t[LS_RTL_COLS];
    memcpy(t, v, (size_t)n * sizeof(float));
    for (int i = 1; i < n; i++) { float x = t[i]; int j = i; for (; j && t[j - 1] > x; j--) t[j] = t[j - 1]; t[j] = x; }
    return t[(n - 1) * pct / 100];
}
static int top(const float *v, int n) { int b = 0; for (int i = 1; i < n; i++) if (v[i] > v[b]) b = i; return b; }
static int col_of(const ls_rtl_plan_t *p, double hz) { return (int)((hz - p->lo) * p->cols / (p->hi - p->lo)); }

static void live(uint32_t lo, uint32_t hi, int rows, const sig_t *s, int n, float zero)
{
    ls_rtl_plan_t p;
    LS_CHECK(ls_rtl_plan(&p, lo, hi, 568));
    LS_EQ_INT(1, p.steps);
    ls_rtl_begin(W, &p);
    for (int r = 0; r < rows; r++) {
        for (int b = 0; b < 16 || !W->looks; b++) { air(ls_rtl_tune(&p, 0), p.rate, 8192, s, n, 3, 0, zero); ls_rtl_feed(W, IQ, 8192, 2); }
        LS_CHECK(ls_rtl_live_row(W, 0, ROW));
    }
}

LS_CASE(the_transform_agrees_with_a_slow_one)
{
    for (int n = 512; n <= 2048; n *= 2) {
        fresh();
        ls_rtl_plan_t p = { .n = n, .steps = 1, .r = 1, .cols = 568, .rate = 2400000, .lo = 1, .hi = 2 };
        ls_rtl_begin(W, &p);
        static float xr[2048], xi[2048];
        for (int i = 0; i < n; i++) { W->re[i] = xr[i] = gauss(); W->im[i] = xi[i] = gauss(); }
        ls_rtl_fft(W);
        float worst = 0;
        for (int k = 0; k < n; k += n / 128 + 1) {
            double r = 0, m = 0;
            for (int i = 0; i < n; i++) { const double a = -2 * M_PI * ((int64_t)i * k % n) / n; r += xr[i] * cos(a) - xi[i] * sin(a); m += xr[i] * sin(a) + xi[i] * cos(a); }
            const float e = fabsf((float)r - W->re[W->at[k]]) + fabsf((float)m - W->im[W->at[k]]);
            if (e > worst) worst = e;
        }
        LS_CHECK_MSG(worst < 0.02f, "n %d off by %f", n, worst);
    }
}

LS_CASE(a_carrier_stands_in_its_own_column_at_every_width)
{
    static const uint32_t SPAN[] = { 2400000, 2000000, 1000000, 600000, 300000, 150000, 75000 };
    for (int i = 0; i < 7; i++) {
        fresh();
        const uint32_t lo = 162400000 - SPAN[i] / 2, hi = lo + SPAN[i];
        for (int side = -1; side <= 1; side += 2) {
            const double hz = 162400000 + side * 0.31 * SPAN[i];
            const sig_t s = { hz, 40 };
            live(lo, hi, 2, &s, 1, 2);
            const int at = top(ROW, 568), want = col_of(&W->p, hz);
            LS_CHECK_MSG(abs(at - want) <= 1, "span %u: column %d, not %d", (unsigned)SPAN[i], at, want);
            const float floor = rank(ROW, 568, 50);
            LS_CHECK_MSG(ROW[at] > -13.5f && ROW[at] < -9, "span %u: %.1f dB", (unsigned)SPAN[i], ROW[at]);
            int wide = 0;
            for (int c = 0; c < 568; c++) wide += ROW[c] > floor + 12;
            LS_CHECK_MSG(wide <= 7, "span %u: %d columns wide", (unsigned)SPAN[i], wide);
        }
    }
}

LS_CASE(the_middle_has_no_spike_and_nothing_folds_into_a_close_look)
{
    fresh();
    live(161200000, 163600000, 6, NULL, 0, 6);
    float mid = rank(ROW, 568, 50);
    for (int c = 280; c < 288; c++) LS_CHECK_MSG(ROW[c] < mid + 4, "column %d is %.1f over the floor", c, ROW[c] - mid);
    /* A strong carrier outside a 75 kHz look, inside the I/Q. */
    fresh();
    const sig_t s = { 162400000 + 120000, 90 };
    live(162400000 - 37500, 162400000 + 37500, 2, &s, 1, 0);
    mid = rank(ROW, 568, 50);
    LS_CHECK_MSG(ROW[top(ROW, 568)] < mid + 14, "%.1f dB over the floor", ROW[top(ROW, 568)] - mid);
}

/* One row of a sweep, tune by tune, as the worker does it. */
static void pass(const ls_rtl_plan_t *p, const sig_t *s, int n, float droop)
{
    for (int k = 0; k < p->steps; k++) {
        air(ls_rtl_tune(p, k), p->rate, 8192, s, n, 3, droop, 2);
        ls_rtl_feed(W, IQ, 8192, 16);
        LS_CHECK(ls_rtl_step(W, k, 0, ROW));
    }
}

LS_CASE(the_tunes_of_a_sweep_join_without_a_gap_or_a_step)
{
    ls_rtl_plan_t p;
    fresh();
    LS_CHECK(ls_rtl_plan(&p, 150000000, 162000000, 568));
    LS_CHECK_MSG(p.steps <= 8, "%d tunes", p.steps);
    LS_CHECK(p.rate <= 2560000 && p.rate >= 2000000);
    ls_rtl_begin(W, &p);
    /* The first tune fills its own columns and leaves the rest empty. */
    air(ls_rtl_tune(&p, 0), p.rate, 8192, NULL, 0, 3, 0, 0);
    ls_rtl_feed(W, IQ, 8192, 16);
    LS_CHECK(ls_rtl_step(W, 0, 0, ROW));
    LS_CHECK(ROW[0] > -100 && ROW[567] == LS_RTL_EMPTY);
    static float sum[LS_RTL_COLS];
    memset(sum, 0, sizeof(sum));
    for (int r = 0; r < 60; r++) { pass(&p, NULL, 0, 0.35f); if (r >= 30) for (int c = 0; c < 568; c++) sum[c] += ROW[c] / 30; }
    const float mid = rank(sum, 568, 50);
    float worst = 0;
    for (int c = 0; c < 568; c++) if (fabsf(sum[c] - mid) > worst) worst = fabsf(sum[c] - mid);
    printf("  floor %.1f, furthest column %.2f dB from it, %d tunes of %u\n", mid, worst, p.steps, (unsigned)p.rate);
    LS_CHECK_MSG(worst < 1.6f, "%.2f dB", worst);
}

LS_CASE(a_carrier_is_in_a_sweep_once_wherever_it_stands)
{
    ls_rtl_plan_t p;
    fresh();
    LS_CHECK(ls_rtl_plan(&p, 150000000, 162000000, 568));
    ls_rtl_begin(W, &p);
    for (int i = 0; i < 15; i++) pass(&p, NULL, 0, 0);       /* the converter's zero is learned */
    for (int i = 0; i < 40; i++) {
        const double hz = 150000000 + 12e6 * (i + 0.5) / 40 + 3333;
        const sig_t s = { hz, 30 };
        pass(&p, &s, 1, 0);
        const int want = col_of(&p, hz), at = top(ROW, 568);
        LS_CHECK_MSG(abs(at - want) <= 1, "%.4f MHz in column %d, not %d", hz / 1e6, at, want);
        const float floor = rank(ROW, 568, 50);
        for (int c = 0; c < 568; c++)
            LS_CHECK_MSG(abs(c - want) <= 2 || ROW[c] < floor + 14, "%.4f MHz also in column %d, %.1f over", hz / 1e6, c, ROW[c] - floor);
    }
}

LS_CASE(the_whole_range_is_planned_in_steps_of_two_megahertz)
{
    ls_rtl_plan_t p;
    LS_CHECK(ls_rtl_plan(&p, 24000000, 1766000000, 568));
    printf("  %d tunes of %u, %d points to a transform, %d under a column\n", p.steps, (unsigned)p.rate, p.n, p.per);
    LS_CHECK(p.steps < 900);
    LS_CHECK(ls_rtl_tune(&p, 0) > 24000000 && ls_rtl_tune(&p, 0) < 25100000);
    LS_CHECK(ls_rtl_tune(&p, p.steps - 1) > 1764900000u && ls_rtl_tune(&p, p.steps - 1) < 1766000000u);
    for (int k = 1; k < p.steps; k++) {
        const uint32_t by = ls_rtl_tune(&p, k) - ls_rtl_tune(&p, k - 1);
        LS_CHECK_MSG(by <= 2100000, "%u Hz to tune %d", (unsigned)by, k);
    }
    /* Every width in between can be shown. */
    for (uint32_t span = 100000; span < 1700000000; span += span / 7 + 1) for (int cols = 256; cols <= 640; cols += 96) {
        LS_CHECK_MSG(ls_rtl_plan(&p, 50000000, 50000000 + span, cols), "no plan for %u Hz in %d", (unsigned)span, cols);
        LS_CHECK_MSG(p.rate > 900001 && p.rate <= 2560000, "rate %u for %u Hz", (unsigned)p.rate, (unsigned)span);
        if (p.steps == 1) LS_CHECK_MSG((uint64_t)span * p.n * p.r / p.rate >= (unsigned)cols * 3 / 4, "%u Hz has too few points", (unsigned)span);
    }
}

LS_CASE(automatic_gain_goes_down_at_once_and_up_slowly)
{
    ls_rtl_agc_t a;
    ls_rtl_agc_reset(&a);
    const int start = ls_rtl_agc_tenths(&a);
    LS_CHECK(!ls_rtl_agc_row(&a, 100, 0));
    LS_CHECK(ls_rtl_agc_row(&a, 127, 5));
    LS_CHECK(ls_rtl_agc_tenths(&a) < start);
    int rows = 0;
    while (!ls_rtl_agc_row(&a, 10, 0)) rows++;
    LS_CHECK_MSG(rows > 90, "back up after %d rows", rows);
    LS_EQ_INT(start, ls_rtl_agc_tenths(&a));
    int pm;
    memset(IQ, 128, 4000);
    LS_EQ_INT(0, ls_rtl_peak(IQ, 2000, &pm));
    LS_EQ_INT(0, pm);
    memset(IQ, 255, 2000);
    LS_EQ_INT(127, ls_rtl_peak(IQ, 2000, &pm));
    LS_NEAR(500, pm, 5);
}

