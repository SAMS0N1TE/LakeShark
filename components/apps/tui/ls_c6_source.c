/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_c6_source.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"

#include "ls_c6_run.h"
#include "ls_waterfall.h"
#include "ls_wf_source.h"
#include "../../lakeshark/radio/c6_client.h"

#define FLOOR_DB (-110.f)
#define JITTER_US 500                    /* never in step with a beacon */

static ls_c6_wf_plan_t s_plan;            /* what is on, while s_on */
static int  s_gain = LS_C6_WF_GAIN;
static bool s_on;
static const char *s_why;

#if CONFIG_LS_C6_SDR
bool ls_c6_source_fitted(void) { return true; }
static bool ask(const lap_c6_plan_t *p) { return ls_c6_request(C6_FALLS, p) == 0; }
static int  poll_look(int16_t *iq, lap_c6_look_t *l) { return ls_c6_poll(C6_FALLS, iq, l); }
static void done(void) { ls_c6_close(C6_FALLS); }
#else
/* The simulator's air: noise in every look, three access points that talk in
   short bursts, a Zigbee carrier and Bluetooth hopping. A look is 50 us long,
   so it finds a packet or the gap between two, as the board's looks do. */
bool ls_c6_source_fitted(void) { return getenv("LSSIM_C6_WIDE") != NULL; }
static bool ask(const lap_c6_plan_t *p) { (void)p; return ls_c6_source_fitted(); }

static uint32_t s_seed = 1;
static float chance(void) { s_seed = s_seed * 1664525u + 1013904223u; return (float)(s_seed >> 8) / 16777216.f; }
static float gauss(void) { return (chance() + chance() + chance() + chance() - 2.f) * 1.73f; }

typedef struct { float re, im, cr, ci; } tone_t;     /* a turning vector and its turn per pair */
static tone_t tone(double hz, double rate, float amp)
{
    const float a = 6.2831853f * chance(), w = (float)(6.283185307 * hz / rate);
    return (tone_t){ amp * cosf(a), amp * sinf(a), cosf(w), sinf(w) };
}
static void turn(tone_t *t) { const float r = t->re * t->cr - t->im * t->ci; t->im = t->re * t->ci + t->im * t->cr; t->re = r; }

/* 52 carriers 312.5 kHz apart, new phases every 4 us, each symbol faded into
   the next: flat on top, steep at the sides, 40 dB down beyond the channel. */
static void wifi(float *iq, int pairs, double off, double rate, float amp)
{
    const int symbol = (int)(4e-6 * rate), fade = symbol / 4;
    for (int c = -26; c <= 26; c++) {
        const double hz = off + c * 312500.0;
        if (!c || fabs(hz) > rate / 2) continue;
        for (int i = -fade; i < pairs; i += symbol) {
            tone_t t = tone(hz, rate, amp / 7.2f);
            for (int k = 0; k < symbol + fade; k++, turn(&t)) {
                if (i + k < 0 || i + k >= pairs) continue;
                const float edge = k < fade ? (float)k / fade : k >= symbol ? (float)(symbol + fade - k) / fade : 1.f;
                const float w = edge * edge * (3 - 2 * edge);
                iq[2 * (i + k)] += w * t.re; iq[2 * (i + k) + 1] += w * t.im;
            }
        }
    }
}
/* A carrier keyed in frequency: `chips` a second, `swing` to either side. */
static void keyed(float *iq, int pairs, double off, double rate, double chips, double swing, float amp)
{
    if (fabs(off) > rate / 2) return;
    double a = 6.283185307 * chance(), next = 0, d = swing;
    for (int i = 0; i < pairs; i++) {
        if (i >= next) { next += rate / chips; d = chance() < .5f ? swing : -swing; }
        a += 6.283185307 * (off + d) / rate;
        iq[2 * i] += amp * (float)cos(a); iq[2 * i + 1] += amp * (float)sin(a);
    }
}

static int poll_look(int16_t *iq, lap_c6_look_t *l)
{
    static const struct { double hz; float amp, busy; } AP[3] = { { 2437e6, 420, .34f }, { 2412e6, 130, .22f }, { 2462e6, 55, .16f } };
    static unsigned number;
    static bool talks[3];
    static float air[2 * 4096];      /* mod-lint: ok the simulator only, no board has this */
    const ls_c6_wf_plan_t *p = &s_plan;
    const unsigned step = number % p->steps;
    *l = (lap_c6_look_t){ .device_us = 7000 * number, .step = (uint16_t)step, .number = number, .pairs = 4096,
        .center_hz = p->centre + step * p->step, .rate_hz = p->rate, .filter_hz = 40000000, .gain = (uint16_t)(s_gain < 0 ? 42 : s_gain) };
    number++;
    extern bool lssim_tone_c6(int16_t *iq, int pairs, double centre, double rate) __attribute__((weak));
    if (lssim_tone_c6 && lssim_tone_c6(iq, l->pairs, l->center_hz, p->rate)) return 1;
    const float up = powf(10, (l->gain - 42) * .5f / 20);
    for (int i = 0; i < 2 * l->pairs; i++) air[i] = 9 * gauss();
    for (int k = 0; k < 3; k++) {
        /* A burst often goes on into the next look, seldom further. */
        talks[k] = chance() < (talks[k] ? .45f : AP[k].busy);
        if (talks[k]) wifi(air, l->pairs, AP[k].hz - l->center_hz, p->rate, AP[k].amp);
    }
    if (chance() < .55f) keyed(air, l->pairs, 2425e6 - l->center_hz, p->rate, 2e6, 5e5, 130);
    for (int k = 0; k < 2; k++)
        if (chance() < .5f) keyed(air, l->pairs, 2402e6 + (int)(chance() * 79) * 1e6 - l->center_hz, p->rate, 1e6, 1.6e5, k ? 60 : 260);
    for (int i = 0; i < 2 * l->pairs; i++) {
        const float v = air[i] * up;
        iq[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    return 1;
}
static void done(void) { }
#endif

static bool request(const ls_c6_wf_plan_t *p)
{
    const lap_c6_plan_t q = { .center_hz = p->centre, .rate_hz = p->rate, .step_hz = p->step, .steps = p->steps,
                              .jitter_us = JITTER_US, .gain = (int16_t)s_gain };
    return ask(&q);
}

static bool start(ls_wf_view_t view, uint32_t lo, uint32_t hi, const char **why)
{
    ls_c6_wf_plan_t p;
    if (!lo && !hi) { view = LS_WF_VIEW_SWEEP; lo = LS_C6_WF_LO; hi = LS_C6_WF_HI; }
    if (view == LS_WF_VIEW_SWEEP ? !ls_c6_wf_sweep(lo, hi, LS_WF_BINS_MAX, &p, why)
                                 : !ls_c6_wf_live(lo + (hi - lo) / 2, hi - lo, LS_WF_BINS_MAX, &p, why)) return false;
    if (!request(&p)) { if (why) *why = "the C6 is busy or not answering"; return false; }
    if (!ls_c6_run_start(&p, poll_look)) {
        done();
        if (why) *why = "no memory for the C6 picture";
        return false;
    }
    s_plan = p;
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);        /* another width is another picture */
    s_why = NULL;
    s_on = true;
    return true;
}

static void stop(void)
{
    ls_c6_run_stop();                    /* first: it polls the C6 this gives back */
    if (s_on) done();
    s_on = false;
}

static bool pump(void)
{
    if (!s_on) return false;
#if !CONFIG_LS_C6_SDR
    ls_c6_run_turn();
#endif
    ls_c6_run_status_t st;
    if (!ls_c6_run_status(&st)) return false;
    const ls_c6_wf_plan_t *p = &s_plan;
    static EXT_RAM_BSS_ATTR ls_c6_row_t row;
    while (ls_c6_run_row(&row)) {
        for (int c = 0; c < p->bins; c++) {
            const float v = (row.db[c] - FLOOR_DB) / -FLOOR_DB;
            row.db[c] = v < 0 ? 0 : v > 1 ? 1 : v;
        }
        const ls_wf_feed_t f = { .center_hz = p->lo + (p->hi - p->lo) / 2, .span_hz = p->hi - p->lo, .floor_db = FLOOR_DB,
                                 .top_db = 0, .live = true, .iq = !p->sweep, .period_ms = (row.row_us + 999) / 1000,
                                 .note = row.clipped ? "CLIPPING: LESS GAIN" : NULL };
        ls_wf_claim(LS_WF_OWNER_C6, "C6");
        ls_wf_push(LS_WF_OWNER_C6, row.db, p->bins, &f);
    }
    if (st.error) {
        s_why = st.error == LAP_RX_EIO ? "The link to the C6 was lost" : "The C6 is busy or not answering";
        return false;
    }
    return st.looks >= p->steps;
}

static void view_get(ls_wf_view_t *view, uint32_t *lo, uint32_t *hi)
{
    if (!s_on) return;
    *view = s_plan.sweep ? LS_WF_VIEW_SWEEP : LS_WF_VIEW_LIVE;
    *lo = s_plan.lo;
    *hi = s_plan.hi;
}

static int spans(uint32_t *hz, int max)
{
    static const uint32_t S[3] = { 80000000, 40000000, 16000000 };
    int n = 0;
    while (n < 3 && n < max) { hz[n] = S[n]; n++; }
    return n;
}

static int limits(uint32_t (*r)[2], int max)
{
    if (max < 1) return 0;
    r[0][0] = LS_C6_WF_MIN;
    r[0][1] = LS_C6_WF_MAX;
    return 1;
}

static bool detail(uint32_t *points, uint32_t *hz)
{
    ls_c6_run_status_t st;
    if (!s_on || !ls_c6_run_status(&st) || st.looks < s_plan.steps) return false;
    if (points) *points = s_plan.bins;
    if (hz) *hz = (s_plan.hi - s_plan.lo) / s_plan.bins;
    return true;
}

static const char *reason(void) { return s_why; }

int ls_c6_source_gain(void) { return s_gain; }
int ls_c6_source_applied(void)
{
    ls_c6_run_status_t st;
    return ls_c6_run_status(&st) && st.looks ? st.gain : -1;
}
void ls_c6_source_set_gain(int step)
{
    s_gain = step < -1 ? -1 : step > LS_C6_WF_GAIN_MAX ? LS_C6_WF_GAIN_MAX : step;
    if (!s_on) return;
    if (request(&s_plan)) (void)ls_c6_run_start(&s_plan, poll_look);
    else s_why = "The C6 is busy or not answering";
}

/* -1 asks, -2 asks what the C6 is on; from there up it is the step plus one, so 0 can be AUTO. */
static int gain(int v)
{
    if (v == -2) return ls_c6_source_applied() + 1;
    if (v >= 0) ls_c6_source_set_gain(v - 1);
    return s_gain + 1;
}

void ls_c6_source_says(char *out, int n)
{
    out[0] = 0;
    ls_c6_run_status_t st;
    if (ls_c6_run_status(&st) && st.row_us)
        snprintf(out, (size_t)n, "%u look%s a row, a row every %u ms", s_plan.steps, s_plan.steps > 1 ? "s" : "",
                 (unsigned)(st.row_us + 500) / 1000);
}

void ls_c6_source_register(bool on)
{
    static const ls_wf_c6_ops_t OPS = { start, pump, stop, view_get, spans, limits, gain, detail, reason };
    if (on && !ls_c6_source_fitted()) return;
    ls_wf_source_c6_register(on ? &OPS : NULL);
}
