#include "ls_test.h"
#include "rtltcp_core.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK_SAMPLES 512u
#define BLOCK_US 2048

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return ~crc;
}

static int16_t *load_advert(size_t *samples)
{
    FILE *f = fopen(RTLTCP_ADVERT, "rb");
    LS_CHECK_MSG(f != NULL, "cannot open %s", RTLTCP_ADVERT);
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long bytes = ftell(f);
    fseek(f, 0, SEEK_SET);
    int16_t *iq = malloc((size_t)bytes);
    LS_CHECK(iq != NULL);
    LS_CHECK(fread(iq, 1, (size_t)bytes, f) == (size_t)bytes);
    fclose(f);
    *samples = (size_t)bytes / 2u;
    return iq;
}

static uint8_t *convert_advert(const int16_t *iq, size_t samples, int *final_shift, int *lowest_shift)
{
    uint8_t *out = malloc(samples);
    rtltcp_level_t level;
    rtltcp_level_reset(&level);
    int lowest = level.shift;
    for (size_t at = 0, block = 0; at < samples; at += BLOCK_SAMPLES, block++) {
        const size_t n = samples - at < BLOCK_SAMPLES ? samples - at : BLOCK_SAMPLES;
        rtltcp_iq16_to_u8(&level, (int64_t)block * BLOCK_US, iq + at, n, out + at);
        if (level.shift < lowest) lowest = level.shift;
    }
    *final_shift = level.shift;
    *lowest_shift = lowest;
    return out;
}

LS_CASE(header_is_the_rtl_tcp_dongle_info)
{
    uint8_t h[RTLTCP_HEADER_BYTES];
    rtltcp_header(h, RTLTCP_TUNER_R820T, 29);
    const uint8_t want[12] = { 'R', 'T', 'L', '0', 0, 0, 0, 5, 0, 0, 0, 29 };
    LS_CHECK(memcmp(h, want, 12) == 0);
    rtltcp_header(h, RTLTCP_TUNER_UNKNOWN, 0);
    const uint8_t none[12] = { 'R', 'T', 'L', '0', 0, 0, 0, 0, 0, 0, 0, 0 };
    LS_CHECK(memcmp(h, none, 12) == 0);
    rtltcp_header(h, 0x01020304u, 0xA0B0C0D0u);
    LS_EQ_UINT(h[4], 0x01);
    LS_EQ_UINT(h[7], 0x04);
    LS_EQ_UINT(h[8], 0xA0);
    LS_EQ_UINT(h[11], 0xD0);
}

typedef struct {
    rtltcp_command_t list[32];
    unsigned n;
} collected_t;

static void collect(void *ctx, const rtltcp_command_t *c)
{
    collected_t *out = ctx;
    if (out->n < 32) out->list[out->n++] = *c;
}

static const uint8_t SESSION[] = {
    0x02, 0x00, 0x1F, 0x40, 0x00,
    0x01, 0x19, 0xDD, 0x18, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x01,
    0x04, 0x00, 0x00, 0x01, 0x2C,
    0x05, 0xFF, 0xFF, 0xFF, 0xFB,
    0x08, 0x00, 0x00, 0x00, 0x00,
    0x0E, 0x00, 0x00, 0x00, 0x01,
};

static void expect_session(const collected_t *c)
{
    LS_EQ_UINT(c->n, 7);
    if (c->n != 7) return;
    LS_EQ_UINT(c->list[0].id, RTLTCP_SET_SAMPLE_RATE);
    LS_EQ_UINT(c->list[0].value, 2048000);
    LS_EQ_UINT(c->list[1].id, RTLTCP_SET_FREQUENCY);
    LS_EQ_UINT(c->list[1].value, 433920000);
    LS_EQ_UINT(c->list[2].id, RTLTCP_SET_GAIN_MODE);
    LS_EQ_UINT(c->list[3].id, RTLTCP_SET_GAIN);
    LS_EQ_UINT(c->list[3].value, 300);
    LS_EQ_UINT(c->list[4].id, RTLTCP_SET_PPM);
    LS_EQ_INT((int32_t)c->list[4].value, -5);
    LS_EQ_UINT(c->list[5].id, RTLTCP_SET_AGC_MODE);
    LS_EQ_UINT(c->list[6].id, RTLTCP_SET_BIAS_TEE);
}

LS_CASE(parser_reads_the_commands_a_client_sends)
{
    rtltcp_parser_t p;
    collected_t c = {0};
    rtltcp_parser_reset(&p);
    rtltcp_parse(&p, SESSION, sizeof(SESSION), collect, &c);
    expect_session(&c);
    LS_EQ_UINT(p.fill, 0);
}

LS_CASE(parser_does_not_care_where_tcp_cuts_the_stream)
{
    for (size_t chunk = 1; chunk <= 13; chunk++) {
        rtltcp_parser_t p;
        collected_t c = {0};
        rtltcp_parser_reset(&p);
        for (size_t at = 0; at < sizeof(SESSION); at += chunk) {
            const size_t n = sizeof(SESSION) - at < chunk ? sizeof(SESSION) - at : chunk;
            rtltcp_parse(&p, SESSION + at, n, collect, &c);
        }
        expect_session(&c);
        LS_EQ_UINT(p.fill, 0);
    }
}

LS_CASE(parser_holds_a_partial_command_until_it_completes)
{
    rtltcp_parser_t p;
    collected_t c = {0};
    rtltcp_parser_reset(&p);
    rtltcp_parse(&p, SESSION, 4, collect, &c);
    LS_EQ_UINT(c.n, 0);
    LS_EQ_UINT(p.fill, 4);
    rtltcp_parse(&p, SESSION + 4, 1, collect, &c);
    LS_EQ_UINT(c.n, 1);
    LS_EQ_UINT(p.fill, 0);
    rtltcp_parse(&p, SESSION + 5, 2, collect, &c);
    rtltcp_parser_reset(&p);
    LS_EQ_UINT(p.fill, 0);
    rtltcp_parse(&p, SESSION + 5, 5, collect, &c);
    LS_EQ_UINT(c.n, 2);
}

static rtltcp_action_t send(rtltcp_request_t *r, uint8_t id, uint32_t value)
{
    const rtltcp_command_t c = { id, value };
    return rtltcp_request_apply(r, &c);
}

LS_CASE(lr_source_takes_frequency_and_rate_and_ignores_the_tuner_commands)
{
    rtltcp_request_t r;
    rtltcp_request_init(&r, RTLTCP_SOURCE_LR, 433920000u, RTLTCP_LR_RATE_HZ);
    LS_EQ_UINT(send(&r, RTLTCP_SET_FREQUENCY, 868300000u), RTLTCP_ACT_TUNE);
    LS_EQ_UINT(r.hz, 868300000u);
    LS_EQ_UINT(send(&r, RTLTCP_SET_SAMPLE_RATE, 2048000u), RTLTCP_ACT_RATE);
    LS_EQ_UINT(r.rate_hz, 2048000u);
    LS_EQ_UINT(send(&r, RTLTCP_SET_GAIN_MODE, 1), RTLTCP_ACT_IGNORED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_GAIN, 300), RTLTCP_ACT_IGNORED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_PPM, 12), RTLTCP_ACT_IGNORED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_AGC_MODE, 1), RTLTCP_ACT_IGNORED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_DIRECT_SAMPLING, 2), RTLTCP_ACT_IGNORED);
    LS_EQ_UINT(send(&r, 0x7f, 1), RTLTCP_ACT_IGNORED);
    LS_CHECK(!r.gain_manual);
    LS_EQ_INT(r.ppm, 0);
    LS_EQ_UINT(r.applied, 2);
    LS_EQ_UINT(r.ignored, 6);
    LS_EQ_UINT(r.refused, 0);
}

LS_CASE(lr_source_refuses_what_the_chip_cannot_reach)
{
    rtltcp_request_t r;
    rtltcp_request_init(&r, RTLTCP_SOURCE_LR, 433920000u, RTLTCP_LR_RATE_HZ);
    LS_EQ_UINT(send(&r, RTLTCP_SET_FREQUENCY, 98500000u), RTLTCP_ACT_REFUSED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_FREQUENCY, 103999999u), RTLTCP_ACT_REFUSED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_FREQUENCY, 104000000u), RTLTCP_ACT_TUNE);
    LS_EQ_UINT(send(&r, RTLTCP_SET_FREQUENCY, 2740000000u), RTLTCP_ACT_TUNE);
    LS_EQ_UINT(send(&r, RTLTCP_SET_FREQUENCY, 2740000001u), RTLTCP_ACT_REFUSED);
    LS_EQ_UINT(r.hz, 2740000000u);
    LS_EQ_UINT(send(&r, RTLTCP_SET_SAMPLE_RATE, 7999), RTLTCP_ACT_REFUSED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_SAMPLE_RATE, 3200001), RTLTCP_ACT_REFUSED);
    LS_EQ_UINT(r.rate_hz, RTLTCP_LR_RATE_HZ);
    LS_EQ_UINT(send(&r, RTLTCP_SET_SAMPLE_RATE, 8000), RTLTCP_ACT_RATE);
    LS_EQ_UINT(send(&r, RTLTCP_SET_SAMPLE_RATE, 3200000), RTLTCP_ACT_RATE);
    LS_EQ_UINT(r.refused, 5);
}

LS_CASE(rtl_source_passes_gain_ppm_and_the_usable_rates_through)
{
    rtltcp_request_t r;
    rtltcp_request_init(&r, RTLTCP_SOURCE_RTL, 100000000u, 2048000u);
    LS_EQ_UINT(send(&r, RTLTCP_SET_GAIN_MODE, 1), RTLTCP_ACT_GAIN);
    LS_CHECK(r.gain_manual);
    LS_EQ_UINT(send(&r, RTLTCP_SET_GAIN, 496), RTLTCP_ACT_GAIN);
    LS_EQ_INT(r.gain_tenths, 496);
    LS_EQ_INT(r.gain_index, -1);
    LS_EQ_UINT(send(&r, RTLTCP_SET_GAIN_INDEX, 7), RTLTCP_ACT_GAIN);
    LS_EQ_INT(r.gain_index, 7);
    LS_EQ_UINT(send(&r, RTLTCP_SET_GAIN_MODE, 0), RTLTCP_ACT_GAIN);
    LS_CHECK(!r.gain_manual);
    LS_EQ_UINT(send(&r, RTLTCP_SET_PPM, (uint32_t)-12), RTLTCP_ACT_PPM);
    LS_EQ_INT(r.ppm, -12);
    LS_EQ_UINT(send(&r, RTLTCP_SET_FREQUENCY, 98500000u), RTLTCP_ACT_TUNE);
    LS_EQ_UINT(send(&r, RTLTCP_SET_FREQUENCY, 1900000000u), RTLTCP_ACT_REFUSED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_SAMPLE_RATE, 250000), RTLTCP_ACT_RATE);
    LS_EQ_UINT(send(&r, RTLTCP_SET_SAMPLE_RATE, 500000), RTLTCP_ACT_REFUSED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_SAMPLE_RATE, 3200000), RTLTCP_ACT_RATE);
    LS_EQ_UINT(send(&r, RTLTCP_SET_SAMPLE_RATE, 3200001), RTLTCP_ACT_REFUSED);
    LS_EQ_UINT(r.rate_hz, 3200000u);
    LS_EQ_UINT(send(&r, RTLTCP_SET_BIAS_TEE, 1), RTLTCP_ACT_IGNORED);
    LS_EQ_UINT(send(&r, RTLTCP_SET_IF_GAIN, 0x00010005), RTLTCP_ACT_IGNORED);
}

LS_CASE(recorded_advert_converts_to_the_reference_bytes)
{
    size_t samples = 0;
    int16_t *iq = load_advert(&samples);
    if (!iq) return;
    LS_EQ_UINT(samples, 300000);
    int final_shift = 0, lowest = 0;
    uint8_t *u8 = convert_advert(iq, samples, &final_shift, &lowest);
    LS_EQ_UINT(crc32_update(0, u8, samples), 0xb5a95727u);
    LS_EQ_INT(final_shift, 6);
    LS_EQ_INT(lowest, 6);
    free(u8);
    free(iq);
}

LS_CASE(conversion_keeps_the_centre_and_rarely_hits_the_rail)
{
    size_t samples = 0;
    int16_t *iq = load_advert(&samples);
    if (!iq) return;
    int final_shift = 0, lowest = 0;
    uint8_t *u8 = convert_advert(iq, samples, &final_shift, &lowest);
    long sum = 0;
    size_t rail = 0;
    for (size_t i = 0; i < samples; i++) {
        sum += u8[i];
        if (u8[i] == 0 || u8[i] == 255) rail++;
    }
    LS_CHECK(rail * 200u < samples);
    LS_NEAR((double)sum / (double)samples, 128.0, 3.0);
    free(u8);
    free(iq);
}

LS_CASE(level_follows_the_signal_down_at_once_and_up_after_a_pause)
{
    rtltcp_level_t level;
    int16_t loud[BLOCK_SAMPLES], quiet[BLOCK_SAMPLES];
    uint8_t out[BLOCK_SAMPLES];
    for (unsigned i = 0; i < BLOCK_SAMPLES; i++) {
        loud[i] = (int16_t)((i & 1u) ? 20000 : -20000);
        quiet[i] = (int16_t)((i & 1u) ? 40 : -40);
    }
    rtltcp_level_reset(&level);
    LS_EQ_INT(level.shift, 8);
    int64_t now = 0;
    for (int k = 0; k < 4; k++, now += BLOCK_US) rtltcp_iq16_to_u8(&level, now, quiet, BLOCK_SAMPLES, out);
    LS_EQ_INT(level.shift, 8);
    for (; now < 400000; now += BLOCK_US) rtltcp_iq16_to_u8(&level, now, quiet, BLOCK_SAMPLES, out);
    LS_CHECK(level.shift < 8);
    LS_CHECK(level.shift >= 1);
    const int quiet_shift = level.shift;
    rtltcp_iq16_to_u8(&level, now, loud, BLOCK_SAMPLES, out);
    LS_EQ_INT(level.shift, 8);
    LS_CHECK(level.shift > quiet_shift);
    LS_EQ_UINT(out[0], 128 - 79);
    LS_EQ_UINT(out[1], 128 + 78);
}

LS_CASE(conversion_clamps_full_scale_samples)
{
    rtltcp_level_t level;
    int16_t iq[4] = { 32767, -32768, 0, 1 };
    uint8_t out[4];
    rtltcp_level_reset(&level);
    level.shift = 0;
    rtltcp_iq16_to_u8(&level, 0, iq, 4, out);
    LS_EQ_UINT(out[0], 255);
    LS_EQ_UINT(out[1], 0);
    LS_EQ_UINT(out[2], 128);
    LS_EQ_UINT(out[3], 128);
    LS_EQ_INT(level.shift, 8);
    level.shift = 0;
    int16_t small[2] = { 1, -1 };
    rtltcp_iq16_to_u8(&level, 0, small, 2, out);
    LS_EQ_UINT(out[0], 129);
    LS_EQ_UINT(out[1], 127);
}

static uint8_t *run_resampler(const uint8_t *in, size_t bytes, uint32_t out_hz, size_t chunk, size_t *out_bytes)
{
    rtltcp_resampler_t r;
    rtltcp_resampler_init(&r, RTLTCP_LR_RATE_HZ, out_hz);
    const size_t cap = rtltcp_resample_capacity(bytes, RTLTCP_LR_RATE_HZ, out_hz);
    uint8_t *out = malloc(cap);
    size_t used = 0;
    for (size_t at = 0; at < bytes; at += chunk) {
        const size_t n = bytes - at < chunk ? bytes - at : chunk;
        used += rtltcp_resample(&r, in + at, n, out + used);
    }
    LS_CHECK(used <= cap);
    *out_bytes = used;
    return out;
}

static void check_resampled(const uint8_t *u8, size_t samples, uint32_t out_hz, size_t want_bytes, uint32_t want_crc)
{
    size_t got = 0;
    uint8_t *whole = run_resampler(u8, samples, out_hz, samples, &got);
    LS_EQ_UINT(got, want_bytes);
    LS_EQ_UINT(crc32_update(0, whole, got), want_crc);
    size_t sizes[3] = { 2, 998, 4096 };
    for (int s = 0; s < 3; s++) {
        size_t n = 0;
        uint8_t *piece = run_resampler(u8, samples, out_hz, sizes[s], &n);
        LS_EQ_UINT(n, got);
        LS_CHECK(n == got && memcmp(piece, whole, got) == 0);
        free(piece);
    }
    free(whole);
}

LS_CASE(recorded_advert_resamples_to_the_rates_clients_ask_for)
{
    size_t samples = 0;
    int16_t *iq = load_advert(&samples);
    if (!iq) return;
    int final_shift = 0, lowest = 0;
    uint8_t *u8 = convert_advert(iq, samples, &final_shift, &lowest);
    check_resampled(u8, samples, 250000u, 600000, 0x1fd5d7efu);
    check_resampled(u8, samples, 2048000u, 4915200, 0x243e8e93u);
    check_resampled(u8, samples, 62500u, 150000, 0x91db3cb4u);
    free(u8);
    free(iq);
}

LS_CASE(the_native_rate_is_copied_untouched)
{
    uint8_t in[64], out[64];
    for (unsigned i = 0; i < sizeof(in); i++) in[i] = (uint8_t)(i * 7u);
    rtltcp_resampler_t r;
    rtltcp_resampler_init(&r, RTLTCP_LR_RATE_HZ, RTLTCP_LR_RATE_HZ);
    LS_EQ_UINT(rtltcp_resample(&r, in, sizeof(in), out), sizeof(in));
    LS_CHECK(memcmp(in, out, sizeof(in)) == 0);
    LS_EQ_UINT(rtltcp_resample(&r, in, 7, out), 6);
}

static double tone_step(uint32_t out_hz, double tone_hz)
{
    const size_t pairs = 20000;
    uint8_t *in = malloc(pairs * 2);
    for (size_t k = 0; k < pairs; k++) {
        const double ph = 2.0 * M_PI * tone_hz * (double)k / (double)RTLTCP_LR_RATE_HZ;
        in[2 * k] = (uint8_t)lrint(128.0 + 100.0 * cos(ph));
        in[2 * k + 1] = (uint8_t)lrint(128.0 + 100.0 * sin(ph));
    }
    size_t n = 0;
    uint8_t *out = run_resampler(in, pairs * 2, out_hz, 1024, &n);
    double sum = 0;
    size_t count = 0;
    for (size_t k = 200; k + 1 < n / 2 - 200; k++) {
        const double i0 = out[2 * k] - 128.0, q0 = out[2 * k + 1] - 128.0;
        const double i1 = out[2 * k + 2] - 128.0, q1 = out[2 * k + 3] - 128.0;
        sum += atan2(i0 * q1 - q0 * i1, i0 * i1 + q0 * q1);
        count++;
    }
    free(in);
    free(out);
    return sum / (double)count * (double)out_hz / (2.0 * M_PI);
}

LS_CASE(a_tone_keeps_its_frequency_at_every_output_rate)
{
    LS_NEAR(tone_step(250000u, 20000.0), 20000.0, 400.0);
    LS_NEAR(tone_step(1024000u, 20000.0), 20000.0, 400.0);
    LS_NEAR(tone_step(2048000u, -15000.0), -15000.0, 400.0);
    LS_NEAR(tone_step(3200000u, 30000.0), 30000.0, 600.0);
    LS_NEAR(tone_step(62500u, 10000.0), 10000.0, 400.0);
}

LS_CASE(output_never_outgrows_the_capacity)
{
    const uint32_t rates[] = { 8000, 62500, 125000, 250000, 1024000, 2048000, 2400000, 3200000 };
    for (unsigned r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
        for (size_t chunk = 2; chunk <= 4096; chunk = chunk * 3 + 2) {
            uint8_t *in = malloc(chunk);
            memset(in, 0x90, chunk);
            rtltcp_resampler_t rs;
            rtltcp_resampler_init(&rs, RTLTCP_LR_RATE_HZ, rates[r]);
            uint8_t *out = malloc(rtltcp_resample_capacity(chunk, RTLTCP_LR_RATE_HZ, rates[r]));
            for (int rep = 0; rep < 5; rep++)
                LS_CHECK(rtltcp_resample(&rs, in, chunk, out) <=
                         rtltcp_resample_capacity(chunk, RTLTCP_LR_RATE_HZ, rates[r]));
            free(in);
            free(out);
        }
    }
}

LS_CASE(the_mean_output_rate_matches_the_requested_rate)
{
    const uint32_t rates[] = { 8000, 62500, 250000, 1024000, 2048000, 2400000, 3200000 };
    uint8_t in[2000];
    memset(in, 128, sizeof(in));
    for (unsigned r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
        rtltcp_resampler_t rs;
        rtltcp_resampler_init(&rs, RTLTCP_LR_RATE_HZ, rates[r]);
        uint8_t *out = malloc(rtltcp_resample_capacity(sizeof(in), RTLTCP_LR_RATE_HZ, rates[r]));
        size_t total = 0;
        const int seconds = 4;
        const int passes = (int)((double)RTLTCP_LR_RATE_HZ * seconds / (sizeof(in) / 2u));
        for (int p = 0; p < passes; p++) total += rtltcp_resample(&rs, in, sizeof(in), out);
        LS_NEAR((double)total / 2.0 / seconds, (double)rates[r], (double)rates[r] * 0.0005 + 4.0);
        free(out);
    }
}

LS_CASE(the_ring_keeps_bytes_in_order_across_the_wrap)
{
    uint8_t store[64];
    rtltcp_ring_t ring;
    rtltcp_ring_init(&ring, store, sizeof(store));
    LS_CHECK(rtltcp_ring_space(&ring) == 64);
    LS_CHECK(rtltcp_ring_used(&ring) == 0);
    uint8_t in[41], out[64];
    uint32_t next_in = 0, next_out = 0;
    for (int round = 0; round < 200; round++) {
        const uint32_t put = 1u + (uint32_t)(round * 7) % 41u;
        for (uint32_t i = 0; i < put; i++) in[i] = (uint8_t)(next_in + i);
        if (rtltcp_ring_write(&ring, in, put)) next_in += put;
        const uint32_t want = 1u + (uint32_t)(round * 11) % 50u;
        const uint32_t got = rtltcp_ring_read(&ring, out, want);
        LS_CHECK(got <= want);
        for (uint32_t i = 0; i < got; i++) LS_CHECK(out[i] == (uint8_t)(next_out + i));
        next_out += got;
        LS_CHECK(rtltcp_ring_used(&ring) == next_in - next_out);
    }
    LS_CHECK(next_in > 64u * 10u);
}

LS_CASE(a_write_that_does_not_fit_is_refused_whole)
{
    uint8_t store[16];
    rtltcp_ring_t ring;
    rtltcp_ring_init(&ring, store, sizeof(store));
    uint8_t in[16];
    memset(in, 7, sizeof(in));
    LS_CHECK(rtltcp_ring_write(&ring, in, 10));
    LS_CHECK(!rtltcp_ring_write(&ring, in, 7));
    LS_CHECK(rtltcp_ring_used(&ring) == 10);
    LS_CHECK(rtltcp_ring_write(&ring, in, 6));
    LS_CHECK(rtltcp_ring_space(&ring) == 0);
    LS_CHECK(!rtltcp_ring_write(&ring, in, 1));
    uint8_t out[16];
    LS_CHECK(rtltcp_ring_read(&ring, out, 4) == 4);
    LS_CHECK(rtltcp_ring_space(&ring) == 4);
    rtltcp_ring_clear(&ring);
    LS_CHECK(rtltcp_ring_used(&ring) == 0);
    LS_CHECK(rtltcp_ring_read(&ring, out, 4) == 0);
}

LS_CASE(the_ring_carries_the_converted_capture_unchanged)
{
    size_t samples = 0;
    int16_t *iq = load_advert(&samples);
    int shift = 0, lowest = 0;
    uint8_t *u8 = convert_advert(iq, samples, &shift, &lowest);
    uint8_t store[4096];
    rtltcp_ring_t ring;
    rtltcp_ring_init(&ring, store, sizeof(store));
    uint32_t in_crc = 0, out_crc = 0;
    size_t sent = 0, got = 0;
    const size_t total = samples;
    uint8_t piece[777];
    while (got < total) {
        const size_t n = total - sent < 513 ? total - sent : 513;
        if (n && rtltcp_ring_write(&ring, u8 + sent, (uint32_t)n)) {
            in_crc = crc32_update(in_crc, u8 + sent, n);
            sent += n;
        }
        const uint32_t r = rtltcp_ring_read(&ring, piece, sizeof(piece) / 2u + (uint32_t)(sent % 300u));
        out_crc = crc32_update(out_crc, piece, r);
        got += r;
    }
    LS_CHECK(got == total);
    LS_CHECK(in_crc == out_crc);
    free(u8);
    free(iq);
}
