/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Made-up 2.4 GHz air for one raw look, from the public signal formats: OFDM of any spacing, Wi-Fi frames, DSSS,
 * GFSK hops, Zigbee, a microwave oven, noise. No signal here carries anything but chance. */
#ifndef OFDM_AIR_H
#define OFDM_AIR_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define AIR_MAX 16384
static uint64_t air_seed = 88172645463325252ull;
static uint32_t air_u32(void) { air_seed ^= air_seed << 13; air_seed ^= air_seed >> 7; air_seed ^= air_seed << 17; return (uint32_t)(air_seed >> 16); }
static double air_rand(void) { return (air_u32() + .5) / 4294967296.0; }
static double air_gauss(void) { return sqrt(-2 * log(air_rand())) * cos(2 * M_PI * air_rand()); }
typedef struct { float re[AIR_MAX], im[AIR_MAX]; int n; double rate; } air_t;
static void air_begin(air_t *a, int n, double rate) { memset(a, 0, sizeof(*a)); a->n = n; a->rate = rate; }

/* One OFDM symbol with its prefix from t0 seconds on: `count` carriers `spacing` apart about off Hz. zc: root of a
 * Zadoff-Chu sequence over the carriers, 0 for chance. power: mean square while it is on. */
static void air_symbol(air_t *a, double t0, double prefix, double spacing, int count, double off, double power, int zc)
{
    const double useful = 1 / spacing;
    int from = (int)ceil(t0 * a->rate), to = (int)ceil((t0 + prefix + useful) * a->rate);
    if (from < 0) from = 0;
    if (to > a->n) to = a->n;
    if (from >= to) return;
    const double amp = sqrt(power / count);
    for (int c = 0; c < count; c++) {
        const int k = c - count / 2;
        const uint32_t q = air_u32();
        if (!k) continue;
        const double hz = k * spacing + off;
        if (fabs(hz) > a->rate * .5) continue;                  /* the receiver's filter */
        const double ph = zc ? -M_PI * zc * (double)((int64_t)c * (c + 1) % (2 * count)) / count : M_PI / 4 + M_PI / 2 * (q & 3);
        /* the carrier's phase counts from the symbol, its offset runs on through all symbols */
        const double p0 = 2 * M_PI * (k * spacing * (from / a->rate - t0 - prefix) + off * (from / a->rate)) + ph, w = 2 * M_PI * hz / a->rate;
        float r = (float)(amp * cos(p0)), i = (float)(amp * sin(p0));
        const float cr = (float)cos(w), ci = (float)sin(w);
        for (int n = from; n < to; n++) { a->re[n] += r; a->im[n] += i; const float t = r * cr - i * ci; i = r * ci + i * cr; r = t; }
    }
}
/* 15 kHz OFDM with LTE's prefixes. first..last: the symbols that are sent. */
static void air_link(air_t *a, double start, int symbols, int carriers, double off, double power, bool marks)
{
    double t = start;
    for (int s = 0; s < symbols; s++) {
        const double p = (s % 7 ? 144.0 : 160.0) / 2048 / 15000;
        air_symbol(a, t, p, 15000, carriers, off, power, marks && (s == 3 || s == 5) ? (s == 3 ? 600 : 147) : 0);
        t += p + 1 / 15000.0;
    }
}
/* Wi-Fi OFDM frames with gaps: ax false 312.5 kHz (20 or 40 MHz wide), true 78.125 kHz. */
static void air_wifi(air_t *a, double off, double power, bool ax, int mhz, double busy)
{
    const double all = a->n / a->rate;
    for (double t = -air_rand() * 1e-3; t < all;) {
        const double len = 60e-6 + air_rand() * 1.5e-3;
        if (air_rand() < busy) {
            double u = t;
            for (int i = 0; i < 10; i++, u += .8e-6) {          /* the short training: one shape ten times */
                static const int K[] = { -24, -20, -16, -12, -8, -4, 4, 8, 12, 16, 20, 24 };
                const uint64_t keep = air_seed;
                air_seed = 1234567;
                (void)K;
                air_symbol(a, u, 0, 1.25e6, 13, off, power, 0);
                air_seed = keep;
            }
            const double sym = ax ? 12.8e-6 : 3.2e-6, gi = ax ? (air_u32() & 1 ? .8e-6 : 3.2e-6) : (air_u32() & 1 ? .8e-6 : .4e-6);
            for (; u < t + len; u += sym + gi) air_symbol(a, u, gi, 1 / sym, ax ? 243 * mhz / 20 : 53 * mhz / 20, off, power, 0);
        }
        t += len + 30e-6 + (air_rand() < busy ? 50e-6 : 1e-3 * air_rand());
    }
}
/* 802.11b: 11 Mchip/s, Barker at 1 Mb/s (cck false) or chance chips. */
static void air_dsss(air_t *a, double off, double power, bool cck)
{
    static const int B[11] = { 1, -1, 1, 1, -1, 1, 1, 1, -1, -1, -1 };
    const double t0 = (air_rand() - .5) * 1e-3, amp = sqrt(power);
    double re = amp, im = 0;
    int chip = -1;
    float fr = 0, fi = 0;
    double sign = 1;
    for (int n = 0; n < a->n; n++) {
        const double t = n / a->rate - t0;
        if (t < 0) continue;
        const int c = (int)(t * 11e6);
        if (c != chip) {
            chip = c;
            if (cck) { const double p = M_PI / 2 * (air_u32() & 3); re = amp * cos(p); im = amp * sin(p); }
            else { if (c % 11 == 0 && air_u32() & 1) sign = -sign; re = amp * sign * B[c % 11]; im = 0; }
        }
        fr += .6f * ((float)re - fr); fi += .6f * ((float)im - fi);     /* a soft edge */
        const double p = 2 * M_PI * off * n / a->rate;
        a->re[n] += (float)(fr * cos(p) - fi * sin(p)); a->im[n] += (float)(fr * sin(p) + fi * cos(p));
    }
}
/* Bluetooth: `slot` long bursts on chance channels, 1 or 2 Mb/s. Zigbee: 2 Mchip/s at one place. */
static void air_gfsk(air_t *a, double lo, double hi, double chips, double swing, double slot, double duty, double power)
{
    double ph = 0, f = 0, off = 0, end = 0;
    bool on = false;
    double next = 0, d = swing;
    for (int n = 0; n < a->n; n++) {
        const double t = n / a->rate;
        if (t >= end) { end = t + slot * (.4 + .6 * air_rand()); on = air_rand() < duty; off = lo + air_rand() * (hi - lo); }
        if (t >= next) { next += 1 / chips; d = air_u32() & 1 ? swing : -swing; }
        f += .15 * (d - f);
        ph += 2 * M_PI * (off + f) / a->rate;
        if (on && fabs(off) < a->rate / 2) { a->re[n] += (float)(sqrt(power) * cos(ph)); a->im[n] += (float)(sqrt(power) * sin(ph)); }
    }
}
/* A magnetron: one carrier that wanders over some MHz, with bursts of splatter. */
static void air_oven(air_t *a, double off, double power)
{
    double ph = 0, f = off, slope = (air_rand() - .5) * 8e9;
    for (int n = 0; n < a->n; n++) {
        f += slope / a->rate + air_gauss() * 3e3;
        if (air_rand() < 1e-4) slope = (air_rand() - .5) * 2e10;
        ph += 2 * M_PI * f / a->rate;
        const double am = 1 + .5 * air_gauss();
        a->re[n] += (float)(sqrt(power) * am * cos(ph)); a->im[n] += (float)(sqrt(power) * am * sin(ph));
    }
}
/* Noise of power 1, then what a converter makes of it: gain in counts for power 1, 10 bits, a leak in the middle. */
static bool air_end(const air_t *a, int16_t *iq, double counts)
{
    int clipped = 0;
    for (int n = 0; n < a->n; n++) {
        const double v[2] = { a->re[n] + air_gauss() * M_SQRT1_2, a->im[n] + air_gauss() * M_SQRT1_2 };
        for (int k = 0; k < 2; k++) {
            long q = lrint(v[k] * counts + (k ? -4 : 7));
            if (q > 511) { q = 511; clipped++; }
            if (q < -512) { q = -512; clipped++; }
            iq[2 * n + k] = (int16_t)(q * 64);
        }
    }
    return clipped > a->n / 500;
}
#endif
