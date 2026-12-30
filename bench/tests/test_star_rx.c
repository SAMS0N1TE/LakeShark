/* SPDX-License-Identifier: GPL-3.0-only
 * StarLight's FM path end to end: the app's transmitter, an ideal carrier with
 * noise and a tuning error, the app's receiver at both I/Q rates. */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "star_rx.h"

static int16_t voice[32000], iq[2 * 260000], pcm[34000];
static uint8_t bits[64000];

static double gauss(void)
{
    double s = 0;
    for (int i = 0; i < 12; i++) s += rand() / (double)RAND_MAX;
    return s - 6;
}
/* Level of one frequency in the last second, full scale 1. */
static double tone_at(const int16_t *x, int n, double hz)
{
    double c = 0, s = 0;
    for (int i = 0; i < n; i++) { const double p = 2 * M_PI * hz * i / 16000; c += x[i] * cos(p); s += x[i] * sin(p); }
    return 2 * sqrt(c * c + s * s) / n / 32768;
}
static int transmit(uint16_t tone)
{
    static star_tx_t tx;
    star_tx_init(&tx, tone);
    int at = 0, bytes = 0, got;
    while (at < 32000) {
        at += star_tx_push(&tx, voice + at, 32000 - at);
        while ((got = star_tx_pull(&tx, bits + bytes, 255)) > 0) bytes += got;
    }
    return bytes;
}
static int receive(star_rx_t *rx, int bytes, unsigned rate, double off, double noise)
{
    const int step = STAR_TX_RATE * 10 / rate;      /* tenths of a symbol per sample */
    double phase = 0;
    int pairs = 0, due = 0;
    for (int k = 0; k < bytes * 8 * 10; k++) {
        const int bit = bits[k / 80] >> (7 - k / 10 % 8) & 1;
        phase += 2 * M_PI * ((bit ? 2500. : -2500.) + off) / (STAR_TX_RATE * 10.);
        if (++due < step) continue;
        due = 0;
        iq[2 * pairs] = (int16_t)lrint(8000 * cos(phase) + noise * gauss());
        iq[2 * pairs + 1] = (int16_t)lrint(8000 * sin(phase) + noise * gauss());
        pairs++;
    }
    int n = 0;
    star_rx_init(rx);
    for (int i = 0; i + 512 <= pairs; i += 512)
        n += star_rx_process(rx, iq + 2 * i, 512, rate, pcm + n, 34000 - n);
    return n;
}
int main(void)
{
    static star_rx_t rx;
    for (int i = 0; i < 32000; i++) voice[i] = (int16_t)(9000 * sin(2 * M_PI * 1000 * i / 16000.));
    const unsigned rates[] = {STAR_IQ_RATE, STAR_CHANNEL_RATE};
    for (int r = 0; r < 2; r++) for (int off = -600; off <= 600; off += 600) {
        const int n = receive(&rx, transmit(0), rates[r], off, 60);
        const double one = tone_at(pcm + n - 16000, 16000, 1000), three = tone_at(pcm + n - 16000, 16000, 3000);
        printf("rate %u off %d: 1 kHz %.3f, 3 kHz %.4f, C/N %.1f\n", rates[r], off, one, three, star_rx_quality_db(&rx));
        assert(n > 31000 && one > 0.05 && three < one * 0.05);
        assert(star_rx_carrier(&rx, 5, false));
    }
    /* A CTCSS tone is found and stays out of the sound. */
    uint16_t hundred = 1;
    while (star_ctcss_dhz(hundred) != 1000) hundred++;
    int n = receive(&rx, transmit(hundred), STAR_CHANNEL_RATE, 0, 60);
    assert(star_rx_tone_heard(&rx) == hundred);
    assert(tone_at(pcm + n - 16000, 16000, 100) < 0.01);
    /* Noise alone keeps the squelch shut. */
    for (int i = 0; i < 2 * 62464; i++) iq[i] = (int16_t)lrint(600 * gauss());
    star_rx_init(&rx);
    for (int i = 0; i + 512 <= 62464; i += 512) star_rx_process(&rx, iq + 2 * i, 512, STAR_CHANNEL_RATE, pcm, 34000);
    assert(!star_rx_carrier(&rx, 2, false));
    puts("ok");
    return 0;
}
