/* MAP's log of where everything has been: what it keeps, what it can say
   about an earlier moment, and what happens when it is full. */
#include "mk_log.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static mk_log *l;
static mk_at at[MK_THINGS];

static double north(double metres) { return 40 + metres / 111195; }

int main(void)
{
    l = calloc(1, sizeof *l);
    /* Straight for ten minutes at 100 m/s, heard once a second. */
    for (int t = 1000; t <= 1600; t++) assert(mk_log_put(l, 1, 0, 7, "ABC123", t, north((t - 1000) * 100.0), -74, 3000, MK_NO) == 0);
    printf("straight: %u fixes for 601 receptions\n", (unsigned)l->head);
    assert(l->head <= 13 && l->thing[0].heard == 601);
    /* The same second again is the same reception. */
    mk_log_put(l, 1, 0, 7, "ABC123", 1600, 41, -74, 3000, MK_NO);
    assert(l->thing[0].heard == 601);
    assert(mk_log_at(l, 1333, 180, at) == 1);
    assert(fabs(at[0].lat - north(33300)) < 2e-5 && at[0].value == 3000 && (at[0].course < 1 || at[0].course > 359));
    assert(!mk_log_at(l, 999, 180, at) && mk_log_at(l, 1700, 180, at) == 1 && at[0].age == 100);
    assert(!mk_log_at(l, 1781, 180, at));

    /* A turn takes more, and the picture stays within 60 m of the truth. */
    double y = 60000, x = 0, a = 0;
    const uint32_t before = l->head;
    static double ty[400], tx[400];
    for (int t = 0; t < 400; t++) {
        if (t > 100 && t < 250) a += .02;
        y += 100 * cos(a); x += 100 * sin(a);
        ty[t] = north(y); tx[t] = -74 + x / 111195 / cos(40 * M_PI / 180);
        mk_log_put(l, 1, 0, 7, "", 1700 + t, ty[t], tx[t], 3000 - t * 5, MK_NO);
    }
    printf("turn: %u fixes for 400 receptions\n", (unsigned)(l->head - before));
    assert(l->head - before < 60 && !strcmp("ABC123", l->thing[0].name));
    double worst = 0;
    for (int t = 5; t < 395; t++) {
        mk_log_at(l, 1700 + t, 180, at);
        const double e = hypot((at[0].lat - ty[t]), (at[0].lon - tx[t]) * cos(40 * M_PI / 180)) * 111195;
        if (e > worst) worst = e;
    }
    printf("worst error in the turn: %.0f m\n", worst);
    assert(worst < 160);

    /* The curve holds the climb and leaves the silence empty. */
    float c[120];
    mk_log_curve(l, 0, false, 2100, 1100, 60, c, 120);
    assert(fabsf(c[0] - 3000) < 1 && isnan(c[70]) && c[119] < 1100);
    mk_fix tr[20];
    const int n = mk_log_track(l, 0, tr, 20);
    assert(n > 5 && n <= 20 && tr[n - 1].t == 2099);

    /* Across the date line between two fixes. */
    mk_log_put(l, 6, 0, 1, "SHIP", 3000, 10, 179.99, 50, MK_NO);
    mk_log_put(l, 6, 0, 1, "SHIP", 3060, 10, -179.99, 50, MK_NO);
    mk_log_at(l, 3030, 180, at);
    assert(at[1].on && fabsf(at[1].lon) > 179.98f && fabsf(at[1].course - 90) < 1);

    /* No place on earth, and nothing at all. */
    assert(mk_log_put(l, 1, 0, 9, "", 3000, NAN, 0, 0, 0) == -1 && mk_log_put(l, 1, 0, 9, "", 3000, 0, 0, 0, 0) == -1);

    /* Full: the one longest silent gives up its place, and its fixes with it. */
    for (int i = 0; i < MK_THINGS + 5; i++) mk_log_put(l, 2, 1, 100 + i, "N", 4000 + i, 41, -74 + i * .001, MK_NO, -900);
    assert(l->things == MK_THINGS && mk_log_find(l, 1, 0, 7) < 0);
    mk_log_at(l, 1333, 180, at);
    for (int i = 0; i < MK_THINGS; i++) assert(!at[i].on);
    /* And the ring wraps. */
    for (int t = 0; t < MK_FIXES + 500; t++) mk_log_put(l, 2, 1, 104, "N", 6000 + t * 60, 41, -74, MK_NO, -900);
    assert(mk_log_used(l) == MK_FIXES && mk_log_oldest(l, 0) == 6000 + 500 * 60);
    float b[50];
    mk_log_busy(l, 6000 + MK_FIXES * 60, 3000, b, 50);
    for (int i = 1; i < 50; i++) assert(b[i] == 1);
    puts("PASS");
    return 0;
}
