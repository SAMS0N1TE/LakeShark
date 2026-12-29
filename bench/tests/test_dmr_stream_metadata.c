/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "dmr_gen.h"
#include "star_dmr_ambe.h"
#include "star_dmr_stream.h"

#include <assert.h>
#include <stdio.h>

enum { FRAME_DIBITS = 288, SAMPLE_RATE = 15625, SYMBOL_RATE = 4800 };
static const star_dmr_channel_t channel = { STAR_DMR_MOBILE, 1, 9 };
static const star_dmr_call_t call = { .source = 0x812345, .destination = 0x923456 };
static uint8_t voice_frames[STAR_DMR_VOICE_FRAMES][STAR_DMR_CODEWORD_BYTES];

typedef struct {
    lap_p25_stats_t stats;
    unsigned sample, symbol;
    int delay[6];
    uint32_t flip;
} stream_fixture_t;

static void feed_burst(stream_fixture_t *fixture, const uint8_t *burst)
{
    static const int16_t levels[] = { 648, 1944, -648, -1944 };
    const unsigned end = fixture->symbol + FRAME_DIBITS;
    int16_t pcm[251];
    unsigned count = 0;
    for (; fixture->sample * SYMBOL_RATE < end * SAMPLE_RATE; ++fixture->sample) {
        const int sample = (int)fixture->sample - fixture->delay[(fixture->symbol / FRAME_DIBITS) % 6];
        const unsigned at = sample < 0 ? 0 : (unsigned)sample * SYMBOL_RATE / SAMPLE_RATE - fixture->symbol;
        int16_t hz = 0;
        if (burst && at >= 12u && at < STAR_DMR_SLOT_DIBITS) {
            unsigned dibit = at - 12u;
            hz = levels[(burst[dibit / 4u] >> (6u - 2u * (dibit % 4u))) & 3u];
        }
        pcm[count++] = hz;
        if (count == sizeof pcm / sizeof pcm[0]) {
            star_dmr_stream_push(pcm, count, &fixture->stats, NULL);
            count = 0;
        }
    }
    star_dmr_stream_push(pcm, count, &fixture->stats, NULL);
    fixture->symbol = end;
}

static void start(stream_fixture_t *fixture, bool have_header)
{
    const lap_p25_config_t cfg = { .nac = channel.colour_code | LAP_DMR_ANY_SLOT,
                                   .unit = LAP_DMR_RX | call.destination };
    *fixture = (stream_fixture_t){0};
    star_dmr_stream_reset(&cfg);
    feed_burst(fixture, NULL);
    if (have_header) {
        star_dmr_tx_t tx;
        uint8_t burst[STAR_DMR_BURST_BYTES];
        assert(star_dmr_tx_begin(&tx, &channel, &call, burst));
        feed_burst(fixture, burst);
    }
}

static void superframe(stream_fixture_t *fixture, const uint8_t block[9], bool privacy)
{
    static const uint8_t lcss[] = { DMR_LCSS_FIRST, DMR_LCSS_CONT, DMR_LCSS_CONT,
                                    DMR_LCSS_LAST, DMR_LCSS_SINGLE };
    uint32_t fragments[4];
    uint8_t burst[STAR_DMR_BURST_BYTES];
    dmr_emb_lc_encode(block, fragments);
    fragments[0] ^= fixture->flip;
    dmr_gen_voice_burst_ambe(burst, dmr_sync_pattern(DMR_SYNC_MS_VOICE), 0, 0, voice_frames);
    feed_burst(fixture, burst);
    for (unsigned i = 0; i < sizeof lcss; ++i) {
        const uint16_t emb = dmr_emb_encode(channel.colour_code, privacy, lcss[i]);
        const uint32_t fragment = i < 4u ? fragments[i] : 0;
        dmr_gen_voice_burst_ambe(burst, NULL, emb, fragment, voice_frames);
        feed_burst(fixture, burst);
    }
}

int main(void)
{
    const int parameters[9] = { 124 };
    star_dmr_codeword_t frame;
    assert(star_dmr_ambe_pack(parameters, &frame));
    for (unsigned i = 0; i < STAR_DMR_VOICE_FRAMES; ++i)
        for (unsigned j = 0; j < STAR_DMR_CODEWORD_BYTES; ++j)
            voice_frames[i][j] = frame.bytes[j];

    const uint8_t alias[] = { DMR_FLCO_TA_HEADER, 0, 0x4a, 'B', 'e', 'n', 'c', 'h', 0 };
    const uint8_t gps[] = { DMR_FLCO_GPS, 0, 0x03, 0x52, 0x71, 0x90, 0x12, 0x34, 0x56 };
    const dmr_lc_t lc = { .source = call.source, .destination = call.destination };
    uint8_t voice[12];
    dmr_gen_lc_bits(&lc, voice);

    /* A delayed sync burst and an isolated late embedded burst must
     * not cost a superframe on the timer-driven SX input. */
    stream_fixture_t fixture;
    const lap_p25_config_t fixed = { .nac = channel.colour_code | LAP_DMR_ANY_SLOT,
        .unit = LAP_DMR_RX | LAP_P25_RX_FIXED_CLOCK | call.destination };
    for (unsigned late = 0; late < 6; ++late) {
        fixture = (stream_fixture_t){0};
        star_dmr_stream_reset(&fixed);
        feed_burst(&fixture, NULL);
        star_dmr_tx_t tx;
        uint8_t header[STAR_DMR_BURST_BYTES];
        assert(star_dmr_tx_begin(&tx, &channel, &call, header));
        feed_burst(&fixture, header);
        fixture.delay[(2 + late) % 6] = 3; /* 192 us at 15625 Hz */
        superframe(&fixture, voice, false);
        assert(fixture.stats.frames == 18 && fixture.stats.errors == 0);
        assert(fixture.stats.unit == call.source && fixture.stats.hdu == call.destination);
    }

    /* A single damaged column parity bit must not drop the call at E
     * and force the next four voice bursts to wait for late entry. */
    start(&fixture, true);
    fixture.flip = UINT32_C(1) << 24;
    superframe(&fixture, voice, false);
    fixture.flip = 0;
    superframe(&fixture, voice, false);
    assert(fixture.stats.frames == 36 && !fixture.stats.muted && !fixture.stats.errors);

    start(&fixture, true);
    superframe(&fixture, alias, false);
    assert(fixture.stats.frames == 18 && fixture.stats.errors == 0);
    superframe(&fixture, gps, false);
    superframe(&fixture, voice, false);
    assert(fixture.stats.frames == 54 && fixture.stats.errors == 0);
    assert(fixture.stats.unit == call.source && fixture.stats.hdu == call.destination);

    start(&fixture, false);
    superframe(&fixture, alias, false);
    superframe(&fixture, gps, false);
    assert(fixture.stats.frames == 0);
    superframe(&fixture, voice, false);
    assert(fixture.stats.frames == 6 && fixture.stats.errors == 0);
    assert(fixture.stats.unit == call.source && fixture.stats.hdu == call.destination);

    start(&fixture, true);
    superframe(&fixture, alias, true);
    superframe(&fixture, voice, false);
    assert(fixture.stats.frames == 3 && fixture.stats.muted == 11);

    /* The same group and unit identities must work through both a full
     * header and embedded late entry. PF and privacy still suppress them. */
    for (unsigned unit = 0; unit < 2; ++unit) {
        for (unsigned protection = 0; protection < 3; ++protection) {
            dmr_lc_t vendor = lc;
            vendor.fid = 0x10;
            vendor.flco = unit ? DMR_FLCO_UNIT_VOICE : DMR_FLCO_GROUP_VOICE;
            vendor.protect_flag = protection == 1;
            vendor.service_options = protection == 2 ? 0x40 : 0;
            dmr_gen_lc_bits(&vendor, voice);
            for (unsigned full = 0; full < 2; ++full) {
                start(&fixture, false);
                if (full) {
                    uint8_t header[STAR_DMR_BURST_BYTES];
                    dmr_gen_burst(header, dmr_sync_pattern(DMR_SYNC_MS_DATA),
                                  channel.colour_code, 1, &vendor);
                    feed_burst(&fixture, header);
                }
                superframe(&fixture, voice, false);
                assert(fixture.stats.frames == (protection ? 0u : full ? 18u : 6u));
                assert(fixture.stats.unit == call.source && fixture.stats.hdu == call.destination);
            }
        }
    }

    puts("PASS: StarLight DMR embedded metadata continuity and clear voice gating");
    return 0;
}
