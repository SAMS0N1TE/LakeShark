#include "ls_test.h"
#include "ls_coords.h"
#include "ls_suntimes.h"
#include "ls_trip.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The arc of the meridian by plain integration: nothing in common with the
   series the grid uses. */
static double arc(double lat)
{
    const double a = 6378137.0, f = 1 / 298.257223563, e2 = f * (2 - f), phi = lat * M_PI / 180;
    const int n = 20000;
    double s = 0;
    for (int i = 0; i < n; i++) {
        const double p = phi * (i + 0.5) / n, q = 1 - e2 * sin(p) * sin(p);
        s += a * (1 - e2) / (q * sqrt(q));
    }
    return s * phi / n;
}

LS_CASE(utm_on_the_middle_meridian_is_the_arc)
{
    for (double lat = -79; lat < 84; lat += 13.7) {
        ls_utm_t u;
        LS_CHECK(ls_utm_from(lat, -75, &u));
        LS_EQ_INT(18, u.zone);
        LS_CHECK(fabs(u.easting - 500000) < 0.001);
        LS_CHECK_MSG(fabs(u.northing - (lat < 0 ? 10000000 : 0) - 0.9996 * arc(lat)) < 0.002, "lat %.1f northing %.4f", lat, u.northing);
    }
}

LS_CASE(utm_published_places)
{
    ls_utm_t u;
    /* The CN Tower, the usual worked example: 17T 630084 4833438. */
    LS_CHECK(ls_utm_from(43 + 38 / 60.0 + 33.24 / 3600, -(79 + 23 / 60.0 + 13.7 / 3600), &u));
    LS_EQ_INT(17, u.zone); LS_EQ_INT('T', u.band);
    LS_CHECK_MSG(fabs(u.easting - 630084) < 1 && fabs(u.northing - 4833438) < 1, "%.1f %.1f", u.easting, u.northing);
    /* The wide zones of Norway and Svalbard. */
    LS_CHECK(ls_utm_from(60.39, 5.32, &u)); LS_EQ_INT(32, u.zone);
    LS_CHECK(ls_utm_from(78.22, 15.65, &u)); LS_EQ_INT(33, u.zone);
    LS_CHECK(ls_utm_from(83.9, 180, &u)); LS_EQ_INT(60, u.zone); LS_EQ_INT('X', u.band);
    LS_CHECK(!ls_utm_from(84.1, 0, &u)); LS_CHECK(!ls_utm_from(-80.1, 0, &u));
    LS_CHECK(!ls_utm_from(NAN, 0, &u));
}

LS_CASE(utm_there_and_back)
{
    srand(7);
    for (int i = 0; i < 4000; i++) {
        const double lat = -79.9 + 163.8 * (rand() / (double)RAND_MAX), lon = -180 + 359.9 * (rand() / (double)RAND_MAX);
        ls_utm_t u; double la, lo;
        LS_CHECK(ls_utm_from(lat, lon, &u));
        LS_CHECK(ls_utm_to(&u, &la, &lo));
        LS_CHECK_MSG(ls_trip_metres(lat, lon, la, lo) < 0.002, "%.6f %.6f came back %.6f %.6f", lat, lon, la, lo);
    }
}

LS_CASE(mgrs_squares)
{
    char t[24]; double la, lo;
    /* The textbook square 4Q FJ 12345 67890, in Honolulu. */
    LS_CHECK(ls_coord_parse("4QFJ1234567890", &la, &lo));
    LS_CHECK_MSG(fabs(la - 21.40974) < 0.0002 && fabs(lo + 157.91608) < 0.0002, "%.6f %.6f", la, lo);
    LS_CHECK(ls_mgrs_from(la, lo, 5, t, sizeof(t))); LS_EQ_STR("4QFJ1234567890", t);
    LS_CHECK(ls_mgrs_from(la, lo, 2, t, sizeof(t))); LS_EQ_STR("4QFJ1267", t);
    srand(3);
    for (int i = 0; i < 4000; i++) {
        const double lat = -79.9 + 163.8 * (rand() / (double)RAND_MAX), lon = -180 + 359.9 * (rand() / (double)RAND_MAX);
        LS_CHECK(ls_mgrs_from(lat, lon, 5, t, sizeof(t)));
        LS_CHECK_MSG(ls_coord_parse(t, &la, &lo), "cannot read %s", t);
        LS_CHECK_MSG(ls_trip_metres(lat, lon, la, lo) < 1.0, "%s: %.6f %.6f came back %.6f %.6f", t, lat, lon, la, lo);
    }
    LS_CHECK(!ls_mgrs_from(86, 0, 5, t, sizeof(t)));
    LS_CHECK(!ls_mgrs_from(40, 0, 5, t, 6));
}

LS_CASE(maidenhead)
{
    char t[12]; double la, lo;
    LS_CHECK(ls_maidenhead_from(41.714775, -72.727260, 3, t, sizeof(t))); LS_EQ_STR("FN31pr", t);   /* W1AW */
    LS_CHECK(ls_maidenhead_from(48.14666, 11.60833, 3, t, sizeof(t))); LS_EQ_STR("JN58td", t);
    LS_CHECK(ls_maidenhead_from(-34.91, -56.21166, 3, t, sizeof(t))); LS_EQ_STR("GF15vc", t);
    LS_CHECK(ls_maidenhead_from(90, 180, 5, t, sizeof(t))); LS_EQ_STR("RR99xx99xx", t);
    LS_CHECK(ls_maidenhead_from(-90, -180, 2, t, sizeof(t))); LS_EQ_STR("AA00", t);
    LS_CHECK(ls_coord_parse("fn31PR", &la, &lo));
    LS_CHECK(fabs(la - 41.7292) < 0.001 && fabs(lo + 72.7083) < 0.001);
    LS_CHECK(!ls_maidenhead_from(10, 10, 5, t, 10));
}

LS_CASE(every_format_reads_back)
{
    static const double P[][2] = { { 28.54000, -81.38000 }, { -33.8568, 151.2153 }, { 0.00001, -0.00001 }, { 59.99999, 10.99999 }, { -54.8, -68.3 } };
    for (unsigned i = 0; i < sizeof(P) / sizeof(P[0]); i++)
        for (int f = 0; f < LS_COORD_FORMATS; f++) {
            char t[48]; double la = 0, lo = 0;
            LS_CHECK(ls_coord_text((ls_coord_fmt_t)f, P[i][0], P[i][1], t, sizeof(t)));
            LS_CHECK_MSG(ls_coord_parse(t, &la, &lo), "%s: cannot read '%s'", ls_coord_name((ls_coord_fmt_t)f), t);
            LS_CHECK_MSG(ls_trip_metres(P[i][0], P[i][1], la, lo) < (f == LS_COORD_GRID ? 40 : 3), "%s '%s' read as %.6f %.6f", ls_coord_name((ls_coord_fmt_t)f), t, la, lo);
        }
    char a[24], b[24];
    LS_CHECK(ls_coord_pair(LS_COORD_DDM, 59.999995, -9.9999999, a, sizeof(a), b, sizeof(b)));
    LS_EQ_STR("60 00.000 N", a); LS_EQ_STR("10 00.000 W", b);
    LS_CHECK(ls_coord_pair(LS_COORD_MGRS, 28.54000, -81.38000, a, sizeof(a), b, sizeof(b)));
    LS_EQ_INT(6, strlen(a)); LS_EQ_INT(11, strlen(b));
}

LS_CASE(typed_places)
{
    double la, lo;
    LS_CHECK(ls_coord_parse("  28.5400,-81.3800 ", &la, &lo)); LS_CHECK(fabs(la - 28.5400) < 1e-9 && fabs(lo + 81.3800) < 1e-9);
    LS_CHECK(ls_coord_parse("N28 32.4 W081 22.8", &la, &lo)); LS_CHECK(fabs(la - 28.5400) < 1e-6 && fabs(lo + 81.3800) < 1e-6);
    LS_CHECK(ls_coord_parse("28\xC2\xB0" "32'24.0\"N, 81\xC2\xB0" "22'48.0\"W", &la, &lo)); LS_CHECK(fabs(la - 28.5400) < 1e-6 && fabs(lo + 81.3800) < 1e-6);
    LS_CHECK(ls_coord_parse("81.3800W 28.5400N", &la, &lo)); LS_CHECK(fabs(la - 28.5400) < 1e-9 && fabs(lo + 81.3800) < 1e-9);
    LS_CHECK(ls_coord_parse("-0 30 -71 30", &la, &lo)); LS_CHECK(fabs(la + 0.5) < 1e-9);
    static const char *const BAD[] = { "", "43", "43 N", "91 0", "43 61 N 71 0 W", "43 N 71 N", "hello", "28.2 -81.0 5", "17RMM123", "99TBJ1234512345", "FN4", "1e999 0", "17I 462841 3157000" };
    for (unsigned i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) LS_CHECK_MSG(!ls_coord_parse(BAD[i], &la, &lo), "read '%s' as %.4f %.4f", BAD[i], la, lo);
}

static long hm(time_t t, int east_h) { return (long)(((t + east_h * 3600LL) % 86400) / 60); }
static void near_hm(const char *what, time_t t, int east_h, int h, int m)
{
    const long d = labs(hm(t, east_h) - (h * 60 + m));
    LS_CHECK_MSG(d <= 2, "%s at %02ld:%02ld, almanac %02d:%02d", what, hm(t, east_h) / 60, hm(t, east_h) % 60, h, m);
}
LS_CASE(sun_against_the_almanac)
{
    ls_suntimes_t s;
    LS_CHECK(ls_suntimes(1718985600, 40.7128, -74.0060, &s) && s.rises);         /* New York, 2024-06-21 */
    near_hm("NY rise", s.rise, -4, 5, 25); near_hm("NY set", s.set, -4, 20, 31);
    LS_CHECK(ls_suntimes(1703160000, 51.5074, -0.1278, &s) && s.rises);          /* London, 2023-12-21 */
    near_hm("London rise", s.rise, 0, 8, 4); near_hm("London set", s.set, 0, 15, 53);
    LS_CHECK(ls_suntimes(1734739200, -33.8688, 151.2093, &s) && s.rises);        /* Sydney, 2024-12-21 */
    near_hm("Sydney rise", s.rise, 11, 5, 41); near_hm("Sydney set", s.set, 11, 20, 5);
    LS_CHECK(s.dawn < s.rise && s.rise < s.noon && s.noon < s.set && s.set < s.dusk);
    LS_CHECK(ls_suntimes(1734782400, 69.6492, 18.9553, &s));                      /* Tromso in December: no sun, some light */
    LS_CHECK(!s.rises && s.twilight && s.noon_deg < 0 && s.noon_deg > -4);
    LS_CHECK(ls_suntimes(1718971200, 69.6492, 18.9553, &s) && !s.rises && s.noon_deg > 40);
    LS_CHECK(!ls_suntimes(0, NAN, 0, &s));
}
LS_CASE(the_day_is_the_one_around_now)
{
    for (double lon = -180; lon <= 180; lon += 30)
        for (int h = 0; h < 24; h += 3) {
            const time_t now = 1766448000 + h * 3600;
            ls_suntimes_t s;
            LS_CHECK(ls_suntimes(now, 20, lon, &s));
            LS_CHECK_MSG(llabs((long long)(now - s.noon)) <= 43200 + 1200, "lon %.0f, %d h: noon %lld away", lon, h, (long long)(now - s.noon));
        }
}
LS_CASE(moon)
{
    float age;
    LS_CHECK(ls_moon_lit(1712600460, &age) < 0.01f);                              /* the eclipse of 2024-04-08 */
    LS_CHECK(ls_moon_lit(1729164360, &age) > 0.99f);                              /* full, 2024-10-17 */
    LS_CHECK(fabsf(ls_moon_lit(1708095660, &age) - 0.5f) < 0.03f && age > 6 && age < 9);
}

static ls_trip_t T;
LS_CASE(trip_standing_still_goes_nowhere)
{
    ls_trip_reset(&T);
    srand(5);
    for (int i = 0; i < 1800; i++) {      /* half an hour of three-foot wander */
        const double n = (rand() % 200 - 100) / 100.0, e = (rand() % 200 - 100) / 100.0;
        ls_trip_fix(&T, (uint32_t)i * 1000, 28.5400 + n / 111132, -81.3800 + e / 97800, 132 + n, 0.05f, 1.0f);
    }
    LS_CHECK_MSG(T.dist_m == 0, "%.1f m", T.dist_m);
    LS_EQ_INT(0, T.moving_ms);
    LS_CHECK(T.still_ms > 1790000 && T.climb_m == 0 && T.drop_m == 0);
    LS_EQ_INT(1, T.npath);
}
LS_CASE(trip_of_a_known_length)
{
    ls_trip_reset(&T);
    /* 1200 s north at 1.5 m/s up a hill of 60 m, then a rest, then a wild speed. */
    double lat = 28.0;
    uint32_t ms = 4294000000u;            /* the clock wraps on the way */
    for (int i = 0; i <= 1200; i++, ms += 1000) ls_trip_fix(&T, ms, lat + i * 1.5 / 111195.0, -81, 100 + i * 0.05f, 1.5f, 1.0f);
    LS_CHECK_MSG(fabs(T.dist_m - 1800) < 6, "%.1f m", T.dist_m);
    LS_CHECK_MSG(fabs(T.climb_m - 60) < 5 && T.drop_m == 0, "climb %.1f drop %.1f", T.climb_m, T.drop_m);
    LS_CHECK(T.moving_ms > 1190000 && T.moving);
    LS_CHECK(fabsf(ls_trip_average(&T) - 1.5f) < 0.03f && fabsf(T.max_mps - 1.5f) < 0.01f);
    lat += 1200 * 1.5 / 111195.0;
    for (int i = 0; i < 60; i++, ms += 1000) ls_trip_fix(&T, ms, lat, -81, 160, i == 30 ? 80.0f : 0, 1.0f);
    LS_CHECK(!T.moving && T.max_mps < 1.6f && T.still_ms > 45000);
    ls_trip_fix(&T, ms, lat + 1, -81, 160, 0, 25);          /* a hopeless fix */
    LS_CHECK(T.dist_m < 1810);
    float a, v;
    LS_CHECK(ls_trip_hist_at(&T.fine, 5, &a, &v) && fabsf(a - 160) < 0.2f);
    LS_CHECK(ls_trip_hist_at(&T.coarse, 20, &a, &v) && a > 120 && a < 160 && fabsf(v - 1.5f) < 0.02f);
    ls_trip_blank(&T, ms + 5000);
    LS_CHECK(!ls_trip_hist_at(&T.fine, 0, &a, &v));
}
LS_CASE(trip_path_keeps_its_ends)
{
    ls_trip_reset(&T);
    for (int i = 0; i < 40000; i++) ls_trip_fix(&T, (uint32_t)i * 1000, 40 + i * 25 / 111195.0, -81, 0, 25, 1);
    LS_CHECK(T.npath > LS_TRIP_PATH / 2 && T.npath <= LS_TRIP_PATH);
    LS_CHECK(T.path[0].lat_e7 == 400000000 && T.path[T.npath - 1].lat_e7 > 489000000);
    LS_CHECK(fabs(T.dist_m - 999975) < 50);
}

static ls_trip_sum_t S;
LS_CASE(gpx_summed_in_any_chunks)
{
    char *buf = malloc(400000);
    size_t n = (size_t)sprintf(buf, "<?xml version=\"1.0\"?>\n<gpx><metadata><name>Ridge</name></metadata>\n<wpt lat=\"1\" lon=\"2\"><name>x</name></wpt><trk><name>walk</name><trkseg>\n");
    for (int i = 0; i < 1000; i++)
        n += (size_t)sprintf(buf + n, "<trkpt lat=\"%.7f\" lon=\"-81.2583\"><ele>%d</ele><time>2026-12-23T%02d:%02d:%02dZ</time><sat>9</sat></trkpt>\n",
                             28 + i * 10 / 111195.0, 100 + (i < 500 ? i / 5 : 200 - i / 5), 12 + i * 5 / 3600, i * 5 / 60 % 60, i * 5 % 60);
    n += (size_t)sprintf(buf + n, "</trkseg><trkseg><trkpt lat='29' lon='-81.2583'/></trkseg></trk></gpx>\n");
    for (size_t chunk = 1; chunk < 6000; chunk = chunk * 7 + 3) {
        ls_trip_sum_begin(&S);
        for (size_t at = 0; at < n; at += chunk) ls_trip_sum_feed(&S, buf + at, n - at < chunk ? n - at : chunk);
        LS_EQ_INT(1001, S.points);
        LS_CHECK_MSG(fabs(S.dist_m - 9990) < 5, "%.1f m", S.dist_m);       /* the gap is not walked */
        LS_CHECK(fabs(S.climb_m - 100) < 5 && fabs(S.drop_m - 100) < 5);
        LS_EQ_INT(4995, S.last - S.first);
        LS_CHECK(S.first == 1798027200);
        LS_CHECK(fabsf(S.max_mps - 2) < 0.01f && S.moving_s == 4995);
        LS_EQ_STR("Ridge", S.name);
        LS_CHECK(S.npt > 60 && S.npt <= LS_TRIP_SUM_PTS && S.pt[S.npt - 1].start);
    }
    ls_trip_sum_begin(&S);
    ls_trip_sum_feed(&S, "<trkpt lat=\"abc\" lon=\"1\"><ele>4</ele></trkpt><trkpt lat=\"99\" lon=\"1\"/>", 71);
    LS_EQ_INT(0, S.points);
    srand(11);                                                        /* noise: no crash, nothing past the ends */
    for (int i = 0; i < 200000; i++) { const char c = "<>/\"= .trkptlaon0123456789\n"[rand() % 26]; ls_trip_sum_feed(&S, &c, 1); }
    free(buf);
}
