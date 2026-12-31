/* Made samples as frequency steps for the SX1262: right to a few Hz, right in
   phase, and only for signals of a steady level. */
#include "ls_test.h"
#include "ls_freq_tx.h"
#include "bits_mod.h"
#include <math.h>
#include <string.h>

static int8_t iq[2 * 32768];
static int16_t v[100000];
static double mean(size_t from, size_t to)
{
    double s = 0;
    for (size_t i = from; i < to; i++) s += v[i];
    return s / (double)(to - from) * LS_FREQ_TX_HZ;
}
LS_CASE(tones_keep_their_frequency)
{
    static const struct { uint32_t rate; double hz; } T[] = { { 4800, 437.5 }, { 19200, -3000 }, { 125000, 40000 }, { 125000, 1 }, { 250000, -59000 } };
    for (unsigned t = 0; t < sizeof(T) / sizeof(T[0]); t++) {
        const size_t n = T[t].rate / 10;
        for (size_t i = 0; i < n; i++) {
            const double a = 6.283185307179586 * T[t].hz * (double)i / T[t].rate;
            iq[2 * i] = (int8_t)lrint(110 * cos(a)); iq[2 * i + 1] = (int8_t)lrint(110 * sin(a));
        }
        const char *why;
        const size_t m = ls_freq_from_iq8(iq, n, T[t].rate, v, 100000, &why);
        LS_CHECK_MSG(!why && m >= 4990 && m <= 5000, "%u: %u %s", t, (unsigned)m, why ? why : "");
        /* The whole turn over a tenth of a second is right to a twentieth of one. */
        LS_CHECK_MSG(fabs(mean(0, m) - T[t].hz) < 0.5, "%.1f for %.1f", mean(0, m), T[t].hz);
    }
}
LS_CASE(bits_arrive_as_their_two_tones)
{
    static const uint8_t bits[] = { 0xAA, 0x55, 0xF0, 0x0F, 0x93, 0x0B, 0x51, 0xDE };
    static const struct { uint32_t bitrate, dev; uint8_t mod; } T[] = { { 1200, 4500, BITS_MOD_FSK }, { 9600, 4800, BITS_MOD_FSK }, { 9600, 2400, BITS_MOD_GFSK },
                                                                    { 12500, 50000, BITS_MOD_FSK }, { 512, 4500, BITS_MOD_FSK } };
    for (unsigned t = 0; t < sizeof(T) / sizeof(T[0]); t++) {
        uint32_t each = (4 * T[t].dev + T[t].bitrate - 1) / T[t].bitrate;
        if (each < 8) each = 8;
        uint32_t rate = each * T[t].bitrate;
        while (rate < 4800) rate += T[t].bitrate;
        const bits_mod_t mod = { .rate = rate, .bitrate = T[t].bitrate, .deviation = T[t].dev, .modulation = T[t].mod, .bt_tenths = 5, .amplitude = 110 };
        const size_t pairs = bits_mod_iq(&mod, bits, 64, iq, sizeof(iq) / 2);
        const char *why;
        const size_t m = pairs ? ls_freq_from_iq8(iq, pairs, rate, v, 100000, &why) : 0;
        LS_CHECK_MSG(m > 0, "%u: %u pairs, %s", t, (unsigned)pairs, why ? why : "");
        const double per = (double)LS_FREQ_TX_RATE / T[t].bitrate;
        unsigned wrong = 0;
        for (unsigned b = 0; b < 64 && m; b++) {
            const size_t k = (size_t)((b + 0.5) * per);
            const double hz = v[k < m ? k : m - 1] * (double)LS_FREQ_TX_HZ;
            if ((hz > 0) != (bits[b / 8] >> (7 - b % 8) & 1)) wrong++;
            if (T[t].mod == BITS_MOD_FSK && fabs(fabs(hz) - T[t].dev) > T[t].dev * 0.12 + 100) wrong++;
        }
        LS_CHECK_MSG(!wrong, "%u: %u wrong", t, wrong);
    }
}
LS_CASE(anything_else_is_refused_with_its_reason)
{
    const char *why;
    for (int i = 0; i < 4000; i++) { iq[2 * i] = (int8_t)(i / 40 % 2 ? 100 : 0); iq[2 * i + 1] = 0; }
    LS_EQ_UINT(0, ls_freq_from_iq8(iq, 4000, 19200, v, 100000, &why)); LS_CHECK(strstr(why, "steady level"));
    for (int i = 0; i < 4000; i++) { iq[2 * i] = (int8_t)(80 + 20 * sin(i * 0.05)); iq[2 * i + 1] = 0; }
    LS_EQ_UINT(0, ls_freq_from_iq8(iq, 4000, 19200, v, 100000, &why)); LS_CHECK(strstr(why, "steady level"));
    for (int i = 0; i < 4000; i++) { const double a = 6.283185307 * 70000 * i / 250000; iq[2 * i] = (int8_t)(100 * cos(a)); iq[2 * i + 1] = (int8_t)(100 * sin(a)); }
    LS_EQ_UINT(0, ls_freq_from_iq8(iq, 4000, 250000, v, 100000, &why)); LS_CHECK(strstr(why, "wider"));
    memset(iq, 0, sizeof(iq));
    LS_EQ_UINT(0, ls_freq_from_iq8(iq, 4000, 125000, v, 100000, &why)); LS_CHECK(strstr(why, "no samples"));
    LS_EQ_UINT(0, ls_freq_from_iq8(iq, 4000, 4000, v, 100000, NULL));
    /* Quiet at both ends is only padding. */
    for (int i = 500; i < 2500; i++) { iq[2 * i] = 48; }
    LS_EQ_UINT(800, ls_freq_from_iq8(iq, 4000, 125000, v, 100000, &why)); LS_CHECK(!why);
}

/* The interrupt as sx126x_voice_carrier.inc has it: every edge of a 19200 baud
   signal on its own 20 us, never two turns under 40 us apart, no value lost. */
LS_CASE(edges_stay_on_the_grid_and_the_core_gets_its_rest)
{
    enum { N = 2000, RING = 2048 };
    for (unsigned baud = 4800; baud <= 19200; baud *= 2) {
        for (unsigned i = 0; i < N; i++) v[i] = (int16_t)((i * baud / LS_FREQ_TX_RATE) * 7919 >> 3 & 1 ? 5000 : -5000);
        unsigned r = 0, turns = 0, wrong = 0;
        while (r < N) {
            const unsigned n = ls_freq_tx_run(v, RING, r, N - r, 2);
            LS_CHECK(n >= 2 && n <= LS_FREQ_TX_RUN);
            for (unsigned k = 0; k < n && r + k < N; k++) wrong += v[r + k] != v[r];
            r += n; turns++;
        }
        LS_EQ_UINT(wrong, 0);
        LS_CHECK(turns < N / 2);
    }
    /* Nothing left: just the rest. */
    LS_EQ_UINT(ls_freq_tx_run(v, RING, 5, 0, 2), 2);
}
