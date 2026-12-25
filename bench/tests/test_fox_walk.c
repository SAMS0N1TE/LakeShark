/* The walking half of a hunt (ls_fox_walk): turns, sidesteps, nearness, the
   beep and the level's history; and the crossing's error against a hunt
   whose answer is known. */
#include "ls_test.h"
#include "ls_fox.h"
#include "ls_fox_walk.h"
#include "ls_geo.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

LS_CASE(turns_take_the_short_way_round)
{
    LS_NEAR(ls_fox_turn(350, 20), 30, 1e-3);
    LS_NEAR(ls_fox_turn(20, 350), -30, 1e-3);
    LS_NEAR(ls_fox_turn(90, 90), 0, 1e-3);
    LS_NEAR(fabsf(ls_fox_turn(0, 180)), 180, 1e-3);
    LS_NEAR(ls_fox_turn(-10, 725), 15, 1e-2);
    LS_CHECK(isnan(ls_fox_turn(NAN, 10)) && isnan(ls_fox_turn(10, NAN)));
}

LS_CASE(sideways_is_square_to_the_bearing_on_the_nearer_side)
{
    LS_NEAR(ls_fox_sideways(0, 80), 90, 1e-3);
    LS_NEAR(ls_fox_sideways(0, 280), 270, 1e-3);
    LS_NEAR(ls_fox_sideways(300, 200), 210, 1e-3);
    LS_NEAR(ls_fox_sideways(300, NAN), 30, 1e-3);
    LS_NEAR(ls_fox_sidestep(1000, 45), 1000, 0.1);
    LS_NEAR(ls_fox_sidestep(1000, 30), 577.35, 0.1);
    LS_CHECK(ls_fox_sidestep(0, 30) == 0 && ls_fox_sidestep(500, 95) == 0);
}

LS_CASE(six_dB_is_half_the_way)
{
    LS_NEAR(ls_fox_nearer(6.0206f), 0.5, 1e-4);
    LS_NEAR(ls_fox_nearer(20), 0.1, 1e-5);
    LS_NEAR(ls_fox_nearer(-6.0206f), 2, 1e-3);
    LS_NEAR(ls_fox_nearer(NAN), 1, 1e-6);
}

LS_CASE(the_beep_rises_and_quickens_and_stays_moderate)
{
    float hz = 0;
    int gap = 100000;
    for (int i = 0; i <= 20; i++) {
        const ls_fox_beep_t b = ls_fox_beep(i / 20.0f);
        LS_CHECK(b.hz > hz && b.gap_ms < gap);
        hz = b.hz; gap = b.gap_ms;
        int16_t pcm[1024];
        const size_t n = ls_fox_beep_pcm(&b, 16000, 2600, pcm, 1024);
        LS_CHECK(n == 720);
        int top = 0;
        for (size_t k = 0; k < n; k++) if (abs(pcm[k]) > top) top = abs(pcm[k]);
        LS_CHECK_MSG(top > 2300 && top <= 2600, "peak %d", top);
        LS_CHECK(pcm[0] == 0 && pcm[n - 1] == 0);
    }
    LS_NEAR(ls_fox_beep(0).hz, 330, 1e-3);
    LS_NEAR(ls_fox_beep(1).hz, 1320, 0.1);
    LS_CHECK(ls_fox_beep(NAN).hz == ls_fox_beep(0).hz && ls_fox_beep(9).hz == ls_fox_beep(1).hz);
    int16_t small[10];
    const ls_fox_beep_t b = ls_fox_beep(0.5f);
    LS_CHECK(ls_fox_beep_pcm(&b, 16000, 2600, small, 10) == 10);
    LS_CHECK(ls_fox_beep_pcm(NULL, 16000, 2600, small, 10) == 0);
}

LS_CASE(the_history_keeps_the_best_of_each_second_and_its_gaps)
{
    static ls_fox_hist_t h;
    memset(&h, 0, sizeof(h));
    float v;
    LS_CHECK(!ls_fox_hist_at(&h, 5000000, 0, &v));
    ls_fox_hist_add(&h, -90, 1000000);
    ls_fox_hist_add(&h, -80, 1300000);
    ls_fox_hist_add(&h, -85, 1900000);
    ls_fox_hist_add(&h, -70, 4100000);          /* two silent seconds */
    ls_fox_hist_add(&h, -75, 3900000);          /* and one that came late */
    LS_CHECK(ls_fox_hist_at(&h, 4500000, 0, &v) && v == -70);
    LS_CHECK(ls_fox_hist_at(&h, 4500000, 1, &v) && v == -75);
    LS_CHECK(!ls_fox_hist_at(&h, 4500000, 2, &v));
    LS_CHECK(ls_fox_hist_at(&h, 4500000, 3, &v) && v == -80);
    LS_CHECK(!ls_fox_hist_at(&h, 9500000, 0, &v));      /* quiet since */
    LS_CHECK(ls_fox_hist_at(&h, 9500000, 5, &v) && v == -70);
    /* Round the ring, and after a pause longer than it. */
    for (int s = 5; s < 700; s++) ls_fox_hist_add(&h, (float)-s, s * 1000000ll);
    for (int a = 0; a < LS_FOX_HIST; a++) LS_CHECK(ls_fox_hist_at(&h, 699000000, a, &v) && v == -(699 - a));
    LS_CHECK(!ls_fox_hist_at(&h, 699000000, LS_FOX_HIST, &v));
    ls_fox_hist_add(&h, -50, 5000000000ll);
    LS_CHECK(ls_fox_hist_at(&h, 5000000000ll, 0, &v) && v == -50);
    LS_CHECK(!ls_fox_hist_at(&h, 5000000000ll, 1, &v));
    ls_fox_hist_add(&h, NAN, 5000000000ll);
    LS_CHECK(ls_fox_hist_at(&h, 5000000000ll, 0, &v) && v == -50);
}

/* Many hunts with bearings of a known error: the ellipse has to hold the
   transmitter about as often as it says, and the crossing must get tighter
   when the walk between bearings is the one ls_fox_sidestep asks for. */
LS_CASE(the_error_ellipse_means_what_it_says)
{
    uint32_t seed = 7;
    int inside = 0, valid = 0;
    double wide = 0, narrow = 0;
    int nw = 0, nn = 0;
    for (int t = 0; t < 400; t++) {
        const double fox_lat = 28.5355, fox_lon = -81.3822, range = 800;
        for (int kind = 0; kind < 2; kind++) {
            const double step = ls_fox_sidestep(range, kind ? 35 : 17) / 2;
            ls_df_bearing_t b[4];
            memset(b, 0, sizeof(b));
            for (int i = 0; i < 4; i++) {
                double lat, lon, brg, rng;
                ls_fox_project(fox_lat, fox_lon, 180, range, &lat, &lon);
                ls_fox_project(lat, lon, 90, step * (i * 2 - 3) / 1.5, &b[i].lat, &b[i].lon);
                ls_geo_bearing_range(b[i].lat, b[i].lon, fox_lat, fox_lon, &brg, &rng);
                float g = 0;
                for (int k = 0; k < 12; k++) { seed = seed * 1664525u + 1013904223u; g += (seed >> 8) / 16777216.0f; }
                b[i].bearing = (float)brg + (g - 6) * 4;        /* 4 degrees, 1 sigma */
                b[i].spread = 8;
                b[i].level = -80;
            }
            ls_fox_fix_t f;
            if (!ls_fox_fix(b, 4, &f)) continue;
            (void)(kind ? (wide += f.major_m, nw++) : (narrow += f.major_m, nn++));
            if (!kind) continue;
            valid++;
            double brg, rng;
            ls_geo_bearing_range(f.lat, f.lon, fox_lat, fox_lon, &brg, &rng);
            const double a = (brg - f.major_deg) * M_PI / 180, u = rng * cos(a) / (2 * f.major_m), w = rng * sin(a) / (2 * f.minor_m);
            inside += u * u + w * w <= 1;
        }
    }
    LS_CHECK_MSG(valid > 380, "%d crossings", valid);
    const double share = (double)inside / valid;
    LS_CHECK_MSG(share > 0.70 && share < 0.99, "inside two sigma %.2f", share);
    LS_CHECK_MSG(nw && nn && wide / nw < narrow / nn, "wide %.0f m narrow %.0f m", wide / nw, narrow / nn);
}
