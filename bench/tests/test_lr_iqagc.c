/* The host's I/Q gain stepping on the LR2021's on-chip route, the same code
   the firmware runs (ls_lora_iqagc.h): int8 blocks at a full scale of 64
   counts meet the raw routes' 16-bit thresholds, the step falls fast on a
   clipped block and climbs slowly after a quiet spell. */
#include "ls_test.h"
#include "ls_lora_iqagc.h"
#include <math.h>
#include <string.h>

#define BLOCK_US 1000

/* The live setting: /8, order 2, shift 5. */
static uint32_t live_full(void) { return ls_iqagc_chip_full(8, 5, false); }

static ls_iqagc_t session(int mode)
{
    ls_iqagc_t a; memset(&a, 0, sizeof(a));
    a.mode = mode;
    a.gain = mode == LS_IQ_GAIN_AUTO ? 13 : mode;
    return a;
}

/* One block whose largest sample is `counts`, as lr20xx_chip_ddc_live feeds
   it; the chip takes every step. Returns the step written, 0 for none. */
static int block(ls_iqagc_t *a, int counts, int64_t now)
{
    uint8_t d[256];
    for (size_t i = 0; i < sizeof(d); i++) d[i] = (uint8_t)(int8_t)((i & 1) ? 1 : -2);
    d[(size_t)(now / BLOCK_US) % sizeof(d)] = (uint8_t)(int8_t)(((now / BLOCK_US) & 1) ? counts : -counts);
    if (a->mode == LS_IQ_GAIN_AUTO) {
        const int top = ls_iqagc_chip_peak(d, sizeof(d), live_full());
        if (top > a->peak) a->peak = top;
    }
    const int want = ls_iqagc_decide(a, now);
    if (want) a->gain = want;
    return want;
}

/* A carrier that reads `at13` counts at step 13 and falls 2.5 dB a step,
   held at the 6-bit rail by the chip. */
static int carrier(int at13, int step)
{
    const double v = at13 * pow(10.0, -(13 - step) * 2.5 / 20.0);
    return v > 64 ? 64 : (int)v;
}

LS_CASE(the_on_chip_full_scale_follows_the_cic)
{
    LS_EQ_UINT(live_full(), 64);
    LS_EQ_UINT(ls_iqagc_chip_full(8, 6, false), 32);
    LS_EQ_UINT(ls_iqagc_chip_full(4, 5, false), 16);
    LS_EQ_UINT(ls_iqagc_chip_full(8, 5, true), 127);    /* 512, held to int8 */
    LS_EQ_UINT(ls_iqagc_chip_full(2, 9, false), 1);     /* never a divide by 0 */
}

LS_CASE(an_int8_block_meets_the_16_bit_thresholds)
{
    uint8_t d[64]; memset(d, 0, sizeof(d));
    d[7] = (uint8_t)(int8_t)-64;
    LS_EQ_INT(ls_iqagc_chip_peak(d, sizeof(d), 64), 32768);
    d[7] = 51; LS_CHECK(ls_iqagc_chip_peak(d, sizeof(d), 64) >= IQAGC_CLIP);
    d[7] = 50; LS_CHECK(ls_iqagc_chip_peak(d, sizeof(d), 64) < IQAGC_CLIP);
    d[7] = 12; LS_CHECK(ls_iqagc_chip_peak(d, sizeof(d), 64) >= IQAGC_QUIET);
    d[7] = 11; LS_CHECK(ls_iqagc_chip_peak(d, sizeof(d), 64) < IQAGC_QUIET);
    d[7] = (uint8_t)(int8_t)-128;
    LS_EQ_INT(ls_iqagc_chip_peak(d, sizeof(d), 64), 65536);
    LS_EQ_INT(ls_iqagc_chip_peak(d, 0, 64), 0);
}

/* The bench case: a tone that rails the chip at step 13 reads 41 counts at
   step 4. Nine steps down, 20 ms apart, then it holds; when the tone goes
   the step climbs back one every 300 ms and stops at 13. */
LS_CASE(a_clipped_carrier_steps_down_then_the_step_climbs_back)
{
    ls_iqagc_t a = session(LS_IQ_GAIN_AUTO);
    const int at13 = (int)(41 * pow(10.0, 9 * 2.5 / 20.0)) + 1;
    int64_t now = 0, last_down = -1000000, settled = 0;
    for (; now < 1000000; now += BLOCK_US) {
        const int before = a.gain;
        const int want = block(&a, carrier(at13, a.gain), now);
        if (!want) continue;
        LS_EQ_INT(want, before - 1);
        LS_CHECK_MSG(now - last_down >= IQAGC_DOWN_US, "two steps %lld us apart", (long long)(now - last_down));
        last_down = settled = now;
    }
    LS_EQ_INT(a.gain, 4); LS_EQ_UINT(a.downs, 9); LS_EQ_UINT(a.ups, 0);
    LS_CHECK_MSG(settled <= 9 * (IQAGC_DOWN_US + BLOCK_US), "settled after %lld us", (long long)settled);
    LS_EQ_INT(carrier(at13, 4), 41);

    int64_t last_up = now - BLOCK_US;       /* the quiet spell starts at the last loud block */
    for (const int64_t end = now + 4000000; now < end; now += BLOCK_US) {
        const int before = a.gain;
        const int want = block(&a, 5, now);
        if (!want) continue;
        LS_EQ_INT(want, before + 1);
        LS_CHECK_MSG(now - last_up >= IQAGC_UP_US, "two climbs %lld us apart", (long long)(now - last_up));
        last_up = now;
    }
    LS_EQ_INT(a.gain, 13); LS_EQ_UINT(a.ups, 9); LS_EQ_UINT(a.downs, 9);
}

LS_CASE(a_signal_between_quiet_and_clip_holds_the_step)
{
    ls_iqagc_t a = session(LS_IQ_GAIN_AUTO);
    a.gain = 8;
    for (int64_t now = 0; now < 3000000; now += BLOCK_US) LS_EQ_INT(block(&a, 30, now), 0);
    LS_EQ_INT(a.gain, 8); LS_EQ_UINT(a.ups, 0); LS_EQ_UINT(a.downs, 0);
}

/* A burst every 250 ms (the pulsed carrier next to 162.400 MHz) is enough to
   keep the step from climbing into it between bursts. */
LS_CASE(a_pulsed_signal_keeps_the_step_down_between_bursts)
{
    ls_iqagc_t a = session(LS_IQ_GAIN_AUTO);
    a.gain = 7;
    for (int64_t now = 0; now < 5000000; now += BLOCK_US)
        block(&a, (now / BLOCK_US) % 250 < 20 ? 40 : 4, now);
    LS_EQ_INT(a.gain, 7); LS_EQ_UINT(a.ups, 0); LS_EQ_UINT(a.downs, 0);
}

LS_CASE(the_step_stops_at_one_and_a_refused_write_is_asked_again)
{
    ls_iqagc_t a = session(LS_IQ_GAIN_AUTO);
    a.gain = 2;
    int64_t now = 0;
    for (; now < 500000; now += BLOCK_US) block(&a, 64, now);
    LS_EQ_INT(a.gain, 1); LS_EQ_UINT(a.downs, 1);

    /* The chip refuses the write: the step in force stays, and the next
       clipped block after the hold asks for the same step. */
    a = session(LS_IQ_GAIN_AUTO);
    a.peak = 32768;
    LS_EQ_INT(ls_iqagc_decide(&a, now), 12);
    LS_EQ_INT(a.gain, 13);
    a.peak = 32768;
    LS_EQ_INT(ls_iqagc_decide(&a, now + IQAGC_DOWN_US - 1), 0);
    a.peak = 32768;
    LS_EQ_INT(ls_iqagc_decide(&a, now + IQAGC_DOWN_US), 12);
}

LS_CASE(a_pinned_step_and_the_chip_agc_never_move)
{
    const int modes[] = {LS_IQ_GAIN_CHIP, 1, 9, 13};
    for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++) {
        ls_iqagc_t a = session(modes[m]);
        for (int64_t now = 0; now < 2000000; now += BLOCK_US)
            LS_EQ_INT(block(&a, now < 1000000 ? 64 : 0, now), 0);
        LS_EQ_INT(a.gain, modes[m]); LS_EQ_UINT(a.ups, 0); LS_EQ_UINT(a.downs, 0);
    }
}
