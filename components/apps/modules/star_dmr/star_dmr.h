/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_STAR_DMR_H
#define LS_STAR_DMR_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Packed MSB first. A 132-symbol payload sits inside a 144-symbol slot.
 * Callers provide the guard or CACH and schedule the 4,800 symbol/s stream. */
#define STAR_DMR_BURST_BYTES 33u
#define STAR_DMR_BURST_DIBITS 132u
#define STAR_DMR_SLOT_DIBITS 144u
#define STAR_DMR_CODEWORD_BYTES 9u
#define STAR_DMR_VOICE_FRAMES 3u

typedef enum {
    STAR_DMR_MOBILE = 1,
    STAR_DMR_BASE,
    STAR_DMR_DIRECT,
} star_dmr_mode_t;

typedef struct {
    star_dmr_mode_t mode;
    uint8_t slot;                       /* 1 or 2 */
    uint8_t colour_code;                /* 0 through 15 */
} star_dmr_channel_t;

typedef struct {
    uint32_t source;                     /* nonzero 24-bit radio ID */
    uint32_t destination;                /* nonzero 24-bit radio or group ID */
    bool individual;
} star_dmr_call_t;

typedef struct {
    uint8_t bytes[STAR_DMR_CODEWORD_BYTES];
} star_dmr_codeword_t;

typedef struct {
    star_dmr_channel_t channel;
    uint8_t lc[9];
    uint32_t embedded[4];
    uint8_t phase;
    bool active;
} star_dmr_tx_t;

/* Begin emits a voice LC header, voice emits one A–F burst in sequence,
 * and end emits a terminator with LC. Only supply clear AMBE+2 codewords.
 * Each successful call writes a complete burst. On error, state and output
 * are unchanged. */
bool star_dmr_tx_begin(star_dmr_tx_t *tx, const star_dmr_channel_t *channel,
                       const star_dmr_call_t *call, uint8_t burst[STAR_DMR_BURST_BYTES]);
bool star_dmr_tx_voice(star_dmr_tx_t *tx,
                       const star_dmr_codeword_t frames[STAR_DMR_VOICE_FRAMES],
                       uint8_t burst[STAR_DMR_BURST_BYTES]);
bool star_dmr_tx_end(star_dmr_tx_t *tx, uint8_t burst[STAR_DMR_BURST_BYTES]);

/* Encode a Channel Timing CSBK from the eight timing information octets. */
bool star_dmr_tx_timing(const star_dmr_channel_t *channel, const uint8_t payload[8],
                        uint8_t burst[STAR_DMR_BURST_BYTES]);

/* Four-level wire dibits 0, 1, 2, 3 map to +1, +3, -1, -3 respectively. */
void star_dmr_burst_to_dibits(const uint8_t burst[STAR_DMR_BURST_BYTES],
                              uint8_t dibits[STAR_DMR_BURST_DIBITS]);

typedef enum {
    STAR_DMR_NONE = 0,
    STAR_DMR_START,
    STAR_DMR_VOICE,
    STAR_DMR_END,
} star_dmr_event_kind_t;

typedef struct {
    star_dmr_event_kind_t kind;
    star_dmr_channel_t channel;
    star_dmr_call_t call;
    uint8_t phase;                       /* 0–5 for voice bursts A–F */
    bool first_voice;                    /* reset the slot's decoder history */
    star_dmr_codeword_t frames[STAR_DMR_VOICE_FRAMES];
} star_dmr_event_t;

typedef struct {
    star_dmr_channel_t channel;
    star_dmr_call_t call;
    uint32_t embedded[4];
    uint8_t next_phase;
    bool have_clear_lc;
    bool have_voice_sync;
    bool emitted_voice;
} star_dmr_rx_t;

/* One receive context per assigned slot. Inputs must already be aligned and
 * assigned to this slot. In mobile/base mode, sync alone has no slot identity.
 * Call star_dmr_rx_gap for a lost slot or a discontinuity. Voice is released
 * only after a validated clear header or embedded LC. A late-entry stream
 * first reports VOICE at burst E. NONE leaves the event output untouched. */
bool star_dmr_rx_init(star_dmr_rx_t *rx, const star_dmr_channel_t *channel);
void star_dmr_rx_gap(star_dmr_rx_t *rx);
star_dmr_event_kind_t star_dmr_rx_burst(star_dmr_rx_t *rx,
                                       const uint8_t burst[STAR_DMR_BURST_BYTES],
                                       star_dmr_event_t *event);

typedef struct {
    star_dmr_rx_t rx;
    uint8_t history[STAR_DMR_BURST_DIBITS];
    uint16_t filled;
    uint16_t at;
    uint16_t until_burst;
} star_dmr_dmo_rx_t;

/* Direct mode stream acquisition after clock recovery and polarity
 * normalization. Supply one dibit per symbol, including the guard and other
 * slot. Once synced, the next selected burst is 288 symbols later. Reinit on
 * discontinuity. The assigned direct slot comes from its own sync pattern. */
bool star_dmr_dmo_rx_init(star_dmr_dmo_rx_t *rx, const star_dmr_channel_t *channel);
star_dmr_event_kind_t star_dmr_dmo_rx_dibit(star_dmr_dmo_rx_t *rx, uint8_t dibit,
                                           star_dmr_event_t *event);

#ifdef __cplusplus
}
#endif

#endif /* LS_STAR_DMR_H */
