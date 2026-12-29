/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr.h"

#include "../../../lakeshark/apps/dmr/dmr.h"

#include <string.h>

#define LC_HEADER 1u
#define LC_TERMINATOR 2u
#define PRIVACY_OPTION 0x40u
#define MAX_SYNC_ERRORS 5u

/* Direct-mode patterns from OP25 frame_sync_magics.h, copyright Max Parke,
 * Graham Norbury et al., GPL-3.0-or-later. Mobile/base reuse LakeShark sync. */
static const uint64_t direct_sync[2][2] = {
    { UINT64_C(0x5d577f7757ff), UINT64_C(0xf7fdd5ddfd55) },
    { UINT64_C(0x7dffd5f55d5f), UINT64_C(0xd7557f5ff7f5) },
};

static const uint8_t voice_lcss[6] = {
    DMR_LCSS_SINGLE, DMR_LCSS_FIRST, DMR_LCSS_CONT,
    DMR_LCSS_CONT, DMR_LCSS_LAST, DMR_LCSS_SINGLE,
};

_Static_assert(STAR_DMR_BURST_BYTES * 8u == DMR_BURST_BITS, "DMR burst size");
_Static_assert(STAR_DMR_CODEWORD_BYTES == DMR_AMBE_BYTES, "DMR codeword size");
_Static_assert(STAR_DMR_VOICE_FRAMES == DMR_VOICE_FRAMES, "DMR voice framing");

static bool channel_valid(const star_dmr_channel_t *channel)
{
    return channel && channel->mode >= STAR_DMR_MOBILE &&
           channel->mode <= STAR_DMR_DIRECT && channel->slot >= 1u &&
           channel->slot <= 2u && channel->colour_code <= 15u;
}

static bool call_valid(const star_dmr_call_t *call)
{
    return call && call->source && call->source <= 0xffffffu &&
           call->destination && call->destination <= 0xffffffu;
}

static bool same_call(const star_dmr_call_t *a, const star_dmr_call_t *b)
{
    return a->source == b->source && a->destination == b->destination &&
           a->individual == b->individual;
}

static uint64_t get_bits(const uint8_t *bytes, unsigned first, unsigned count)
{
    uint64_t bits = 0;
    for (unsigned k = first; k < first + count; k++)
        bits = (bits << 1) | ((bytes[k / 8u] >> (7u - k % 8u)) & 1u);
    return bits;
}

/* Fields are written once into a zeroed burst. */
static void put_bits(uint8_t *bytes, unsigned first, unsigned count, uint64_t bits)
{
    for (unsigned k = first + count; k > first; bits >>= 1) {
        --k;
        bytes[k / 8u] |= (uint8_t)((bits & 1u) << (7u - k % 8u));
    }
}

static uint64_t sync_pattern(const star_dmr_channel_t *channel, bool data)
{
    if (channel->mode == STAR_DMR_DIRECT)
        return direct_sync[channel->slot - 1u][data];
    dmr_sync_class_t kind;
    if (channel->mode == STAR_DMR_MOBILE)
        kind = data ? DMR_SYNC_MS_DATA : DMR_SYNC_MS_VOICE;
    else
        kind = data ? DMR_SYNC_BS_DATA : DMR_SYNC_BS_VOICE;
    return get_bits(dmr_sync_pattern(kind), 0, DMR_SYNC_BITS);
}

static bool has_sync(uint64_t received, const star_dmr_channel_t *channel, bool data)
{
    uint64_t differences = received ^ sync_pattern(channel, data);
    for (unsigned i = 0; i < MAX_SYNC_ERRORS && differences; i++)
        differences &= differences - 1u;
    return differences == 0;
}

/* RS(12,9) generation follows LakeShark dmr_lc.c and its cross-checked host
 * vectors. Both the header and terminator use the same parity, with different
 * octet masks. The DMR core exposes the checker and the other wire encoders. */
static uint8_t gf_multiply(uint8_t a, uint8_t b)
{
    uint8_t product = 0;
    while (b) {
        if (b & 1u) product ^= a;
        a = (uint8_t)((a << 1) ^ ((a & 0x80u) ? 0x1du : 0u));
        b >>= 1;
    }
    return product;
}

static void data_packet(const star_dmr_channel_t *channel, uint8_t type, const uint8_t block[12],
                        uint8_t burst[STAR_DMR_BURST_BYTES])
{
    uint8_t coded[(DMR_BPTC_BITS + 7u) / 8u];
    dmr_bptc_encode(block, coded);
    const uint32_t slot = dmr_slot_type_encode((uint8_t)((channel->colour_code << 4) | type));

    memset(burst, 0, STAR_DMR_BURST_BYTES);
    memcpy(burst, coded, 12);
    put_bits(burst, 96, 2, get_bits(coded, 96, 2));
    put_bits(burst, 98, 10, slot >> 10);
    put_bits(burst, DMR_SYNC_OFFSET_BITS, DMR_SYNC_BITS, sync_pattern(channel, true));
    put_bits(burst, 156, 10, slot & 0x3ffu);
    put_bits(burst, 166, 2, get_bits(coded, 98, 2));
    /* Coded bit 100 and burst bit 168 still differ in octet alignment. */
    for (unsigned i = 0; i < 12; i++)
        burst[21u + i] = (uint8_t)get_bits(coded, 100u + 8u * i, 8);
}

static void full_lc_burst(const star_dmr_tx_t *tx, uint8_t type,
                          uint8_t burst[STAR_DMR_BURST_BYTES])
{
    uint8_t block[12];
    uint8_t parity[3] = {0};
    memcpy(block, tx->lc, sizeof(tx->lc));
    for (unsigned i = 0; i < sizeof(tx->lc); i++) {
        uint8_t feedback = (uint8_t)(block[i] ^ parity[2]);
        parity[2] = (uint8_t)(parity[1] ^ gf_multiply(14, feedback));
        parity[1] = (uint8_t)(parity[0] ^ gf_multiply(56, feedback));
        parity[0] = gf_multiply(64, feedback);
    }
    const uint8_t mask = type == LC_HEADER ? 0x96u : 0x99u;
    for (unsigned i = 0; i < 3; i++) block[9u + i] = (uint8_t)(parity[2u - i] ^ mask);
    data_packet(&tx->channel, type, block, burst);
}

bool star_dmr_tx_timing(const star_dmr_channel_t *channel, const uint8_t payload[8],
                        uint8_t burst[STAR_DMR_BURST_BYTES])
{
    if (!channel_valid(channel) || channel->mode != STAR_DMR_DIRECT || !payload || !burst)
        return false;
    uint8_t block[12] = {0x80u | DMR_CSBKO_CT_CSBK, 0};
    memcpy(block + 2, payload, 8);
    const uint16_t check = dmr_crc_ccitt(block, 10) ^ DMR_CRC_MASK_CSBK;
    block[10] = (uint8_t)(check >> 8);
    block[11] = (uint8_t)check;
    data_packet(channel, 3, block, burst);
    return true;
}

bool star_dmr_tx_begin(star_dmr_tx_t *tx, const star_dmr_channel_t *channel,
                       const star_dmr_call_t *call, uint8_t burst[STAR_DMR_BURST_BYTES])
{
    if (!tx || !channel_valid(channel) || !call_valid(call) || !burst) return false;
    const dmr_lc_t lc = {
        .flco = call->individual ? DMR_FLCO_UNIT_VOICE : DMR_FLCO_GROUP_VOICE,
        .source = call->source,
        .destination = call->destination,
    };
    *tx = (star_dmr_tx_t){ .channel = *channel, .active = true };
    dmr_lc_pack(&lc, tx->lc);
    dmr_emb_lc_encode(tx->lc, tx->embedded);
    full_lc_burst(tx, LC_HEADER, burst);
    return true;
}

bool star_dmr_tx_voice(star_dmr_tx_t *tx,
                       const star_dmr_codeword_t frames[STAR_DMR_VOICE_FRAMES],
                       uint8_t burst[STAR_DMR_BURST_BYTES])
{
    if (!tx || !tx->active || !frames || !burst) return false;
    memset(burst, 0, STAR_DMR_BURST_BYTES);
    memcpy(burst, frames[0].bytes, STAR_DMR_CODEWORD_BYTES);
    put_bits(burst, 72, 36, get_bits(frames[1].bytes, 0, 36));
    put_bits(burst, 156, 36, get_bits(frames[1].bytes, 36, 36));
    memcpy(burst + 24, frames[2].bytes, STAR_DMR_CODEWORD_BYTES);

    uint64_t middle = sync_pattern(&tx->channel, false);
    if (tx->phase != 0u) {
        const uint16_t emb = dmr_emb_encode(tx->channel.colour_code, false, voice_lcss[tx->phase]);
        const uint32_t fragment = tx->phase <= 4u ? tx->embedded[tx->phase - 1u] : 0u;
        middle = ((uint64_t)(emb >> 8) << 40) | ((uint64_t)fragment << 8) | (emb & 0xffu);
    }
    put_bits(burst, DMR_SYNC_OFFSET_BITS, DMR_SYNC_BITS, middle);
    tx->phase = (uint8_t)((tx->phase + 1u) % 6u);
    return true;
}

bool star_dmr_tx_end(star_dmr_tx_t *tx, uint8_t burst[STAR_DMR_BURST_BYTES])
{
    if (!tx || !tx->active || !burst) return false;
    full_lc_burst(tx, LC_TERMINATOR, burst);
    tx->active = false;
    return true;
}

void star_dmr_burst_to_dibits(const uint8_t burst[STAR_DMR_BURST_BYTES],
                              uint8_t dibits[STAR_DMR_BURST_DIBITS])
{
    for (unsigned i = 0; i < STAR_DMR_BURST_DIBITS; i++)
        dibits[i] = (uint8_t)((burst[i / 4u] >> (6u - 2u * (i % 4u))) & 3u);
}

bool star_dmr_rx_init(star_dmr_rx_t *rx, const star_dmr_channel_t *channel)
{
    if (!rx || !channel_valid(channel)) return false;
    *rx = (star_dmr_rx_t){ .channel = *channel };
    return true;
}

void star_dmr_rx_gap(star_dmr_rx_t *rx)
{
    if (rx) *rx = (star_dmr_rx_t){ .channel = rx->channel };
}

static bool clear_call(const dmr_lc_t *lc, star_dmr_call_t *call)
{
    if (lc->protect_flag || lc->fid || (lc->service_options & PRIVACY_OPTION) ||
        (lc->flco != DMR_FLCO_GROUP_VOICE && lc->flco != DMR_FLCO_UNIT_VOICE))
        return false;
    *call = (star_dmr_call_t){
        .source = lc->source,
        .destination = lc->destination,
        .individual = lc->flco == DMR_FLCO_UNIT_VOICE,
    };
    return call_valid(call);
}

static void set_event(const star_dmr_rx_t *rx, star_dmr_event_t *event,
                      star_dmr_event_kind_t kind)
{
    *event = (star_dmr_event_t){ .kind = kind, .channel = rx->channel, .call = rx->call };
}

static star_dmr_event_kind_t receive_lc(star_dmr_rx_t *rx, const uint8_t *burst,
                                        star_dmr_event_t *event)
{
    uint8_t colour, type, coded[(DMR_BPTC_BITS + 7u) / 8u], block[12];
    dmr_lc_t lc;
    star_dmr_call_t call;
    if (dmr_burst_slot_type(burst, &colour, &type) < 0 ||
        colour != rx->channel.colour_code || (type != LC_HEADER && type != LC_TERMINATOR))
        return STAR_DMR_NONE;
    dmr_burst_extract_bptc(burst, coded);
    if (dmr_bptc_decode(coded, block) < 0 || !dmr_lc_decode(block, type, &lc) ||
        !clear_call(&lc, &call))
        return STAR_DMR_NONE;

    if (type == LC_TERMINATOR &&
        (!rx->have_clear_lc || !same_call(&rx->call, &call))) return STAR_DMR_NONE;
    if (type == LC_HEADER)
        *rx = (star_dmr_rx_t){ .channel = rx->channel, .call = call, .have_clear_lc = true };
    const star_dmr_event_kind_t kind = type == LC_HEADER ? STAR_DMR_START : STAR_DMR_END;
    set_event(rx, event, kind);
    return kind;
}

static bool receive_embedded(star_dmr_rx_t *rx, const uint8_t *burst, unsigned phase)
{
    uint8_t colour, lcss;
    bool privacy;
    if (dmr_emb_decode(dmr_burst_emb(burst), &colour, &privacy, &lcss) < 0 ||
        colour != rx->channel.colour_code || privacy || lcss != voice_lcss[phase])
        return false;
    if (phase <= 4u) rx->embedded[phase - 1u] = dmr_burst_embedded(burst);
    if (phase == 4u) {
        uint8_t block[12] = {0};          /* LC occupies the first nine octets. */
        dmr_lc_t lc;
        star_dmr_call_t call;
        if (dmr_emb_lc_decode(rx->embedded, block) < 0) return false;
        dmr_lc_parse(block, &lc);
        /* Standard embedded metadata carries no call identity. Keep tracking
         * the superframe and retain any previously validated voice LC. */
        if (!lc.protect_flag && !lc.fid &&
            ((lc.flco >= DMR_FLCO_TA_HEADER && lc.flco <= DMR_FLCO_TA_BLOCK3) ||
             lc.flco == DMR_FLCO_GPS)) return true;
        if (!clear_call(&lc, &call) || (rx->have_clear_lc && !same_call(&rx->call, &call)))
            return false;
        rx->call = call;
        rx->have_clear_lc = true;
    }
    return true;
}

star_dmr_event_kind_t star_dmr_rx_burst(star_dmr_rx_t *rx,
                                       const uint8_t burst[STAR_DMR_BURST_BYTES],
                                       star_dmr_event_t *event)
{
    if (!rx || !channel_valid(&rx->channel) || !burst || !event) return STAR_DMR_NONE;
    const uint64_t middle = get_bits(burst, DMR_SYNC_OFFSET_BITS, DMR_SYNC_BITS);
    if (has_sync(middle, &rx->channel, true)) {
        const star_dmr_event_kind_t result = receive_lc(rx, burst, event);
        if (result != STAR_DMR_START) star_dmr_rx_gap(rx);
        return result;
    }

    unsigned phase = rx->next_phase;
    if (has_sync(middle, &rx->channel, false)) {
        if (phase != 0u) star_dmr_rx_gap(rx);
        phase = 0;
        rx->have_voice_sync = true;
    } else if (!rx->have_voice_sync || phase == 0u || !receive_embedded(rx, burst, phase)) {
        star_dmr_rx_gap(rx);
        return STAR_DMR_NONE;
    }
    rx->next_phase = (uint8_t)((phase + 1u) % 6u);
    if (!rx->have_clear_lc) return STAR_DMR_NONE;

    uint8_t frames[DMR_VOICE_FRAMES][DMR_AMBE_BYTES];
    dmr_burst_extract_voice(burst, frames);
    set_event(rx, event, STAR_DMR_VOICE);
    event->phase = (uint8_t)phase;
    event->first_voice = !rx->emitted_voice;
    rx->emitted_voice = true;
    for (unsigned i = 0; i < STAR_DMR_VOICE_FRAMES; i++)
        memcpy(event->frames[i].bytes, frames[i], DMR_AMBE_BYTES);
    return STAR_DMR_VOICE;
}

bool star_dmr_dmo_rx_init(star_dmr_dmo_rx_t *rx, const star_dmr_channel_t *channel)
{
    if (!rx || !channel_valid(channel) || channel->mode != STAR_DMR_DIRECT) return false;
    const star_dmr_channel_t config = *channel;
    memset(rx, 0, sizeof(*rx));
    return star_dmr_rx_init(&rx->rx, &config);
}

/* Within this sliding window the centre is always at dibit 54. */
static uint64_t stream_sync(const star_dmr_dmo_rx_t *rx)
{
    uint64_t middle = 0;
    for (unsigned i = 0; i < DMR_SYNC_BITS / 2u; i++) {
        const unsigned at = (rx->at + DMR_SYNC_OFFSET_BITS / 2u + i) % STAR_DMR_BURST_DIBITS;
        middle = (middle << 2) | rx->history[at];
    }
    return middle;
}

star_dmr_event_kind_t star_dmr_dmo_rx_dibit(star_dmr_dmo_rx_t *rx, uint8_t dibit,
                                           star_dmr_event_t *event)
{
    if (!rx || rx->rx.channel.mode != STAR_DMR_DIRECT || !event) return STAR_DMR_NONE;
    if (dibit > 3u) {
        (void)star_dmr_dmo_rx_init(rx, &rx->rx.channel);
        return STAR_DMR_NONE;
    }
    rx->history[rx->at] = dibit;
    rx->at = (uint16_t)((rx->at + 1u) % STAR_DMR_BURST_DIBITS);
    if (rx->filled < STAR_DMR_BURST_DIBITS) rx->filled++;
    if (rx->filled < STAR_DMR_BURST_DIBITS) return STAR_DMR_NONE;

    if (rx->until_burst) {
        if (--rx->until_burst) return STAR_DMR_NONE;
    } else {
        const uint64_t middle = stream_sync(rx);
        if (!has_sync(middle, &rx->rx.channel, true) &&
            !has_sync(middle, &rx->rx.channel, false))
            return STAR_DMR_NONE;
    }

    uint8_t burst[STAR_DMR_BURST_BYTES] = {0};
    for (unsigned i = 0; i < STAR_DMR_BURST_DIBITS; i++)
        burst[i / 4u] = (uint8_t)((burst[i / 4u] << 2) |
                                 rx->history[(rx->at + i) % STAR_DMR_BURST_DIBITS]);
    const star_dmr_event_kind_t result = star_dmr_rx_burst(&rx->rx, burst, event);
    if (rx->rx.have_clear_lc || rx->rx.have_voice_sync) rx->until_burst = 2u * STAR_DMR_SLOT_DIBITS;
    return result;
}
