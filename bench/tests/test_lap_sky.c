/* lap_sky on made-up flights whose true answer is known. Prints the errors. */
#include "ls_test.h"
#include "lap_sky.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
static float gauss(float s)
{
    float a = 0;
    for (int i = 0; i < 12; i++) a += rand() / (float)RAND_MAX;
    return (a - 6) * s;
}
static int cmp(const void *a, const void *b) { const float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }

LS_CASE(bearing_and_range)
{
    float deg, m;
    lap_sky_to(28.54, -81.38, 28.55, -81.38, &deg, &m);
    LS_CHECK(fabsf(deg) < 0.01f); LS_CHECK(fabsf(m - 1112) < 2);
    lap_sky_to(28.54, -81.38, 28.54, -81.39, &deg, &m);
    LS_CHECK(fabsf(deg - 270) < 0.1f); LS_CHECK(fabsf(m - 977) < 2);
    lap_sky_to(28.54, -81.38, 28.54, -81.38, &deg, &m);
    LS_CHECK(m < 0.01f);
}

LS_CASE(how_high_to_look)
{
    float err;
    /* 60 m over the take-off point, which is 40 m from you; the drone is 100 m away. */
    lap_sky_up_t h = { 60, LAP_SKY_TAKEOFF, 40 };
    LS_CHECK(fabsf(lap_sky_angle(&h, 100, &err) - 30.96f) < 0.1f);
    LS_CHECK(err > 2 && err < 6);
    /* The same drone whose pilot is two miles off: his ground says nothing about yours. */
    h.from_m = 3200;
    LS_CHECK(isnan(lap_sky_angle(&h, 100, &err))); LS_CHECK(isnan(err));
    /* Far away the ground matters little: 100 m up at 3 km. */
    h.up = 100; h.from_m = 1000;
    LS_CHECK(fabsf(lap_sky_angle(&h, 3000, &err) - 1.91f) < 0.05f); LS_CHECK(err < 2);
    /* No height, no take-off point, no reference: no angle. */
    h.up = NAN; LS_CHECK(isnan(lap_sky_angle(&h, 100, NULL)));
    h.up = 60; h.from_m = NAN; LS_CHECK(isnan(lap_sky_angle(&h, 100, NULL)));
    h.from = LAP_SKY_NONE; LS_CHECK(isnan(lap_sky_angle(&h, 100, NULL)));
    h.from = LAP_SKY_GROUND; LS_CHECK(!isnan(lap_sky_angle(&h, 100, NULL)));
    /* Below you is below the horizon. */
    h = (lap_sky_up_t){ -50, LAP_SKY_SEA, 0 };
    LS_CHECK(lap_sky_angle(&h, 200, NULL) < -10);
}

LS_CASE(nothing_below_the_minimum)
{
    lap_sky_pass_t o;
    lap_sky_point_t p[8];
    for (int i = 0; i < 8; i++) p[i] = (lap_sky_point_t){ i, -300 + 10 * i, 50 };
    LS_CHECK(lap_sky_pass(p, 4, 3, 5, &o) == LAP_SKY_FEW); LS_CHECK(isnan(o.near_m) && isnan(o.speed));
    LS_CHECK(lap_sky_pass(p, 8, 7, 5, &o) == LAP_SKY_COMING);
    for (int i = 0; i < 8; i++) p[i].t = i * 0.3;                 /* enough points, too short a time */
    LS_CHECK(lap_sky_pass(p, 8, 2.1, 5, &o) == LAP_SKY_FEW);
    for (int i = 0; i < 8; i++) p[i].t = i;
    LS_CHECK(lap_sky_pass(p, 8, 40, 5, &o) == LAP_SKY_FEW);       /* old */
    LS_CHECK(lap_sky_pass(NULL, 0, 0, 5, &o) == LAP_SKY_FEW);
}

/* 2,000 straight flights, positions 3 m off (1 sigma), a report a second. */
LS_CASE(closest_approach_against_the_truth)
{
    enum { N = 2000 };
    static float near_e[N], time_e[N];
    int kept = 0, in1 = 0, in1t = 0, in2 = 0, in2t = 0, wrong = 0;
    srand(7);
    for (int k = 0; k < N; k++) {
        const float v = 4 + rand() % 16, near = rand() % 400, ahead = 10 + rand() % 60, dir = (rand() % 360) * 0.0174533f;
        const float se = sinf(dir), cn = cosf(dir), side = rand() & 1 ? 1 : -1;
        const int pts = 8 + rand() % 12;
        lap_sky_point_t p[20];
        for (int i = 0; i < pts; i++) {
            const float t = i - (pts - 1), s = v * (t - ahead);   /* metres past the nearest point */
            p[i] = (lap_sky_point_t){ t, se * s + side * cn * near + gauss(3), cn * s - side * se * near + gauss(3) };
        }
        lap_sky_pass_t o;
        const int r = lap_sky_pass(p, pts, 0, 3, &o);
        if (r != LAP_SKY_COMING || isnan(o.near_m)) { wrong++; continue; }
        near_e[kept] = fabsf(o.near_m - near); time_e[kept] = fabsf(o.in_s - ahead);
        in1 += near_e[kept] <= o.near_err; in1t += time_e[kept] <= o.in_err;
        in2 += near_e[kept] <= 2 * o.near_err; in2t += time_e[kept] <= 2 * o.in_err;
        kept++;
    }
    qsort(near_e, kept, sizeof(float), cmp); qsort(time_e, kept, sizeof(float), cmp);
    printf("    %d of %d flights answered; distance off: half under %.0f ft, 9 of 10 under %.0f ft; time off: half under %.1f s, 9 of 10 under %.1f s\n",
           kept, N, near_e[kept / 2] * 3.28084f, near_e[kept * 9 / 10] * 3.28084f, time_e[kept / 2], time_e[kept * 9 / 10]);
    printf("    truth inside the error shown: distance %.0f %%, time %.0f %%; inside twice of it: %.0f %%, %.0f %%\n",
           100.0 * in1 / kept, 100.0 * in1t / kept, 100.0 * in2 / kept, 100.0 * in2t / kept);
    LS_CHECK(in1 * 3 > kept * 2); LS_CHECK(in1t * 3 > kept * 2);
    LS_CHECK(wrong < N / 50);
    LS_CHECK(in2 > kept * 0.92); LS_CHECK(in2t > kept * 0.92);
}

LS_CASE(hover_turn_and_leave)
{
    lap_sky_pass_t o;
    lap_sky_point_t p[20];
    int hover = 0, turn = 0;
    srand(3);
    for (int k = 0; k < 200; k++) {
        for (int i = 0; i < 20; i++) p[i] = (lap_sky_point_t){ i, 120 + gauss(3), 80 + gauss(3) };
        hover += lap_sky_pass(p, 20, 19, 3, &o) == LAP_SKY_HOVERS;
        for (int i = 0; i < 20; i++) p[i] = (lap_sky_point_t){ i, 300 + 80 * cosf(i * 0.15f) + gauss(3), 80 * sinf(i * 0.15f) + gauss(3) };
        turn += lap_sky_pass(p, 20, 19, 3, &o) == LAP_SKY_TURNS;
    }
    printf("    of 200: %d hovering told as hovering, %d circling told as turning\n", hover, turn);
    LS_CHECK(hover >= 195); LS_CHECK(turn >= 195);
    for (int i = 0; i < 12; i++) p[i] = (lap_sky_point_t){ i, 100 + 10 * i, 0 };
    LS_CHECK(lap_sky_pass(p, 12, 11, 3, &o) == LAP_SKY_LEAVING); LS_CHECK(isnan(o.near_m)); LS_CHECK(fabsf(o.deg - 90) < 1);
}
