/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_cross: places and bearings made here, thrown a thousand times. */
#include "lap_cross.h"
#include <math.h>
#include <stdio.h>
#include <stdint.h>

#define RAD 0.017453292519943295
static int bad;
#define CHECK(x, ...) do { if (!(x)) { bad++; printf("FAILED %s:%d %s  ", __FILE__, __LINE__, #x); printf(__VA_ARGS__); puts(""); } } while (0)
static uint32_t seed = 7;
static double uni(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed / 4294967296.0; }
static double gauss(void) { return sqrt(-2 * log(uni() + 1e-12)) * cos(6.283185307 * uni()); }
static double east(double lat) { return 111320.0 * cos(lat * RAD); }
static float to(double lat, double lon, double a, double o) { return (float)(atan2((o - lon) * east((lat + a) / 2), (a - lat) * 111132.0) / RAD); }

int main(void)
{
    const double tla = 40.77, tlo = -73.97, p[4][2] = { { 40.748, -73.985 }, { 40.752, -73.964 }, { 40.78, -73.99 }, { 40.76, -73.93 } };
    lap_cross_line_t l[4] = { { 0 } };
    lap_cross_t c;
    CHECK(lap_cross(l, 1, &c) == LAP_CROSS_FEW, "one line");
    for (int i = 0; i < 4; i++) l[i] = (lap_cross_line_t){ p[i][0], p[i][1], to(p[i][0], p[i][1], tla, tlo), 5 };
    for (int n = 2; n <= 4; n++) {      /* no error: the place itself */
        CHECK(lap_cross(l, n, &c) == LAP_CROSS_OK, "%d lines", n);
        const double off = hypot((c.lat - tla) * 111132, (c.lon - tlo) * east(tla));
        CHECK(off < 10 && c.worst < 0.2f && c.lines == n, "%d lines %.0f m off, worst %.2f", n, off, (double)c.worst);
    }
    for (int n = 2; n <= 4; n += 2) {   /* the error it claims is the error it has */
        double two = 0, claim = 0; int in = 0, all = 0;
        for (int r = 0; r < 2000; r++) {
            for (int i = 0; i < n; i++) l[i].deg = to(p[i][0], p[i][1], tla, tlo) + 5 * (float)gauss();
            if (lap_cross(l, n, &c) != LAP_CROSS_OK) continue;
            const double off = hypot((c.lat - tla) * 111132, (c.lon - tlo) * east(tla));
            all++; in += off < 2 * c.error_m; two += off * off; claim += c.error_m * c.error_m + c.narrow_m * c.narrow_m;
        }
        printf("%d places at 5 deg: %.0f m rms, claimed %.0f m, within two sigma %.0f %%, solved %.0f %%\n", n, sqrt(two / all), sqrt(claim / all), 100.0 * in / all, all / 20.0);
        CHECK(all > 1900 && in > all * 0.85, "within %d of %d", in, all);
        CHECK(two < claim * 2 && two > claim * 0.5, "claimed %.0f has %.0f", sqrt(claim / all), sqrt(two / all));
    }
    l[0] = (lap_cross_line_t){ 40, -74, 10, 5 }; l[1] = (lap_cross_line_t){ 40.01, -74, 13, 5 };
    CHECK(lap_cross(l, 2, &c) == LAP_CROSS_FLAT, "3 degrees apart");
    l[1].deg = 190; CHECK(lap_cross(l, 2, &c) == LAP_CROSS_FLAT, "towards each other on one line");
    l[0] = (lap_cross_line_t){ 40, -74, 270, 5 }; l[1] = (lap_cross_line_t){ 40, -73.99, 0, 5 };
    CHECK(lap_cross(l, 2, &c) == LAP_CROSS_BEHIND, "the cross is behind the first");
    l[0] = (lap_cross_line_t){ 10, 179.99, 45, 3 }; l[1] = (lap_cross_line_t){ 10, -179.99, 315, 3 };
    CHECK(lap_cross(l, 2, &c) == LAP_CROSS_OK && fabs(c.lat - 10.0099) < 0.0005, "over the date line: %.4f %.4f", c.lat, c.lon);
    puts(bad ? "lap_cross BAD" : "lap_cross ok");
    return bad != 0;
}
