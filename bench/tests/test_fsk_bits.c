/* fsk_bits.c: bits out of a 31250 S/s stream, clean, off tune, upside down
   and rebuilt from the signs of a noisy carrier as the SX1262 gives it. */
#include "ls_test.h"
#include "fsk_bits.h"
#include <math.h>
#include <string.h>

enum { RATE = 31250, OVER = 8, BYTES = 300 };
#define SYNC 0x4469481fu
static uint8_t s_sent[BYTES], s_got[1024];
static int s_n, s_starts;
static bool s_inv;
static void out(void *ctx, uint8_t b, bool restarted, bool inverted)
{
    (void)ctx;
    if (restarted) { s_n = 0; ++s_starts; }
    s_inv = inverted;
    if (s_n < (int)sizeof(s_got)) s_got[s_n++] = b;
}
static uint32_t s_seed;
static double noise(void)
{
    double v = 0;
    for (int k = 0; k < 6; ++k) { s_seed = s_seed * 1664525u + 1013904223u; v += (s_seed >> 8) / 8388608.0 - 1; }
    return v * 0.7071;                                     /* about one unit of power */
}
/* Returns wrong bits in the frame, or -1 when no frame began. */
static int run(double offset, double clock, bool invert, bool signs, double snr_db)
{
    fsk_bits_t s; s_n = s_starts = 0; s_seed = 7;
    LS_CHECK(fsk_bits_init(&s, RATE, 4800, 2400, SYNC, out, NULL));
    static uint8_t bits[4096]; int nb = 0;
    for (int k = 0; k < 320; ++k) bits[nb++] = k & 1;
    for (int k = 31; k >= 0; --k) bits[nb++] = SYNC >> k & 1;
    for (int k = 0; k < BYTES; ++k) {
        s_seed = s_seed * 1664525u + 1013904223u; s_sent[k] = (uint8_t)(s_seed >> 16);
        for (int j = 7; j >= 0; --j) bits[nb++] = s_sent[k] >> j & 1;
    }
    const double rate = (double)RATE * OVER, amp = pow(10, snr_db / 20) / sqrt(OVER);
    double ph = 0, shaped = 0; int16_t iq[2];
    const int samples = (int)((nb + 8) * (double)RATE / 4800 / clock);
    for (int k = 0; k < samples; ++k) {
        double a = 0, b = 0;
        for (int o = 0; o < OVER; ++o) {
            int at = (int)((k * (double)OVER + o) * 4800 * clock / rate); if (at >= nb) at = nb - 1;
            shaped += 0.12 * ((bits[at] ? 1 : -1) - shaped);
            ph += 2 * M_PI * (offset + (invert ? -2400 : 2400) * shaped) / rate;
            double re = amp * cos(ph) + noise() * M_SQRT1_2, im = amp * sin(ph) + noise() * M_SQRT1_2;
            if (signs) { re = re >= 0 ? 1 : -1; im = im >= 0 ? 1 : -1; }
            a += re; b += im;
        }
        iq[0] = (int16_t)lround(a / OVER * 4000); iq[1] = (int16_t)lround(b / OVER * 4000);
        fsk_bits_feed(&s, iq, 1);
    }
    if (!s_starts || s_n < BYTES) return -1;
    int bad = 0;
    for (int k = 0; k < BYTES; ++k) bad += __builtin_popcount((uint8_t)(s_got[k] ^ (s_inv ? 0xff : 0)) ^ s_sent[k]);
    return bad;
}
LS_CASE(rates_it_can_and_cannot_clock)
{
    fsk_bits_t s;
    LS_CHECK(fsk_bits_init(&s, RATE, 9600, 5000, SYNC, out, NULL));
    LS_CHECK(!fsk_bits_init(&s, RATE, 19200, 5000, SYNC, out, NULL));
    LS_CHECK(!fsk_bits_init(&s, RATE, 1200, 5000, SYNC, out, NULL));
    LS_CHECK(!fsk_bits_init(&s, RATE, 0, 5000, SYNC, out, NULL));
}
LS_CASE(a_long_frame_comes_out_whole)
{
    LS_EQ_INT(0, run(0, 1, false, false, 25)); LS_CHECK(!s_inv);
    LS_EQ_INT(0, run(0, 1, true, false, 25)); LS_CHECK(s_inv);
    LS_EQ_INT(0, run(2500, 1.0002, false, false, 25));
    LS_EQ_INT(0, run(-2500, 0.9998, false, false, 25));
}
LS_CASE(signs_alone_carry_it)
{
    LS_EQ_INT(0, run(0, 1, false, true, 20));
    LS_EQ_INT(0, run(1500, 1.0001, true, true, 20));
    const int weak = run(800, 1, false, true, 11);
    printf("  signs at 11 dB: %d wrong of %d\n", weak, BYTES * 8);
    LS_CHECK(weak >= 0 && weak < BYTES * 8 / 100);
}
LS_CASE(noise_alone_starts_nothing)
{
    fsk_bits_t s; s_n = s_starts = 0; s_seed = 3;
    LS_CHECK(fsk_bits_init(&s, RATE, 4800, 2400, SYNC, out, NULL));
    for (int k = 0; k < RATE * 60; ++k) { const int16_t iq[2] = { (int16_t)(noise() * 3000), (int16_t)(noise() * 3000) }; fsk_bits_feed(&s, iq, 1); }
    LS_CHECK(s_starts <= 1);
}
