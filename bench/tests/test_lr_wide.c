/* The LR2021's picture from its own FFT, through the real plan and the real
 * column code, on made-up air (shims/lr_air.h): carriers are lines, noise is
 * dark, looks join without a seam, and nothing of the receiver's own shows. */
#include "ls_test.h"
#include "../../components/lakeshark/board/lr_fine.h"
#include "../shims/lr_air.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct { const char *name; uint32_t lo, hi; } VIEW[] = {
    { "zoom 62k", 433888750, 433951250 }, { "live 125k", 433857500, 433982500 }, { "live 250k", 433795000, 434045000 },
    { "live 500k", 433670000, 434170000 }, { "live 1M", 433420000, 434420000 }, { "live 2M", 432920000, 434920000 },
    { "live 5M", 431420000, 436420000 }, { "433 ISM", 433050000, 434790000 }, { "mesh", 909500000, 911500000 },
    { "868", 863000000, 870000000 }, { "US915", 902000000, 928000000 }, { "2.4G", 2400000000u, 2483500000u },
    { "150-960", 150000000, 960000000 },
};
#define VIEWS (int)(sizeof(VIEW) / sizeof(VIEW[0]))
static const int COLS[] = { 500, 568, 616 };        /* sideways, upright, half of 1232 */

static lr_wide_run_t run;
static float row_ms;
/* Row `rows` of a view, in dBm. */
static void rows(lra_t *a, uint32_t lo, uint32_t hi, int cols, int count, float *dbm)
{
    LS_CHECK(lr_wide_plan(&run.p, lo, hi, cols));
    lr_wide_start(&run);
    double t = 0, t0 = 0;
    const double look = 0.0022 + 256.0 / run.p.rate;
    for (int done = 0; done < count; ) {
        if (!run.at) t0 = t;
        uint8_t b[256];
        lra_look(a, t, lr_wide_look_hz(&run.p, lr_wide_look(&run)), run.p.rate, run.p.code, b);
        t += look;
        if (lr_wide_feed(&run, b, t - t0 >= 0.085)) { done++; row_ms = (float)((t - t0) * 1000); lr_wide_dbm(&run, -178.5f, dbm); }
    }
}
static float mid_of(const float *v, int n)
{ static float t[640]; memcpy(t, v, sizeof(float) * (size_t)n); for (int i = 1; i < n; i++) for (int j = i; j && t[j - 1] > t[j]; j--) { float x = t[j]; t[j] = t[j - 1]; t[j - 1] = x; } return t[n / 2]; }

LS_CASE(a_plan_is_true_points_inside_the_filter)
{
    lr_wide_plan_t p;
    for (int v = 0; v < VIEWS; v++) for (unsigned c = 0; c < 3; c++) {
        LS_CHECK(lr_wide_plan(&p, VIEW[v].lo, VIEW[v].hi, COLS[c]));
        LS_CHECK(p.cols == COLS[c] && lr_wide_points(&p) >= 256 && p.looks >= 3 && p.rate <= LR_WIDE_RATE_MAX);
        const double over = p.rate / lra_filter_hz(p.code);
        LS_CHECK(over >= 0.999 && over <= 1.201);
        /* Every point is one look's, near its middle, and where the grid says. */
        LS_EQ_INT(lr_wide_first(&p, 0), 0); LS_EQ_INT(lr_wide_first(&p, p.looks), lr_wide_points(&p));
        const double bin = (double)(p.hi - p.lo) / lr_wide_points(&p);
        LS_CHECK(fabs(bin - p.rate / 256.0) < 0.01 + bin * 1e-3);
        for (int k = 0; k < p.looks; k++) {
            const int a = lr_wide_first(&p, k), b = lr_wide_first(&p, k + 1), m = lr_wide_mid(&p, k);
            LS_CHECK(b - a <= LR_WIDE_USED + 1 && m - a <= 96 && b - m <= 96);
            LS_CHECK(fabs(lr_wide_look_hz(&p, k) - (p.lo + (m + 0.5) * bin)) < 1.5);
        }
    }
    LS_CHECK(!lr_wide_plan(&p, 5, 5, 500) && !lr_wide_plan(&p, 0, 1000, 500) && !lr_wide_plan(&p, 0, 1000000, 641));
}

LS_CASE(a_carrier_is_a_line_at_its_frequency_on_every_span)
{
    static float d[640];
    for (int v = 0; v < VIEWS; v++) for (unsigned c = 0; c < (v < VIEWS - 2 ? 3 : 1); c++) {
        const uint32_t lo = VIEW[v].lo, hi = VIEW[v].hi;
        const int n = COLS[c];
        lr_wide_plan_t p; lr_wide_plan(&p, lo, hi, n);
        const double col = (double)(hi - lo) / n, bin = p.rate / 256.0;
        /* 25 dB over a point's noise, on a point, between two, and at a look's edge. */
        const double at[3] = { lo + 100.5 * col, lo + 200.98 * col, lo + (lr_wide_first(&p, 1) + 0.02) * bin };
        for (int i = 0; i < 3; i++) {
            const lra_tx_t tx = { at[i], (float)(-167 + 10 * log10(bin) + 25), LRA_CW, 0, 0, 0, 0 };
            lra_t a = { .tx = &tx, .n = 1, .own_marks = true, .seed = (uint32_t)(v * 9 + i + 1) };
            rows(&a, lo, hi, n, 3, d);
            int best = 0, wide = 0;
            for (int k = 0; k < n; k++) if (d[k] > d[best]) best = k;
            for (int k = 0; k < n; k++) if (d[k] > d[best] - 10) wide++;
            LS_CHECK(abs(best - (int)((at[i] - lo) / col)) <= 1);
            LS_CHECK(wide <= 3);
            LS_CHECK(fabsf(d[best] - tx.dbm) < 4.5f);
            if (wide > 3 || abs(best - (int)((at[i] - lo) / col)) > 1 || fabsf(d[best] - tx.dbm) >= 4.5f)
                printf("%s %d cols place %d: col %d for %.2f, %d wide, %.1f dBm for %.1f\n", VIEW[v].name, n, i, best, (at[i] - lo) / col, wide, d[best], tx.dbm);
            if (c == 0 && i == 0) printf("%-9s %5d points %6.0f Hz each, %4.0f ms a row, carrier %d px\n", VIEW[v].name, lr_wide_points(&p), bin, row_ms, wide);
        }
    }
}

LS_CASE(two_carriers_three_points_apart_are_two_lines)
{
    static float d[640];
    for (int v = 0; v < VIEWS; v++) {
        const uint32_t lo = VIEW[v].lo, hi = VIEW[v].hi;
        lr_wide_plan_t p; lr_wide_plan(&p, lo, hi, 500);
        const double col = (double)(hi - lo) / 500, bin = p.rate / 256.0;
        for (int part = 0; part < 3; part++) {
            const double f = lo + (300 + part * 0.33) * col;
            const lra_tx_t tx[2] = { { f, (float)(-167 + 10 * log10(bin) + 25), LRA_CW, 0, 0, 0, 0 }, { f + 3 * col, (float)(-167 + 10 * log10(bin) + 25), LRA_CW, 0, 0, 0, 0 } };
            lra_t a = { .tx = tx, .n = 2, .own_marks = true, .seed = 77 };
            rows(&a, lo, hi, 500, 3, d);
            const int a0 = (int)((f - lo) / col), b0 = a0 + 3;
            const float one = fmaxf(d[a0], fmaxf(d[a0 - 1], d[a0 + 1])), two = fmaxf(d[b0], fmaxf(d[b0 - 1], d[b0 + 1]));
            const float dip = fminf(d[a0 + 1], d[a0 + 2]);
            LS_CHECK(dip < fminf(one, two) - 4);
            if (dip >= fminf(one, two) - 4) printf("%s part %d: %.1f %.1f %.1f\n", VIEW[v].name, part, one, dip, two);
        }
    }
}

LS_CASE(a_quiet_band_is_flat_with_no_seams_and_nothing_of_the_receiver)
{
    static float d[640], sum[640];
    for (int v = 0; v < VIEWS; v++) {
        const uint32_t lo = VIEW[v].lo, hi = VIEW[v].hi;
        lra_t a = { .own_marks = true, .seed = (uint32_t)v + 5 };
        const int n = 500, R = VIEW[v].hi - VIEW[v].lo > 88000000u ? 10 : 60;
        LS_CHECK(lr_wide_plan(&run.p, lo, hi, n)); lr_wide_start(&run);
        memset(sum, 0, sizeof(sum));
        double t = 0, t0 = 0, sq = 0;
        for (int done = 0; done < R; ) {
            if (!run.at) t0 = t;
            uint8_t b[256];
            lra_look(&a, t, lr_wide_look_hz(&run.p, lr_wide_look(&run)), run.p.rate, run.p.code, b);
            t += 0.0022 + 256.0 / run.p.rate;
            if (!lr_wide_feed(&run, b, t - t0 >= 0.085)) continue;
            lr_wide_dbm(&run, -178.5f, d);
            if (done++ < R / 5) continue;
            const float m = mid_of(d, n);
            for (int i = 0; i < n; i++) { sum[i] += (d[i] - m) / (float)(R - R / 5); sq += (d[i] - m) * (d[i] - m) / (n * (double)(R - R / 5)); }
        }
        float worst = 0, bright = 0, seam = 0;
        for (int i = 0; i < n; i++) { if (fabsf(sum[i]) > worst) worst = fabsf(sum[i]); if (sum[i] > bright) bright = sum[i]; }
        for (int k = 1; k < run.p.looks; k++) {
            const int c = lr_wide_first(&run.p, k) / run.p.per;
            float l = 0, r = 0;
            for (int i = 0; i < 6; i++) if (c - 1 - i >= 0 && c + i < n) { l += sum[c - 1 - i] / 6; r += sum[c + i] / 6; }
            if (fabsf(l - r) > seam) seam = fabsf(l - r);
        }
        printf("%-9s noise +-%.1f dB, steadiest wrong %.2f dB, seam %.2f dB\n", VIEW[v].name, sqrt(sq), worst, seam);
        LS_CHECK(bright < 2 && worst < 3.5f && seam < 1);     /* dark ones do not show */
    }
}

/* A view that hears the whole band several times for a row has its columns at
   the row's end; until then there is nothing of it to show. */
LS_CASE(a_row_being_heard_shows_only_columns_that_hold_something)
{
    static uint8_t b[256];
    memset(b, 100, sizeof(b));
    int whole = 0, parts = 0;
    const uint32_t band[][2] = { { 902000000, 928000000 }, { 433050000, 434790000 }, { 863000000, 870000000 }, { 150000000, 960000000 } };
    for (unsigned v = 0; v < sizeof(band) / sizeof(band[0]); v++) {
        LS_CHECK(lr_wide_plan(&run.p, band[v][0], band[v][1], 500)); lr_wide_start(&run);
        lr_wide_whole(&run.p) ? whole++ : parts++;
        for (int look = 0; look < 3 * run.p.looks && !lr_wide_feed(&run, b, look >= 2 * run.p.looks); look++) {
            const int n = lr_wide_ready(&run);
            LS_CHECK(n >= 0 && n <= 500);
            for (int c = 0; c < n; c++) LS_CHECK(run.col[c] > 0);
        }
    }
    LS_CHECK(whole > 0 && parts > 0);
}

LS_CASE(the_receivers_own_lines_are_gone_after_the_first_row)
{
    static float d[640];
    lra_t a = { .own_marks = true, .seed = 3 };
    rows(&a, 433050000, 434790000, 500, 1, d);
    const float m = mid_of(d, 500);
    for (int k = 0; k < run.p.looks; k++) LS_CHECK(d[lr_wide_mid(&run.p, k)] < m + 6);
}

LS_CASE(the_floor_is_levelled_and_a_wide_signal_stays)
{
    static float d[500];
    lr_wide_floor_t f = { 0 };
    uint32_t s = 9;
    for (int r = 0; r < 200; r++) {
        for (int i = 0; i < 500; i++) d[i] = -120 + 4.0f * i / 500 + (float)lra_gauss(&s) * 1.5f + (i >= 200 && i < 330 ? 15 : 0);
        lr_wide_level(&f, d, 500);
    }
    float a = 0, b = 0, sig = 0;
    for (int i = 0; i < 60; i++) { a += d[i] / 60; b += d[440 + i] / 60; sig += d[230 + i] / 60; }
    LS_CHECK(fabsf(a - b) < 1.5f);
    LS_CHECK(sig > a + 9);
}

/* 55 dB over the noise, everywhere in the row: nothing else comes up with it. */
LS_CASE(a_strong_carrier_has_no_double_one_rate_away)
{
    static float d[640];
    const int cols[] = { 410, 450, 460, 500, 560, 580, 640 };
    float worst = -999; char what[80] = "";
    for (int v = 0; v < VIEWS; v++) for (unsigned c = 0; c < sizeof(cols) / sizeof(*cols); c++) {
        if (v == VIEWS - 1 && c) continue;
        lr_wide_plan_t p; lr_wide_plan(&p, VIEW[v].lo, VIEW[v].hi, cols[c]);
        const double col = (double)(p.hi - p.lo) / p.cols, bin = p.rate / 256.0;
        for (int go = 0; go < (v < 10 ? 10 : 4); go++) {
            /* The last three sit where the looks are tuned. */
            const double part = v < 10 && go > 6 ? (lr_wide_mid(&p, go - 7) + 0.5) / lr_wide_points(&p) : 0.03 + go * (v < 10 ? 0.137 : 0.31);
            const lra_tx_t tx = { p.lo + part * (p.hi - p.lo), (float)(-167 + 10 * log10(bin) + 55), LRA_CW, 0, 0, 0, 0 };
            if (tx.dbm > -76) continue;                       /* the converter's own limit */
            lra_t a = { .tx = &tx, .n = 1, .own_marks = true, .seed = (uint32_t)(v * 31 + c + 1) };
            rows(&a, p.lo, p.hi, p.cols, 3, d);
            const int at = (int)((tx.hz - p.lo) / col);
            const float mid = mid_of(d, p.cols);
            LS_CHECK(d[at] > mid + 40 || d[at > 0 ? at - 1 : 0] > mid + 40 || d[at < p.cols - 1 ? at + 1 : at] > mid + 40);
            for (int i = 0; i < p.cols; i++) {
                if (abs(i - at) < 5) continue;
                if (d[i] - mid > worst) { worst = d[i] - mid; snprintf(what, sizeof(what), "%s, %d columns, %d for %d", VIEW[v].name, p.cols, i, at); }
            }
        }
    }
    printf("beside a carrier 55 dB up: at most %.1f dB over the noise (%s)\n", worst, what);
    LS_CHECK_MSG(worst < 16, "%.1f dB over the noise: %s", worst, what);
}

/* The live views of up to 1 MHz: one capture heard whole, transformed here. */
static lr_fine_run_t fine;
static void fine_rows(lra_t *a, int count, float *d)
{
    static int8_t iq[2 * LR_FINE_SAMPLES];
    lr_fine_start(&fine);
    double t = 0;
    unsigned shot = 0;
    for (int r = 0; r < count; r++) {
        lr_fine_row(&fine);
        for (int k = 0; k < 6; k++, shot++) {
            lra_shot(a, t, lr_fine_hz(&fine, shot), fine.p.rate, fine.p.code, iq, LR_FINE_SAMPLES);
            lr_fine_add(&fine, shot, iq);
            t += 0.0065 + LR_FINE_SAMPLES / (double)fine.p.rate;
        }
        lr_fine_dbm(&fine, -119.7f + 10 * log10f(fine.p.rate / 3330000.0f), d);
    }
}
LS_CASE(a_narrow_view_is_one_ground_with_a_carrier_of_any_strength_in_it)
{
    static float d[640];
    for (int v = 0; v < VIEWS; v++) {
        const uint32_t lo = VIEW[v].lo, hi = VIEW[v].hi;
        if (hi - lo > 1100000) continue;
        for (unsigned c = 0; c < 3; c++) {
            const int n = COLS[c];
            LS_CHECK_MSG(lr_fine_plan(&fine, lo, hi, n), "%s %d", VIEW[v].name, n);
            const double w = lra_filter_hz(fine.p.code), col = (double)(hi - lo) / n;
            LS_CHECK(w <= fine.p.rate && w >= 1.2 * (hi - lo));
            const float want = (float)(-166 + 10 * log10(col * 1.5));
            for (int over = 0; over <= 60; over += 15) {
                const double f = lo + (n / 4 + 0.5 + 0.3) * col;
                const lra_tx_t tx = { f, over ? want + (float)over : -200, LRA_CW, 0, 0, 0, 0 };
                lra_t a = { .tx = &tx, .n = 1, .own_marks = true, .seed = 5 + (uint32_t)over };
                fine_rows(&a, 2, d);
                float q[5], lift = 0; int top = 0, wide = 0;
                for (int i = 0; i < n; i++) if (d[i] > d[top]) top = i;
                for (int i = 0; i < 5; i++) q[i] = mid_of(d + i * n / 5, n / 5);
                for (int i = 0; i < n; i++) { if (d[i] > d[top] - 10) wide++; if (abs(i - top) > 6 && d[i] - want > lift) lift = d[i] - want; }
                for (int i = 0; i < 5; i++) LS_CHECK_MSG(fabsf(q[i] - want) < 2, "%s %d cols, +%d: ground %d is %.1f, not %.1f", VIEW[v].name, n, over, i, q[i], want);
                LS_CHECK_MSG(lift < 7, "%s +%d: %.1f over the noise", VIEW[v].name, over, lift);
                if (over) LS_CHECK_MSG(top == n / 4 && wide <= 3 && fabsf(d[top] - want - (float)over) < (over < 60 ? 3 : 5), "%s +%d: column %d of %d, %d wide, %.1f", VIEW[v].name, over, top, n / 4, wide, d[top] - want);
            }
            if (!c) printf("%-9s one capture: %u S/s, %d points, filter %.0f k, %.0f Hz a column\n", VIEW[v].name, (unsigned)fine.p.rate, fine.n, w / 1e3, col);
        }
    }
    LS_CHECK(!lr_fine_plan(&fine, 1000000, 6000000, 500));
}
/* As wide as the look it is in, a chirp stands over the ground beside it. */
LS_CASE(a_wide_chirp_in_a_narrow_view_keeps_its_strength)
{
    static float d[640];
    const lra_tx_t tx = { 910525000, -110, LRA_LORA, 125000, 0, 0, 0 };
    lra_t a = { .tx = &tx, .n = 1, .own_marks = true, .seed = 8 };
    LS_CHECK(lr_fine_plan(&fine, 910400000, 910650000, 500));
    fine_rows(&a, 2, d);
    const float in = mid_of(d + 150, 200), out = mid_of(d, 80);
    printf("LoRa 125k at -110 dBm in 250k: %.1f dB over the ground\n", in - out);
    LS_CHECK(in - out > 3.5f && fabsf(out + 139) < 2.5f);
}

/* What a strong carrier does to the look it is in: its noise 9 dB down. */
LS_CASE(a_look_whose_noise_was_pulled_down_is_no_stripe)
{
    static float d[640];
    uint32_t seed = 4;
    const uint32_t band[][2] = { { 909250000, 911250000 }, { 902000000, 928000000 } };
    for (int v = 0; v < 2; v++) {
        LS_CHECK(lr_wide_plan(&run.p, band[v][0], band[v][1], 500)); lr_wide_start(&run);
        const int loud = run.p.looks / 3;
        for (int row = 0, look = 0; row < 12; look++) {
            uint8_t b[256];
            const int k = lr_wide_look(&run);
            for (int i = 0; i < 256; i++) b[i] = (uint8_t)(128 + 4 * lra_gauss(&seed) - (k == loud ? 18 : 0));
            if (lr_wide_feed(&run, b, look >= 6 * run.p.looks * (row + 1) - 1)) { row++; lr_wide_dbm(&run, -178.5f, d); }
        }
        const int a = lr_wide_first(&run.p, loud) / run.p.per, e = lr_wide_first(&run.p, loud + 1) / run.p.per;
        const float in = mid_of(d + a + 2, e - a - 4), all = mid_of(d, 500);
        LS_CHECK_MSG(fabsf(in - all) < 1, "%d looks: %.1f in the loud one, %.1f all", run.p.looks, in, all);
    }
}
