/* The SX1262's wide sign channel (sx_sign_wide.h), fed with photographs of a
   modelled chip: the sign of I on MISO while BUSY is high, of Q while low. */
#include "ls_test.h"
#include <math.h>
#include <stdlib.h>
#include "../../components/lakeshark/board/sx_sign_wide.h"
#include "../../components/lakeshark/radio/burst_trig.h"

enum { PAIRS = 4096, SKIP = 64 };
static uint8_t photo[PAIRS * SX_WIDE_BYTES * SX_WIDE_DEC];
static int16_t out[PAIRS * 2];

static double gauss(void)
{
    const double u = (rand() + 1.0) / (RAND_MAX + 2.0), v = (rand() + 1.0) / (RAND_MAX + 2.0);
    return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}
/* hz off the channel; amp against noise of 1 at the comparator. The chip's
   clock runs 13 ppm off the port's. */
static void feed(double hz, double amp, double noise)
{
    static sx_wide_t s;
    sx_wide_init(&s);
    long seen = -1;
    int i = 1, q = 1;
    memset(photo, 0, sizeof(photo));
    for (long n = 0; n < (long)sizeof(photo) * 4; n++) {
        const double t = n / 10e6 * (1 + 13e-6);
        const long sign = (long)(t * 1e6);
        if (sign != seen) {
            const double p = 2 * M_PI * (hz - SX_WIDE_OFFSET) * sign / 1e6;
            i = amp * cos(p) + noise * gauss() > 0; q = amp * sin(p) + noise * gauss() > 0; seen = sign;
        }
        const double b = t * 16e6;
        const int busy = b - floor(b) < 0.5;
        photo[n / 4] |= (uint8_t)(((busy ? i : q) | busy << 1) << (n % 4 * 2));
    }
    /* In uneven pieces: the state carries over. */
    for (unsigned at = 0, step = 64; at < PAIRS; at += step, step = step == 64 ? 192 : 64) {
        if (step > PAIRS - at) step = PAIRS - at;
        sx_wide_block(&s, photo + at * SX_WIDE_BYTES * SX_WIDE_DEC, out + 2 * at, step);
    }
}
static double level(double hz)
{
    double re = 0, im = 0;
    for (int n = SKIP; n < PAIRS; n++) {
        const double p = -2 * M_PI * hz * n / SX_WIDE_RATE;
        re += out[2 * n] * cos(p) - out[2 * n + 1] * sin(p);
        im += out[2 * n] * sin(p) + out[2 * n + 1] * cos(p);
    }
    return hypot(re, im) / (PAIRS - SKIP);
}
static double rms(void)
{
    double e = 0;
    for (int n = SKIP; n < PAIRS; n++) e += (double)out[2 * n] * out[2 * n] + (double)out[2 * n + 1] * out[2 * n + 1];
    return sqrt(e / (PAIRS - SKIP));
}

LS_CASE(a_carrier_lands_on_its_offset_and_side)
{
    static const double AT[] = { -30000, -12500, 0, 7000, 30000 };
    for (unsigned k = 0; k < sizeof(AT) / sizeof(AT[0]); k++) {
        srand(1); feed(AT[k], 1, 0.1);
        const double in = level(AT[k]);
        LS_CHECK(in > 5000 && in < 18000);
        if (AT[k]) LS_CHECK(level(-AT[k]) < in / 30);
        LS_CHECK(rms() < in * 1.2);
    }
}
LS_CASE(a_carrier_outside_the_channel_is_kept_out)
{
    srand(2); feed(0, 1, 0.1); const double in = rms();
    srand(2); feed(95000, 1, 0.1);
    LS_CHECK(rms() < in / 30);
}
/* The model's noise is white over the whole sign rate, so less of it lands in
   the channel than behind the chip's filter; the order is what matters. */
LS_CASE(level_grows_with_the_signal_and_never_clips)
{
    static const double AMP[] = { 0, 1, 2, 4 };
    double last = 0;
    for (int k = 0; k < 4; k++) {
        srand(3); feed(5000, AMP[k], 1);
        const double now = rms();
        LS_CHECK(now > last * 1.3); last = now;
        for (int n = 0; n < 2 * PAIRS; n++) LS_CHECK(abs(out[n]) < 32767);
        if (!k) LS_CHECK(now < 1000);
    }
    LS_CHECK(last > 4000);
}

/* The burst capture of DISSECT, BURST SCOPE and TAP on this channel, scaled as
   ls_lap_burst_hw.inc does it. The noise is shaped by the chip's 467 kHz
   filter (one-pole sections are near enough) and the sender is 2-FSK. */
static unsigned kept;
static double beside = 5e3;            /* where the sender is, from the channel's middle */
static uint32_t floor_min = SX_WIDE_BURST_NOISE_Q8;
static burst_trig_event_t event;
static bool emit(void *ctx, const burst_trig_event_t *e, const int8_t *iq)
{
    (void)ctx; (void)iq;
    kept++; event = *e;
    return true;
}
static void air(int trigger_tenths_db, double amp, unsigned blocks, unsigned on, unsigned off)
{
    enum { BLOCK = 125 };                                 /* 1 ms */
    static sx_wide_t s;
    static double shaped[2][3];
    const burst_trig_config_t c = { .rate = SX_WIDE_RATE, .pre_ms = 5, .hang_ms = 10, .max_ms = 200,
                                    .min_us = 500, .trigger_tenths_db = trigger_tenths_db,
                                    .floor_min_q8 = floor_min };
    const size_t bytes = burst_trig_bytes(&c);
    void *scratch = malloc(bytes);
    burst_trig_t t;
    LS_CHECK(burst_trig_init(&t, &c, scratch, bytes, NULL, emit, NULL));
    sx_wide_init(&s);
    kept = 0;
    double phase = 0;
    long bit = 0;
    for (unsigned ms = 0; ms < blocks; ms++) {
        uint8_t raw[BLOCK * SX_WIDE_BYTES * SX_WIDE_DEC];
        int16_t pairs[2 * BLOCK];
        int8_t iq[2 * BLOCK];
        const double a = ms >= on && ms < off ? amp : 0;
        memset(raw, 0, sizeof(raw));
        for (unsigned n = 0; n < sizeof(raw) * 4; n += 10) {        /* one sign a microsecond */
            bit++;
            phase += 2 * M_PI * ((bit / 104 % 2 ? 20e3 : -20e3) + beside - SX_WIDE_OFFSET) / 1e6;
            bool up[2];
            for (int k = 0; k < 2; k++) {
                double x = gauss();
                for (int m = 0; m < 2; m++) x = shaped[k][m] += 0.75 * (x - shaped[k][m]);
                up[k] = x + a * (k ? sin(phase) : cos(phase)) > 0;
            }
            for (unsigned p = 0; p < 10; p++) {
                const int busy = p % 5 < 3;
                raw[(n + p) / 4] |= (uint8_t)(((busy ? up[0] : up[1]) | busy << 1) << ((n + p) % 4 * 2));
            }
        }
        sx_wide_block(&s, raw, pairs, BLOCK);
        for (int i = 0; i < 2 * BLOCK; i++) {
            const int v = pairs[i] * 3 / 512;
            iq[i] = (int8_t)(v > 127 ? 127 : v < -127 ? -127 : v);
        }
        burst_trig_feed(&t, iq, BLOCK, ms * 1000ull);
    }
    burst_trig_finish(&t);
    free(scratch);
}
LS_CASE(a_burst_opens_the_capture_and_noise_does_not)
{
    srand(5);
    air(60, 0, 3000, 0, 0); LS_EQ_UINT(0, kept);
    /* 6 dB is over what the bare signs could ever show; 10 dB far over it. */
    static const int DB[] = { 30, 60, 100 };
    for (unsigned k = 0; k < 3; k++) {
        air(DB[k], 4, 500, 200, 260); LS_EQ_UINT(1, kept);
        LS_CHECK(event.start_us > 190000 && event.start_us < 200000);
        LS_CHECK(event.pairs > 60 * 125 && event.pairs < 80 * 125);
        LS_CHECK(event.peak_tenths_dbfs > event.floor_tenths_dbfs + 100 && !event.flags);
    }
}
/* A strong sender beside the channel takes the limiter over and the channel's
   noise drops. When it stops, plain noise is back: that is not a burst. */
LS_CASE(noise_coming_back_after_a_strong_neighbour_is_not_a_burst)
{
    beside = 150e3;
    srand(6); floor_min = 0; air(30, 6, 1200, 200, 600);
    LS_CHECK(kept > 0);                                   /* what the floor is held for */
    srand(6); floor_min = SX_WIDE_BURST_NOISE_Q8; air(30, 6, 1200, 200, 600);
    LS_EQ_UINT(0, kept);
    beside = 5e3;
}
/* The gain follows the signal's share of the band. Followed too closely it
   trembles, and that stands round a strong carrier as a skirt. */
static double beside_db(double hz, double off)
{
    double e = 0; int n = 0;
    for (double d = off; d < off + 4000; d += 250, n += 2) e += pow(level(hz + d), 2) + pow(level(hz - d), 2);
    return 10 * log10(e / n / pow(level(hz), 2));
}
LS_CASE(a_strong_carrier_has_no_skirt_and_a_key_is_followed_at_once)
{
    double skirt = 0, away = 0;
    for (int k = 0; k < 6; k++) {
        srand(20 + k); feed(5000, 3, 1);
        skirt += beside_db(5000, 1500) / 6; away += beside_db(5000, 30000) / 6;
    }
    printf("skirt %.1f dB, %.1f dB further off\n", skirt, away);
    LS_CHECK(skirt < away + 6);
    /* Noise, then a clean carrier: at its height within 25 pairs (200 us). */
    static sx_wide_t s;
    sx_wide_init(&s);
    srand(31); feed(5000, 0, 1);
    sx_wide_block(&s, photo, out, PAIRS);
    srand(32); feed(5000, 3, 1);
    static int16_t key[PAIRS * 2];
    sx_wide_block(&s, photo, key, PAIRS);
    double top = 0, early = 0;
    for (int n = 0; n < 2000; n++) top += hypot(key[2 * (n + 1000)], key[2 * (n + 1000) + 1]) / 2000;
    for (int n = 0; n < 40; n++) early += hypot(key[2 * (n + 25)], key[2 * (n + 25) + 1]) / 40;
    LS_CHECK_MSG(early > top * 0.6, "%.0f of %.0f", early, top);
}
