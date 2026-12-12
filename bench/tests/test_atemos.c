#include "ls_test.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../components/apps/tui/experiments/atemos_decode.c"

static const uint8_t POS[9] = { 0x42, 0x91, 0xa2, 0xc5, 0x67, 0x8d, 0xa0, 0x01, 0xef };
static const uint8_t VER[9] = { 0x42, 0x05, 0xc6, 0x02, 0x00, 0x00, 0x00, 0x89, 0x61 };

static uint32_t g_seed = 20261211u;
static double rnd(void)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return ((g_seed >> 8) + 0.5) / 16777216.0;
}
static double gauss(void) { return sqrt(-2.0 * log(rnd())) * cos(2.0 * M_PI * rnd()); }

static void seal(uint8_t *b)
{
    b[7] &= 0xE0;
    const uint16_t c = atemos_checksum(b);
    b[7] = (uint8_t)(b[7] | (c >> 8));
    b[8] = (uint8_t)c;
}

static int engine(const uint8_t *bits, int n, uint8_t (*out)[9], int cap)
{
    uint32_t reg = 0;
    int got = 0;
    for (int i = 0; i < n; i++) {
        reg = ((reg << 1) | bits[i]) & 0xFFFFu;
        if (i < 15 || reg != (ATEMOS_SYNC >> 16) || i + 72 >= n || got >= cap) continue;
        for (int k = 0; k < 9; k++) {
            unsigned v = 0;
            for (int j = 0; j < 8; j++) v = (v << 1) | bits[i + 1 + 8 * k + j];
            out[got][k] = (uint8_t)v;
        }
        got++;
        i += 72;
        reg = 0;
    }
    return got;
}

LS_CASE(atemos_fields_match_the_upstream_vector)
{
    atemos_fix_t f;
    LS_EQ_UINT(atemos_checksum(POS), 0x1ef);
    LS_CHECK(atemos_position(POS));
    LS_CHECK(atemos_decode(POS, false, 0, 0, &f));
    LS_EQ_UINT(f.addr, 0x42);
    LS_EQ_UINT(f.lat_raw, 0x12345);
    LS_EQ_UINT(f.lon_raw, 0x45678);
    LS_EQ_UINT(f.behavior, 1);
    LS_EQ_UINT(f.rate, 2);
    LS_EQ_UINT(f.battery, 3);
    LS_EQ_UINT(f.quality, 3);
    LS_CHECK(!f.placed);
    for (int i = 1; i < ATEMOS_NCH; i++) LS_EQ_UINT(atemos_channels[i] - atemos_channels[i - 1], 12500);
}

LS_CASE(atemos_position_is_the_alias_nearest_the_receiver)
{
    atemos_fix_t f;
    LS_CHECK(atemos_decode(POS, true, -3.4, -16.4, &f));
    LS_NEAR(f.lat, -4.0250086784, 1e-9);
    LS_NEAR(f.lon, -16.4000129700, 1e-9);
    LS_CHECK(atemos_decode(POS, true, -4.0, -16.4, &f));
    LS_CHECK(f.km > 2.6f && f.km < 3.0f);
    LS_CHECK(atemos_decode(POS, true, -4.0, -179.9, &f));
    LS_NEAR(f.lon, 174.8499870300, 1e-9);
    LS_CHECK(atemos_decode(POS, true, 26.6, -81.9, &f));
    LS_CHECK(fabs(f.lat - 26.6) <= 1.40625 && f.km < 700.0f);
}

LS_CASE(atemos_rejects_damage_and_other_families)
{
    atemos_fix_t f;
    for (int bit = 0; bit < 72; bit++) {
        uint8_t d[9];
        memcpy(d, POS, 9);
        d[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        LS_CHECK_MSG(!atemos_decode(d, true, 0, 0, &f), "flip %d", bit);
        memcpy(d, VER, 9);
        d[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        LS_CHECK_MSG(!atemos_position(d), "version flip %d", bit);
    }
    LS_CHECK(atemos_extended(VER));
    LS_CHECK(!atemos_position(VER));
    uint8_t r[9];
    memcpy(r, POS, 9);
    r[7] |= 4;
    const uint16_t c = atemos_checksum(r);
    r[7] = (uint8_t)((r[7] & 0xFC) | (c >> 8));
    r[8] = (uint8_t)c;
    LS_CHECK(!atemos_position(r));
}

#define FS 50000
#define SPS 20
#define DEV 1116.0

LS_CASE(atemos_synthesized_gfsk_bursts_decode)
{
    uint8_t second[9] = { 0x17, 0x55, 0x0f, 0x3c, 0xa1, 0x70, 0x48, 0x00, 0x00 };
    seal(second);
    LS_CHECK(atemos_position(second));
    const uint8_t *bodies[2] = { POS, second };
    static uint8_t air[2000];
    int na = 0;
    for (int i = 0; i < 300; i++) air[na++] = rnd() < 0.5;
    for (int b = 0; b < 2; b++) {
        for (int i = 0; i < 24; i++) air[na++] = !(i & 1);
        for (int j = 7; j >= 0; j--) air[na++] = (0xA5 >> j) & 1;
        for (int k = 0; k < 9; k++) for (int j = 7; j >= 0; j--) air[na++] = (bodies[b][k] >> j) & 1;
        for (int i = 0; i < 6; i++) air[na++] = 0;
        for (int i = 0; i < 400; i++) air[na++] = rnd() < 0.5;
    }
    const int ns = na * SPS;
    double *sym = calloc((size_t)ns, sizeof(double)), *fr = calloc((size_t)ns, sizeof(double));
    double *zi = calloc((size_t)ns, sizeof(double)), *zq = calloc((size_t)ns, sizeof(double));
    LS_CHECK(sym && fr && zi && zq);
    const double sigma = sqrt(log(2.0)) / (2.0 * M_PI * 0.5) * SPS;
    for (int i = 0; i < ns; i++) sym[i] = air[i / SPS] ? 1.0 : -1.0;
    double ph = 0;
    for (int i = 0; i < ns; i++) {
        double acc = 0, w = 0;
        for (int k = -3 * SPS; k <= 3 * SPS; k++) {
            const int j = i + k < 0 ? 0 : i + k >= ns ? ns - 1 : i + k;
            const double g = exp(-0.5 * k * k / (sigma * sigma));
            acc += g * sym[j];
            w += g;
        }
        ph += 2.0 * M_PI * (900.0 + DEV * acc / w) / FS;
        zi[i] = cos(ph) + 0.15 * gauss();
        zq[i] = sin(ph) + 0.15 * gauss();
    }
    for (int i = 1; i < ns; i++)
        fr[i] = atan2(zq[i] * zi[i - 1] - zi[i] * zq[i - 1], zi[i] * zi[i - 1] + zq[i] * zq[i - 1]) * FS / (2.0 * M_PI);
    static uint8_t bits[2000];
    int found = 0, placed = 0;
    for (int phase = 0; phase < SPS; phase++) {
        int nb = 0;
        for (int s = phase; s + SPS / 2 < ns && nb < na; s += SPS) {
            double m = 0, dc = 0;
            for (int k = -SPS / 4; k <= SPS / 4; k++) m += fr[s + k < 1 ? 1 : s + k];
            int cnt = 0;
            for (int k = -32 * SPS; k <= 32 * SPS; k += SPS / 2) {
                const int j = s + k;
                if (j > 0 && j < ns) { dc += fr[j]; cnt++; }
            }
            bits[nb++] = m / (SPS / 2 + 1) > dc / cnt;
        }
        uint8_t got[8][9];
        const int n = engine(bits, nb, got, 8);
        for (int i = 0; i < n; i++) {
            atemos_fix_t f;
            if (!atemos_decode(got[i], true, -3.4, -16.4, &f)) continue;
            found |= !memcmp(got[i], POS, 9) ? 1 : !memcmp(got[i], second, 9) ? 2 : 4;
            placed += f.placed;
        }
    }
    LS_EQ_INT(found, 3);
    LS_CHECK(placed >= 2);
    free(sym); free(fr); free(zi); free(zq);
}

LS_CASE(atemos_noise_rarely_passes_the_check)
{
    enum { N = 4000000 };
    uint8_t *bits = malloc(N);
    LS_CHECK(bits != NULL);
    for (int i = 0; i < N; i++) bits[i] = rnd() < 0.5;
    static uint8_t got[200][9];
    const int n = engine(bits, N, got, 200);
    int pass = 0;
    for (int i = 0; i < n; i++) pass += atemos_position(got[i]);
    printf("  noise: %d bits (%.0f min at 2500 bps), %d syncs, %d pass the check\n", N, N / 2500.0 / 60.0, n, pass);
    LS_CHECK(n > 20);
    LS_CHECK(pass * 200 <= n);
    free(bits);
}

LS_CASE(atemos_random_bodies_pass_about_one_in_eight_thousand)
{
    enum { N = 4000000 };
    uint8_t b[9];
    int pass = 0, ext = 0;
    for (int i = 0; i < N; i++) {
        for (int k = 0; k < 9; k++) b[k] = (uint8_t)(rnd() * 256.0);
        pass += atemos_position(b);
        ext += atemos_extended(b);
    }
    printf("  random bodies: %d, %d pass as positions (1 in %.0f), %d as extended\n", N, pass, pass ? (double)N / pass : 0.0, ext);
    LS_CHECK(pass > N / 12000 && pass < N / 5000);
}
