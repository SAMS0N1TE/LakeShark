/* lap_stars against the firmware's own sun, two eclipses and plain geometry. */
#include "../lib/lap_stars.h"
#include "../../components/apps/tui/ls_sun.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static float turn(float a, float b) { float d = fmodf(a - b + 540, 360) - 180; return fabsf(d); }

int main(void)
{
    /* The sun is the one the board's compass is checked against. */
    for (int i = 0; i < 400; i++) {
        const int64_t t = 1767225600 + i * 78901LL;
        const double lat = -60 + i % 13 * 10, lon = -170 + i % 29 * 12;
        ls_sun_t s;
        ls_sun_position((time_t)t, lat, lon, &s);
        const lap_stars_pos_t p = lap_stars_sun(t, lat, lon);
        OK(fabs(p.el - s.elevation) < 0.02);
        if (fabs(s.elevation) < 80) OK(turn(p.az, (float)s.azimuth) < 0.05f);
    }
    /* 12 August 2026, 17:46 UTC: the moon stands in front of the sun at 65.2 N 25.2 W. */
    const int64_t solar = 1786556760;
    lap_stars_moon_t m = lap_stars_moon(solar, 65.2, -25.2);
    lap_stars_pos_t s = lap_stars_sun(solar, 65.2, -25.2);
    OK(fabsf(m.el - s.el) < 0.5f && turn(m.az, s.az) * cosf(s.el / 57.3f) < 0.5f);
    OK(m.lit < 0.01f && s.el > 24 && s.el < 28);
    /* 3 March 2026, 11:34 UTC: a full moon in the earth's shadow, overhead when the sun is under foot. */
    const int64_t lunar = 1772537640;
    m = lap_stars_moon(lunar, 6, -170);
    s = lap_stars_sun(lunar, -6, 10);
    OK(m.lit > 0.995f && m.el > 85 && s.el > 85);
    OK(lap_stars_moon(lunar - 5 * 86400, 6, -170).waxing && !lap_stars_moon(lunar + 5 * 86400, 6, -170).waxing);
    /* The pole star stands as high as the place is far north, and due north, all day. */
    lap_star_t st[LAP_STARS_MAX];
    float sirius = -90, high = 0;
    for (int64_t t = lunar; t < lunar + 86400; t += 600) {
        const int n = lap_stars_up(t, 45.0, 10.0, st, LAP_STARS_MAX);
        OK(n > 20 && n <= LAP_STARS_MAX);
        bool pole = false;
        for (int i = 0; i < n; i++) {
            if (i) OK(st[i].mag >= st[i - 1].mag);
            OK(st[i].el > 0);
            if (!strcmp(st[i].name, "POLARIS")) { pole = true; OK(fabsf(st[i].el - 45.0f) < 0.9f && turn(st[i].az, 0) < 1.3f); }
            if (!strcmp(st[i].name, "SIRIUS") && st[i].el > sirius) { sirius = st[i].el; high = st[i].az; }
            OK(strcmp(st[i].name, "ACRUX"));             /* never over that place */
        }
        OK(pole);
        lap_star_t few[5];
        OK(lap_stars_up(t, 45.0, 10.0, few, 5) == 5 && !strcmp(few[0].name, st[0].name) && !strcmp(few[4].name, st[4].name));
    }
    OK(fabsf(sirius - (90 - 45.0f - 16.7f)) < 0.3f && turn(high, 180) < 2);
    /* Lines join stars that exist. */
    uint8_t a, b;
    int lines = 0;
    while (lap_stars_line(lines, &a, &b)) { OK(a != b && a < LAP_STARS_MAX && b < LAP_STARS_MAX); lines++; }
    OK(lines > 30 && !lap_stars_line(-1, &a, &b));
    /* On the equator at the equinox the day is 12 hours and 7 minutes. */
    const int64_t up = lap_stars_sun_at(1773964800, 0, 0, -0.83f, true), down = lap_stars_sun_at(up, 0, 0, -0.83f, false);
    OK(up && down && llabs(down - up - (12 * 3600 + 400)) < 120);
    OK(fabsf(lap_stars_sun(up, 0, 0).el + 0.27f) < 0.15f && turn(lap_stars_sun(up, 0, 0).az, 90) < 1.5f);
    /* Midsummer in the far north: it does not set. */
    OK(!lap_stars_sun_at(1782000000, 78, 15, -0.83f, false));
    if (!bad) puts("stars ok");
    return bad;
}
