/* IRIDIUM as the SD app builds it (app-sdk/apps/iridium): made-up satellites
   that call in 2.56 ms of carrier and 6 ms of data, in noise, with a birdie and
   a keyed carrier beside them. It has to find the calls, tell two satellites
   apart, and say when each is nearest before it is. */

#include "ls_test.h"
#include "irid.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define PI 3.14159265358979323846
static irid_t R;
static ls_rng_t rng;
static float noise[65536];
static int16_t iq[2 * 8192];

typedef struct { lap_pass_t p; bool space; double node, t0; float amp; } sat_t;

/* A satellite in space, with none of the app's own sums: a circle 780 km up,
   tilted 86.4 degrees, over an earth that turns under it, seen from 28 north. */
static double space_km(const sat_t *v, double t, double *up)
{
    const double re = 6371, r = re + 780, w = sqrt(398600.4418 / (r * r * r)), lat = 28 / 57.29578, in = 86.4 / 57.29578;
    const double u = w * (t - v->t0) + lat / sin(in), a = 7.2921e-5 * (t - v->t0);
    const double x = r * (cos(u) * cos(v->node) - sin(u) * cos(in) * sin(v->node)) - re * cos(lat) * cos(a);
    const double y = r * (cos(u) * sin(v->node) + sin(u) * cos(in) * cos(v->node)) - re * cos(lat) * sin(a);
    const double z = r * sin(u) * sin(in) - re * sin(lat), d = sqrt(x * x + y * y + z * z);
    if (up) *up = asin((x * cos(lat) * cos(a) + y * cos(lat) * sin(a) + z * sin(lat)) / d) * 57.29578;
    return d;
}
static void where(const sat_t *v, double t, float *km, float *deg, float *hz)
{
    if (!v->space) { lap_pass_at(&v->p, (float)t, km, deg, hz); return; }
    double up;
    *km = (float)space_km(v, t, &up);
    *deg = (float)up;
    *hz = (float)(-(double)IRID_RING_HZ * (space_km(v, t + 0.05, NULL) - space_km(v, t - 0.05, NULL)) / 0.1 / 299792.458);
}

static double uniform(void) { return (ls_rng_u32(&rng) >> 8) / 16777216.0; }
static void make_noise(void)
{
    for (int i = 0; i < 65536; i++) noise[i] = (float)(sqrt(-2.0 * log(uniform() + 1e-9)) * cos(2 * PI * uniform()));
}
static sat_t satellite(float t0, float side, float amp)
{
    return (sat_t){ .p = { .carrier_hz = IRID_RING_HZ, .alt_km = 780, .t0 = t0, .side = side }, .amp = amp };
}

/* n pairs from time t: noise at -50 dBFS, a birdie, a keyed carrier, and at
   `burst` (seconds into the block, below 0 for none) a call hz off the channel. */
static void air(uint32_t rate, double t, int n, double burst, double hz, double amp, double tune_off)
{
    uint32_t k = ls_rng_u32(&rng);
    int sym = 0;
    double ph = 0;
    for (int i = 0; i < n; i++) {
        const double s = i / (double)rate, at = t + s;
        double re = 100 * noise[(k += 7) & 65535], im = 100 * noise[(k += 7) & 65535];
        re += 60 * cos(2 * PI * (tune_off - 21000.0) * at); im += 60 * sin(2 * PI * (tune_off - 21000.0) * at);
        if (fmod(at, 0.4) < 0.12) { re += 200 * cos(2 * PI * (tune_off + 33000.0) * at); im += 200 * sin(2 * PI * (tune_off + 33000.0) * at); }
        const double b = s - burst;
        if (burst >= 0 && b >= 0 && b < 0.0086) {
            if (b >= 0.00256) {                 /* data: a new quarter turn 25000 times a second */
                const int q = (int)((b - 0.00256) * 25000);
                if (q != sym) { sym = q; ph = (ls_rng_u32(&rng) >> 9 & 3) * PI / 2; }
            }
            const double w = 2 * PI * (hz + tune_off) * b + ph;
            re += amp * cos(w); im += amp * sin(w);
        }
        iq[2 * i] = (int16_t)lrint(re); iq[2 * i + 1] = (int16_t)lrint(im);
    }
}

/* Runs from a to b with these satellites; only the 24 ms around each call are
   made, the rest of the time is skipped. */
static int calls, told;
static double told_at;
static void run(uint32_t rate, uint32_t center, double a, double b, const sat_t *s, int ns, double offset)
{
    const double step = 0.35, off = (double)IRID_RING_HZ - center;
    const int n = (int)(0.024 * rate);
    for (int k = 0; a + k * step < b; k++) {
        const double t = a + k * step;
        const sat_t *v = &s[k % ns];
        float km, deg, hz;
        where(v, t, &km, &deg, &hz);
        const bool up = deg > 8 && uniform() < 0.6;
        air(rate, t, n, up ? 0.008 : -1, hz + offset, v->amp * 780 / km, off);
        calls += up;
        irid_feed(&R, iq, n, t, true);
        for (int e; (e = irid_tick(&R, (float)t)) != IRID_NONE;) if (e == IRID_NEAREST) { told++; told_at = t; }
    }
}
static void settle(uint32_t rate, uint32_t center)
{
    irid_clear(&R);
    LS_CHECK(irid_start(&R, rate, center, 14));
    for (int k = 0; k < 40; k++) { air(rate, k * 0.016, (int)(0.016 * rate), -1, 0, 0, (double)IRID_RING_HZ - center); irid_feed(&R, iq, (int)(0.016 * rate), k * 0.016, false); }
}

LS_CASE(one_pass_is_read_before_it_is_nearest)
{
    static const struct { uint32_t rate, center; } RADIO[] = { { 125000, IRID_RING_HZ }, { 250000, IRID_RING_HZ + 62000 } };
    for (int k = 0; k < 2; k++) {
        ls_rng_seed(&rng, 11 + k); make_noise();
        settle(RADIO[k].rate, RADIO[k].center);
        LS_EQ_INT(R.bursts, 0);
        const sat_t s = satellite(400, 0.10f, 1500);
        calls = told = 0;
        run(RADIO[k].rate, RADIO[k].center, 100, 330, &s, 1, 3200);
        ls_note("%u Hz: %u of %d calls, %u carriers left alone", (unsigned)RADIO[k].rate, (unsigned)R.bursts, calls, (unsigned)R.steady);
        LS_CHECK((int)R.bursts > calls * 8 / 10);
        const irid_sat_t *b = irid_best(&R, 330);
        LS_CHECK(b && b->fitted);
        if (!b) return;
        ls_note("70 s ahead: nearest at %.0f +-%.0f s, %.0f +-%.0f km, %.0f deg", b->fit.t0, b->fit.t0_err, b->fit.near_km, b->fit.near_err, b->fit.top_deg);
        LS_CHECK(fabsf(b->fit.t0 - 400) < 12);
        run(RADIO[k].rate, RADIO[k].center, 330, 700, &s, 1, 3200);
        LS_EQ_INT(told, 1);
        LS_CHECK(fabs(told_at - 400) < 6);
        float km;
        lap_pass_at(&s.p, 400, &km, NULL, NULL);
        b = irid_best(&R, 700);
        LS_CHECK(b && fabsf(b->fit.near_km - km) < 0.05f * km);
        LS_CHECK(b && fabsf(b->fit.offset_hz - 3200) < 300);
        LS_CHECK((int)R.bursts < calls * 11 / 10);
        const sat_t none = satellite(9000, 0, 0);
        run(RADIO[k].rate, RADIO[k].center, 700, 900, &none, 1, 0);
        LS_CHECK(R.over_now.sure && R.over_now.bursts > 100 && fabsf(R.over_now.t0 - 400) < 6);
        LS_CHECK(R.offset_known && fabsf(R.next_t - 947) < 8 && R.next_err > 0);
        LS_CHECK(!irid_best(&R, 900));
    }
}

/* From the raw samples to miles, against an orbit worked out in space. What the
   page writes behind +- has to hold the truth. */
LS_CASE(an_orbit_in_space_is_read_within_its_error)
{
    static const double NODE[4] = { -0.02, 0.10, -0.24, 0.33 };
    for (int k = 0; k < 4; k++) {
        ls_rng_seed(&rng, 21 + k); make_noise();
        settle(125000, IRID_RING_HZ);
        const sat_t s = { .space = true, .node = NODE[k], .t0 = 400, .amp = 1500 };
        double km = 1e9, at = 0, top = 0, up;
        for (double t = 100; t < 800; t += 0.25) { const double d = space_km(&s, t, &up); if (d < km) { km = d; at = t; top = up; } }
        calls = told = 0;
        run(125000, IRID_RING_HZ, 30, at - 45, &s, 1, 2400);
        const irid_sat_t *b = irid_best(&R, (float)at - 45);
        LS_CHECK(b && b->fitted);
        if (b) {
            const lap_pass_t p = b->fit;
            ls_note("45 s before: true %.0f km, %.0f deg; read %.0f +-%.0f km, %.0f +-%.0f deg, %.1f s off, +-%.0f", km, top, p.near_km, p.near_err, p.top_deg, p.top_err, p.t0 - at, p.t0_err);
            LS_CHECK(fabs(p.near_km - km) <= p.near_err && fabs(p.t0 - at) <= 2 * p.t0_err + 1);
        }
        run(125000, IRID_RING_HZ, at - 45, at + 200, &s, 1, 2400);
        b = irid_best(&R, (float)at + 200);
        LS_CHECK(b && fabs(b->fit.near_km - km) <= b->fit.near_err && fabs(b->fit.t0 - at) <= b->fit.t0_err + 1 && fabs(b->fit.top_deg - top) <= b->fit.top_err + 1);
        if (b) ls_note("afterwards:  read %.0f +-%.0f km, %.0f +-%.0f deg, %.1f s off", b->fit.near_km, b->fit.near_err, b->fit.top_deg, b->fit.top_err, b->fit.t0 - at);
    }
}

LS_CASE(two_satellites_stay_apart)
{
    ls_rng_seed(&rng, 5); make_noise();
    settle(125000, IRID_RING_HZ);
    const sat_t s[2] = { satellite(300, 0.05f, 1500), satellite(520, 0.2f, 1800) };
    calls = told = 0;
    run(125000, IRID_RING_HZ, 60, 460, s, 2, -2500);
    int known = 0;
    for (int i = 0; i < IRID_SATS; i++) {
        const irid_sat_t *v = &R.sat[i];
        if (!v->id || !v->fitted) continue;
        const int k = fabsf(v->fit.t0 - 300) < fabsf(v->fit.t0 - 520);
        ls_note("satellite %d: nearest %.0f +-%.0f s, %.0f +-%.0f km, %d calls", v->id, v->fit.t0, v->fit.t0_err, v->fit.near_km, v->fit.near_err, v->bursts);
        known |= 1 << k;
        LS_CHECK(fabsf(v->fit.t0 - (k ? 300 : 520)) < 15);
    }
    LS_EQ_INT(known, 3);
}

/* A pass kept with a later clock than now: no age, instead of one that wrapped round. */
LS_CASE(a_pass_later_than_the_clock_has_no_age)
{
    irid_pass_t v = {.when = 1000000};
    uint32_t s = 77;
    LS_CHECK(!irid_since(&v, 999999, &s) && s == 77);
    LS_CHECK(!irid_since(&v, 0, &s) && s == 77);
    LS_CHECK(irid_since(&v, 1000000, &s) && s == 0);
    LS_CHECK(irid_since(&v, 1086400, &s) && s == 86400);
    v.when = 0;
    LS_CHECK(!irid_since(&v, 1000000, &s));
}

LS_CASE(nothing_there_stays_nothing)
{
    ls_rng_seed(&rng, 3); make_noise();
    settle(125000, IRID_RING_HZ);
    calls = told = 0;
    const sat_t none = satellite(9000, 0, 0);
    run(125000, IRID_RING_HZ, 1, 900, &none, 1, 0);
    ls_note("%u false calls in %u looks", (unsigned)R.bursts, (unsigned)R.blocks);
    LS_CHECK(R.bursts <= 2);
    LS_EQ_INT(told, 0);
    LS_CHECK(!irid_best(&R, 900));
    LS_CHECK(!irid_start(&R, 48000, IRID_RING_HZ, 14));
}

/* Calls without a satellite's curve, as a strong transmitter's leftovers would be. */
LS_CASE(a_steady_ticker_is_never_a_pass)
{
    ls_rng_seed(&rng, 8);
    irid_clear(&R);
    LS_CHECK(irid_start(&R, 125000, IRID_RING_HZ, 14));
    for (int i = 0; i < 300; i++) {
        irid_burst(&R, (float)i * 2, (float)(5000 + 40 * uniform()), 20);
        while (irid_tick(&R, (float)i * 2) != IRID_NONE) {}
    }
    const irid_sat_t *b = irid_best(&R, 600);
    LS_CHECK(b != NULL);
    if (b) ls_note("%d calls, nearest %.0f +-%.0f, %.0f km +-%.0f, rms %.0f", b->bursts, b->fit.t0, b->fit.t0_err, b->fit.near_km, b->fit.near_err, b->fit.rms_hz);
    LS_CHECK(b && !b->fitted && irid_ready(b) < 1);
}
