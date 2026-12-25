/* lap_pass against a satellite in space: a tilted circular orbit over an earth
   that turns, a receiver that is off by a fixed amount, noisy readings, some of
   them wrong altogether. All made up. */
#include "lap_pass.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static double lat, node, incl, alt;     /* the made-up sky */
static double range_at(double t)
{
    const double re = 6371, r = re + alt, w = sqrt(398600.4418 / (r * r * r)), u = w * t, a = 7.2921e-5 * t;
    const double sx = cos(u) * cos(node) - sin(u) * cos(incl) * sin(node), sy = cos(u) * sin(node) + sin(u) * cos(incl) * cos(node), sz = sin(u) * sin(incl);
    const double gx = cos(lat) * cos(a), gy = cos(lat) * sin(a), gz = sin(lat);
    const double dx = r * sx - re * gx, dy = r * sy - re * gy, dz = r * sz - re * gz;
    return sqrt(dx * dx + dy * dy + dz * dz);
}
static double shift(double t, double hz) { return -hz * (range_at(t + 0.05) - range_at(t - 0.05)) / 0.1 / 299792.458; }
static double noise(void) { return (rand() % 2001 - 1000) / 1000.0; }
/* When it is nearest, and how near. */
static double nearest(double *km)
{
    double best = 1e9, at = 0;
    for (double t = 0; t < 3000; t += 0.5) if (range_at(t) < best) { best = range_at(t); at = t; }
    *km = best;
    return at;
}

int main(void)
{
    int bad = 0;
    lap_pass_t p;
    lap_pass_obs_t o[256];
    const double hz = 1626270833.0;
    CHECK(fabsf(lap_pass_period(LAP_PASS_IRIDIUM_KM) - 6020) < 40);
    CHECK(fabsf(lap_pass_period(LAP_PASS_ISS_KM) - 5570) < 40);
    srand(4);
    double worst_t = 0, worst_km = 0;
    for (int k = 0; k < 12; k++) {                      /* over the middle, then further and further off */
        lat = 28 / 57.29578; incl = 86.4 / 57.29578; alt = 780; node = (k - 6) * 2.4 / 57.29578;
        double km;
        const double t0 = nearest(&km), off = 4000 * noise();
        int n = 0;
        for (double t = t0 - 240; t < t0 + 240 && n < 200; t += 4 + 3 * noise())
            o[n] = (lap_pass_obs_t){ (float)(t - t0 + 300), (float)(shift(t, hz) + off + 40 * noise() + (n % 17 == 5 ? 9000 * noise() : 0)) }, n++;
        CHECK(lap_pass_fit(o, n, hz, LAP_PASS_IRIDIUM_KM, 15000, &p));
        CHECK(p.sure);
        const double et = fabs(p.t0 - 300), ek = fabs(p.near_km - km) / km;
        if (et > worst_t) worst_t = et;
        if (ek > worst_km) worst_km = ek;
        CHECK(et < 6); CHECK(ek < 0.12);
        CHECK(fabs(p.offset_hz - off) < 1200);
        float a, d, f;
        lap_pass_at(&p, p.t0, &a, &d, &f);
        CHECK(fabsf(a - p.near_km) < 1 && fabsf(d - p.top_deg) < 0.1f && fabsf(f) < 5);
        lap_pass_at(&p, p.t0 + lap_pass_half(&p), NULL, &d, NULL);
        CHECK(fabsf(d) < 0.3f);
    }
    printf("whole passes: nearest within %.1f s, distance within %.0f %%\n", worst_t, worst_km * 100);

    /* Still coming: a sure answer must hold what it says, and early on it says it is not sure. */
    int sure = 0, wrong = 0, early = 0;
    for (int k = 0; k < 40; k++) {
        lat = (20 + k) / 57.29578; incl = 86.4 / 57.29578; alt = 780; node = (k % 9 - 4) * 3 / 57.29578;
        double km;
        const double t0 = nearest(&km), off = 5000 * noise(), stop = t0 - 60 + k * 4;
        int n = 0;
        for (double t = t0 - 250; t < stop && n < 200; t += 4 + 3 * noise()) o[n] = (lap_pass_obs_t){ (float)(t - t0), (float)(shift(t, hz) + off + 40 * noise()) }, n++;
        if (!lap_pass_fit(o, n, hz, LAP_PASS_IRIDIUM_KM, 15000, &p) || !p.sure) continue;
        sure++;
        if (fabs(p.t0) > 2 * p.t0_err + 8 || fabs(p.near_km - km) > 3 * p.near_err + 0.12 * km) { wrong++; printf("  k=%d t0 %.0f +-%.0f near %.0f +-%.0f true %.0f\n", k, p.t0, p.t0_err, p.near_km, p.near_err, km); }
    }
    printf("half passes: %d of 40 sure, %d of them wrong\n", sure, wrong);
    CHECK(sure >= 20); CHECK(wrong == 0);
    for (int k = 0; k < 10; k++) {                       /* 40 s of a satellite far off: nothing to be sure of */
        lat = 28 / 57.29578; node = 0.02 * k; alt = 780;
        double km;
        const double t0 = nearest(&km);
        int n = 0;
        for (double t = t0 - 300; t < t0 - 260; t += 4) o[n] = (lap_pass_obs_t){ (float)t, (float)(shift(t, hz) + 3000 + 40 * noise()) }, n++;
        if (lap_pass_fit(o, n, hz, LAP_PASS_IRIDIUM_KM, 15000, &p) && p.sure) early++;
    }
    CHECK(early == 0);

    /* No satellite: a carrier that stands still, and readings all over the place. */
    for (int i = 0; i < 60; i++) o[i] = (lap_pass_obs_t){ (float)i * 5, (float)(2000 + 30 * noise()) };
    CHECK(!lap_pass_fit(o, 60, hz, LAP_PASS_IRIDIUM_KM, 15000, &p) || !p.sure);
    for (int i = 0; i < 60; i++) o[i].hz = (float)(30000 * noise());
    CHECK(!lap_pass_fit(o, 60, hz, LAP_PASS_IRIDIUM_KM, 15000, &p) || !p.sure);
    CHECK(!lap_pass_fit(o, 4, hz, LAP_PASS_IRIDIUM_KM, 15000, &p));
    printf("%d bad\n", bad);
    return bad != 0;
}
