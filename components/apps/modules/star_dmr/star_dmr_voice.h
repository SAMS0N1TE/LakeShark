/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_STAR_DMR_VOICE_H
#define LS_STAR_DMR_VOICE_H
#include "star_dmr_encoder.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    STAR_DMR_SLOT_US = 30000, STAR_DMR_PERIOD_US = 60000,
    STAR_DMR_PDM_RATE = 67200, STAR_DMR_PDM_DEVIATION = 3600,
    STAR_DMR_PACKET_BYTES = 238, STAR_DMR_QUEUE = 500,
    STAR_DMR_ARM_US = 10000, STAR_DMR_SETUP_US = 5000,
    STAR_DMR_TX_LIMIT_US = 30000000
};

/* A TDMA controller supplies the current channel timing state on termination.
 * The clock and channel grant are inputs. This is not a timing leader. */
typedef struct {
    uint32_t leader, source;       /* 20-bit timing IDs */
    uint16_t age;                   /* 11-bit Sync Age */
    uint8_t generation, leader_di, source_di, opcode;
    bool new_leader;
} star_dmr_timing_t;

typedef struct {
    star_dmr_channel_t channel;
    star_dmr_call_t call;
    unsigned pcm_rate;              /* mono 8000 or 16000 */
    unsigned launch_delay_us;       /* measured SetTx to first payload bit */
    bool aligned;                   /* externally acquired slot 1 start */
    bool live;                      /* a late microphone sends silence, not a fault */
    int64_t frame_epoch_us;
    bool (*timing)(void *, star_dmr_timing_t *);
    void *context;
} star_dmr_voice_cfg_t;

typedef enum {
    STAR_DMR_FAULT = -1, STAR_DMR_WAIT = 0, STAR_DMR_READY, STAR_DMR_COMPLETE
} star_dmr_result_t;
typedef enum {
    STAR_DMR_HEADER, STAR_DMR_SPEECH, STAR_DMR_TERMINATOR, STAR_DMR_TIMING
} star_dmr_kind_t;
typedef enum {
    STAR_DMR_OK, STAR_DMR_CANCELLED, STAR_DMR_LATE, STAR_DMR_UNDERRUN,
    STAR_DMR_TIMEOUT, STAR_DMR_BAD_TIMING, STAR_DMR_CODEC, STAR_DMR_RADIO
} star_dmr_fault_t;
typedef struct {
    int64_t slot_us, launch_us, deadline_us;
    star_dmr_kind_t kind;
    unsigned phase;
    uint8_t burst[STAR_DMR_BURST_BYTES];
    uint8_t packed[STAR_DMR_PACKET_BYTES];
} star_dmr_packet_t;

typedef struct {
    star_dmr_encoder_t encoder;
    int16_t input[160], fir[31];
    unsigned fill, pos, parity;
    star_dmr_codeword_t frames[STAR_DMR_QUEUE], silence;
    /* One producer writes head and released. One consumer writes tail.
     * Cross-task flags are accessed only through the API. */
    unsigned head, tail, released, fault;
    star_dmr_voice_cfg_t cfg;
    star_dmr_tx_t framer;
    uint8_t header[STAR_DMR_BURST_BYTES];
    int16_t taps[14][16];
    int64_t slot_us, start_us, last_poll_us;
    unsigned bursts, encoded, padded, clipped;
    bool armed, terminated, complete, initialized;
} star_dmr_voice_t;

/* Allocate the context outside the worker stack. Initialize while idle.
 * One producer calls write and finish. A partial write is backpressure:
 * retain and retry the surplus PCM. A negative result is terminal. */
bool star_dmr_voice_init(star_dmr_voice_t *v, const star_dmr_voice_cfg_t *cfg);
int star_dmr_voice_write(star_dmr_voice_t *v, const int16_t *pcm, int n);
/* Producer only. Silence for samples the capture lost, half a second at
 * most, so the stream keeps its lead. False when the call has ended. */
bool star_dmr_voice_gap(star_dmr_voice_t *v, unsigned samples);
bool star_dmr_voice_finish(star_dmr_voice_t *v);
void star_dmr_voice_abort(star_dmr_voice_t *v, star_dmr_fault_t why);
star_dmr_fault_t star_dmr_voice_fault(const star_dmr_voice_t *v);
/* Consumer only. Each READY transfers one whole packet to the caller,
 * which must submit it exactly once by launch_us or abort the session. */
star_dmr_result_t star_dmr_voice_next(star_dmr_voice_t *v, int64_t now_us,
                                      star_dmr_packet_t *packet);
#ifdef __cplusplus
}
#endif
#endif
