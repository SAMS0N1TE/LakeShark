/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr_stream.h"
#include "star_dmr_ambe.h"

#include "dmr_gen.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HEADER, VOICE_A, VOICE_B, VOICE_C, VOICE_D, VOICE_E, VOICE_F, TERMINATOR };
typedef uint8_t burst_t[STAR_DMR_BURST_BYTES];

static const star_dmr_call_t office = { .source = 0x123456, .destination = 0x813579 };
static const star_dmr_call_t shop = { .source = 0x654321, .destination = 0xafe432, .individual = true };
static const int speech[STAR_DMR_VOICE_FRAMES][9] = {
    { 22, 15, 20, 159, 48, 3, 4, 7, 5 }, { 25, 13, 19, 163, 47, 4, 6, 6, 5 },
    { 29, 17, 18, 173, 50, 3, 7, 5, 4 },
};

static struct {
    int8_t level[5200];
    size_t symbols;
    unsigned pcm_bursts, pcm_samples, nonzero;
    uint32_t pcm_hash;
} fixture;

static void make_call(const star_dmr_channel_t *channel, const star_dmr_call_t *call, burst_t bursts[8])
{
    star_dmr_tx_t tx;
    star_dmr_codeword_t frames[STAR_DMR_VOICE_FRAMES];
    for (unsigned i = 0; i < STAR_DMR_VOICE_FRAMES; ++i) assert(star_dmr_ambe_pack(speech[i], &frames[i]));
    assert(star_dmr_tx_begin(&tx, channel, call, bursts[HEADER]));
    for (unsigned i = VOICE_A; i <= VOICE_F; ++i) assert(star_dmr_tx_voice(&tx, frames, bursts[i]));
    assert(star_dmr_tx_end(&tx, bursts[TERMINATOR]));
}

static void put_level(int8_t level)
{
    assert(fixture.symbols < sizeof(fixture.level));
    fixture.level[fixture.symbols++] = level;
}

static void put_idle(unsigned symbols)
{
    for (unsigned i = 0; i < symbols; ++i) put_level(0);
}

static void put_slot(const uint8_t *burst, star_dmr_mode_t mode, unsigned slot)
{
    static const int8_t levels[] = {1, 3, -1, -3};
    if (mode == STAR_DMR_BASE) {
        /* Slot 2 sets the TC bit and its three parity bits. Keep the other
         * TACT and short LC bits zero. */
        const uint32_t cach = slot == 2u ? UINT32_C(0x080222) : 0u;
        for (unsigned i = 0; i < 12; ++i) put_level(levels[(cach >> (22u - i * 2u)) & 3u]);
    } else {
        put_idle(12);
    }
    if (burst) {
        uint8_t dibits[STAR_DMR_BURST_DIBITS];
        star_dmr_burst_to_dibits(burst, dibits);
        for (unsigned i = 0; i < STAR_DMR_BURST_DIBITS; ++i) put_level(levels[dibits[i]]);
    } else {
        put_idle(STAR_DMR_BURST_DIBITS);
    }
}

static void capture(const int16_t *pcm, int count)
{
    assert(count == 960);
    ++fixture.pcm_bursts;
    fixture.pcm_samples += (unsigned)count;
    for (int i = 0; i < count; ++i) {
        if (pcm[i]) ++fixture.nonzero;
        if (i > 1 && i % 2 == 0) assert(pcm[i] == ((int)pcm[i - 1] + pcm[i + 1]) / 2);
        if (i % 2) fixture.pcm_hash = fixture.pcm_hash * 31u + (uint16_t)pcm[i];
    }
}

static uint32_t reference_audio(unsigned bursts)
{
    star_dmr_event_t event = { .kind = STAR_DMR_VOICE, .first_voice = true };
    for (unsigned i = 0; i < STAR_DMR_VOICE_FRAMES; ++i) assert(star_dmr_ambe_pack(speech[i], &event.frames[i]));
    star_dmr_pcm_t decoder;
    uint32_t hash = 0;
    for (unsigned i = 0; i < bursts; ++i) {
        int16_t pcm[STAR_DMR_PCM_BURST_SAMPLES];
        assert(star_dmr_pcm_decode(&decoder, &event, pcm));
        for (unsigned k = 0; k < STAR_DMR_PCM_BURST_SAMPLES; ++k) hash = hash * 31u + (uint16_t)pcm[k];
        event.first_voice = false;
    }
    return hash;
}

static lap_p25_stats_t run(const lap_p25_config_t *cfg, bool inverted, int offset, bool shaped)
{
    put_idle(37);
    fixture.pcm_bursts = fixture.pcm_samples = fixture.nonzero = 0;
    fixture.pcm_hash = 0;
    lap_p25_stats_t stats = {0};
    star_dmr_stream_reset(cfg);
    const double rate = 4800.0 / 15625.0 * (shaped ? 1.00037 : 1.0);
    int16_t buffer[251];
    unsigned fill = 0;
    uint32_t noise = 965437u;
    for (double t = 0.43; t < (double)fixture.symbols; t += rate) {
        const unsigned symbol = (unsigned)t;
        const double within = t - symbol;
        double value = fixture.level[symbol];
        if (shaped && symbol && within < 0.24)
            value = fixture.level[symbol - 1u] + (within / 0.24) * (value - fixture.level[symbol - 1u]);
        noise = noise * UINT32_C(1664525) + UINT32_C(1013904223);
        const int jitter = shaped ? (int)(noise >> 25) - 64 : 0;
        buffer[fill++] = (int16_t)(offset + (inverted ? -1 : 1) * (shaped ? 582 : 648) * value + jitter);
        if (fill == sizeof(buffer) / sizeof(buffer[0])) {
            star_dmr_stream_push(buffer, (int)fill, &stats, capture);
            fill = 0;
        }
    }
    star_dmr_stream_push(buffer, (int)fill, &stats, capture);
    return stats;
}

static void check_audio(const lap_p25_stats_t *stats, const star_dmr_channel_t *channel,
                        const star_dmr_call_t *call, unsigned expected_bursts)
{
    if (stats->frames != expected_bursts * 3u) {
        fprintf(stderr, "mode %u slot %u: sync=%lu nid=%lu ldu=%lu clear=%lu frames=%lu muted=%lu errors=%lu cc=%u id=%lx dst=%lx off=%d alg=%u\n",
                channel->mode, channel->slot, (unsigned long)stats->sync, (unsigned long)stats->nid,
                (unsigned long)stats->ldu, (unsigned long)stats->clear, (unsigned long)stats->frames,
                (unsigned long)stats->muted, (unsigned long)stats->errors, stats->nac,
                (unsigned long)stats->unit, (unsigned long)stats->hdu, stats->offset, stats->alg);
    }
    assert(fixture.pcm_bursts == expected_bursts && fixture.pcm_samples == expected_bursts * 960u);
    assert(fixture.nonzero > fixture.pcm_samples / 2u);
    assert(stats->frames == expected_bursts * 3u && stats->clear == expected_bursts);
    assert(stats->unit == call->source && stats->hdu == call->destination);
    assert(stats->nac == channel->colour_code && stats->duid == channel->slot && stats->alg == 0u);
}

static void check_no_audio(lap_p25_stats_t stats)
{
    assert(stats.clear == 0 && stats.frames == 0 && fixture.pcm_samples == 0);
}

static void direct_filters(void)
{
    const star_dmr_channel_t channel = {STAR_DMR_DIRECT, 2, 11};
    burst_t bursts[8];
    make_call(&channel, &office, bursts);
    fixture.symbols = 0;
    put_idle(21);
    for (unsigned i = HEADER; i <= TERMINATOR; ++i) {
        put_slot(NULL, STAR_DMR_DIRECT, 1);
        put_slot(bursts[i], STAR_DMR_DIRECT, 2);
    }
    lap_p25_config_t cfg = { .nac = 11 | LAP_DMR_SLOT_2, .unit = LAP_DMR_RX | office.destination };
    lap_p25_stats_t stats = run(&cfg, true, 1035, true);
    check_audio(&stats, &channel, &office, 6);
    assert(fixture.pcm_hash == reference_audio(6));
    assert(stats.sync == 3 && stats.nid == 1 && stats.ldu == 6 && stats.muted == 0 && stats.errors == 0);
    assert(abs(stats.offset - 1035) < 100);

    cfg.nac ^= LAP_DMR_SLOT_2;
    stats = run(&cfg, true, 1035, true);
    check_no_audio(stats);
    assert(stats.muted == 6);
    cfg.nac = LAP_DMR_ANY_SLOT | 1u;
    check_no_audio(run(&cfg, true, 1035, true));
    cfg.nac |= LAP_DMR_ANY_CC;
    cfg.unit = shop.destination;
    check_no_audio(run(&cfg, true, 1035, true));
    cfg.unit = LAP_P25_RX_FIXED_CLOCK;
    stats = run(&cfg, false, -760, false);
    check_audio(&stats, &channel, &office, 6);
    assert(fixture.pcm_hash == reference_audio(6));
}

static void base_slots(void)
{
    const star_dmr_channel_t first = {STAR_DMR_BASE, 1, 3}, second = {STAR_DMR_BASE, 2, 9};
    burst_t a[8], b[8];
    make_call(&first, &office, a);
    make_call(&second, &shop, b);
    fixture.symbols = 0;
    put_idle(17);
    for (unsigned i = HEADER; i <= TERMINATOR; ++i) {
        put_slot(a[i], STAR_DMR_BASE, 1);
        put_slot(b[i], STAR_DMR_BASE, 2);
    }
    const lap_p25_config_t cfg = { .nac = LAP_DMR_ANY_CC | LAP_DMR_SLOT_2 };
    const lap_p25_stats_t stats = run(&cfg, false, -630, true);
    check_audio(&stats, &second, &shop, 6);
    assert(stats.sync == 6 && stats.nid == 2 && stats.ldu == 12 && stats.muted == 6 && stats.errors == 0);

    const lap_p25_config_t either = { .nac = LAP_DMR_ANY_CC | LAP_DMR_ANY_SLOT };
    const lap_p25_stats_t first_stats = run(&either, true, 945, true);
    check_audio(&first_stats, &first, &office, 6);
    assert(first_stats.ldu == 12 && first_stats.muted == 6 && first_stats.errors == 0);

    const lap_p25_config_t first_only = { .nac = 3 };
    const lap_p25_stats_t filtered = run(&first_only, true, -630, true);
    check_audio(&filtered, &first, &office, 6);
    assert(fixture.pcm_hash == reference_audio(6));

    fixture.symbols = 0;
    put_idle(17);
    for (unsigned i = HEADER; i <= TERMINATOR; ++i) {
        put_idle(STAR_DMR_SLOT_DIBITS);
        const size_t prefix = fixture.symbols;
        put_slot(b[i], STAR_DMR_BASE, 2);
        /* The slot bit is the sign of CACH dibit 2. Erase that sample so
         * the other TACT bits have to establish the absolute slot. */
        fixture.level[prefix + 2] = 0;
    }
    const lap_p25_stats_t repaired = run(&cfg, false, -630, true);
    check_audio(&repaired, &second, &shop, 6);
    assert(fixture.pcm_hash == reference_audio(6));
    const lap_p25_config_t wrong_slot = { .nac = 9 };
    check_no_audio(run(&wrong_slot, false, -630, true));
}

static void simplex_bursts(const burst_t bursts[8])
{
    fixture.symbols = 0;
    put_idle(21);
    for (unsigned i = HEADER; i <= TERMINATOR; ++i) {
        put_idle(STAR_DMR_SLOT_DIBITS);
        /* Keep the BS sync pattern and replace its prefix with idle. */
        put_slot(bursts[i], STAR_DMR_DIRECT, 1);
    }
}

static void base_without_cach(void)
{
    const star_dmr_channel_t channel = { STAR_DMR_BASE, 1, 11 };
    lap_p25_config_t cfg = { .nac = 11 | LAP_DMR_ANY_SLOT, .unit = LAP_DMR_RX | office.destination };
    burst_t bursts[8];
    make_call(&channel, &office, bursts);
    simplex_bursts(bursts);
    const uint32_t expected = reference_audio(6);
    for (unsigned polarity = 0; polarity < 2; ++polarity) {
        const bool inverted = polarity != 0;
        lap_p25_stats_t stats = run(&cfg, inverted, 0, true);
        check_audio(&stats, &channel, &office, 6);
        assert(fixture.pcm_hash == expected);
        assert(stats.nid == 1 && stats.ldu == 6 && stats.muted == 0 && stats.errors == 0);

        lap_p25_config_t filtered = cfg;
        filtered.nac = 11;
        check_no_audio(run(&filtered, inverted, 0, true));
        filtered.nac |= LAP_DMR_SLOT_2;
        check_no_audio(run(&filtered, inverted, 0, true));
        filtered.nac = cfg.nac;
        filtered.unit = LAP_DMR_RX | shop.destination;
        stats = run(&filtered, inverted, 0, true);
        check_no_audio(stats);
        assert(stats.muted == 6);
    }

    const dmr_lc_t protected = { .service_options = 0x40, .source = office.source,
                                 .destination = office.destination };
    dmr_gen_burst(bursts[HEADER], dmr_sync_pattern(DMR_SYNC_BS_DATA), channel.colour_code, 1, &protected);
    simplex_bursts(bursts);
    lap_p25_stats_t stats = run(&cfg, true, 0, true);
    check_no_audio(stats);
    assert(stats.nid == 1 && stats.muted == 6 && stats.alg == 1u);
    assert(stats.hdu == office.destination && stats.unit == office.source && stats.duid == 1u);

    make_call(&channel, &office, bursts);
    dmr_gen_voice_burst(bursts[VOICE_B], NULL, dmr_emb_encode(channel.colour_code, true, DMR_LCSS_FIRST), 0, 2);
    simplex_bursts(bursts);
    stats = run(&cfg, false, -500, true);
    assert(stats.frames == 3 && stats.muted == 5 && stats.alg == 1u);
}

static void mobile_late_entry_and_privacy(void)
{
    const star_dmr_channel_t channel = {STAR_DMR_MOBILE, 1, 5};
    burst_t bursts[8];
    make_call(&channel, &office, bursts);
    fixture.symbols = 0;
    put_idle(33);
    for (unsigned i = VOICE_A; i <= TERMINATOR; ++i) {
        put_slot(bursts[i], STAR_DMR_MOBILE, 1);
        put_slot(NULL, STAR_DMR_MOBILE, 2);
    }
    const lap_p25_config_t cfg = { .nac = LAP_DMR_ANY_CC, .unit = office.destination };
    lap_p25_stats_t stats = run(&cfg, true, -1200, true);
    check_audio(&stats, &channel, &office, 2);
    assert(stats.nid == 0 && stats.errors == 0);

    const dmr_lc_t private_call = { .service_options = 0x40, .source = office.source,
                                   .destination = office.destination };
    dmr_gen_burst(bursts[HEADER], dmr_sync_pattern(DMR_SYNC_MS_DATA), channel.colour_code, 1, &private_call);
    fixture.symbols = 0;
    put_idle(33);
    for (unsigned i = HEADER; i <= TERMINATOR; ++i) {
        put_slot(bursts[i], STAR_DMR_MOBILE, 1);
        put_slot(NULL, STAR_DMR_MOBILE, 2);
    }
    stats = run(&cfg, false, 320, true);
    check_no_audio(stats);
    assert(stats.nid == 1 && stats.muted == 6 && stats.alg == 1u);
    assert(stats.hdu == office.destination && stats.unit == office.source);

    fixture.symbols = 0;
    put_idle(33);
    make_call(&channel, &office, bursts);
    dmr_gen_voice_burst(bursts[VOICE_B], NULL, dmr_emb_encode(channel.colour_code, true, DMR_LCSS_FIRST), 0, 2);
    for (unsigned i = HEADER; i <= TERMINATOR; ++i) {
        put_slot(bursts[i], STAR_DMR_MOBILE, 1);
        put_slot(NULL, STAR_DMR_MOBILE, 2);
    }
    stats = run(&cfg, false, 320, false);
    assert(stats.frames == 3 && stats.muted == 5 && stats.alg == 1u);

    uint8_t lc[12];
    uint32_t fragments[4];
    dmr_gen_lc_bits(&private_call, lc);
    dmr_emb_lc_encode(lc, fragments);
    static const uint8_t lcss[] = { DMR_LCSS_FIRST, DMR_LCSS_CONT, DMR_LCSS_CONT, DMR_LCSS_LAST, DMR_LCSS_SINGLE };
    fixture.symbols = 0;
    put_idle(33);
    for (unsigned i = VOICE_A; i <= TERMINATOR; ++i) {
        if (i >= VOICE_B && i <= VOICE_F) {
            const uint16_t emb = dmr_emb_encode(channel.colour_code, true, lcss[i - VOICE_B]);
            dmr_gen_voice_burst(bursts[i], NULL, emb, i == VOICE_F ? 0u : fragments[i - VOICE_B], i);
        }
        put_slot(bursts[i], STAR_DMR_MOBILE, 1);
        put_slot(NULL, STAR_DMR_MOBILE, 2);
    }
    stats = run(&cfg, true, -1200, true);
    check_no_audio(stats);
    assert(stats.nid == 0 && stats.muted == 2 && stats.alg == 1u);
    assert(stats.hdu == office.destination && stats.unit == office.source);
}

static void idle_and_gap(void)
{
    const star_dmr_channel_t channel = {STAR_DMR_DIRECT, 1, 7};
    burst_t bursts[8];
    make_call(&channel, &office, bursts);
    fixture.symbols = 0;
    put_idle(809);
    const lap_p25_config_t cfg = { .nac = LAP_DMR_ANY_CC | LAP_DMR_ANY_SLOT };
    lap_p25_stats_t stats = run(&cfg, false, 1030, true);
    check_no_audio(stats);
    assert(stats.sync == 0 && stats.nid == 0);

    fixture.symbols = 0;
    put_idle(31);
    for (unsigned i = HEADER; i <= TERMINATOR; ++i) {
        put_slot(i == VOICE_B ? NULL : bursts[i], STAR_DMR_DIRECT, 1);
        put_slot(NULL, STAR_DMR_DIRECT, 2);
    }
    stats = run(&cfg, false, 550, true);
    assert(fixture.pcm_bursts == 1 && stats.frames == 3 && stats.errors > 0);
}

int main(void)
{
    direct_filters();
    base_slots();
    base_without_cach();
    mobile_late_entry_and_privacy();
    idle_and_gap();
    puts("PASS: StarLight DMR discriminator samples to 16 kHz PCM");
    return 0;
}
