#ifndef LR_WF_SESSION_H
#define LR_WF_SESSION_H
#include "esp_err.h"
#include "ls_lora.h"
#include "ls_sx_slope.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* UI holds the radio until stop returns. Owner confirms each tune by receiving
 * checked blocks; center remains zero until then. start is nonblocking. */
esp_err_t lr_wf_start(uint32_t hz);
/* The chip in the socket can run this session: an LR2021, or the T-Display's
 * SX1262 through its sign I/Q (ls_sx_slope.h), 150 to 960 MHz. The SX1262
 * hands out the same 125k IQ16 with the level rebuilt from its signs
 * (sx_sign_wide.h): relative to the noise, and never over about 18 dB of it.
 * No wide or broadcast mode there; those settings are ignored or refused. */
static inline bool lr_wf_sx(void) { return LS_BOARD_DEVIATION && ls_lora_fitted() == LS_LORA_CHIP_SX126X; }
static inline bool lr_wf_available(void) { return ls_lora_chip() == LS_LORA_CHIP_LR20XX || lr_wf_sx(); }
/* Single owner invokes consumer before releasing each checked block. Never
 * block here. NULL/0 signals a discontinuity and requires a full DSP reset.
 * Consumer registration is immutable until stop returns. */
typedef void (*lr_wf_consumer_t)(void *, const uint8_t *, size_t, bool spare);
esp_err_t lr_wf_start_consumer(uint32_t hz, lr_wf_consumer_t consume, void *ctx);
/* Signed IQ8, 250000 pairs/s, widest matched filter (192 kHz).
 * The ordinary 125k taps still see the down-converted channel. */
esp_err_t lr_wf_start_broadcast(uint32_t hz, lr_wf_consumer_t consume);
typedef struct { uint32_t lost_pairs, gaps; bool done; esp_err_t error; } lr_wf_stats;
void lr_wf_get_stats(lr_wf_stats *out);
void lr_wf_stop_stats(lr_wf_stats *out);
void lr_wf_stop(void);
/* Stops the session only when it is the one started with this consumer and
 * ctx; true when it stopped it. lr_wf_stop ends whatever session exists, so
 * an owner cleaning up after itself could end FM's or another app's.
 * Consumer-less owners (the waterfall, RF SURVEY) start with
 * lr_wf_start_consumer(hz, NULL, &their_tag) to be told apart. */
bool lr_wf_stop_if(lr_wf_consumer_t consume, void *ctx);
bool lr_wf_stop_if_stats(lr_wf_consumer_t consume, void *ctx, lr_wf_stats *out);

/* Wide mode, off by default. The LO sits offset_hz below the channel, the
 * 576k IQ8 route streams, and a down-converter in the owner task hands the
 * consumer and the waterfall the same 125k IQ16 they get today, at most 256
 * pairs a call, with the channel at 0 Hz: the LO's DC leakage and centre
 * spurs land offset_hz away, outside the channel. A running session moves
 * to the new setting by restarting its stream (the consumer sees one NULL/0
 * reset); a retune already restarts it. Any change clears the counters. */
#define LR_WF_WIDE_OFFSET_HZ     100000   /* a general offset (oscillator mix) */
/* The setting at boot: 576k/4, where lr_ddc mixes by sign and swap instead
   of an oscillator, its cheapest case. */
#define LR_WF_WIDE_DEFAULT_HZ    144000
#define LR_WF_WIDE_OFFSET_MIN_HZ 10000
#define LR_WF_WIDE_OFFSET_MAX_HZ 225000   /* 576k/2 - 125k/2: lr_ddc's limit */
/* |offset_hz| outside MIN..MAX is ESP_ERR_INVALID_ARG; the sign picks the side. */
esp_err_t lr_wf_set_wide(bool on, int32_t offset_hz);
/* The setting alone, cheap enough to poll per block. */
bool lr_wf_wide_on(void);
/* Chip wide (on by default): every run takes 1 MS/s and the LR2021 itself
 * mixes and decimates to the same 125k IQ16 (lr20xx_chip_ddc_live), the
 * LO 250 kHz below the channel (above it near the bottom of the range); no
 * down-converter or FIFO polling on the ESP32-P4. The offset setting does
 * not apply. Gain is the chip's AGC. Off, runs are narrow unless wide is on.
 * A radio that refuses the program drops back to those for the boot. */
void lr_wf_set_wide_chip(bool on);
void lr_wf_chip_retry(void);
bool lr_wf_wide_chip_on(void);
/* A run of the shared session now would be wide: WIDE I/Q, or chip wide
   that the radio has not refused. What P25 follows. */
bool lr_wf_shared_wide(void);
/* A run at hz now would be chip wide: ON-CHIP on, not refused this boot,
   and a chip LO that fits hz. P25 goes wide only on this (12-09: the raw
   576k route holds core 0 and its watchdog dumps stall the panel). */
bool lr_wf_chip_wide_for(uint32_t hz);
/* An owner that wants wide whatever the setting (`p25 lrwide on`) pins it
   for its session and clears the pin when it stops; the setting and its
   counters are untouched. Set it before start, or the next run switches. */
void lr_wf_set_wide_force(bool on);
typedef struct {
    bool on; int32_t offset_hz;          /* the setting                        */
    bool active, wide;                   /* a stream runs; that run is wide    */
    bool chip_on, chip;                  /* the chip setting; this run is chip wide */
    bool chip_failed;                    /* the radio refused it this boot     */
    uint32_t channel_hz, lo_hz, rate_hz; /* the running stream, 0 when none   */
    uint32_t ddc_mcycles, expand_mcycles;/* per input pair x1000, last ~1 s    */
    uint32_t queue_slots, queue_high_water, queue_drops;
    uint32_t fifo_overflows, fifo_full;  /* FIFO flag overflows, level-full ends */
    uint32_t runs, switches;             /* wide streams started, in-session moves */
    uint32_t in_pairs, out_pairs, ddc_dropped;
    /* The last wide run that lost samples: when (us into the run), the
       worst gap between FIFO reads, the worst wake lateness, the longest
       drain and the peak FIFO level. All 0 until one does. */
    uint32_t bad_at_us, bad_drain_gap_us, bad_wake_late_us, bad_drain_us, bad_peak_fifo;
    uint32_t bad_level_us, bad_read_us, bad_publish_us, bad_agc_us; /* worst single steps */
    uint32_t bad_busy_us;                /* worst BUSY wait inside a read      */
    /* In-session retunes (lr_wf_retune): how many, and the request-to-first-
       block time of the last and the slowest, narrow or wide. */
    uint32_t retunes, retune_us, retune_max_us;
} lr_wf_wide_status;
void lr_wf_wide_get(lr_wf_wide_status *out);

/* Move the running session to hz without ending it: the capture stops, the
 * consumer sees one NULL/0 reset, and the next block is the new channel.
 * Narrow re-programs the modem there; wide only moves the LO and keeps the
 * down-converter's filter, so a hop costs one chip recovery either way and
 * wide skips the modem's re-program. For trunking (P25 grant follow).
 * ESP_ERR_INVALID_STATE without a live session, INVALID_ARG off the band. */
esp_err_t lr_wf_retune(uint32_t hz);

/* One observer of the checked blocks the owner hands out, narrow or wide:
 * 125k IQ16 with the channel at 0 Hz. Called on the owner task after the
 * consumer; it must only copy what it wants and return. NULL removes it. */
typedef void (*lr_wf_tap_t)(const uint8_t *iq16, size_t bytes, uint32_t channel_hz);
void lr_wf_set_tap(lr_wf_tap_t tap);
/* The capture tap, separate from the RF LAB tap above: a copy of every block
   the consumer gets (125k IQ16, the channel at 0 Hz), on the owner task, for
   TIME MACHINE (ls_tmach.h): hz is the channel, and NULL/0 is the consumer's
   own discontinuity. It must copy and return. NULL removes it. */
typedef void (*lr_wf_capture_tap_t)(uint32_t hz, const uint8_t *iq16, size_t bytes);
void lr_wf_set_capture_tap(lr_wf_capture_tap_t tap);
/* The same tap for RECEIVER and P25 on the SX1262, which read the chip's
   31250 pairs a second themselves: four times as many go out, on the line
   between two of them, so a clip is the 125k one its decoders know. One
   caller at a time. NULL or 0 is a discontinuity. */
void lr_wf_capture_narrow(uint32_t hz, const int16_t *pairs, int n);
#ifdef __cplusplus
}
#endif
#endif
