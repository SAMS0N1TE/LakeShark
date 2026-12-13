/* The shared bearing map (ls_bearing.c): bins and the wrap at north, the
   peak, the confidence, stale decay, the heading gate, HOTTER / COLDER, the
   hold, the motion state and the two gestures. Fed with heading and level
   sequences as a finder records them, and with the LR board's recorded
   compass trace (tests/data/compass_trace_lr.txt) for a board that does not
   turn. */
#include "ls_test.h"
#include "ls_bearing.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static ls_brg_map_t m;
static const ls_brg_head_t OK = { LS_BRG_HEAD_OK, 0, 8, "" };

static double diff(double a, double b) { return fabs(fmod(a - b + 540, 360) - 180); }

/* A deterministic fade: a few dB of scatter like a hand-held receiver's. */
static uint32_t seed = 12345;
static float fade(float db)
{
    seed = seed * 1664525u + 1013904223u;
    return ((float)(seed >> 8) / 16777216.0f - 0.5f) * 2.0f * db;
}

static float lobe(float off) { return -60.0f - 12.0f * (1.0f - cosf(off * 0.0174533f)) / 2.0f; }
static float flat(float off) { (void)off; return -80.0f; }
/* A flat-held whip: two lobes back to back. */
static float eight(float off) { return -60.0f - 10.0f * fabsf(sinf(off * 0.0174533f)); }

/* A turn recorded the way a finder records one: a level every 120 ms at the
   heading of the moment, turning at `dps`, with scatter. */
static int64_t turn(int64_t t, float from, float degrees, float dps, float (*pattern)(float), float truth,
                    float scatter, const ls_brg_head_t *head)
{
    ls_brg_head_t h = head ? *head : OK;
    seed = 12345u + (uint32_t)(truth * 7 + from * 3 + scatter * 11);
    for (float done = 0; done < degrees; done += dps * 0.12f, t += 120000) {
        h.deg = fmodf(from + done + 360.0f, 360.0f);
        ls_brg_add(&m, &h, LS_BRG_TURNING, true, pattern((float)diff(h.deg, truth)) + fade(scatter), t);
    }
    return t;
}

LS_CASE(bins_wrap_at_north)
{
    ls_brg_clear(&m);
    ls_brg_head_t h = OK;
    h.deg = 359.0f; LS_CHECK(ls_brg_add(&m, &h, LS_BRG_STILL, true, -50, 1000));
    h.deg = 1.0f;   LS_CHECK(ls_brg_add(&m, &h, LS_BRG_STILL, true, -52, 2000));
    h.deg = 357.6f; LS_CHECK(ls_brg_add(&m, &h, LS_BRG_STILL, true, -51, 3000));
    LS_EQ_INT(m.sw.count[0], 3);
    float b[LS_DF_BINS];
    ls_brg_bins(&m, b);
    LS_NEAR(b[0], -51, 0.01);
    for (int i = 1; i < LS_DF_BINS; i++) LS_CHECK(isnan(b[i]));
    /* A lobe across north is found across north. */
    for (float truth = 356; truth < 366; truth += 3) {
        ls_brg_clear(&m);
        turn(0, 0, 360, 30, lobe, fmodf(truth, 360), 0, NULL);
        ls_brg_fix_t f;
        ls_brg_fix(&m, LS_BRG_PEAK, 13000000, 0, &f);
        LS_CHECK(f.valid);
        LS_CHECK_MSG(diff(f.bearing, truth) < 4, "truth %.0f got %.1f", truth, f.bearing);
    }
    LS_CHECK(!strcmp(ls_brg_point(359), "N") && !strcmp(ls_brg_point(202), "SSW") && !strcmp(ls_brg_point(-90), "W"));
}

LS_CASE(a_turn_finds_the_peak_with_high_confidence)
{
    for (float truth = 15; truth < 360; truth += 47) {
        ls_brg_clear(&m);
        const int64_t t = turn(0, 40, 380, 25, lobe, truth, 1.5f, NULL);
        ls_brg_fix_t f;
        ls_brg_fix(&m, LS_BRG_PEAK, t, 0, &f);
        LS_CHECK(f.valid && !f.ambiguous);
        LS_CHECK_MSG(diff(f.bearing, truth) < 8, "truth %.0f got %.1f", truth, f.bearing);
        LS_CHECK_MSG(f.confidence >= 55, "confidence %d", f.confidence);
        LS_EQ_INT(f.coverage, 360);
    }
}

LS_CASE(confidence_follows_what_the_turn_shows)
{
    ls_brg_fix_t full, half, noisy, nothing, two;
    ls_brg_clear(&m); turn(0, 0, 360, 25, lobe, 90, 0.5f, NULL); ls_brg_fix(&m, LS_BRG_PEAK, 15000000, 0, &full);
    ls_brg_clear(&m); turn(0, 0, 200, 25, lobe, 90, 0.5f, NULL); ls_brg_fix(&m, LS_BRG_PEAK, 9000000, 0, &half);
    ls_brg_clear(&m); turn(0, 0, 360, 25, lobe, 90, 5.0f, NULL); ls_brg_fix(&m, LS_BRG_PEAK, 15000000, 0, &noisy);
    ls_brg_clear(&m); turn(0, 0, 360, 25, flat, 90, 0.5f, NULL); ls_brg_fix(&m, LS_BRG_PEAK, 15000000, 0, &nothing);
    ls_brg_clear(&m); turn(0, 0, 360, 25, eight, 90, 0.5f, NULL); ls_brg_fix(&m, LS_BRG_PEAK, 15000000, 0, &two);
    LS_CHECK(full.valid && half.valid && noisy.valid);
    LS_CHECK_MSG(full.confidence > half.confidence, "full %d half %d", full.confidence, half.confidence);
    LS_CHECK_MSG(full.confidence > noisy.confidence || diff(noisy.bearing, 90) < 10, "noisy %d brg %.1f spread %.1f full %d", noisy.confidence, noisy.bearing, noisy.spread, full.confidence);
    LS_CHECK(!nothing.valid);
    LS_EQ_INT(nothing.confidence, 0);
    LS_CHECK(two.valid && two.ambiguous);
    LS_CHECK(isfinite(two.alt) && diff(two.alt, two.bearing) > 120);
    LS_CHECK_MSG(two.confidence < full.confidence, "two lobes %d full %d", two.confidence, full.confidence);
    /* A half turn cannot say anything a quarter turn would have to guess. */
    ls_brg_fix_t quarter;
    ls_brg_clear(&m); turn(0, 0, 90, 25, lobe, 45, 0.5f, NULL); ls_brg_fix(&m, LS_BRG_PEAK, 4000000, 0, &quarter);
    LS_CHECK(!quarter.valid && quarter.coverage <= 100);
}

LS_CASE(old_directions_decay_and_go)
{
    ls_brg_clear(&m);
    int64_t t = turn(0, 0, 360, 30, lobe, 180, 0.0f, NULL);
    ls_brg_fix_t f;
    ls_brg_fix(&m, LS_BRG_PEAK, t, 0, &f);
    LS_CHECK(f.valid && f.fresh > 0.95f);
    const float top = m.sw.top;
    /* The peak bin heard its best just now and less since: the held level
       lets go after its hold, down to the latest. */
    const int pb = 36;                              /* 180 degrees */
    ls_brg_head_t h = OK; h.deg = 180;
    ls_brg_add(&m, &h, LS_BRG_STILL, true, top, t + 1000);
    ls_brg_add(&m, &h, LS_BRG_STILL, true, top - 10, t + 2000);
    ls_brg_fix(&m, LS_BRG_PEAK, t + 1000000, 0, &f);
    LS_NEAR(m.sw.level[pb], top, 0.01);            /* inside the 4 s hold */
    for (int64_t k = 2; k <= 16; k++) ls_brg_fix(&m, LS_BRG_PEAK, t + k * 1000000, 0, &f);
    LS_CHECK_MSG(m.sw.level[pb] < top - 5, "decayed to %.1f from %.1f", m.sw.level[pb], top);
    LS_CHECK(m.sw.level[pb] >= top - 10 - 0.01);   /* never under what it last heard */
    /* After the map's age with nothing new, the circle is empty again. */
    ls_brg_fix(&m, LS_BRG_PEAK, t + LS_BRG_AGE_US + 2000000, 0, &f);
    LS_CHECK(!f.valid);
    LS_EQ_INT(f.coverage, 0);
    LS_NEAR(f.fresh, 0, 0.001);
    /* A shorter age forgets sooner. */
    ls_brg_clear(&m);
    t = turn(0, 0, 360, 30, lobe, 180, 0.0f, NULL);
    ls_brg_fix(&m, LS_BRG_PEAK, t + 11000000, 10000000, &f);
    LS_CHECK(f.coverage < 360);
}

LS_CASE(an_untrusted_heading_keeps_levels_out)
{
    static const uint8_t BAD[] = { LS_BRG_HEAD_NONE, LS_BRG_HEAD_NOCAL, LS_BRG_HEAD_BENT };
    for (unsigned i = 0; i < sizeof(BAD); i++) {
        ls_brg_clear(&m);
        ls_brg_head_t h = { BAD[i], 90, 45, "x" };
        turn(0, 0, 360, 30, lobe, 90, 0, &h);
        LS_EQ_INT(m.filed, 0);
        LS_CHECK(m.kept_out > 50 && m.why_out == 1);
        ls_brg_fix_t f;
        ls_brg_fix(&m, LS_BRG_PEAK, 13000000, 0, &f);
        LS_CHECK(!f.valid && isfinite(f.level));   /* the level still shows */
    }
    LS_CHECK(!ls_brg_add(&m, NULL, LS_BRG_STILL, true, -40, 1));
    /* Rough files, at a discount. */
    ls_brg_fix_t ok, rough;
    ls_brg_clear(&m); turn(0, 0, 360, 25, lobe, 90, 0.5f, NULL); ls_brg_fix(&m, LS_BRG_PEAK, 15000000, 0, &ok);
    const ls_brg_head_t r = { LS_BRG_HEAD_ROUGH, 0, 20, "ON USB" };
    ls_brg_clear(&m); turn(0, 0, 360, 25, lobe, 90, 0.5f, &r); ls_brg_fix(&m, LS_BRG_PEAK, 15000000, 0, &rough);
    LS_CHECK(rough.valid);
    LS_CHECK_MSG(rough.confidence < ok.confidence, "rough %d ok %d", rough.confidence, ok.confidence);
    /* Walking: hotter or colder, not a direction. */
    ls_brg_clear(&m);
    ls_brg_head_t h = OK;
    for (int i = 0; i < 100; i++) { h.deg = (float)(i * 3); ls_brg_add(&m, &h, LS_BRG_WALKING, true, -80 + i * 0.3f, i * 200000LL); }
    LS_EQ_INT(m.filed, 0);
    LS_EQ_INT(m.why_out, 2);
    ls_brg_fix_t f;
    ls_brg_fix(&m, LS_BRG_PEAK, 20000000, 0, &f);
    LS_EQ_INT(f.trend, 1);
    /* Unweighted, the same walk is filed. */
    ls_brg_clear(&m);
    for (int i = 0; i < 10; i++) { h.deg = (float)(i * 3); ls_brg_add(&m, &h, LS_BRG_WALKING, false, -80, i * 200000LL); }
    LS_EQ_INT(m.filed, 10);
}

LS_CASE(hotter_and_colder_follow_the_level)
{
    ls_brg_clear(&m);
    ls_brg_head_t h = OK;
    ls_brg_fix_t f;
    for (int i = 0; i < 60; i++) ls_brg_add(&m, &h, LS_BRG_WALKING, true, -70 + fade(1), i * 250000LL);
    ls_brg_fix(&m, LS_BRG_PEAK, 15000000, 0, &f);
    LS_EQ_INT(f.trend, 0);
    for (int i = 60; i < 80; i++) ls_brg_add(&m, &h, LS_BRG_WALKING, true, -70 + (i - 60) * 0.8f, i * 250000LL);
    ls_brg_fix(&m, LS_BRG_PEAK, 20000000, 0, &f);
    LS_EQ_INT(f.trend, 1);
    LS_CHECK(f.heat > 2);
    for (int i = 80; i < 110; i++) ls_brg_add(&m, &h, LS_BRG_WALKING, true, -54 - (i - 80) * 1.0f, i * 250000LL);
    ls_brg_fix(&m, LS_BRG_PEAK, 27500000, 0, &f);
    LS_EQ_INT(f.trend, -1);
    /* Nothing heard for 5 s: no claim either way. */
    ls_brg_fix(&m, LS_BRG_PEAK, 34000000, 0, &f);
    LS_EQ_INT(f.trend, 0);
}

LS_CASE(held_takes_nothing_and_ages_nothing)
{
    ls_brg_clear(&m);
    const int64_t t = turn(0, 0, 360, 30, lobe, 270, 0, NULL);
    ls_brg_hold(&m, true);
    ls_brg_head_t h = OK; h.deg = 10;
    LS_CHECK(!ls_brg_add(&m, &h, LS_BRG_STILL, true, -20, t + 1000));
    LS_EQ_INT(m.why_out, 3);
    ls_brg_fix_t f;
    ls_brg_fix(&m, LS_BRG_PEAK, t + 10 * LS_BRG_AGE_US, 0, &f);
    LS_CHECK(f.valid && diff(f.bearing, 270) < 5);
    LS_NEAR(f.fresh, 1, 0.001);
    /* Clearing keeps the hold. */
    ls_brg_clear(&m);
    LS_CHECK(m.frozen);
    ls_brg_hold(&m, false);
    LS_CHECK(ls_brg_add(&m, &h, LS_BRG_STILL, true, -20, t + 2000));
}

LS_CASE(the_heading_is_judged_before_it_is_used)
{
    struct { ls_brg_head_in_t in; uint8_t state; const char *why; } T[] = {
        { { .imu = false }, LS_BRG_HEAD_NONE, "NO COMPASS" },
        { { .imu = true, .valid = false, .deg = NAN }, LS_BRG_HEAD_NONE, "NO HEADING" },
        { { .imu = true, .valid = true, .deg = 10, .low_confidence = true, .calibrated = true, .sigma = NAN }, LS_BRG_HEAD_NONE, "TILTED" },
        { { .imu = true, .valid = true, .deg = 10, .sigma = NAN }, LS_BRG_HEAD_NOCAL, "CALIBRATE" },
        { { .imu = true, .valid = true, .deg = 10, .calibrated = true, .interference = true, .sigma = 5 }, LS_BRG_HEAD_BENT, "MAG BENT" },
        { { .imu = true, .valid = true, .deg = 10, .calibrated = true, .usb = true, .sigma = NAN }, LS_BRG_HEAD_ROUGH, "ON USB" },
        { { .imu = true, .valid = true, .deg = 10, .calibrated = true, .usb = true, .learnt = true, .sigma = 6 }, LS_BRG_HEAD_OK, "" },
        { { .imu = true, .valid = true, .deg = 10, .calibrated = true, .sigma = 31 }, LS_BRG_HEAD_ROUGH, "ROUGH" },
        { { .imu = true, .valid = true, .deg = -30, .calibrated = true, .sigma = NAN }, LS_BRG_HEAD_OK, "" },
    };
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        ls_brg_head_t h;
        ls_brg_head_judge(&T[i].in, &h);
        LS_CHECK_MSG(h.state == T[i].state && !strcmp(h.why, T[i].why), "row %u: state %d why %s", i, h.state, h.why);
        LS_CHECK(LS_BRG_HEAD_USABLE(h.state) == (h.state == LS_BRG_HEAD_OK || h.state == LS_BRG_HEAD_ROUGH));
    }
    ls_brg_head_t h;
    ls_brg_head_judge(&T[8].in, &h);
    LS_NEAR(h.deg, 330, 0.01);
    LS_NEAR(h.sigma, 8, 0.01);
    LS_CHECK(LS_BRG_HEAD_USABLE(LS_BRG_HEAD_SIM));
}

/* The LR board's recorded trace: stationary, then picked up. */
static int load_trace(float a[][3], float hd[], int max)
{
    FILE *fp = fopen(COMPASS_TRACE, "r");
    LS_CHECK(fp);
    if (!fp) return 0;
    char line[256];
    int n = 0;
    while (n < max && fgets(line, sizeof(line), fp)) {
        int ms; char fr; float v[13];
        if (sscanf(line, "T %d %c %f %f %f %f %f %f %f %f %f %f %f %f", &ms, &fr, &v[0], &v[1], &v[2], &v[3], &v[4],
                   &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11]) != 14) continue;
        /* ls_imu has x and z reversed against the screen (ls_compass_gravity) */
        a[n][0] = -v[0]; a[n][1] = v[1]; a[n][2] = -v[2];
        hd[n] = v[11];
        n++;
    }
    fclose(fp);
    return n;
}

LS_CASE(a_still_board_does_nothing)
{
    float a[128][3], hd[128];
    const int n = load_trace(a, hd, 128);
    LS_CHECK(n > 50);
    ls_brg_motion_t mo;
    ls_brg_motion_reset(&mo);
    int still = 0;
    for (int i = 0; i < n - 4; i++) {
        /* the turn rate as ls_bearing_live takes it: the heading's change over a second */
        const float yaw = i >= 14 ? (float)(fmod(hd[i] - hd[i - 14] + 540, 360) - 180) / 0.98f : NAN;
        ls_brg_motion_step(&mo, a[i], yaw, 0.07f);
        still += mo.state == LS_BRG_STILL;
    }
    LS_CHECK_MSG(still > (n - 4) * 8 / 10, "still %d of %d", still, n - 4);
    LS_EQ_INT(mo.flips, 0);
    LS_EQ_INT(mo.shakes, 0);
    /* Its headings and a transmitter: a board that never turns gives no answer. */
    ls_brg_clear(&m);
    ls_brg_head_t h = OK;
    for (int i = 0; i < n; i++) { h.deg = hd[i]; ls_brg_add(&m, &h, LS_BRG_STILL, true, lobe((float)diff(hd[i], 100)) + fade(2), i * 70000LL); }
    ls_brg_fix_t f;
    ls_brg_fix(&m, LS_BRG_PEAK, n * 70000LL, 0, &f);
    LS_CHECK(!f.valid);
    LS_EQ_INT(f.confidence, 0);
    LS_CHECK(f.coverage < 60);
}

static void feed(ls_brg_motion_t *mo, float ax, float ay, float az, float secs, float dt)
{
    for (float t = 0; t < secs; t += dt) { const float a[3] = { ax, ay, az }; ls_brg_motion_step(mo, a, 0, dt); }
}

LS_CASE(walking_turning_and_still)
{
    ls_brg_motion_t mo;
    ls_brg_motion_reset(&mo);
    feed(&mo, 0, 0.3f, 0.95f, 2, 0.025f);
    LS_EQ_INT(mo.state, LS_BRG_STILL);
    /* Steps at 1.8 Hz: the board bobs 0.15 g, heel strikes to about 1.4 g. */
    float t = 0;
    for (int i = 0; i < 80; i++, t += 0.025f) {
        const float b = 0.15f * sinf(2 * 3.14159f * 1.8f * t) + (fmodf(t, 0.555f) < 0.03f ? 0.25f : 0);
        const float a[3] = { 0.02f, 0.3f, 0.95f + b };
        ls_brg_motion_step(&mo, a, 0, 0.025f);
    }
    LS_EQ_INT(mo.state, LS_BRG_WALKING);
    LS_EQ_INT(mo.shakes, 0);
    feed(&mo, 0, 0.3f, 0.95f, 2.5f, 0.025f);
    LS_EQ_INT(mo.state, LS_BRG_STILL);
    /* Turning on the spot: the heading moves, the hand barely does. */
    for (int i = 0; i < 60; i++) { const float a[3] = { 0, 0.3f, 0.95f }; ls_brg_motion_step(&mo, a, 25, 0.05f); }
    LS_EQ_INT(mo.state, LS_BRG_TURNING);
    LS_CHECK(!strcmp(ls_brg_motion_name(mo.state), "TURNING"));
}

LS_CASE(face_down_is_one_flip)
{
    ls_brg_motion_t mo;
    ls_brg_motion_reset(&mo);
    feed(&mo, 0, 0, 1, 1, 0.025f);
    feed(&mo, 0, 0, -1, 0.5f, 0.025f);
    LS_EQ_INT(mo.flips, 0);                         /* not yet: 0.7 s */
    feed(&mo, 0, 0, -1, 3, 0.025f);
    LS_EQ_INT(mo.flips, 1);                         /* lying there is still one */
    feed(&mo, 0, 0, 1, 0.5f, 0.025f);
    feed(&mo, 0, 0, -1, 1, 0.025f);
    LS_EQ_INT(mo.flips, 2);
    /* A board that starts face down is not a flip until it has been up. */
    ls_brg_motion_reset(&mo);
    feed(&mo, 0, 0, -1, 2, 0.025f);
    LS_EQ_INT(mo.flips, 0);
}

LS_CASE(a_firm_shake_is_one_shake)
{
    ls_brg_motion_t mo;
    ls_brg_motion_reset(&mo);
    feed(&mo, 0, 0, 1, 1, 0.025f);
    /* 5 Hz, 1.5 g each way on y, for one second, as the board reads it */
    float t = 0;
    for (int i = 0; i < 40; i++, t += 0.025f) {
        const float y = fmaxf(-2, fminf(2, 1.5f * sinf(2 * 3.14159f * 5 * t)));
        const float a[3] = { 0, y, 1 };
        ls_brg_motion_step(&mo, a, 0, 0.025f);
    }
    LS_EQ_INT(mo.shakes, 1);
    feed(&mo, 0, 0, 1, 2, 0.025f);
    LS_EQ_INT(mo.shakes, 1);
    /* Two bumps are not a shake. */
    const float bump[3] = { 0, 1.9f, 1 }, rest[3] = { 0, 0, 1 };
    ls_brg_motion_step(&mo, bump, 0, 0.025f); ls_brg_motion_step(&mo, rest, 0, 0.025f);
    ls_brg_motion_step(&mo, bump, 0, 0.025f); ls_brg_motion_step(&mo, rest, 0, 0.025f);
    feed(&mo, 0, 0, 1, 2, 0.025f);
    LS_EQ_INT(mo.shakes, 1);
}

LS_CASE(a_confident_answer_is_a_right_one)
{
    /* Over many turns with fading from none to heavy, any answer the map
       calls 70% sure or better is within 15 degrees. */
    int sure = 0, wrong = 0;
    for (float scatter = 0; scatter <= 6.0f; scatter += 1.5f)
        for (float truth = 3; truth < 360; truth += 29) {
            ls_brg_clear(&m);
            const int64_t t = turn(0, truth * 0.7f, 360, 25, lobe, truth, scatter, NULL);
            ls_brg_fix_t f;
            ls_brg_fix(&m, LS_BRG_PEAK, t, 0, &f);
            if (!f.valid || f.confidence < 70) continue;
            sure++;
            if (diff(f.bearing, truth) >= 15) { wrong++; LS_CHECK_MSG(0, "scatter %.1f truth %.0f got %.1f at %d%%", scatter, truth, f.bearing, f.confidence); }
        }
    LS_CHECK_MSG(sure >= 20, "only %d confident answers", sure);
    LS_EQ_INT(wrong, 0);
}
