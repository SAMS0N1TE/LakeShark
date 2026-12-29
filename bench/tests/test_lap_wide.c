/* lap_wide on made-up sweeps: which runs are found, how wide and where, and what is no shape at all. */
#include "ls_test.h"
#include "lap_wide.h"
#include <math.h>
#include <stdbool.h>
#include <string.h>
#define BINS 84
#define FIRST 2400.0f
#define STEP (83.5f / 83)
static lap_wide_t w;
static ls_rng_t rng;
static float u(void) { return (float)(ls_rng_u32(&rng) % 10000) / 10000; }

/* One signal: from lo to hi MHz, on the air in `busy` of the bins' looks. A slow sweep meets a burst in some bins only.
   `spill`: so many dB under it right beside its band, and 1.2 dB more for each MHz further out; 0 for none. */
typedef struct { float lo, hi, busy, dbm, spill; } tx_t;
static void sweeps(const tx_t *tx, int count, int rows)
{
    lap_wide_begin(&w, BINS);
    for (int r = 0; r < rows; r++) {
        float d[BINS];
        for (int b = 0; b < BINS; b++) d[b] = -104 + 4 * u();
        for (int i = 0; i < count; i++) {
            bool on = false;
            for (int b = 0; b < BINS; b++) {
                if (b % 6 == 0) on = u() < tx[i].busy;                  /* a packet lasts for six steps */
                const float mhz = FIRST + STEP * (float)b;
                const float out = mhz < tx[i].lo ? tx[i].lo - mhz : mhz > tx[i].hi ? mhz - tx[i].hi : 0;
                if (on && (out == 0 || tx[i].spill > 0)) d[b] = fmaxf(d[b], tx[i].dbm - (out > 0 ? tx[i].spill + 1.2f * out : 0) - 3 * u());
            }
        }
        lap_wide_row(&w, d);
    }
}
static int found(lap_wide_say_t s[LAP_WIDE_SAYS]) { return lap_wide_find(&w, FIRST, STEP, s, LAP_WIDE_SAYS); }

LS_CASE(each_shape_by_its_width_and_place)
{
    static const struct { tx_t tx; int kind; float mhz, width; } T[] = {
        { { 2454.6f, 2464.4f, .8f, -60 }, LAP_WIDE_NARROW, 2459.5f, 10 },
        { { 2454.6f, 2464.4f, 1, -60 }, LAP_WIDE_NARROW, 2459.5f, 10 },          /* never pauses */
        { { 2435.5f, 2453.5f, .8f, -60 }, LAP_WIDE_OFFSET, 2444.5f, 18 },
        { { 2454.6f, 2464.4f, .8f, -30, 20 }, LAP_WIDE_NARROW, 2459.5f, 10 },    /* close by: heard beside its band too */
        { { 2435.5f, 2453.5f, .8f, -30, 20 }, LAP_WIDE_OFFSET, 2444.5f, 18 },
        { { 2428, 2446, .8f, -30, 20 }, LAP_WIDE_WIFI, 2437, 18 },
        { { 2454.6f, 2464.4f, .8f, -80 }, LAP_WIDE_NARROW, 2459.5f, 10 },
        { { 2454.6f, 2464.4f, .8f, -87 }, LAP_WIDE_OTHER, 2459.5f, 10 },         /* its sides are lost in the noise */
        { { 2428, 2446, .8f, -60 }, LAP_WIDE_WIFI, 2437, 18 },
        { { 2403, 2421, .8f, -45 }, LAP_WIDE_WIFI, 2412, 18 },
        { { 2413, 2451, .8f, -60 }, LAP_WIDE_OTHER, 2432, 38 },                  /* 40 MHz Wi-Fi */
        { { 2400, 2408, .8f, -60 }, LAP_WIDE_OTHER, 2404, 8 },                   /* goes on below the band, who knows how far */
    };
    ls_rng_seed(&rng, 5);
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) for (int k = 0; k < 20; k++) {
        lap_wide_say_t s[LAP_WIDE_SAYS];
        sweeps(&T[i].tx, 1, 32);
        const int n = found(s);
        LS_CHECK_MSG(n == 1 && s[0].kind == T[i].kind && fabsf(s[0].mhz - T[i].mhz) < 1.6f && fabsf(s[0].width - T[i].width) < 2.1f,
                     "%u: %d found, kind %d, %.1f MHz, %.1f wide", i, n, n ? s[0].kind : -1, n ? (double)s[0].mhz : 0, n ? (double)s[0].width : 0);
        if (n == 1) LS_CHECK(fabsf(s[0].dbm - T[i].tx.dbm) < 3 && (float)s[0].busy > T[i].tx.busy * 100 - 25);
    }
}
LS_CASE(what_is_no_wide_signal)
{
    lap_wide_say_t s[LAP_WIDE_SAYS];
    ls_rng_seed(&rng, 6);
    sweeps(NULL, 0, 60); LS_EQ_INT(found(s), 0);
    const tx_t narrow = { 2440, 2442, 1, -40 };                                 /* a steady carrier */
    sweeps(&narrow, 1, 60); LS_EQ_INT(found(s), 0);
    const tx_t seldom = { 2450, 2468, .2f, -50 };                               /* a quiet network */
    sweeps(&seldom, 1, 60); LS_EQ_INT(found(s), 0);
    const tx_t video = { 2454.6f, 2464.4f, .8f, -60 };
    sweeps(&video, 1, LAP_WIDE_ROWS - 1); LS_EQ_INT(found(s), 0);               /* too few sweeps to say */
    sweeps(&video, 1, 300); LS_CHECK(w.rows == 255 && found(s) == 1);           /* more than it counts */
    float none[BINS];
    for (int b = 0; b < BINS; b++) none[b] = -103;
    for (int r = 0; r < LAP_WIDE_KEPT; r++) lap_wide_row(&w, none);             /* gone, and so are its sweeps */
    LS_EQ_INT(found(s), 0); LS_EQ_INT(lap_wide_held(&w, 60, 100), -103); LS_EQ_INT(lap_wide_held(&w, LAP_WIDE_BINS, 100), -127);
    /* Faint in half of the sweeps and loud in a quarter: what several networks leave, no one sender's width. */
    for (int loud = 0; loud < 2; loud++) {
        lap_wide_begin(&w, BINS);
        for (int r = 0; r < LAP_WIDE_KEPT; r++) {
            for (int b = 0; b < BINS; b++) none[b] = b < 55 || b > 64 || r % 4 == 3 ? -103 : r % 4 || !loud ? -78 : -45;
            lap_wide_row(&w, none);
        }
        LS_EQ_INT(found(s), 1); LS_EQ_INT(s[0].kind, loud ? LAP_WIDE_OTHER : LAP_WIDE_NARROW);
    }
}
LS_CASE(two_apart_are_two_and_two_together_are_one_of_no_shape)
{
    lap_wide_say_t s[LAP_WIDE_SAYS];
    ls_rng_seed(&rng, 7);
    const tx_t apart[] = { { 2403, 2421, .8f, -50 }, { 2454.6f, 2464.4f, .8f, -60 } };
    sweeps(apart, 2, 40);
    LS_EQ_INT(found(s), 2); LS_EQ_INT(s[0].kind, LAP_WIDE_WIFI); LS_EQ_INT(s[1].kind, LAP_WIDE_NARROW);
    const tx_t together[] = { { 2428, 2446, .8f, -50 }, { 2446, 2456, .8f, -54 } };
    sweeps(together, 2, 40);
    LS_EQ_INT(found(s), 1); LS_EQ_INT(s[0].kind, LAP_WIDE_OTHER);
    const tx_t under[] = { { 2428, 2446, .8f, -50 }, { 2446.2f, 2457, .8f, -75 } };        /* right beside a stronger one: not named */
    sweeps(under, 2, 40);
    LS_EQ_INT(found(s), 1); LS_EQ_INT(s[0].kind, LAP_WIDE_WIFI);
}
LS_CASE(only_what_comes_again_stays)
{
    lap_wide_past_t past = {0};
    const lap_wide_say_t video = { LAP_WIDE_NARROW, 80, 2459.5f, 10, -60 }, ragged = { LAP_WIDE_NARROW, 45, 2413, 8, -50 };
    lap_wide_say_t s[LAP_WIDE_SAYS] = { video, ragged };
    LS_EQ_INT(lap_wide_again(&past, s, 2), 0);                                  /* the first round says nothing yet */
    s[0] = video; s[0].mhz += 1;
    LS_EQ_INT(lap_wide_again(&past, s, 1), 1); LS_CHECK(s[0].mhz == 2460.5f);
    LS_EQ_INT(lap_wide_again(&past, s, 0), 0);                                  /* a round without it */
    s[0] = video; LS_EQ_INT(lap_wide_again(&past, s, 1), 1);
    LS_EQ_INT(lap_wide_again(&past, s, 0), 0); LS_EQ_INT(lap_wide_again(&past, s, 0), 0);
    s[0] = video; LS_EQ_INT(lap_wide_again(&past, s, 1), 0);                    /* two rounds without: from the start */
    s[0] = video; s[0].kind = LAP_WIDE_OFFSET; LS_EQ_INT(lap_wide_again(&past, s, 1), 0);
    for (int k = 0; k < 2; k++) {
        for (int i = 0; i < LAP_WIDE_SAYS; i++) { s[i] = video; s[i].mhz = 2400 + 20.0f * (float)i; }
        LS_EQ_INT(lap_wide_again(&past, s, LAP_WIDE_SAYS), k ? LAP_WIDE_SAYS : 1);          /* 2460 was there two rounds ago */
    }
}
LS_CASE(invalid_counts_do_not_change_history)
{
    lap_wide_past_t past = {0};
    lap_wide_say_t s[LAP_WIDE_SAYS] = { { LAP_WIDE_WIFI, 60, 2412, 20, -50 } };
    LS_EQ_INT(lap_wide_again(&past, s, 1), 0);
    LS_EQ_INT(lap_wide_again(&past, s, -1), 0);
    LS_EQ_INT(lap_wide_again(&past, s, LAP_WIDE_SAYS + 1), 0);
    LS_EQ_INT(lap_wide_again(&past, s, 1), 1);
}
LS_CASE(any_sweep_is_safe)
{
    ls_rng_seed(&rng, 8);
    for (int k = 0; k < 3000; k++) {
        const unsigned bins = ls_rng_u32(&rng) % 130;
        lap_wide_begin(&w, bins);
        LS_CHECK(w.bins <= LAP_WIDE_BINS);
        for (int r = 0; r < 20; r++) {
            float d[LAP_WIDE_BINS];
            for (int b = 0; b < LAP_WIDE_BINS; b++) d[b] = 200 * u() - 180;
            lap_wide_row(&w, d);
        }
        struct { lap_wide_say_t s[2]; uint32_t guard; } o = { .guard = 0xA5A5A5A5 };
        const int n = lap_wide_find(&w, FIRST, STEP, o.s, 2);
        LS_CHECK(n >= 0 && n <= 2 && o.guard == 0xA5A5A5A5);
    }
}
