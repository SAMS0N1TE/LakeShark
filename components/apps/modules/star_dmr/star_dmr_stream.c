/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr_stream.h"
#include "star_dmr_ambe.h"

#include "../../../lakeshark/apps/dmr/dmr.h"

#include <math.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

#define SYMBOL_PERIOD (15625.0f / 4800.0f)
#define OUTER_HZ 1944.0f
#define SIGN_MASK UINT32_C(0xffffff)

enum {
    COLOUR_MASK = 15,
    PI_HEADER = 0, VOICE_HEADER = 1, TERMINATOR = 2,
    SYNC_DIBITS = DMR_SYNC_BITS / 2,
    SYNC_LAST = DMR_SYNC_OFFSET_BITS / 2 + SYNC_DIBITS - 1,
    SYNC_BACK = STAR_DMR_BURST_DIBITS - SYNC_LAST,
    FRAME_DIBITS = STAR_DMR_SLOT_DIBITS * 2,
    CACH_DIBITS = STAR_DMR_SLOT_DIBITS - STAR_DMR_BURST_DIBITS,
    CACH_ABSENT = 0, CACH_UNCERTAIN = 3,
    HISTORY = 64, SYNC_ERRORS = 5, SHAPE_TAPS = 27,
};

typedef struct {
    uint32_t normal, average, at;
    float frac;
} strobe_t;

typedef struct {
    uint32_t signs;
    star_dmr_mode_t mode;
    unsigned direct_slot;
} pattern_t;

typedef struct {
    uint32_t at;
    float first, period, high, low;
} eye_t;

typedef struct {
    star_dmr_rx_t rx;
    uint32_t next_at, ready_at;
    float next_frac, high, low;
    bool active, have_colour, unsupported, relative_slot;
} slot_t;

static EXT_RAM_BSS_ATTR struct {
    dmr_symsync_t clock;
    strobe_t history[HISTORY];
    pattern_t patterns[4];
    slot_t tracks[2][2];                    /* physical polarity, slot */
    star_dmr_pcm_t pcm;
    int16_t speech[STAR_DMR_PCM_BURST_SAMPLES];
    int16_t out[STAR_DMR_PCM_BURST_SAMPLES * 2];
    int16_t prev_pcm;
    uint32_t symbols, signs, avg_signs, last_sync, mobile_at, proof_at;
    uint32_t destination;
    unsigned mobile_slot, play_slot;
    uint16_t filter;
    int polarity;                         /* -1 until checked LC */
    float average;
    float shape[SHAPE_TAPS], line[2 * SHAPE_TAPS];
    unsigned line_at;
    bool have_sync, fixed_clock;
} stream;

/* The transmitter sends a root raised cosine, alpha 0.2. The other half
 * belongs in the receiver. */
static void init_shape(void)
{
    const float a = 0.2f, pi = 3.14159265f;
    float sum = 0;
    for (int i = 0; i < SHAPE_TAPS; ++i) {
        const float t = (float)(i - SHAPE_TAPS / 2) / SYMBOL_PERIOD;
        const float u = 4.0f * a * t, d = pi * t * (1.0f - u * u);
        float h;
        if (i == SHAPE_TAPS / 2) h = 1.0f - a + 4.0f * a / pi;
        else if (fabsf(1.0f - u * u) < 0.001f)
            h = a * 0.70710678f * ((1.0f + 2.0f / pi) * sinf(pi / (4.0f * a)) +
                                   (1.0f - 2.0f / pi) * cosf(pi / (4.0f * a)));
        else h = (sinf(pi * t * (1.0f - a)) + u * cosf(pi * t * (1.0f + a))) / d;
        stream.shape[i] = h;
        sum += h;
    }
    for (int i = 0; i < SHAPE_TAPS; ++i) stream.shape[i] /= sum;
}

static uint32_t sync_signs(const uint8_t sync[6])
{
    uint32_t signs = 0;
    for (unsigned i = 0; i < 6; ++i) {
        for (unsigned bit = 0; bit < 8; bit += 2)
            signs = (signs << 1) | ((sync[i] >> (7u - bit)) & 1u);
    }
    return signs;
}

void star_dmr_stream_reset(const lap_p25_config_t *cfg)
{
    /* Direct-mode voice syncs are the slot-specific patterns in star_dmr.c.
     * Each data sync flips every sign bit of its corresponding voice sync. */
    static const uint8_t direct_1[] = { 0x5d, 0x57, 0x7f, 0x77, 0x57, 0xff };
    static const uint8_t direct_2[] = { 0x7d, 0xff, 0xd5, 0xf5, 0x5d, 0x5f };
    memset(&stream, 0, sizeof(stream));
    stream.filter = cfg ? cfg->nac : LAP_DMR_ANY_CC | LAP_DMR_ANY_SLOT;
    stream.destination = cfg ? cfg->unit & UINT32_C(0xffffff) : 0;
    stream.fixed_clock = cfg && (cfg->unit & LAP_P25_RX_FIXED_CLOCK);
    stream.polarity = -1;
    init_shape();
    dmr_symsync_reset(&stream.clock, SYMBOL_PERIOD);
    stream.patterns[0] = (pattern_t){ sync_signs(dmr_sync_pattern(DMR_SYNC_BS_VOICE)), STAR_DMR_BASE, 0 };
    stream.patterns[1] = (pattern_t){ sync_signs(dmr_sync_pattern(DMR_SYNC_MS_VOICE)), STAR_DMR_MOBILE, 0 };
    stream.patterns[2] = (pattern_t){ sync_signs(direct_1), STAR_DMR_DIRECT, 1 };
    stream.patterns[3] = (pattern_t){ sync_signs(direct_2), STAR_DMR_DIRECT, 2 };
}

static const pattern_t *find_sync(const strobe_t *sync, bool *data)
{
    const pattern_t *best = NULL;
    unsigned errors = SYNC_ERRORS + 1;
    for (unsigned i = 0; i < 4; ++i) {
        const pattern_t *p = &stream.patterns[i];
        const uint32_t variants[] = { sync->normal, sync->average };
        for (unsigned j = 0; j < 2; ++j) {
            unsigned distance = (unsigned)__builtin_popcount(variants[j] ^ p->signs);
            const bool inverted = distance > SYNC_DIBITS / 2;
            if (inverted) distance = SYNC_DIBITS - distance;
            if (distance >= errors) continue;
            errors = distance;
            best = p;
            *data = inverted;
        }
    }
    return best;
}

static bool fit_sync(const strobe_t *sync, uint32_t signs, eye_t *eye)
{
    const float period = stream.fixed_clock ? SYMBOL_PERIOD : stream.clock.period;
    float best_loss = 0.40f;
    bool found = false;
    /* A strobe grid across the sync provides the carrier offset, slicer
     * levels and a fresh timing phase even after an unmodulated guard. */
    static const float phases[] = { 0, -0.35f, 0.35f, -0.7f, 0.7f, -1.05f, 1.05f };
    for (unsigned p = 0; p < sizeof(phases) / sizeof(phases[0]); ++p) {
        float sum[2] = {0}, squares[2] = {0};
        unsigned n[2] = {0};
        float at = sync->frac - (SYNC_DIBITS - 1) * period + phases[p];
        for (unsigned i = 0; i < SYNC_DIBITS; ++i, at += period) {
            const unsigned sign = (signs >> (SYNC_DIBITS - 1u - i)) & 1u;
            const float v = dmr_symsync_sample(&stream.clock, sync->at, at);
            sum[sign] += v;
            squares[sign] += v * v;
            ++n[sign];
        }
        const float high = sum[0] / (float)n[0], low = sum[1] / (float)n[1];
        const float half = 0.5f * (high - low);
        if (half < 0.28f || half > 2.5f) continue;
        const float residual = squares[0] + squares[1] - high * sum[0] - low * sum[1];
        const float loss = residual / (SYNC_DIBITS * half * half);
        if (loss >= best_loss) continue;
        best_loss = loss;
        found = true;
        *eye = (eye_t){ sync->at, sync->frac + phases[p] - SYNC_LAST * period, period, high, low };
    }
    return found;
}

static uint8_t slice(float value, const eye_t *eye)
{
    const float center = 0.5f * (eye->high + eye->low);
    const float cut = (eye->high - eye->low) / 3.0f;
    const float v = value - center;
    return (uint8_t)((v < 0.0f ? 2u : 0u) | (fabsf(v) > cut ? 1u : 0u));
}

static float slice_burst(const eye_t *eye, bool invert, uint8_t burst[STAR_DMR_BURST_BYTES])
{
    const float center = 0.5f * (eye->high + eye->low);
    const float unit = (eye->high - eye->low) / 6.0f;
    static const int levels[] = {1, 3, -1, -3};
    float loss = 0.0f, at = eye->first;
    for (unsigned i = 0; i < STAR_DMR_BURST_BYTES; ++i) {
        unsigned octet = 0;
        for (unsigned k = 0; k < 4; ++k, at += eye->period) {
            const float sample = dmr_symsync_sample(&stream.clock, eye->at, at);
            const uint8_t dibit = slice(sample, eye);
            const float error = sample - center - unit * levels[dibit];
            loss += error * error;
            octet = (octet << 2) | dibit;
        }
        burst[i] = (uint8_t)(octet ^ (invert ? 0xaau : 0u));
    }
    return loss;
}

static bool check_sync(const uint8_t *burst, uint32_t signs)
{
    unsigned errors = 0;
    for (unsigned i = 0; i < SYNC_DIBITS; ++i) {
        const unsigned symbol = DMR_SYNC_OFFSET_BITS / 2 + i;
        const unsigned dibit = (burst[symbol / 4] >> (6u - 2u * (symbol % 4u))) & 3u;
        const unsigned expect = 1u | (((signs >> (SYNC_DIBITS - 1u - i)) & 1u) << 1);
        errors += (unsigned)__builtin_popcount(dibit ^ expect);
    }
    return errors <= SYNC_ERRORS;
}

static unsigned base_slot(const eye_t *eye, bool invert)
{
    /* CACH TACT Hamming(7,4), as in LakeShark dmr_cach_slot. The second
     * systematic bit carries TDMA channel number. */
    static const unsigned bits[] = {0, 4, 8, 12, 14, 18, 22};
    static const unsigned syndrome[] = {5, 7, 3, 6, 1, 2, 4};
    const float center = 0.5f * (eye->high + eye->low);
    const float weak = (eye->high - eye->low) / 12.0f;
    unsigned slot_bit = 0, check = 0, present = 0, erasure = 0;
    for (unsigned i = 0; i < 7; ++i) {
        const float at = eye->first + ((int)(bits[i] / 2) - CACH_DIBITS) * eye->period;
        const float sample = dmr_symsync_sample(&stream.clock, eye->at, at);
        if (fabsf(sample - center) > weak) ++present;
        else erasure = syndrome[i];
        const unsigned dibit = slice(sample, eye) ^ (invert ? 2u : 0u);
        const unsigned bit = (dibit >> (1u - bits[i] % 2u)) & 1u;
        if (bit) check ^= syndrome[i];
        if (i == 1u) slot_bit = bit;
    }
    /* Hamming(7,4) can decode any hard bits. A mostly idle prefix has no
     * slot number, and a signal with uncertain TACT bits cannot select an
     * absolute slot. One weak bit can be recovered when the others agree. */
    if (present < 4u) return CACH_ABSENT;
    if (present < 6u || (present == 6u && check && check != erasure)) return CACH_UNCERTAIN;
    return (slot_bit ^ (check == syndrome[1])) + 1u;
}

static unsigned mobile_slot(void)
{
    /* Mobile syncs carry no absolute slot bit. Number the first observed
     * burst as slot 1, then label the other half-frame as slot 2. */
    const uint32_t elapsed = stream.symbols - stream.mobile_at;
    const unsigned phase = elapsed % FRAME_DIBITS;
    unsigned slot = 1;
    if (stream.mobile_slot && elapsed < 48000u) {
        if (phase <= 5u || phase >= FRAME_DIBITS - 5u) slot = stream.mobile_slot;
        if (phase >= STAR_DMR_SLOT_DIBITS - 5u && phase <= STAR_DMR_SLOT_DIBITS + 5u)
            slot = 3u - stream.mobile_slot;
    }
    stream.mobile_at = stream.symbols;
    stream.mobile_slot = slot;
    return slot;
}

static bool allowed(const star_dmr_channel_t *channel)
{
    const unsigned slot = stream.filter & LAP_DMR_SLOT_2 ? 2u : 1u;
    return ((stream.filter & LAP_DMR_ANY_CC) || channel->colour_code == (stream.filter & COLOUR_MASK)) &&
           ((stream.filter & LAP_DMR_ANY_SLOT) || channel->slot == slot);
}

static void report(lap_p25_stats_t *stats, const star_dmr_channel_t *channel,
                   uint32_t source, uint32_t destination, bool unsupported)
{
    if (stream.play_slot && stream.play_slot != channel->slot) return;
    stats->unit = source;
    stats->hdu = destination;
    stats->nac = channel->colour_code;
    stats->duid = channel->slot;
    stats->alg = (uint8_t)((stats->alg & LAP_DMR_STATS_MARKER) | unsupported);
}

static void gap(slot_t *track, unsigned polarity)
{
    if (stream.polarity == (int)polarity && stream.play_slot == track->rx.channel.slot)
        stream.play_slot = 0;
    memset(track, 0, sizeof(*track));
}

static void confirm(unsigned polarity)
{
    if (stream.polarity != (int)polarity) {
        memset(stream.tracks[1u - polarity], 0, sizeof(stream.tracks[0]));
        stream.play_slot = 0;
    }
    stream.polarity = (int)polarity;
    stream.proof_at = stream.symbols;
}

static void voice(unsigned polarity, const star_dmr_event_t *event, lap_p25_stats_t *stats,
                  void (*emit)(const int16_t *, int))
{
    confirm(polarity);
    ++stats->ldu;
    report(stats, &event->channel, event->call.source, event->call.destination, false);
    if (!allowed(&event->channel) ||
        (stream.destination && stream.destination != event->call.destination) ||
        (stream.play_slot && stream.play_slot != event->channel.slot)) {
        ++stats->muted;
        return;
    }
    star_dmr_event_t selected = *event;
    if (!stream.play_slot) selected.first_voice = true;
    stream.play_slot = event->channel.slot;
    ++stats->clear;
    if (!star_dmr_pcm_decode(&stream.pcm, &selected, stream.speech)) {
        ++stats->errors;
        return;
    }
    if (selected.first_voice) stream.prev_pcm = stream.speech[0];
    for (unsigned i = 0; i < STAR_DMR_PCM_BURST_SAMPLES; ++i) {
        const int16_t sample = stream.speech[i];
        stream.out[2 * i] = (int16_t)(((int)stream.prev_pcm + sample) / 2);
        stream.out[2 * i + 1] = sample;
        stream.prev_pcm = sample;
    }
    stats->frames += STAR_DMR_VOICE_FRAMES;
    if (emit) emit(stream.out, (int)(sizeof(stream.out) / sizeof(stream.out[0])));
}

static void mute(const slot_t *track, unsigned polarity, lap_p25_stats_t *stats)
{
    if (stream.polarity == (int)polarity) {
        ++stats->ldu;
        ++stats->muted;
        if (track->have_colour && track->unsupported)
            report(stats, &track->rx.channel, track->rx.call.source,
                   track->rx.call.destination, true);
    }
}

static bool unsupported_lc(const dmr_lc_t *lc)
{
    return !dmr_lc_is_voice(lc) || dmr_lc_protected(lc);
}

static void data_burst(slot_t *track, unsigned polarity, star_dmr_channel_t channel,
                       const uint8_t *burst, lap_p25_stats_t *stats)
{
    uint8_t type, coded[DMR_BPTC_BITS / 8 + 1], block[12];
    const bool known = stream.polarity == (int)polarity;
    gap(track, polarity);
    if (dmr_burst_slot_type(burst, &channel.colour_code, &type) < 0) {
        if (known) ++stats->errors;
        return;
    }
    if (type != PI_HEADER && type != VOICE_HEADER && type != TERMINATOR) return;
    dmr_burst_extract_bptc(burst, coded);
    dmr_lc_t lc = {0};
    if (dmr_bptc_decode(coded, block) < 0 ||
        (type == PI_HEADER ? !dmr_block_crc_ok(block, 0x6969u) : !dmr_lc_decode(block, type, &lc))) {
        if (known) ++stats->errors;
        return;
    }

    confirm(polarity);
    const bool unsupported = type == PI_HEADER || unsupported_lc(&lc);
    if (type == TERMINATOR) return;
    if (type == VOICE_HEADER) ++stats->nid;
    report(stats, &channel, lc.source, lc.destination, unsupported);

    track->have_colour = true;
    track->unsupported = unsupported;
    track->active = true;
    (void)star_dmr_rx_init(&track->rx, &channel);
    if (unsupported) {
        track->rx.call.source = lc.source;
        track->rx.call.destination = lc.destination;
        return;
    }
    star_dmr_event_t event;
    if (star_dmr_rx_burst(&track->rx, burst, &event) != STAR_DMR_START) {
        ++stats->errors;
        gap(track, polarity);
    }
}

static void schedule(slot_t *track, const eye_t *eye)
{
    const float first = eye->first + FRAME_DIBITS * SYMBOL_PERIOD;
    const int whole = (int)first;
    track->next_at = eye->at + (uint32_t)whole;
    track->next_frac = first - (float)whole;
    /* Leave room for the last symbol and its interpolation margin. */
    track->ready_at = track->next_at + (unsigned)(STAR_DMR_BURST_DIBITS * SYMBOL_PERIOD) +
                      (stream.fixed_clock ? 7u : 4u);
    track->high = eye->high;
    track->low = eye->low;
}

static void on_sync(const pattern_t *pattern, bool data, const eye_t *eye,
                    const uint8_t raw[STAR_DMR_BURST_BYTES], lap_p25_stats_t *stats,
                    void (*emit)(const int16_t *, int))
{
    const unsigned ms = pattern->mode == STAR_DMR_MOBILE ? mobile_slot() : 0;
    /* Validate the apparent data orientation first. Until an LC checks, the
     * inverted reading of a voice sync is indistinguishable from data sync. */
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned p = (unsigned)data ^ 1u ^ i;
        if (i == 1u && stream.polarity != -1 && stream.polarity != (int)p) continue;
        unsigned slot = pattern->direct_slot;
        bool relative_slot = false;
        if (pattern->mode == STAR_DMR_BASE) {
            if (stream.symbols >= STAR_DMR_SLOT_DIBITS + 1u)
                slot = base_slot(eye, p != 0u);
            if (slot == CACH_UNCERTAIN) continue;
            slot_t *relative = &stream.tracks[p][0];
            if (slot == CACH_ABSENT) {
                if (!(stream.filter & LAP_DMR_ANY_SLOT)) continue;
                const slot_t *other = &stream.tracks[p][1];
                if ((relative->active && !relative->relative_slot) || other->active) continue;
                /* A simplex carrier has no absolute slot identity. Keep its
                 * burst cadence on relative slot 1 throughout the call. */
                slot = 1;
                relative_slot = true;
            } else if (relative->relative_slot) {
                gap(relative, p);
            }
        } else if (ms) {
            slot = ms;
        }
        slot_t *track = &stream.tracks[p][slot - 1u];
        star_dmr_channel_t channel = { pattern->mode, (uint8_t)slot, (uint8_t)(stream.filter & COLOUR_MASK) };
        uint8_t burst[STAR_DMR_BURST_BYTES];
        for (unsigned j = 0; j < STAR_DMR_BURST_BYTES; ++j) burst[j] = raw[j] ^ (p ? 0xaau : 0u);

        if (i == 0u) {
            data_burst(track, p, channel, burst, stats);
        } else {
            const float timing_error = (float)(int32_t)(eye->at - track->next_at) +
                                       eye->first - track->next_frac;
            if (!track->active || track->rx.channel.mode != channel.mode ||
                fabsf(timing_error) > 2.0f * SYMBOL_PERIOD) {
                gap(track, p);
                (void)star_dmr_rx_init(&track->rx, &channel);
            }
            track->active = true;
            star_dmr_event_t event;
            if (track->unsupported) {
                track->rx.next_phase = 1u;
                mute(track, p, stats);
            } else if (star_dmr_rx_burst(&track->rx, burst, &event) == STAR_DMR_VOICE) {
                voice(p, &event, stats, emit);
            } else {
                mute(track, p, stats);
            }
        }
        if (track->active) {
            track->relative_slot = relative_slot;
            schedule(track, eye);
        }
    }
}

static bool embedded_burst(unsigned polarity, const slot_t *track, unsigned lcss,
                           uint8_t *colour, bool *privacy, uint8_t *burst, eye_t *grid)
{
    /* Fixed-clock input anchors B-F to A. A delayed A moves every
     * prediction early, while a delayed B-F moves just that burst late.
     * Search +/-269 us on that path. Still require the expected EMB,
     * slot and color and rank valid candidates by whole-burst error. */
    const int steps = stream.fixed_clock ? 12 : 4;
    /* Reject valid-looking EMB fields in a window without a four-level eye. */
    const float half = 0.5f * (track->high - track->low);
    float best = STAR_DMR_BURST_DIBITS * half * half * 0.18f;
    bool found = false;
    for (int i = 0; i <= 2 * steps; ++i) {
        const float phase = (i & 1 ? -(i + 1) / 2 : i / 2) * 0.35f;
        const eye_t eye = { track->next_at, track->next_frac + phase, SYMBOL_PERIOD,
                            track->high, track->low };
        uint8_t candidate[STAR_DMR_BURST_BYTES], cc, ls;
        bool pi;
        float loss = slice_burst(&eye, polarity != 0u, candidate);
        if (dmr_emb_decode(dmr_burst_emb(candidate), &cc, &pi, &ls) < 0 || ls != lcss ||
            (track->have_colour && cc != track->rx.channel.colour_code)) continue;
        if (track->rx.channel.mode == STAR_DMR_BASE) {
            const unsigned slot = base_slot(&eye, polarity != 0u);
            const unsigned expected = track->relative_slot ? CACH_ABSENT : track->rx.channel.slot;
            if (slot != expected) continue;
        }
        if (loss >= best) continue;
        best = loss;
        found = true;
        *colour = cc;
        *privacy = pi;
        *grid = eye;
        memcpy(burst, candidate, sizeof(candidate));
    }
    return found;
}

static bool embedded_identity(const uint32_t fragments[4], dmr_lc_t *lc)
{
    uint8_t block[12] = {0};
    if (dmr_emb_lc_decode(fragments, block) < 0) return false;
    dmr_lc_parse(block, lc);
    return true;
}

static void on_embedded(slot_t *track, unsigned polarity, lap_p25_stats_t *stats,
                        void (*emit)(const int16_t *, int))
{
    static const uint8_t expected[] = { DMR_LCSS_SINGLE, DMR_LCSS_FIRST, DMR_LCSS_CONT,
                                      DMR_LCSS_CONT, DMR_LCSS_LAST, DMR_LCSS_SINGLE };
    const unsigned phase = track->rx.next_phase;
    uint8_t burst[STAR_DMR_BURST_BYTES], colour = 0;
    bool privacy = false;
    eye_t grid;
    if (!phase || !embedded_burst(polarity, track, expected[phase], &colour, &privacy, burst, &grid)) {
        if (stream.polarity == (int)polarity && track->rx.have_voice_sync) ++stats->errors;
        gap(track, polarity);
        return;
    }
    track->rx.channel.colour_code = colour;
    track->have_colour = true;

    if (privacy || track->unsupported) {
        track->unsupported = true;
        if (phase <= 4u) track->rx.embedded[phase - 1u] = dmr_burst_embedded(burst);
        dmr_lc_t lc;
        if (phase == 4u && !track->rx.call.source && embedded_identity(track->rx.embedded, &lc)) {
            confirm(polarity);
            track->rx.call.source = lc.source;
            track->rx.call.destination = lc.destination;
        }
        if (stream.polarity == (int)polarity) {
            stream.proof_at = stream.symbols;
            if (stream.play_slot == track->rx.channel.slot) stream.play_slot = 0;
        }
        track->rx.next_phase = (uint8_t)((phase + 1u) % 6u);
        mute(track, polarity, stats);
    } else {
        /* The core releases only validated clear LC. Keep the candidate LC
         * separately at E so a verified unsupported call can be reported. */
        uint32_t fragments[4];
        if (phase == 4u) {
            memcpy(fragments, track->rx.embedded, sizeof(fragments));
            fragments[3] = dmr_burst_embedded(burst);
        }
        star_dmr_event_t event;
        if (star_dmr_rx_burst(&track->rx, burst, &event) == STAR_DMR_VOICE) {
            voice(polarity, &event, stats, emit);
        } else if (!track->rx.have_voice_sync) {
            dmr_lc_t lc;
            if (phase == 4u && embedded_identity(fragments, &lc) && unsupported_lc(&lc)) {
                confirm(polarity);
                track->rx.call.source = lc.source;
                track->rx.call.destination = lc.destination;
                track->rx.next_phase = 5u;
                track->unsupported = true;
                if (stream.play_slot == track->rx.channel.slot) stream.play_slot = 0;
            }
            if (!track->unsupported) {
                if (stream.polarity == (int)polarity) ++stats->errors;
                gap(track, polarity);
                return;
            }
            mute(track, polarity, stats);
        } else {
            mute(track, polarity, stats);
        }
    }
    /* The timer-driven SX path keeps its nominal cadence anchored to A.
     * Recover phase between embedded bursts for other sample sources. */
    if (stream.fixed_clock) grid.first = track->next_frac;
    schedule(track, &grid);
}

static void symbol(const dmr_symbol_t *sym, lap_p25_stats_t *stats, void (*emit)(const int16_t *, int))
{
    ++stream.symbols;
    stream.signs = ((stream.signs << 1) | (sym->value < sym->center)) & SIGN_MASK;
    stream.avg_signs = ((stream.avg_signs << 1) | (sym->value < stream.average)) & SIGN_MASK;
    stream.history[stream.symbols % HISTORY] = (strobe_t){ stream.signs, stream.avg_signs, sym->at, sym->frac };
    if (stream.symbols < STAR_DMR_BURST_DIBITS + 1u && !stream.have_sync) return;

    if (stream.polarity >= 0 && stream.symbols - stream.proof_at > 4800u) {
        memset(stream.tracks, 0, sizeof(stream.tracks));
        stream.polarity = -1;
        stream.play_slot = 0;
    }
    const strobe_t *sync = &stream.history[(stream.symbols - SYNC_BACK) % HISTORY];
    bool data = false;
    const pattern_t *pattern = NULL;
    if (!stream.have_sync || stream.symbols - stream.last_sync >= STAR_DMR_BURST_DIBITS)
        pattern = find_sync(sync, &data);
    if (pattern) {
        const uint32_t signs = pattern->signs ^ (data ? SIGN_MASK : 0u);
        eye_t eye;
        uint8_t raw[STAR_DMR_BURST_BYTES];
        if (fit_sync(sync, signs, &eye)) {
            (void)slice_burst(&eye, false, raw);
            if (check_sync(raw, signs)) {
                stream.have_sync = true;
                stream.last_sync = stream.symbols;
                ++stats->sync;
                stats->offset = (int16_t)(0.5f * (eye.high + eye.low) * OUTER_HZ);
                dmr_symsync_set_levels(&stream.clock, eye.high, eye.low);
                on_sync(pattern, data, &eye, raw, stats, emit);
            }
        }
    }

    for (unsigned p = 0; p < 2; ++p) {
        for (unsigned slot = 0; slot < 2; ++slot) {
            slot_t *track = &stream.tracks[p][slot];
            if (track->active && (int32_t)(sym->at - track->ready_at) >= 0)
                on_embedded(track, p, stats, emit);
        }
    }
}

void star_dmr_stream_push(const int16_t *hz, int n, lap_p25_stats_t *stats,
                         void (*emit)(const int16_t *, int))
{
    if (!hz || !stats || !stream.clock.period) return;
    for (int i = 0; i < n; ++i) {
        /* Noise between bursts swings far past any symbol. Hold it to the
         * channel so it cannot reach into the first and last ones. */
        float value = (float)hz[i] / OUTER_HZ;
        value = value > 2.0f ? 2.0f : value < -2.0f ? -2.0f : value;
        const unsigned at = stream.line_at;
        stream.line[at] = stream.line[at + SHAPE_TAPS] = value;
        stream.line_at = at + 1u == SHAPE_TAPS ? 0u : at + 1u;
        value = 0;
        for (unsigned k = 0; k < SHAPE_TAPS; ++k)
            value += stream.shape[k] * stream.line[stream.line_at + k];
        stream.average += (value - stream.average) * (1.0f / 128.0f);
        dmr_symbol_t sym;
        if (dmr_symsync_push(&stream.clock, value, &sym)) symbol(&sym, stats, emit);
    }
}
