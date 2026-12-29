#include "star_rx.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAU 6.28318530717958647692
#define IQ_BLOCK 2048
#define DISC_BLOCK 240
#define PCM_BLOCK 272

static int16_t discriminator(double hz)
{
    return (int16_t)lround(hz * 65536.0 / 31250.0);
}

static void iq_carrier(int16_t *iq, unsigned count, double carrier_hz,
                       double mod_hz, double deviation_hz, unsigned start)
{
    for (unsigned i = 0; i < count; ++i) {
        double t = (double)(start + i) / STAR_IQ_RATE;
        double p = TAU * carrier_hz * t;
        if (mod_hz)
            p -= deviation_hz / mod_hz * cos(TAU * mod_hz * t);
        iq[2 * i] = (int16_t)lround(16384.0 * cos(p));
        iq[2 * i + 1] = (int16_t)lround(16384.0 * sin(p));
    }
}

static void test_iq_discriminator(void)
{
    star_rx_t rx;
    int16_t iq[2 * IQ_BLOCK];
    int16_t disc[IQ_BLOCK / 8];

    star_rx_init(&rx);
    iq_carrier(iq, IQ_BLOCK, -1250.0, 0.0, 0.0, 0);
    assert(star_rx_disc(&rx, iq, IQ_BLOCK, disc, IQ_BLOCK / 8) == IQ_BLOCK / 8);
    for (unsigned i = 16; i < IQ_BLOCK / 8; ++i)
        assert(abs(disc[i] - discriminator(-1250.0)) <= 2);
    assert(rx.measured >= IQ_BLOCK / 8 - 1);
    assert(100u * rx.centered >= 98u * rx.measured);
    assert(fabsf(star_rx_power_db(&rx) + 6.0206f) < 0.15f);

    star_rx_init(&rx);
    iq_carrier(iq, IQ_BLOCK, 12500.0, 0.0, 0.0, 0);
    assert(star_rx_disc(&rx, iq, IQ_BLOCK, disc, IQ_BLOCK / 8) == IQ_BLOCK / 8);
    assert(100u * rx.centered < 6u * rx.measured);
    assert(star_rx_power_db(&rx) < -32.0f);
}

static void test_iq_voice_chunking(void)
{
    star_rx_t block, stream, discard;
    int16_t iq[2 * IQ_BLOCK];
    int16_t expected[PCM_BLOCK], actual[PCM_BLOCK], clipped[2];
    int peak = 0;

    star_rx_init(&block);
    star_rx_init(&stream);
    star_rx_init(&discard);
    for (unsigned start = 0; start < 12 * IQ_BLOCK; start += IQ_BLOCK) {
        iq_carrier(iq, IQ_BLOCK, 1600.0, 930.0, 1250.0, start);
        int n = star_rx_process(&block, iq, IQ_BLOCK, expected, PCM_BLOCK);
        int k = star_rx_process(&stream, iq, 7, actual, PCM_BLOCK);
        k += star_rx_process(&stream, iq + 14, 680, actual + k, PCM_BLOCK - k);
        k += star_rx_process(&stream, iq + 2 * 687, IQ_BLOCK - 687, actual + k, PCM_BLOCK - k);
        assert(star_rx_process(&discard, iq, IQ_BLOCK, clipped, 1) == 1);
        assert(clipped[0] == expected[0]);
        assert(n >= 262 && n <= 263 && n == k);
        assert(memcmp(expected, actual, n * sizeof(*expected)) == 0);
        for (int i = 0; i < n; ++i)
            if (abs(actual[i]) > peak)
                peak = abs(actual[i]);
    }
    assert(peak > 14000 && peak < 30000);
}

typedef struct {
    double energy, fundamental_sin, fundamental_cos, third_sin, third_cos;
    unsigned count;
    int peak;
} audio_measurement_t;

static void measure_sample(audio_measurement_t *m, int sample, double phase)
{
    m->energy += (double)sample * sample;
    m->fundamental_sin += sample * sin(phase);
    m->fundamental_cos += sample * cos(phase);
    m->third_sin += sample * sin(3 * phase);
    m->third_cos += sample * cos(3 * phase);
    ++m->count;
    if (abs(sample) > m->peak)
        m->peak = abs(sample);
}

static double third_harmonic(const audio_measurement_t *m)
{
    return hypot(m->third_sin, m->third_cos) / hypot(m->fundamental_sin, m->fundamental_cos);
}

static audio_measurement_t measure_fm_audio(unsigned hz, double deviation)
{
    star_rx_t rx;
    int16_t disc[DISC_BLOCK], pcm[PCM_BLOCK];
    audio_measurement_t m = {0};
    unsigned produced = 0;

    star_rx_init(&rx);
    for (unsigned start = 0; start < STAR_DISC_RATE; start += DISC_BLOCK) {
        unsigned count = STAR_DISC_RATE - start;
        if (count > DISC_BLOCK)
            count = DISC_BLOCK;
        for (unsigned i = 0; i < count; ++i) {
            double phase = TAU * hz * (start + i) / STAR_DISC_RATE;
            disc[i] = discriminator(900.0 + deviation * sin(phase));
        }
        int n = star_rx_process_fm(&rx, disc, count, pcm, PCM_BLOCK);
        for (int i = 0; i < n; ++i, ++produced) {
            if (produced >= STAR_PCM_RATE / 5u)
                measure_sample(&m, pcm[i], TAU * hz * produced / STAR_PCM_RATE);
        }
    }
    assert(produced == STAR_PCM_RATE);
    return m;
}

static void test_fm_audio_levels(void)
{
    audio_measurement_t quiet = measure_fm_audio(1000, 300.0);
    audio_measurement_t nominal = measure_fm_audio(650, 2500.0);
    audio_measurement_t overmod = measure_fm_audio(650, 5800.0);

    assert(sqrt(quiet.energy / quiet.count) > 3000.0);
    assert(sqrt(nominal.energy / nominal.count) > 20000.0);
    assert(overmod.peak >= 30000 && overmod.peak <= 31750);
    assert(third_harmonic(&nominal) < 0.02);
    assert(third_harmonic(&overmod) < 0.02);
}

static void test_ctcss(void)
{
    star_rx_t rx;
    int16_t disc[DISC_BLOCK], pcm[PCM_BLOCK];
    const uint16_t selection = 27; /* 159.8 Hz, next standard frequency at 162.2 Hz. */
    unsigned seen = 0;

    star_rx_init(&rx);
    assert(star_ctcss_dhz(0) == 0 && star_ctcss_dhz(1) == 670);
    assert(star_ctcss_dhz(selection) == 1598);
    for (unsigned start = 0; start < STAR_DISC_RATE; start += DISC_BLOCK) {
        for (unsigned i = 0; i < DISC_BLOCK; ++i) {
            double t = (double)(start + i) / STAR_DISC_RATE;
            disc[i] = discriminator(320.0 * sin(TAU * 159.9 * t)
                                    + 1250.0 * sin(TAU * 797.0 * t) + 925.0);
        }
        int n = star_rx_process_fm(&rx, disc, DISC_BLOCK, pcm, PCM_BLOCK);
        assert(n == 245 || n == 246);
        uint16_t heard = star_rx_ctcss_heard(&rx);
        if (heard) {
            assert(heard == selection);
            ++seen;
        }
    }
    assert(seen > 30);
    star_rx_tone_reset(&rx);
    assert(star_rx_tone_heard(&rx) == 0);
    assert(star_rx_process_fm(&rx, disc, DISC_BLOCK, NULL, 0) == 0);
    assert(star_rx_tone_heard(&rx) == 0);
}

static void feed_dcs(star_rx_t *rx, uint32_t word, unsigned amount)
{
    int16_t disc[DISC_BLOCK];
    for (unsigned start = 0; start < amount; start += DISC_BLOCK) {
        unsigned n = amount - start < DISC_BLOCK ? amount - start : DISC_BLOCK;
        for (unsigned i = 0; i < n; ++i) {
            double t = (double)(start + i) / STAR_DISC_RATE;
            unsigned bit = (unsigned)(t * 134.4 + 9.31) % 23;
            double dcs = (word >> bit) & 1u ? 450.0 : -450.0;
            disc[i] = discriminator(dcs + 800.0 * sin(TAU * 1021.0 * t) + 630.0);
        }
        star_rx_process_fm(rx, disc, n, NULL, 0);
    }
}

static void test_dcs(void)
{
    star_rx_t rx;
    const unsigned first_dcs = STAR_CTCSS_TONES + 1u;
    const uint32_t d023 = 0x763813u;

    assert(star_dcs_word(0023) == d023);
    star_rx_init(&rx);
    feed_dcs(&rx, d023, STAR_DISC_RATE);
    assert(star_tone_matches(first_dcs, star_rx_tone_heard(&rx)));
    assert(!star_tone_matches(first_dcs + 1u, star_rx_tone_heard(&rx)));
    assert(!star_tone_matches(first_dcs + STAR_DCS_COUNT, star_rx_tone_heard(&rx)));

    star_rx_tone_reset(&rx);
    feed_dcs(&rx, d023 ^ 0x7fffffu, STAR_DISC_RATE);
    assert(star_tone_matches(first_dcs + STAR_DCS_COUNT, star_rx_tone_heard(&rx)));
    assert(!star_tone_matches(first_dcs, star_rx_tone_heard(&rx)));
}

static void test_squelch_and_channels(void)
{
    star_squelch_t gate;
    star_squelch_init(&gate);
    assert(!star_squelch_update(&gate, -110.0f, 4, 0));
    assert(!star_squelch_update(&gate, -72.0f, 4, UINT32_MAX - 9u));
    assert(star_squelch_update(&gate, -72.0f, 4, 10));
    assert(star_squelch_update(&gate, -90.0f, 4, 11));
    assert(star_squelch_update(&gate, -120.0f, 4, 20));
    assert(!star_squelch_update(&gate, -120.0f, 4, 60));
    assert(star_squelch_update(&gate, -120.0f, 0, 60));

    assert(star_channel_hz(0) == 0);
    assert(star_channel_hz(1) == 446006250u);
    assert(star_channel_hz(16) == 446193750u);
    assert(star_channel_hz(17) == 0);
}

static void test_tx_chunking(void)
{
    star_tx_t block, stream;
    int16_t pcm[256];
    uint8_t expected[200], received[200];

    star_tx_init(&block, 12);
    star_tx_init(&stream, 12);
    star_tx_set_gain(&block, 1.25f);
    star_tx_set_gain(&stream, 1.25f);
    for (unsigned start = 0; start < 4 * 256; start += 256) {
        for (unsigned i = 0; i < 256; ++i)
            pcm[i] = (int16_t)lround(11000.0 * sin(TAU * 824.0 * (start + i) / STAR_PCM_RATE));

        assert(star_tx_push(&block, pcm, 256) == 256);
        assert(star_tx_pull(&block, expected, sizeof(expected)) == sizeof(expected));
        assert(star_tx_push(&stream, pcm, 131) == 131);
        assert(star_tx_pull(&stream, received, 7) == 7);
        assert(star_tx_push(&stream, pcm + 131, 125) == 125);
        assert(star_tx_pull(&stream, received + 7, sizeof(received) - 7) == sizeof(received) - 7);
        assert(memcmp(expected, received, sizeof(expected)) == 0);
    }
}

static void test_tx_baseband(void)
{
    star_tx_t tx;
    uint8_t packed[200];
    star_tx_init(&tx, 1);
    star_tx_set_gain(&tx, 0.0f);

    for (unsigned i = 0; i < 256; ++i)
        assert(star_tx_baseband(&tx, -0.6f));
    assert(star_tx_pull(&tx, packed, sizeof(packed)) == sizeof(packed));
    unsigned ones = 0;
    for (unsigned i = 0; i < sizeof(packed); ++i) {
        for (unsigned bit = 0; bit < 8; ++bit)
            ones += (packed[i] >> bit) & 1u;
    }
    assert(ones >= 319 && ones <= 323);
    assert(star_tx_pull(&tx, packed, sizeof(packed)) == 0);

    for (unsigned i = 0; i < STAR_TX_FIFO; ++i)
        assert(star_tx_baseband(&tx, 1.0f));
    int consumed = star_tx_push(&tx, NULL, STAR_TX_FIFO);
    assert(consumed > 0 && (unsigned)consumed < STAR_TX_FIFO);
    assert(!star_tx_baseband(&tx, 1.0f));
    assert(star_tx_pull(&tx, packed, sizeof(packed)) == sizeof(packed));
    assert(star_tx_baseband(&tx, 1.0f));
}

static void test_tx_overdrive(void)
{
    star_tx_t tx;
    int16_t pcm[256];
    uint8_t packed[200];
    audio_measurement_t m = {0};
    const unsigned hz = 625;
    unsigned symbols = 0;
    double ctcss_sin = 0.0, ctcss_cos = 0.0;

    star_tx_init(&tx, 13); /* 100 Hz CTCSS remains available under overload. */
    star_tx_set_gain(&tx, 5.0f);
    for (unsigned block = 0; block < 64; ++block) {
        for (unsigned i = 0; i < sizeof(pcm) / sizeof(pcm[0]); ++i) {
            unsigned sample = block * (sizeof(pcm) / sizeof(pcm[0])) + i;
            pcm[i] = (int16_t)lround(16000.0 * sin(TAU * hz * sample / STAR_PCM_RATE));
        }
        assert(star_tx_push(&tx, pcm, sizeof(pcm) / sizeof(pcm[0])) == sizeof(pcm) / sizeof(pcm[0]));
        assert(star_tx_pull(&tx, packed, sizeof(packed)) == sizeof(packed));
        for (unsigned bit = 0; bit < 8 * sizeof(packed); ++bit, ++symbols) {
            if (block < 14)
                continue;
            int sample = (packed[bit / 8] & (0x80u >> (bit % 8))) ? 1 : -1;
            measure_sample(&m, sample, TAU * hz * symbols / STAR_TX_RATE);
            double tone_phase = TAU * 100 * symbols / STAR_TX_RATE;
            ctcss_sin += sample * sin(tone_phase);
            ctcss_cos += sample * cos(tone_phase);
        }
    }
    double voice = 2 * hypot(m.fundamental_sin, m.fundamental_cos) / m.count;
    double tone = 2 * hypot(ctcss_sin, ctcss_cos) / m.count;
    assert(voice > 0.70 && voice < 0.82);
    assert(tone > 0.14 && tone < 0.16);
    assert(third_harmonic(&m) < 0.02);
}

static void test_tx_mic_start(uint16_t selection, bool impulse)
{
    enum { MUTE = 800, END_FADE = 1120, SAMPLES = 3200 };
    star_tx_t mic, tone, unguarded;
    uint8_t actual[1], expected[1], normal[1];
    unsigned bytes = 0;
    float ungated_peak = 0.f;
    float gated_peak = 0.f;

    star_tx_init(&mic, selection);
    star_tx_init(&tone, selection);
    star_tx_init(&unguarded, selection);
    star_tx_mic_start(&mic);
    for (unsigned i = 0; i < SAMPLES; ++i) {
        /* A large step near 33 ms and continuous voice across both ends of the fade. */
        int16_t pcm = (int16_t)lround(2700.0 * sin(TAU * 625 * i / STAR_PCM_RATE));
        if (impulse && i >= 528 && i < 740)
            pcm += 28000;
        else if (impulse && i >= 740 && i < MUTE)
            pcm -= 28000;

        assert(star_tx_push(&mic, &pcm, 1) == 1);
        assert(star_tx_push(&tone, NULL, 1) == 1);
        assert(star_tx_push(&unguarded, &pcm, 1) == 1);
        assert(mic.tone_phase == tone.tone_phase && mic.dcs_bit == tone.dcs_bit);
        assert(mic.last_voice == unguarded.last_voice);
        int n = star_tx_pull(&mic, actual, sizeof actual);
        assert(n == star_tx_pull(&tone, expected, sizeof expected));
        assert(n == star_tx_pull(&unguarded, normal, sizeof normal));
        bytes += (unsigned)n;
        if (i < MUTE) {
            assert(mic.last_deviation == tone.last_deviation);
            assert(!n || actual[0] == expected[0]);
            ungated_peak = fmaxf(ungated_peak, fabsf(unguarded.last_deviation - tone.last_deviation));
            gated_peak = fmaxf(gated_peak, fabsf(mic.last_deviation - tone.last_deviation));
        }
        if (!impulse && i >= MUTE && i < END_FADE) {
            float x = (i - MUTE + 1u) / (float)(END_FADE - MUTE);
            float gain = x * x * (3.f - 2.f * x);
            float expected_voice = gain * (unguarded.last_deviation - tone.last_deviation);
            assert(fabsf((mic.last_deviation - tone.last_deviation) - expected_voice) < 1e-6f);
        }
        if (i >= (impulse ? 2400u : END_FADE))
            assert(mic.last_deviation == unguarded.last_deviation);
    }
    assert((!impulse || ungated_peak > 0.65f) && gated_peak == 0.f);
    assert(!mic.mic_fade && bytes == SAMPLES * STAR_TX_RATE / STAR_PCM_RATE / 8);
    star_tx_init(&mic, selection);
    assert(!mic.mic_fade);
    star_tx_mic_start(&mic);
    assert(mic.mic_fade == END_FADE);
    if (impulse)
        printf("Mic startup tone %u: %.0f to %.0f Hz voice peak, %u bytes\n",
               selection, ungated_peak * STAR_TX_DEVIATION, gated_peak * STAR_TX_DEVIATION, bytes);
}

static void test_tx_tone_roundtrip(uint16_t selection)
{
    star_tx_t tx;
    star_rx_t rx;
    uint8_t packed[200];
    int16_t disc[250];

    star_tx_init(&tx, selection);
    star_rx_init(&rx);
    for (unsigned block = 0; block < 65; ++block) {
        assert(star_tx_push(&tx, NULL, 256) == 256);
        assert(star_tx_pull(&tx, packed, sizeof(packed)) == sizeof(packed));

        /* Integrate the ideal FSK deviation over receiver sample intervals.
           The 100000:15625 ratio is 32:5. */
        for (unsigned i = 0; i < sizeof(disc) / sizeof(disc[0]); ++i) {
            int deviation = 0;
            for (unsigned t = 32 * i; t < 32 * (i + 1); ++t) {
                unsigned bit = t / 5;
                deviation += packed[bit / 8] & (0x80u >> (bit % 8)) ? 1 : -1;
            }
            disc[i] = discriminator(2500.0 * deviation / 32.0);
        }
        star_rx_process_fm(&rx, disc, sizeof(disc) / sizeof(disc[0]), NULL, 0);
    }
    assert(star_tone_matches(selection, star_rx_tone_heard(&rx)));
}

int main(void)
{
    test_iq_discriminator();
    test_iq_voice_chunking();
    test_fm_audio_levels();
    test_ctcss();
    test_dcs();
    test_squelch_and_channels();
    test_tx_chunking();
    test_tx_baseband();
    test_tx_overdrive();
    test_tx_mic_start(0, true);
    test_tx_mic_start(0, false);
    test_tx_mic_start(13, true);
    test_tx_mic_start(STAR_CTCSS_TONES + 1u, true);
    test_tx_tone_roundtrip(15);
    test_tx_tone_roundtrip(STAR_CTCSS_TONES + 1u);
    puts("StarLight FM RF, tone and PCM checks passed");
    return 0;
}
