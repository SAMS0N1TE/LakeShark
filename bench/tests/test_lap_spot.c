/* lap_spot on made-up drives past a transmitter whose place is known. The made-up street is not the library's own
   model: the level falls with 2.2 to 3.8 (drawn for each), walls take 5 dB off or add it over about 20 m, each reading
   strays 3 dB more, the GPS is 4 m off, and below -90 dBm nothing is heard. Prints the errors in feet. */
#include "ls_test.h"
#include "lap_spot.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#define FT 3.28084f
static float work[LAP_SPOT_GRID * LAP_SPOT_GRID];
static float any(void) { return rand() / (float)RAND_MAX; }
static float gauss(float s) { float a = 0; for (int i = 0; i < 12; i++) a += any(); return (a - 6) * s; }
static int cmp(const void *a, const void *b) { const float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }

/* Along the corners given, a place about every 8 m; what is under -90 dBm, and one of five more, is not heard. */
static int drive(const float (*c)[2], int corners, float e, float n, lap_spot_heard_t *p, int most)
{
    const float fall = 22 + 16 * any(), one = -38 + gauss(7);
    float wall = gauss(5); int k = 0;
    for (int i = 0; i + 1 < corners; i++) {
        const float a = c[i + 1][0] - c[i][0], b = c[i + 1][1] - c[i][1], way = hypotf(a, b);
        for (float s = 0; s < way; s += 8) {
            const float pe = c[i][0] + a * s / way, pn = c[i][1] + b * s / way;
            wall = wall * 0.67f + gauss(5 * 0.742f);
            const float d = one - fall * log10f(fmaxf(hypotf(pe - e, pn - n), 1)) + wall + gauss(3);
            if (k == most) break;
            const int missed = d < -90 || any() < 0.2f;            /* one scan of five misses it anyway */
            p[k++] = (lap_spot_heard_t){ pe + gauss(4), pn + gauss(4), missed ? NAN : roundf(d) };
        }
    }
    return k;
}
typedef struct { int runs, said[4]; float err[2000]; int errs, in1, in2; } sum_t;
static void add(sum_t *s, int state, const lap_spot_t *o, float e, float n)
{
    s->runs++; s->said[state]++;
    if (state < LAP_SPOT_SIDES) return;
    float d = hypotf(o->e - e, o->n - n), r = o->err;
    if (state == LAP_SPOT_SIDES && hypotf(o->e2 - e, o->n2 - n) < d) { d = hypotf(o->e2 - e, o->n2 - n); r = o->err2; }
    s->err[s->errs++] = d; s->in1 += d <= r; s->in2 += d <= 2 * r;
}
static void tell(const char *name, sum_t *s)
{
    qsort(s->err, s->errs, sizeof(float), cmp);
    printf("  %-22s %d drives: place %d, two sides %d, not sure %d, too few %d; off by half under %.0f ft, 9 of 10 under %.0f ft; inside the ring %.0f %%, inside twice it %.0f %%\n",
           name, s->runs, s->said[3], s->said[2], s->said[1], s->said[0], s->errs ? s->err[s->errs / 2] * FT : 0, s->errs ? s->err[s->errs * 9 / 10] * FT : 0,
           s->errs ? 100.0 * s->in1 / s->errs : 0, s->errs ? 100.0 * s->in2 / s->errs : 0);
}

LS_CASE(nothing_below_the_minimum)
{
    lap_spot_t o; lap_spot_heard_t p[8];
    for (int i = 0; i < 8; i++) p[i] = (lap_spot_heard_t){ i * 10, 0, -60 - i };
    LS_CHECK(lap_spot_find(p, 5, NAN, work, &o) == LAP_SPOT_FEW); LS_CHECK(isnan(o.e) && isnan(o.err));
    LS_CHECK(lap_spot_find(p, 0, NAN, work, &o) == LAP_SPOT_FEW);
    for (int i = 0; i < 8; i++) p[i].e = i * 4;                 /* eight hearings on 28 m of road */
    LS_CHECK(lap_spot_find(p, 8, NAN, work, &o) == LAP_SPOT_FEW);
}

LS_CASE(a_straight_road_has_two_sides)
{
    static const float ROAD[2][2] = { { -240, 0 }, { 240, 0 } };
    static sum_t s; srand(3);
    lap_spot_heard_t p[LAP_SPOT_MOST]; lap_spot_t o; int picked = 0;
    for (int i = 0; i < 1000; i++) {
        const float e = gauss(40), n = (any() < .5f ? -1 : 1) * (15 + 50 * any());
        const int k = drive(ROAD, 2, e, n, p, LAP_SPOT_MOST), st = lap_spot_find(p, k, LAP_SPOT_WIFI, work, &o);
        add(&s, st, &o, e, n);
        /* said to be on one side, the ring clear of the road, and it is on the other */
        if (st == LAP_SPOT_PLACE && fabsf(o.n) > o.err && (o.n < 0) != (n < 0)) picked++;
    }
    tell("straight road", &s);
    printf("  one side named, the wrong one: %d\n", picked);
    LS_CHECK(picked < 20);
    LS_CHECK(s.in1 > s.errs * 65 / 100); LS_CHECK(s.in2 > s.errs * 95 / 100); LS_CHECK(s.err[s.errs / 2] < 25);
}

LS_CASE(round_the_corner_there_is_one_place)
{
    static const float ROAD[3][2] = { { -200, 0 }, { 60, 0 }, { 60, 200 } };
    static sum_t s; srand(4);
    lap_spot_heard_t p[LAP_SPOT_MOST]; lap_spot_t o;
    for (int i = 0; i < 1000; i++) {
        const float e = 60 - 15 - 60 * any(), n = 15 + 60 * any();
        const int k = drive(ROAD, 3, e, n, p, LAP_SPOT_MOST);
        add(&s, lap_spot_find(p, k, LAP_SPOT_WIFI, work, &o), &o, e, n);
    }
    tell("round one corner", &s);
    LS_CHECK(s.in1 > s.errs * 65 / 100); LS_CHECK(s.in2 > s.errs * 95 / 100); LS_CHECK(s.err[s.errs / 2] < 25);
}

LS_CASE(round_the_block)
{
    static const float ROAD[5][2] = { { 0, 0 }, { 110, 0 }, { 110, 90 }, { 0, 90 }, { 0, 0 } };
    static sum_t s, q; srand(5);
    lap_spot_heard_t p[LAP_SPOT_MOST]; lap_spot_t o;
    for (int i = 0; i < 1000; i++) {
        const float e = 15 + 80 * any(), n = 15 + 60 * any();
        const int k = drive(ROAD, 5, e, n, p, LAP_SPOT_MOST);
        add(&s, lap_spot_find(p, k, LAP_SPOT_WIFI, work, &o), &o, e, n);
        add(&q, lap_spot_find(p, k, NAN, work, &o), &o, e, n);
    }
    tell("round the block", &s); tell("the same, kind unknown", &q);
    LS_CHECK(s.errs > 450); LS_CHECK(s.in1 > s.errs * 65 / 100); LS_CHECK(s.in2 > s.errs * 95 / 100); LS_CHECK(s.err[s.errs / 2] < 35);
}
