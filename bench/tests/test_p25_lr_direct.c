/* p25_lr_direct: the LR2021's 125 kHz I/Q straight to the demodulator's
 * 48 kHz, one filter in place of three (channel filter, interpolator to
 * 240 kHz, low-pass and /5).
 *
 * It is only worth having if the decoder cannot tell: every case here runs
 * the three-stage chain beside it (p25_lr_frontend -> dsp_process_float_iq,
 * as p25_lr_block did) and compares what the decoder's ring would get. One
 * LSB is the allowance, for float rounding in a different order; a wrong
 * weight, a slipped sample or a stale history is hundreds.
 */
#include "ls_test.h"
#include "dsp_pipeline.h"
#include "p25_lr_direct.h"
#include "p25_lr_frontend.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

void sys_log(unsigned char color, const char *fmt, ...) { (void)color; (void)fmt; }

#define BLOCK 1280                  /* bytes: P25's queue block on the board */
#define SECOND 125000               /* input pairs */
#define GAIN -9000.0f               /* p25_demod_output_gain(DEMOD_C4FM, false) */

static void put(uint8_t *p, long v)
{
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    p[0] = (uint8_t)v; p[1] = (uint8_t)((unsigned long)v >> 8);
}
/* C4FM-shaped: four deviations at 4800 baud, smoothed, with noise and, when
   asked, a second carrier one channel (12.5 kHz) up. chip: eight bits times
   256, as the on-chip route delivers; otherwise all sixteen. */
static void signal(uint8_t *iq, size_t pairs, unsigned long long seed,
                   double amp, double noise, double neighbour, bool chip)
{
    static const double level[4] = {-1800, -600, 600, 1800};
    ls_rng_t rng; ls_rng_seed(&rng, seed);
    double ph = 0, dev = 0, to = 0, ph2 = 0, dev2 = 0, to2 = 0;
    for (size_t n = 0; n < pairs; ++n) {
        if (n % 26 == 0) { to = level[ls_rng_u32(&rng) & 3]; to2 = level[ls_rng_u32(&rng) & 3]; }
        dev += 0.15 * (to - dev); dev2 += 0.15 * (to2 - dev2);
        ph += 6.283185307179586 * dev / 125000; ph2 += 6.283185307179586 * (12500 + dev2) / 125000;
        const double i = amp * cos(ph) + neighbour * cos(ph2) + noise * ls_rng_noise(&rng);
        const double q = amp * sin(ph) + neighbour * sin(ph2) + noise * ls_rng_noise(&rng);
        put(iq + 4 * n, chip ? lround(i / 256) * 256 : lround(i));
        put(iq + 4 * n + 2, chip ? lround(q / 256) * 256 : lround(q));
    }
}

/* The two chains, each with its demodulator, fed the same chunks. */
typedef struct {
    p25_lr_frontend_t front; p25_lr_direct_t direct; dsp_state_t dsp;
    float iq[2 * 640];
    double level; unsigned blocks;      /* sum of the meter's block peaks */
} chain_t;
static chain_t s_old, s_new;

static void demod_start(dsp_state_t *d)
{
    dsp_init(d); dsp_set_mode(d, DEMOD_C4FM); dsp_set_gain(d, GAIN);
}
static void chains_start(bool filtered)
{
    memset(&s_old, 0, sizeof(s_old)); memset(&s_new, 0, sizeof(s_new));
    LS_CHECK(p25_lr_frontend_init(&s_old.front, 0, filtered));
    demod_start(&s_old.dsp); demod_start(&s_new.dsp);
    LS_CHECK(p25_lr_direct_design(&s_new.direct, &s_old.front, s_new.dsp.fir_coeffs));
}
/* As p25_lr_block before: front end, the level meter's scan, demodulator. */
static size_t old_feed(const uint8_t *in, size_t bytes, size_t chunk, int16_t *out)
{
    size_t n = 0;
    for (size_t at = 0; at < bytes; at += chunk) {
        const size_t take = bytes - at < chunk ? bytes - at : chunk;
        const size_t pairs = p25_lr_frontend_process(&s_old.front, in + at, take, s_old.iq, 640);
        LS_CHECK(pairs != SIZE_MAX);
        float peak = 0;
        for (size_t k = 0; k < 2 * pairs; k += 4) {
            const float v = fmaxf(fabsf(s_old.iq[k]), fabsf(s_old.iq[k + 1]));
            if (v > peak) peak = v;
        }
        s_old.level += peak; s_old.blocks++;
        n += (size_t)dsp_process_float_iq(&s_old.dsp, s_old.iq, (int)pairs, out + n, 1024);
    }
    return n;
}
static size_t new_feed(const uint8_t *in, size_t bytes, size_t chunk, int16_t *out)
{
    size_t n = 0;
    for (size_t at = 0; at < bytes; at += chunk) {
        const size_t take = bytes - at < chunk ? bytes - at : chunk;
        float peak = -1;
        const size_t pairs = p25_lr_direct_process(&s_new.direct, in + at, take, s_new.iq, 640, &peak);
        LS_CHECK(pairs != SIZE_MAX);
        s_new.level += peak; s_new.blocks++;
        n += (size_t)dsp_process_48k_iq(&s_new.dsp, s_new.iq, (int)pairs, out + n, 1024);
    }
    return n;
}
/* Largest difference between the two decoder inputs; how many differ at all. */
static int worst(const int16_t *a, const int16_t *b, size_t n, size_t *differ)
{
    int w = 0; *differ = 0;
    for (size_t k = 0; k < n; ++k) {
        const int d = abs(a[k] - b[k]);
        if (d) ++*differ;
        if (d > w) w = d;
    }
    return w;
}

static uint8_t s_in[SECOND * 4];
static int16_t s_a[48200], s_b[48200];

LS_CASE(the_decoder_gets_what_the_three_stage_chain_gave_it)
{
    static const struct { const char *name; double amp, noise, neighbour; bool chip, filtered; } run[] = {
        {"chip route, weak, neighbour twice as strong", 5 * 256, 12 * 256, 10 * 256, true, true},
        {"chip route, strong", 20 * 256, 12 * 256, 0, true, true},
        {"wide route, sixteen bits", 12000, 1200, 6000, false, true},
        {"narrow capture, no channel filter", 12000, 1200, 0, false, false},
        {"narrow capture, noise only", 0, 3000, 0, false, false},
        {"chip route, noise only", 0, 12 * 256, 0, true, true},
    };
    for (unsigned r = 0; r < sizeof(run) / sizeof(run[0]); ++r) {
        signal(s_in, SECOND, 0x25d1 + r, run[r].amp, run[r].noise, run[r].neighbour, run[r].chip);
        chains_start(run[r].filtered);
        const size_t n_old = old_feed(s_in, sizeof(s_in), BLOCK, s_a);
        const size_t n_new = new_feed(s_in, sizeof(s_in), BLOCK, s_b);
        LS_EQ_UINT(n_new, n_old);
        LS_EQ_UINT(n_new, 47999);       /* 48 out for 125 in, less the filter's start */
        size_t differ;
        const int w = worst(s_a, s_b, n_old, &differ);
        LS_CHECK_MSG(w <= 1, "%s: decoder input off by %d", run[r].name, w);
        LS_CHECK_MSG(differ < n_old / 100, "%s: %lu of %lu samples differ", run[r].name,
                     (unsigned long)differ, (unsigned long)n_old);
        /* The level meter (P25.iq_level): the same reading on a carrier, to
           4%. On noise alone the filtered path reads up to 8% low: its level
           is taken past the low-pass as well as the channel filter. */
        const double ratio = s_new.level / s_old.level;
        LS_EQ_UINT(s_new.blocks, s_old.blocks);
        if (run[r].amp > 0) LS_CHECK_MSG(ratio > 0.96 && ratio < 1.04, "%s: level reads %.3f of before", run[r].name, ratio);
        else LS_CHECK_MSG(ratio > 0.88 && ratio < 1.04, "%s: level reads %.3f of before", run[r].name, ratio);
        ls_note("%-44s worst %d LSB, %lu of %lu differ, level x%.3f", run[r].name, w,
                (unsigned long)differ, (unsigned long)n_old, ratio);
    }
}

/* The 48 kHz I/Q itself against the definition: the front end's 240 kHz
   output through the demodulator's low-pass, every fifth sample, starting
   on zeros. Sharper than the decoder's input at a start, where the AGC is
   still settling: the first six outputs reach back before the first sample,
   and the stream there is not what the sum assumes (p25_lr_direct.c, fix). */
static size_t reference_48k(const uint8_t *in, size_t bytes, bool filtered, const float *lpf, float *out)
{
    static p25_lr_frontend_t front;
    static float wide[2 * 2048];
    LS_CHECK(bytes <= 4000 && p25_lr_frontend_init(&front, 0, filtered));
    const size_t n = p25_lr_frontend_process(&front, in, bytes, wide, 2048);
    size_t made = 0;
    for (size_t newest = 4; newest < n; newest += 5, ++made)
        for (unsigned c = 0; c < 2; ++c) {
            double sum = 0;
            for (unsigned t = 0; t < P25_LR_DIRECT_LPF && t <= newest; ++t)
                sum += (double)lpf[t] * wide[2 * (newest - t) + c];
            out[2 * made + c] = (float)sum;
        }
    return made;
}
LS_CASE(the_first_samples_after_a_start_are_right)
{
    static float want[2 * 512], got[2 * 512];
    for (int filtered = 0; filtered < 2; ++filtered) {
        /* A start on a full-scale sample: the worst case for that reach. */
        signal(s_in, 1000, 0x57a7, 30000, 0, 0, false);
        put(s_in, 32767); put(s_in + 2, -32768);
        chains_start(filtered);
        const size_t n_want = reference_48k(s_in, 4000, filtered, s_new.dsp.fir_coeffs, want);
        const size_t n_got = p25_lr_direct_process(&s_new.direct, s_in, 4000, got, 512, NULL);
        LS_EQ_UINT(n_got, n_want);
        double off = 0;
        for (size_t k = 0; k < 2 * n_got; ++k) if (fabs(got[k] - want[k]) > off) off = fabs(got[k] - want[k]);
        LS_CHECK_MSG(off < 1e-6, "%s: 48k I/Q off by %g of full scale", filtered ? "filtered" : "unfiltered", off);
        /* And the first six, which are the ones the start can get wrong. */
        for (size_t k = 0; k < 12; ++k) LS_NEAR(got[k], want[k], 1e-6);
        ls_note("%s start: 48k I/Q within %.1e of full scale over %lu outputs",
                filtered ? "filtered" : "unfiltered", off, (unsigned long)n_got);
    }
}

LS_CASE(a_reset_mid_stream_leaves_no_history)
{
    static uint8_t next[SECOND];        /* a quarter second of a different signal */
    static float first[2 * 256], again[2 * 256];
    for (int filtered = 0; filtered < 2; ++filtered) {
        signal(s_in, SECOND / 4, 0xa11, 9000, 900, 0, false);
        signal(next, SECOND / 4, 0xb22, 20 * 256, 3 * 256, 0, true);
        /* What a clean start gives: the I/Q of the first signal's first
           block, and the decoder's input for the whole second signal. */
        chains_start(filtered);
        LS_CHECK(p25_lr_direct_process(&s_new.direct, s_in, BLOCK, first, 256, NULL) != SIZE_MAX);
        chains_start(filtered);
        const size_t n_fresh = new_feed(next, sizeof(next), BLOCK, s_a);
        /* Now the first signal, cut mid-block, then a gap: reset, as after
           any discontinuity, and the second signal. */
        chains_start(filtered);
        new_feed(s_in, SECOND - 372, 1000, s_b);
        old_feed(s_in, SECOND - 372, 1000, s_b);
        p25_lr_direct_reset(&s_new.direct); demod_start(&s_new.dsp);
        p25_lr_frontend_reset(&s_old.front); demod_start(&s_old.dsp);
        const size_t n_new = new_feed(next, sizeof(next), BLOCK, s_b);
        LS_EQ_UINT(n_new, n_fresh);
        LS_CHECK(memcmp(s_a, s_b, n_new * sizeof(int16_t)) == 0);   /* bit for bit a clean start */
        const size_t n_old = old_feed(next, sizeof(next), BLOCK, s_a);
        LS_EQ_UINT(n_old, n_new);
        size_t differ;
        LS_CHECK(worst(s_a, s_b, n_new, &differ) <= 1);             /* and the old chain's after its reset */
        /* The I/Q too, not only what survives the demodulator. */
        p25_lr_direct_reset(&s_new.direct);
        LS_CHECK(p25_lr_direct_process(&s_new.direct, s_in, BLOCK, again, 256, NULL) != SIZE_MAX);
        LS_CHECK(memcmp(first, again, sizeof(first)) == 0);
    }
}

LS_CASE(chunk_boundaries_change_nothing_and_a_refusal_changes_no_state)
{
    static float whole[2 * 24100], split[2 * 24100];
    signal(s_in, SECOND / 2, 0xc4a, 11000, 2000, 5000, false);
    const size_t bytes = SECOND / 2 * 4;
    for (int filtered = 0; filtered < 2; ++filtered) {
        chains_start(filtered);
        size_t n = 0;
        for (size_t at = 0; at < bytes; at += 125256) {     /* the most one call takes */
            const size_t take = bytes - at < 125256 ? bytes - at : 125256;
            const size_t got = p25_lr_direct_process(&s_new.direct, s_in + at, take, whole + 2 * n, 24100 - n, NULL);
            LS_CHECK(got != SIZE_MAX); n += got;
        }
        LS_EQ_UINT(n, 23999);                               /* 62500 pairs: the exact rate */
        p25_lr_direct_reset(&s_new.direct);
        size_t used = 0;
        for (size_t at = 0; at < bytes;) {
            size_t take = 4 * (1 + (at * 17) % 331);        /* 1 to 331 pairs, FIFO-sized and odd */
            if (take > bytes - at) take = bytes - at;
            const size_t got = p25_lr_direct_process(&s_new.direct, s_in + at, take, split + 2 * used, 24100 - used, NULL);
            LS_CHECK(got != SIZE_MAX); used += got; at += take;
        }
        LS_EQ_UINT(used, n);
        LS_CHECK(memcmp(whole, split, n * 2 * sizeof(float)) == 0);
        /* Refused: a torn pair, no room, too much at once. Nothing moves. */
        static p25_lr_direct_t saved;
        saved = s_new.direct;
        float out[8] = {123, 123, 123, 123, 123, 123, 123, 123};
        LS_EQ_UINT(p25_lr_direct_process(&s_new.direct, s_in, 4 * 30 + 3, out, 4, NULL), SIZE_MAX);
        LS_EQ_UINT(p25_lr_direct_process(&s_new.direct, s_in, 4 * 30, out, 4, NULL), SIZE_MAX);
        LS_EQ_UINT(p25_lr_direct_process(&s_new.direct, s_in, BLOCK, whole, 122, NULL), SIZE_MAX);
        LS_EQ_UINT(p25_lr_direct_process(&s_new.direct, s_in, 125260, whole, 24100, NULL), SIZE_MAX);
        LS_CHECK(memcmp(&saved, &s_new.direct, sizeof(saved)) == 0);
        LS_CHECK(out[0] == 123 && out[7] == 123);
        /* 320 pairs give 122 or 123 outputs; room for 123 always does. */
        LS_CHECK(p25_lr_direct_process(&s_new.direct, s_in, BLOCK, whole, 123, NULL) >= 122);
    }
}

LS_CASE(a_front_end_that_mixes_or_no_design_at_all_is_refused)
{
    static p25_lr_frontend_t mixing;
    static p25_lr_direct_t d;
    float out[8];
    demod_start(&s_new.dsp);
    /* Not designed yet: nothing to run. */
    LS_EQ_UINT(p25_lr_direct_process(&d, s_in, 16, out, 4, NULL), SIZE_MAX);
    /* The front end's mixer turns each sample by a different angle: there
       is no fixed sum for that, and P25 never asks for it (centre 0). */
    LS_CHECK(p25_lr_frontend_init(&mixing, 1300, true));
    LS_CHECK(!p25_lr_direct_design(&d, &mixing, s_new.dsp.fir_coeffs));
    LS_EQ_UINT(p25_lr_direct_process(&d, s_in, 16, out, 4, NULL), SIZE_MAX);
    LS_CHECK(p25_lr_frontend_init(&mixing, 0, true));
    LS_CHECK(p25_lr_direct_design(&d, &mixing, s_new.dsp.fir_coeffs));
    LS_EQ_UINT(p25_lr_direct_process(&d, s_in, 16, out, 4, NULL), 1);
}
