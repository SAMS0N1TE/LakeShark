/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr.h"
#include "star_dmr_ambe.h"

#include "ambe_vcw.h"
#include "dmr.h"
#include "dmr_gen.h"
#include "dmr_reference_vectors.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t burst_t[STAR_DMR_BURST_BYTES];
enum { HEADER, VOICE_A, VOICE_B, VOICE_C, VOICE_D, VOICE_E, VOICE_F, TERMINATOR };
static const star_dmr_call_t group = { .source = 0x123456, .destination = 91 };
static const star_dmr_call_t unit = { .source = 0x654321, .destination = 0x102030, .individual = true };
static const int speech[STAR_DMR_VOICE_FRAMES][9] = {
    { 22, 15, 20, 159, 48, 3, 4, 7, 5 },
    { 25, 13, 19, 163, 47, 4, 6, 6, 5 },
    { 29, 17, 18, 173, 50, 3, 7, 5, 4 },
};
static const uint8_t sync_voice[4][6] = {
    {0x7f, 0x7d, 0x5d, 0xd5, 0x7d, 0xfd},
    {0x75, 0x5f, 0xd7, 0xdf, 0x75, 0xf7},
    {0x5d, 0x57, 0x7f, 0x77, 0x57, 0xff},
    {0x7d, 0xff, 0xd5, 0xf5, 0x5d, 0x5f},
};

static void encoded_frames(star_dmr_codeword_t frames[STAR_DMR_VOICE_FRAMES])
{
    for (unsigned i = 0; i < STAR_DMR_VOICE_FRAMES; i++)
        assert(star_dmr_ambe_pack(speech[i], &frames[i]));
}

static void bit_flip(uint8_t *buffer, unsigned bit)
{
    buffer[bit / 8u] ^= (uint8_t)(0x80u >> (bit & 7u));
}

static unsigned bit_at(const uint8_t *buffer, unsigned bit)
{
    return (buffer[bit / 8u] >> (7u - bit % 8u)) & 1u;
}

static void check_call(const star_dmr_event_t *event, const star_dmr_call_t *call)
{
    assert(event->call.source == call->source && event->call.destination == call->destination);
    assert(event->call.individual == call->individual);
}

static void make_call(const star_dmr_channel_t *channel, const star_dmr_call_t *call,
                      burst_t bursts[8])
{
    star_dmr_tx_t transmitter = {0};
    star_dmr_codeword_t frames[STAR_DMR_VOICE_FRAMES];
    encoded_frames(frames);
    assert(star_dmr_tx_begin(&transmitter, channel, call, bursts[HEADER]));
    for (unsigned i = VOICE_A; i <= VOICE_F; i++) {
        assert(star_dmr_tx_voice(&transmitter, frames, bursts[i]));
        /* Vary payload order to exercise both halves of codeword two. */
        const star_dmr_codeword_t first = frames[0];
        frames[0] = frames[1];
        frames[1] = frames[2];
        frames[2] = first;
    }
    assert(star_dmr_tx_end(&transmitter, bursts[TERMINATOR]));
    assert(!star_dmr_tx_end(&transmitter, bursts[TERMINATOR]));
    assert(!star_dmr_tx_voice(&transmitter, frames, bursts[VOICE_F]));
}

static void test_reference_lc_and_sync(void)
{
    const star_dmr_channel_t channels[] = {
        { STAR_DMR_MOBILE, 1, 0 }, { STAR_DMR_BASE, 2, 5 },
        { STAR_DMR_DIRECT, 1, 10 }, { STAR_DMR_DIRECT, 2, 15 },
    };
    for (unsigned c = 0; c < sizeof(channels) / sizeof(channels[0]); c++) {
        const star_dmr_channel_t *channel = &channels[c];
        burst_t bursts[8];
        make_call(channel, &group, bursts);
        for (unsigned type = 1; type <= 2u; type++) {
            const uint8_t *burst = bursts[type == 1u ? HEADER : TERMINATOR];
            const uint8_t *reference = dmr_reference_lc[type - 1u].burst;
            const uint32_t slot = dmr_reference_slot[(channel->colour_code << 4) | type];
            for (unsigned i = 0; i < 98u; i++) {
                assert(bit_at(burst, i) == bit_at(reference, i));
                assert(bit_at(burst, 166u + i) == bit_at(reference, 166u + i));
            }
            for (unsigned i = 0; i < 10u; i++) {
                assert(bit_at(burst, 98u + i) == ((slot >> (19u - i)) & 1u));
                assert(bit_at(burst, 156u + i) == ((slot >> (9u - i)) & 1u));
            }
            for (unsigned i = 0; i < 48u; i++)
                assert(bit_at(burst, 108u + i) == (bit_at(sync_voice[c], i) ^ (i % 2u == 0)));
        }
        for (unsigned i = 0; i < 48u; i++)
            assert(bit_at(bursts[VOICE_A], 108u + i) == bit_at(sync_voice[c], i));

        /* Correctable sync and BPTC hits in a checked full LC. */
        for (unsigned i = 0; i < 5u; i++) bit_flip(bursts[HEADER], 109u + i * 4u);
        bit_flip(bursts[HEADER], 83);
        star_dmr_rx_t receiver;
        star_dmr_event_t event;
        assert(star_dmr_rx_init(&receiver, channel));
        assert(star_dmr_rx_burst(&receiver, bursts[HEADER], &event) == STAR_DMR_START);
        check_call(&event, &group);
        assert(star_dmr_rx_burst(&receiver, bursts[TERMINATOR], &event) == STAR_DMR_END);
        check_call(&event, &group);
    }
}

static void test_voice_payload_and_cadence(void)
{
    const star_dmr_channel_t channel = { STAR_DMR_DIRECT, 2, 12 };
    burst_t bursts[8];
    make_call(&channel, &unit, bursts);
    star_dmr_codeword_t frames[STAR_DMR_VOICE_FRAMES];
    encoded_frames(frames);
    star_dmr_rx_t receiver;
    star_dmr_event_t event;
    assert(star_dmr_rx_init(&receiver, &channel));
    assert(star_dmr_rx_burst(&receiver, bursts[HEADER], &event) == STAR_DMR_START);
    check_call(&event, &unit);
    for (unsigned cycle = 0; cycle < 2u; cycle++) {
        for (unsigned phase = 0; phase < 6u; phase++) {
            assert(star_dmr_rx_burst(&receiver, bursts[VOICE_A + phase], &event) == STAR_DMR_VOICE);
            assert(event.phase == phase && event.first_voice == (cycle == 0u && phase == 0u));
            check_call(&event, &unit);
            for (unsigned i = 0; i < STAR_DMR_VOICE_FRAMES; i++)
                assert(memcmp(event.frames[i].bytes, frames[(phase + i) % 3u].bytes,
                              STAR_DMR_CODEWORD_BYTES) == 0);
        }
    }
    assert(star_dmr_rx_burst(&receiver, bursts[TERMINATOR], &event) == STAR_DMR_END);
    assert(star_dmr_rx_burst(&receiver, bursts[TERMINATOR], &event) == STAR_DMR_NONE);
    assert(star_dmr_rx_burst(&receiver, bursts[VOICE_A], &event) == STAR_DMR_NONE);
}

static void test_clear_gate_and_late_entry(void)
{
    const star_dmr_channel_t channel = { STAR_DMR_MOBILE, 1, 7 };
    burst_t bursts[8], other[8], synthetic;
    make_call(&channel, &group, bursts);
    make_call(&channel, &unit, other);
    star_dmr_event_t event = { .phase = 99 };
    star_dmr_rx_t receiver;
    assert(star_dmr_rx_init(&receiver, &channel));
    for (unsigned i = VOICE_A; i < VOICE_E; i++)
        assert(star_dmr_rx_burst(&receiver, bursts[i], &event) == STAR_DMR_NONE);
    assert(event.phase == 99);
    assert(star_dmr_rx_burst(&receiver, bursts[VOICE_E], &event) == STAR_DMR_VOICE);
    assert(event.phase == 4 && event.first_voice);
    assert(star_dmr_rx_burst(&receiver, bursts[VOICE_F], &event) == STAR_DMR_VOICE);
    check_call(&event, &group);

    /* Invalid traffic indicators are represented by signalling on fake payloads. */
    dmr_lc_t marker = { .source = group.source, .destination = group.destination };
    for (unsigned flag = 0; flag < 4u; flag++) {
        marker.service_options = flag == 0u ? 0x40u : 0u;
        marker.protect_flag = flag == 1u;
        marker.fid = flag == 2u ? 0x10u : 0u;
        marker.flco = flag == 3u ? 4u : DMR_FLCO_GROUP_VOICE;
        dmr_gen_burst(synthetic, dmr_sync_pattern(DMR_SYNC_MS_DATA), channel.colour_code, 1, &marker);
        assert(star_dmr_rx_burst(&receiver, bursts[HEADER], &event) == STAR_DMR_START);
        /* FID alone never marks an otherwise clear group call protected. */
        if (flag == 2u) {
            assert(star_dmr_rx_burst(&receiver, synthetic, &event) == STAR_DMR_START);
            assert(star_dmr_rx_burst(&receiver, bursts[VOICE_A], &event) == STAR_DMR_VOICE);
            check_call(&event, &group);
        } else {
            assert(star_dmr_rx_burst(&receiver, synthetic, &event) == STAR_DMR_NONE);
            assert(star_dmr_rx_burst(&receiver, bursts[VOICE_A], &event) == STAR_DMR_NONE);
        }
    }

    uint8_t lc[12];
    dmr_gen_lc_signed(dmr_reference_lc[0].lc, 1, lc);
    lc[10] ^= 0x20u; /* Intact BPTC with a bad RS byte. */
    dmr_gen_data_burst(synthetic, dmr_sync_pattern(DMR_SYNC_MS_DATA), channel.colour_code, 1, lc);
    assert(star_dmr_rx_burst(&receiver, synthetic, &event) == STAR_DMR_NONE);
    dmr_gen_voice_burst(synthetic, NULL, dmr_emb_encode(channel.colour_code, true, DMR_LCSS_FIRST), 0, 4);
    assert(star_dmr_rx_burst(&receiver, bursts[HEADER], &event) == STAR_DMR_START);
    assert(star_dmr_rx_burst(&receiver, bursts[VOICE_A], &event) == STAR_DMR_VOICE);
    assert(star_dmr_rx_burst(&receiver, synthetic, &event) == STAR_DMR_NONE);
    assert(star_dmr_rx_burst(&receiver, bursts[VOICE_C], &event) == STAR_DMR_NONE);

    assert(star_dmr_rx_burst(&receiver, bursts[HEADER], &event) == STAR_DMR_START);
    assert(star_dmr_rx_burst(&receiver, bursts[VOICE_A], &event) == STAR_DMR_VOICE);
    for (unsigned i = VOICE_B; i < VOICE_E; i++)
        assert(star_dmr_rx_burst(&receiver, other[i], &event) == STAR_DMR_VOICE);
    assert(star_dmr_rx_burst(&receiver, other[VOICE_E], &event) == STAR_DMR_NONE);
    assert(star_dmr_rx_burst(&receiver, other[VOICE_F], &event) == STAR_DMR_NONE);
    assert(star_dmr_rx_burst(&receiver, other[TERMINATOR], &event) == STAR_DMR_NONE);

    assert(star_dmr_rx_burst(&receiver, bursts[HEADER], &event) == STAR_DMR_START);
    star_dmr_rx_gap(&receiver);
    assert(star_dmr_rx_burst(&receiver, bursts[VOICE_A], &event) == STAR_DMR_NONE);
    assert(star_dmr_rx_burst(&receiver, bursts[VOICE_C], &event) == STAR_DMR_NONE);
}

static star_dmr_event_kind_t push_slot(star_dmr_dmo_rx_t *receiver, const uint8_t *burst,
                                       star_dmr_event_t *event)
{
    uint8_t symbols[STAR_DMR_BURST_DIBITS];
    star_dmr_burst_to_dibits(burst, symbols);
    star_dmr_event_kind_t result = STAR_DMR_NONE;
    for (unsigned i = 0; i < STAR_DMR_SLOT_DIBITS; i++) {
        const uint8_t symbol = i < STAR_DMR_BURST_DIBITS ? symbols[i] : 0;
        const star_dmr_event_kind_t read = star_dmr_dmo_rx_dibit(receiver, symbol, event);
        if (read != STAR_DMR_NONE) {
            assert(result == STAR_DMR_NONE && i == STAR_DMR_BURST_DIBITS - 1u);
            result = read;
        }
    }
    return result;
}

static void test_direct_stream(void)
{
    const star_dmr_channel_t first = { STAR_DMR_DIRECT, 1, 3 };
    const star_dmr_channel_t second = { STAR_DMR_DIRECT, 2, 3 };
    burst_t a[8], b[8], empty = {0};
    star_dmr_dmo_rx_t receiver;
    star_dmr_event_t event;
    make_call(&first, &group, a);
    make_call(&second, &unit, b);
    assert(star_dmr_dmo_rx_init(&receiver, &second));
    for (unsigned i = 0; i < 17u; i++)
        assert(star_dmr_dmo_rx_dibit(&receiver, i % 4u, &event) == STAR_DMR_NONE);
    const star_dmr_event_kind_t wanted[8] = {
        STAR_DMR_START, STAR_DMR_VOICE, STAR_DMR_VOICE, STAR_DMR_VOICE,
        STAR_DMR_VOICE, STAR_DMR_VOICE, STAR_DMR_VOICE, STAR_DMR_END,
    };
    for (unsigned i = HEADER; i <= TERMINATOR; i++) {
        assert(push_slot(&receiver, a[i], &event) == STAR_DMR_NONE);
        assert(push_slot(&receiver, b[i], &event) == wanted[i]);
        check_call(&event, &unit);
        assert(event.channel.slot == 2u);
    }

    assert(push_slot(&receiver, b[HEADER], &event) == STAR_DMR_START);
    assert(push_slot(&receiver, a[HEADER], &event) == STAR_DMR_NONE);
    assert(push_slot(&receiver, empty, &event) == STAR_DMR_NONE);
    assert(push_slot(&receiver, a[VOICE_A], &event) == STAR_DMR_NONE);
    assert(push_slot(&receiver, b[VOICE_B], &event) == STAR_DMR_NONE);
    assert(push_slot(&receiver, b[HEADER], &event) == STAR_DMR_START);
    assert(star_dmr_dmo_rx_dibit(&receiver, 4, &event) == STAR_DMR_NONE);
    assert(push_slot(&receiver, b[VOICE_A], &event) == STAR_DMR_NONE);
}

static void test_ambe_playback(void)
{
    const star_dmr_channel_t channel = { STAR_DMR_DIRECT, 2, 12 };
    star_dmr_codeword_t frames[STAR_DMR_VOICE_FRAMES], untouched;
    encoded_frames(frames);
    for (unsigned i = 0; i < STAR_DMR_VOICE_FRAMES; i++) {
        int indices[9], e0, e1;
        assert(ambe_vcw_decode(frames[i].bytes, indices, &e0, &e1) == 0);
        assert(memcmp(indices, speech[i], sizeof(indices)) == 0);
    }
    untouched = frames[0];
    const int bad[9] = { 22, 15, 20, 512, 48, 3, 4, 7, 5 };
    assert(!star_dmr_ambe_pack(bad, &frames[0]));
    assert(memcmp(untouched.bytes, frames[0].bytes, sizeof(untouched.bytes)) == 0);

    burst_t bursts[8];
    make_call(&channel, &group, bursts);
    star_dmr_rx_t receiver;
    star_dmr_event_t event;
    assert(star_dmr_rx_init(&receiver, &channel));
    assert(star_dmr_rx_burst(&receiver, bursts[HEADER], &event) == STAR_DMR_START);
    star_dmr_pcm_t pcm;
    star_dmr_pcm_reset(&pcm);
    int16_t samples[STAR_DMR_PCM_BURST_SAMPLES] = { 11 };
    assert(!star_dmr_pcm_decode(&pcm, &event, samples) && samples[0] == 11);
    assert(star_dmr_rx_burst(&receiver, bursts[VOICE_A], &event) == STAR_DMR_VOICE);
    assert(star_dmr_pcm_decode(&pcm, &event, samples));
    for (unsigned frame = 0; frame < STAR_DMR_VOICE_FRAMES; frame++) {
        bool audible = false;
        for (unsigned i = 0; i < STAR_DMR_PCM_FRAME_SAMPLES; i++)
            audible |= samples[frame * STAR_DMR_PCM_FRAME_SAMPLES + i] != 0;
        assert(audible);
    }

    /* A new first-voice event reinitializes synthesis, independently of
     * any preceding speech decoded in the slot. */
    int16_t again[STAR_DMR_PCM_BURST_SAMPLES];
    assert(star_dmr_pcm_decode(&pcm, &event, again));
    assert(memcmp(samples, again, sizeof(samples)) == 0);
}

int main(void)
{
    test_reference_lc_and_sync();
    test_voice_payload_and_cadence();
    test_clear_gate_and_late_entry();
    test_direct_stream();
    test_ambe_playback();
    puts("PASS: StarLight DMR framing, clear receive, direct slot acquisition and AMBE+2 audio");
    return 0;
}
