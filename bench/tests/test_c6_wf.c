/* The C6's looks as waterfall rows: the plan asked of the coprocessor and
   where a tone of a known frequency lands. */
#include "ls_test.h"
#include "ls_c6_wf.h"
#include <math.h>
#include <string.h>

static ls_c6_wf_t W;

static void tone(double hz, double centre, double rate, double amp)
{
    for (int i = 0; i < LAP_C6_PAIRS; i++) {
        const double a = 2 * M_PI * (hz - centre) / rate * i;
        W.iq[2 * i] = (int16_t)(500 + 32768 * amp * cos(a));      /* 500: the leak in the middle */
        W.iq[2 * i + 1] = (int16_t)(-300 + 32768 * amp * sin(a));
    }
}

static bool look(unsigned step, unsigned number, double hz)
{
    const ls_c6_wf_plan_t *p = &W.plan;
    lap_c6_look_t l = { .device_us = 1000 + number * 6000, .center_hz = p->centre + step * p->step, .rate_hz = p->rate,
                        .number = number, .step = step, .pairs = LAP_C6_PAIRS };
    tone(hz, l.center_hz, p->rate, fabs(hz - l.center_hz) < p->rate / 2.0 ? 0.1 : 0);
    return ls_c6_wf_look(&W, &l);
}

static int peak(void)
{
    int at = 0;
    for (int i = 1; i < W.plan.bins; i++) if (W.row[i] > W.row[at]) at = i;
    return at;
}

LS_CASE(live_spans_and_limits)
{
    ls_c6_wf_plan_t p;
    const char *why = NULL;
    LS_CHECK(ls_c6_wf_live(2437000000u, 16000000, 568, &p, &why));
    LS_EQ_UINT(p.rate, 16000000); LS_EQ_UINT(p.steps, 1); LS_EQ_UINT(p.fft, 1024);
    LS_EQ_UINT(p.lo, 2429000000u); LS_EQ_UINT(p.hi, 2445000000u);
    LS_CHECK(ls_c6_wf_live(2437000000u, 40000000, 480, &p, &why)); LS_EQ_UINT(p.rate, 40000000); LS_EQ_UINT(p.fft, 512);
    LS_CHECK(ls_c6_wf_live(2437000000u, 80000000, 568, &p, &why)); LS_EQ_UINT(p.rate, 80000000);
    LS_CHECK(!ls_c6_wf_live(446000000u, 80000000, 568, &p, &why));
    LS_CHECK(why && strstr(why, "1950"));
    LS_CHECK(!ls_c6_wf_live(2700000001u, 80000000, 568, &p, &why));
}

LS_CASE(sweep_plans)
{
    ls_c6_wf_plan_t p;
    const char *why = NULL;
    LS_CHECK(ls_c6_wf_sweep(LS_C6_WF_LO, LS_C6_WF_HI, 568, &p, &why));
    LS_EQ_UINT(p.steps, 3); LS_EQ_UINT(p.rate, 80000000); LS_EQ_UINT(p.bins, 568);
    /* every column lies in the flat middle of its look */
    for (unsigned s = 0; s < p.steps; s++) {
        const double mid = p.centre + (double)s * p.step, w = (double)(p.hi - p.lo) / p.steps;
        LS_CHECK(fabs(mid - (p.lo + w * (s + .5))) < 2000);
        LS_CHECK(w <= p.rate * .351);
    }
    LS_CHECK(ls_c6_wf_sweep(2412000000u, 2402000000u, 568, &p, &why));      /* the wrong way round */
    LS_EQ_UINT(p.lo, 2402000000u); LS_EQ_UINT(p.rate, 16000000);
    LS_EQ_UINT(p.centre % 1000, 0); LS_EQ_UINT(p.step % 1000, 0);
    LS_CHECK(!ls_c6_wf_sweep(2000000000u, 2600000000u, 568, &p, &why));
    LS_CHECK(!ls_c6_wf_sweep(902000000u, 928000000u, 568, &p, &why));
    LS_CHECK(!ls_c6_wf_sweep(2400000000u, 2400100000u, 568, &p, &why));
}

LS_CASE(a_tone_lands_on_its_column)
{
    ls_c6_wf_plan_t p;
    const char *why = NULL;
    static const uint32_t SPAN[3] = { 16000000, 40000000, 80000000 };
    for (int s = 0; s < 3; s++) {
        LS_CHECK(ls_c6_wf_live(2437000000u, SPAN[s], 568, &p, &why));
        ls_c6_wf_begin(&W, &p);
        const double hz = 2437000000.0 + SPAN[s] * 0.21;
        LS_CHECK(look(0, 0, hz));
        const int at = peak(), want = (int)((hz - p.lo) / (p.hi - p.lo) * p.bins);
        LS_CHECK(abs(at - want) <= 1);
        LS_CHECK(fabsf(W.row[at] + 20) < 2);                  /* a tenth of full scale */
        /* nothing is drawn where nothing is: the leak in the middle neither */
        LS_CHECK(W.row[p.bins / 2] < -90);
        LS_CHECK(W.row[(at + p.bins / 4) % p.bins] < -90);
    }
    LS_CHECK(ls_c6_wf_sweep(LS_C6_WF_LO, LS_C6_WF_HI, 568, &p, &why));
    static const double HZ[3] = { 2402e6, 2441e6, 2480e6 };
    for (int k = 0; k < 3; k++) {
        ls_c6_wf_begin(&W, &p);
        LS_CHECK(!look(0, 7, HZ[k])); LS_CHECK(!look(1, 8, HZ[k])); LS_CHECK(look(2, 9, HZ[k]));
        const int want = (int)((HZ[k] - p.lo) / (p.hi - p.lo) * p.bins);
        LS_CHECK(abs(peak() - want) <= 1);
    }
}

LS_CASE(a_missing_look_drops_the_row)
{
    ls_c6_wf_plan_t p;
    const char *why = NULL;
    LS_CHECK(ls_c6_wf_sweep(LS_C6_WF_LO, LS_C6_WF_HI, 256, &p, &why));
    ls_c6_wf_begin(&W, &p);
    LS_CHECK(!look(0, 0, 2402e6)); LS_CHECK(!look(2, 2, 2402e6));
    LS_CHECK(!look(0, 3, 2402e6)); LS_CHECK(!look(1, 5, 2402e6)); LS_CHECK(!look(2, 6, 2402e6));
    LS_CHECK(!look(0, 7, 2402e6)); LS_CHECK(!look(1, 8, 2402e6)); LS_CHECK(look(2, 9, 2402e6));
    LS_CHECK(!look(0, 10, 2402e6)); LS_CHECK(!look(1, 11, 2402e6)); LS_CHECK(look(2, 12, 2402e6));
    LS_EQ_UINT(W.row_us, 18000);
}

LS_CASE(channel_marks)
{
    int ch; uint32_t hz, w;
    LS_CHECK(ls_c6_mark_at(LS_C6_MARK_WIFI, 0, &ch, &hz, &w)); LS_EQ_UINT(ch, 1); LS_EQ_UINT(hz, 2412000000u);
    LS_CHECK(ls_c6_mark_at(LS_C6_MARK_WIFI, 12, &ch, &hz, &w)); LS_EQ_UINT(ch, 13); LS_EQ_UINT(hz, 2472000000u);
    LS_CHECK(ls_c6_mark_at(LS_C6_MARK_ZIGBEE, 15, &ch, &hz, &w)); LS_EQ_UINT(ch, 26); LS_EQ_UINT(hz, 2480000000u);
    LS_CHECK(ls_c6_mark_at(LS_C6_MARK_BLE, 1, &ch, &hz, &w)); LS_EQ_UINT(ch, 38); LS_EQ_UINT(hz, 2426000000u);
    LS_CHECK(!ls_c6_mark_at(LS_C6_MARK_OFF, 0, &ch, &hz, &w));
}
