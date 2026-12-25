/* RF LAB > COMPARE on made-up I/Q: an antenna, a filter and an amplifier are told
 * apart, equal things are called equal, and what cannot be compared is not. */
#include "ls_test.h"
#include "rflab_cmp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAIRS 4096
static int16_t iq[PAIRS * 2];
static rflab_t lab;
static double gauss(void)
{
    const double u = (rand() + 1.0) / (RAND_MAX + 2.0), v = (rand() + 1.0) / (RAND_MAX + 2.0);
    return sqrt(-2 * log(u)) * cos(6.283185307 * v);
}
static const rflab_cfg_t CFG = { .rate_hz = 1024000, .center_hz = 162400000, .chan_bw_hz = 12500, .chan_offset_hz = 50000 };

/* Eleven seconds, four readings each: a carrier of `sig` dBFS that flutters by `wave` dB
   over `noise` dBFS of noise in the whole band. */
static cmp_run_t take(const char *name, double sig, double noise, double wave)
{
    static cmp_take_t t;
    cmp_run_t r;
    memset(&r, 0, sizeof(r));
    r.how = (cmp_how_t){ .hz = CFG.center_hz, .rate = CFG.rate_hz, .bw = CFG.chan_bw_hz, .off = CFG.chan_offset_hz, .gain = 280, .radio = "RTL-SDR" };
    snprintf(r.name, sizeof(r.name), "%s", name);
    if (!lab.ready) rflab_init(&lab);
    cmp_begin(&t, 10);
    const double sg = sqrt(pow(10, noise / 10) / 2);
    double drift = gauss() * wave;
    for (int k = 0; k < 44; k++) {
        drift = 0.6 * drift + 0.8 * gauss() * wave;
        const double a = pow(10, (sig + drift) / 20), turn = 6.283185307 * gauss();
        for (int i = 0; i < PAIRS; i++) {
            const double ph = 6.283185307 * 50000.0 * i / CFG.rate_hz + turn;
            iq[2 * i] = (int16_t)lrint(32767 * (a * cos(ph) + sg * gauss()));
            iq[2 * i + 1] = (int16_t)lrint(32767 * (a * sin(ph) + sg * gauss()));
        }
        rflab_result_t m;
        float spec[CMP_COLS];
        LS_CHECK(rflab_measure(&lab, &CFG, iq, PAIRS, &m));
        LS_CHECK(rflab_spectrum_db(&lab, spec, CMP_COLS));
        cmp_feed(&t, &m, CFG.chan_bw_hz, spec, (uint32_t)k * 250u, 0);
    }
    cmp_end(&t, &r);
    return r;
}
static cmp_two_t say(const cmp_run_t *a, const cmp_run_t *b)
{
    const cmp_two_t c = cmp_two(a, b);
    ls_note("%s to %s: SNR %+.1f +-%.1f, signal %+.1f, noise %+.1f: %s", a->name, b->name, c.snr.diff, c.snr.error, c.sig.diff, c.noise.diff, cmp_why(&c));
    return c;
}

LS_CASE(an_antenna_a_filter_and_an_amplifier_are_told_apart)
{
    srand(3);
    const cmp_run_t whip = take("WHIP", -40, -45, 0.5), beam = take("BEAM", -36, -45, 0.5), filter = take("FILTER", -41, -51, 0.5), amp = take("AMP", -30, -35, 0.5);
    LS_NEAR(whip.snr, -40 + 45 + 10 * log10(1024000 / 12500.0), 0.7);
    LS_NEAR(whip.sig, -40, 0.7);
    cmp_two_t c = say(&whip, &beam);
    LS_CHECK(c.snr.verdict == LAP_AB_MORE && fabsf(c.snr.diff - 4) < 0.8f && !strcmp(cmp_why(&c), "more signal, the noise stayed"));
    c = say(&beam, &whip);
    LS_CHECK(c.snr.verdict == LAP_AB_LESS && !strcmp(cmp_why(&c), "less signal, the noise stayed"));
    c = say(&whip, &filter);
    LS_CHECK(c.snr.verdict == LAP_AB_MORE && fabsf(c.snr.diff - 5) < 0.8f && !strcmp(cmp_why(&c), "less of both, of the noise most"));
    c = say(&whip, &amp);
    LS_CHECK(c.snr.verdict != LAP_AB_MORE && c.snr.verdict != LAP_AB_LESS && fabsf(c.sig.diff - 10) < 0.8f && fabsf(c.noise.diff - 10) < 0.3f);
    /* the spectrum of the run: the carrier stands in its column */
    const int at = (int)((50000.0 / 1024000 + 0.5) * CMP_COLS);
    LS_CHECK(beam.spec[at] - whip.spec[at] > 30 && beam.spec[at] - whip.spec[at] < 50);
}
LS_CASE(the_same_thing_twice_is_seldom_called_a_difference)
{
    srand(9);
    int wrong = 0;
    for (int i = 0; i < 25; i++) {
        const cmp_run_t a = take("A", -40, -45, 1), b = take("B", -40, -45, 1);
        const cmp_two_t c = cmp_two(&a, &b);
        wrong += c.snr.verdict == LAP_AB_MORE || c.snr.verdict == LAP_AB_LESS;
    }
    ls_note("%d of 25 equal pairs called different", wrong);
    LS_CHECK(wrong <= 3);
}
/* The same 3 dB of flutter in both cases: 1 dB apart is not seen, 9 dB apart is. */
LS_CASE(less_than_the_scatter_and_more)
{
    srand(6);
    int less = 0, more = 0;
    for (int i = 0; i < 8; i++) {
        const cmp_run_t a = take("A", -40, -45, 3), near = take("NEAR", -39, -45, 3), far = take("FAR", -31, -45, 3);
        const cmp_two_t n = cmp_two(&a, &near), f = cmp_two(&a, &far);
        if (!i) { say(&a, &near); say(&a, &far); }
        less += n.snr.verdict == LAP_AB_UNSURE || n.snr.verdict == LAP_AB_SAME;
        more += f.snr.verdict == LAP_AB_MORE;
    }
    ls_note("1 dB apart: %d of 8 not called a difference; 9 dB apart: %d of 8 found", less, more);
    LS_CHECK(less >= 7 && more == 8);
}
LS_CASE(drift_gain_and_other_settings)
{
    srand(4);
    cmp_run_t a = take("A", -40, -45, 0.3), b = take("B", -38, -45, 0.3);
    LS_CHECK(cmp_two(&a, &b).snr.verdict == LAP_AB_MORE);
    a.drift = 3;                                        /* A was 3 dB off when it was measured again */
    cmp_two_t c = cmp_two(&a, &b);
    LS_CHECK(c.snr.verdict == LAP_AB_UNSURE && !strcmp(cmp_why(&c), "it scatters more than the difference"));
    a.drift = 0;
    b.how.gain = CMP_AUTO;                              /* the SNR still counts, the levels do not */
    c = cmp_two(&a, &b);
    LS_CHECK(!c.levels && c.snr.verdict == LAP_AB_MORE && !*cmp_why(&c));
    LS_CHECK(!cmp_fits(&a.how, &b.how));
    b.how.hz++; LS_CHECK(!strcmp(cmp_fits(&a.how, &b.how), "ANOTHER FREQUENCY")); b.how.hz--;
    b.how.bw *= 2; LS_CHECK(!strcmp(cmp_fits(&a.how, &b.how), "ANOTHER CHANNEL")); b.how.bw /= 2;
    strcpy(b.how.radio, "HACKRF"); LS_CHECK(!strcmp(cmp_fits(&a.how, &b.how), "ANOTHER RADIO"));
    const cmp_run_t none = take("NOTHING", -120, -45, 0);
    LS_CHECK(none.snr < -5);
}
