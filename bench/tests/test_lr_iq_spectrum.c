#include "ls_test.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <string.h>
/* Include the producer to exercise mailbox contention deterministically. */
#include "../../components/lakeshark/dsp/lr_iq_spectrum.c"
static uint8_t raw[1280];
static uint64_t pair;
static uint32_t ms;
static unsigned fft_count;
static float bins[LR_SPEC_BINS];
static lr_spec_line line;
static void block(int bin, uint32_t gen, bool spare)
{
    for (unsigned k = 0; k < sizeof(raw)/4; ++k) {
        double a = 6.283185307179586 * bin * (double)(pair+k) / SPEC_FFT_N;
        int16_t i = (int16_t)(16000*cos(a)), q = (int16_t)(16000*sin(a));
        raw[4*k] = i; raw[4*k+1] = (uint16_t)i >> 8;
        raw[4*k+2] = q; raw[4*k+3] = (uint16_t)q >> 8;
    }
    const int navg_before = s->fft.navg;
    const uint32_t sequence_before = s->line.sequence;
    lr_spec_feed(raw, sizeof(raw), pair, gen, ms, spare);
    /* A publication resets navg, so count that transition as its FFT too. */
    if (s->fft.navg > navg_before || s->line.sequence != sequence_before)
        fft_count++;
    pair += sizeof(raw)/4; ms += 3;
}
static void begin(void)
{
    lr_spec_enable(false); lr_spec_end();
    LS_CHECK(lr_spec_enable(true)); lr_spec_begin(433920000);
    pair = 0; ms = 1000; fft_count = 0;
}
static int peak(void)
{
    int best = 0;
    for (int i = 1; i < LR_SPEC_BINS; ++i) if (bins[i] > bins[best]) best = i;
    return best;
}
LS_CASE(signed_iq_tones_land_in_shifted_bins)
{
    const int tones[] = {-80, 0, 64};
    for (unsigned t = 0; t < 3; ++t) {
        begin();
        for (int k = 0; k < 80; ++k) block(tones[t], 1, true);
        LS_CHECK(lr_spec_read(bins, &line, ms));
        LS_EQ_INT(tones[t] + 256, peak());
        LS_NEAR(bins[peak()], 0.938, .003);
        LS_EQ_UINT(433920000, line.center_hz);
    }
}
LS_CASE(one_fft_window_publishes_each_100ms_row)
{
    begin();
    const uint32_t first_sequence = s->line.sequence;
    for (int k = 0; k < 260; ++k) block(64, 1, true);
    const unsigned rows = s->line.sequence - first_sequence;
    LS_CHECK(rows >= 6 && rows <= 8);
    LS_EQ_UINT(rows, fft_count);
    LS_CHECK(lr_spec_read(bins, &line, ms));
    LS_EQ_INT(320, peak());
    printf("LR waterfall FFT budget: %u windows for %u rows in %u ms (prior 20 ms cadence: about 5 windows/row)\n",
           fft_count, rows, ms - 1000);
}
/* A tone at `hz` round the channel; `tight` blocks have no time to spare. */
static void look(double hz, int blocks, int tight)
{
    static double turn;
    for (int n = 0; n < blocks; ++n) {
        for (unsigned k = 0; k < sizeof(raw)/4; ++k) {
            turn = fmod(turn + 6.283185307179586 * hz / 125000, 6.283185307179586);
            int16_t i = (int16_t)(16000*cos(turn)), q = (int16_t)(16000*sin(turn));
            raw[4*k] = i; raw[4*k+1] = (uint16_t)i >> 8;
            raw[4*k+2] = q; raw[4*k+3] = (uint16_t)q >> 8;
        }
        lr_spec_feed(raw, sizeof(raw), pair, 1, ms, !tight || n % tight);
        pair += sizeof(raw)/4; ms += 3;
    }
}
LS_CASE(a_closer_look_has_finer_points_and_true_frequencies)
{
    for (unsigned z = 2; z <= 32; z *= 2) {
        const double per = 125000.0 / z / LR_SPEC_BINS;
        for (int want = 5; want < LR_SPEC_BINS; want += 97) {
            begin(); LS_CHECK(lr_spec_zoom(z, 433930000));
            look(10000 + (want - LR_SPEC_BINS / 2) * per, 80, 0);
            LS_CHECK(lr_spec_read(bins, &line, ms));
            LS_EQ_UINT(z == 1 ? 433920000 : 433930000, line.center_hz); LS_EQ_UINT(125000 / z, line.span_hz);
            LS_CHECK_MSG(peak() == want, "zoom %u: point %d, not %d", z, peak(), want);
        }
    }
    /* Two of three blocks without time to spare still make rows. */
    begin(); LS_CHECK(lr_spec_zoom(32, 0));
    const uint32_t before = s->line.sequence;
    look(400, 300, 3);
    LS_CHECK(s->line.sequence - before >= 6);
    LS_CHECK(!lr_spec_zoom(3, 0) && !lr_spec_zoom(64, 0));
    /* A view the channel's width cannot hold goes back to the middle. */
    LS_CHECK(lr_spec_zoom(4, 434500000)); look(400, 90, 0);
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_EQ_UINT(433920000, line.center_hz);
    LS_CHECK(lr_spec_zoom(1, 0)); look(400, 90, 0);
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_EQ_UINT(125000, line.span_hz);
}
LS_CASE(gaps_reset_partial_frames_and_mark_next_line)
{
    begin();
    for (int k = 0; k < 45; ++k) block(-80, 1, true);
    LS_CHECK(lr_spec_read(bins, &line, ms));
    for (int k = 0; k < 45; ++k) block(-80, 1, true);
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_CHECK(!line.gap);
    pair += 17;
    for (int k = 0; k < 45; ++k) block(64, 1, true);
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_CHECK(line.gap);
    LS_EQ_INT(320, peak());
    for (int k = 0; k < 45; ++k) block(64, 2, true);
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_CHECK(line.gap);
    lr_spec_end(); LS_CHECK(!lr_spec_read(bins, &line, ms));
    lr_spec_begin(433920000); LS_CHECK(!lr_spec_read(bins, &line, ms));
}
LS_CASE(backlog_and_busy_reader_skip_without_waiting_or_allocating)
{
    begin();
    unsigned allocations = ls_shim_heap_call_count();
    for (int k = 0; k < 200; ++k) block(64, 1, false);
    LS_CHECK(!lr_spec_read(bins, &line, ms));
    LS_EQ_INT(0, s->fft.navg);
    atomic_flag_test_and_set(&mailbox);
    for (int k = 0; k < 80; ++k) block(64, 1, true);
    atomic_flag_clear(&mailbox);
    LS_CHECK(!lr_spec_read(bins, &line, ms));
    for (int k = 0; k < 40; ++k) block(64, 1, true);
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_EQ_INT(320, peak());
    LS_EQ_UINT(allocations, ls_shim_heap_call_count());
    for (int k = 0; k < 40; ++k) block(64, 1, true);
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_CHECK(!line.gap);
    LS_CHECK(!lr_spec_read(bins, &line, ms + 501));
    lr_spec_enable(false); LS_CHECK(!lr_spec_read(bins, &line, ms));
}

#include "switch_budget.h"
LS_CASE(enable_disable_never_allocates_or_initializes_fft)
{
    /* The owner may already have initialized it; enabling must not touch it. */
    const float before = s->fft.win[17];
    switch_budget_begin();
    for (int i = 0; i < 20; ++i) { lr_spec_enable(true); lr_spec_enable(false); }
    LS_EQ_UINT(switch_budget_end(), 0);
    LS_CHECK(s->fft.win[17] == before);
}

/* ---- the helper ---- */
static uint8_t room[LR_SPEC_QUEUE_BYTES] __attribute__((aligned(8)));
static unsigned rolls;
static double gauss(void)
{
    double u = ((rolls = rolls * 1103515245u + 12345u) >> 8 & 0xffff) + 1, v;
    v = (rolls = rolls * 1103515245u + 12345u) >> 8 & 0xffff;
    return sqrt(-2 * log(u / 65537)) * cos(6.283185307179586 * v / 65536);
}
/* 256 pairs of noise, 2 ms and a bit, with a tone `amp` over it in bin 320. */
static void noise(int blocks, double amp)
{
    static uint64_t us;
    uint8_t some[1024];
    for (int n = 0; n < blocks; ++n) {
        for (unsigned k = 0; k < 256; ++k) {
            const double a = 6.283185307179586 * 64 * (double)(pair + k) / SPEC_FFT_N;
            const int16_t i = (int16_t)(600 * gauss() + amp * cos(a)), q = (int16_t)(600 * gauss() + amp * sin(a));
            some[4*k] = i; some[4*k+1] = (uint16_t)i >> 8;
            some[4*k+2] = q; some[4*k+3] = (uint16_t)q >> 8;
        }
        lr_spec_feed(some, sizeof(some), pair, 1, ms, true);
        pair += 256; us += 2048; ms += us / 1000; us %= 1000;
    }
}
static double scatter(double *mean)
{
    double sum = 0, sq = 0;
    for (int i = 0; i < LR_SPEC_BINS; ++i) { const double v = bins[i] * 100 - 100; sum += v; sq += v * v; }
    *mean = sum / LR_SPEC_BINS;
    return sqrt(sq / LR_SPEC_BINS - *mean * *mean);
}
LS_CASE(a_helper_averages_every_window_and_the_owner_transforms_nothing)
{
    double mean;
    begin(); rolls = 7;
    noise(100, 0); LS_CHECK(lr_spec_read(bins, &line, ms));
    LS_CHECK(scatter(&mean) > 4);                        /* one window: a carpet */
    begin(); lr_spec_queue(room); rolls = 7;
    for (unsigned z = 1; z <= 32; z *= 2) {
        LS_CHECK(lr_spec_zoom(z, 0));
        const uint32_t rows = s->line.sequence, from = ms;
        for (int k = 0; k < 120; ++k) {
            noise(8, 0);
            const int navg = s->fft.navg; const uint32_t seq = s->line.sequence;
            noise(1, 0);
            LS_CHECK(s->fft.navg == navg && s->line.sequence == seq);
            LS_CHECK(lr_spec_help()); LS_CHECK(!lr_spec_help());
        }
        const double each = (double)(s->line.sequence - rows) * 1000 / (ms - from);
        LS_CHECK_MSG(each >= 8 && each <= (z < 16 ? 10.5 : 16), "%.1f rows a second at %ux", each, z);
        LS_CHECK(lr_spec_read(bins, &line, ms)); LS_CHECK(!line.gap || z == 1);
        const double sd = scatter(&mean);
        LS_CHECK_MSG(sd < (z == 1 ? 1.2 : z < 8 ? 2.4 : 3.8), "%.2f dB of scatter at %ux", sd, z);
    }
    /* A tone 6 dB over a bin's noise stands clear of all the others. */
    LS_CHECK(lr_spec_zoom(1, 0));
    for (int k = 0; k < 30; ++k) { noise(8, 600 * sqrt(2 * 1.5 / 512) * 2); (void)lr_spec_help(); }
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_EQ_INT(320, peak());
    lr_spec_queue(NULL);
}
LS_CASE(a_helper_that_is_late_loses_samples_and_not_the_row_or_the_tuning)
{
    begin(); lr_spec_queue(room); rolls = 9;
    for (int k = 0; k < 10; ++k) { noise(20, 8000); (void)lr_spec_help(); }
    LS_CHECK(lr_spec_read(bins, &line, ms));
    const uint32_t gaps = atomic_load(&n_gaps), rows = s->line.sequence;
    for (int k = 0; k < 6; ++k) { noise(100, 8000); (void)lr_spec_help(); }
    LS_CHECK(s->line.sequence - rows >= 5); LS_EQ_UINT(gaps, atomic_load(&n_gaps));
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_EQ_INT(320, peak());
    /* What was heard before a hop is not drawn at the new frequency. */
    noise(60, 8000); const uint32_t before = s->line.sequence;
    lr_spec_begin(868000000); (void)lr_spec_help();
    LS_EQ_UINT(before, s->line.sequence); LS_CHECK(!lr_spec_read(bins, &line, ms));
    pair = 0; for (int k = 0; k < 10; ++k) { noise(20, 8000); (void)lr_spec_help(); }
    LS_CHECK(lr_spec_read(bins, &line, ms)); LS_EQ_UINT(868000000, line.center_hz);
    lr_spec_queue(NULL);
}
