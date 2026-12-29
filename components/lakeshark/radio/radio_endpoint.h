/* SPDX-License-Identifier: GPL-3.0-or-later
   LakeShark original. Not librtlsdr - see UPSTREAM.md in this
   directory for which files here are third-party and which are ours. */
#ifndef LS_RADIO_ENDPOINT_H
#define LS_RADIO_ENDPOINT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_RADIO_ENDPOINT_ID_MAX       48
#define LS_RADIO_ENDPOINT_NAME_MAX     64
#define LS_RADIO_OWNER_MAX             32
#define LS_RADIO_MAX_FREQUENCY_RANGES   4
#define LS_RADIO_MAX_RATE_RANGES        8

/* Stable service identity used by explicit RTL diagnostics and recovery. */
#define LS_RADIO_ENDPOINT_RTL_USB "rtl-sdr.usb"
#define LS_RADIO_ENDPOINT_HACKRF_USB "hackrf.usb"
/* The Wi-Fi coprocessor, for looks at 2 GHz (c6_sdr.h). */
#define LS_RADIO_ENDPOINT_COPROCESSOR "coprocessor.sdr"

typedef struct ls_radio_session ls_radio_session_t;

typedef enum {
    LS_RADIO_ENDPOINT_ATTACHED = 0,
    LS_RADIO_ENDPOINT_DETACHED,
} ls_radio_endpoint_event_kind_t;

typedef struct {
    ls_radio_endpoint_event_kind_t kind;
    char endpoint_id[LS_RADIO_ENDPOINT_ID_MAX];
    uint32_t capabilities;
} ls_radio_endpoint_event_t;

typedef void (*ls_radio_endpoint_event_fn)(
    const ls_radio_endpoint_event_t *event, void *user);

typedef enum {
    LS_RADIO_OK               = 0,
    LS_RADIO_ERR_INVALID      = -1,
    LS_RADIO_ERR_UNAVAILABLE  = -2,
    LS_RADIO_ERR_BUSY         = -3,
    LS_RADIO_ERR_DISCONNECTED = -4,
    LS_RADIO_ERR_UNSUPPORTED  = -5,
    LS_RADIO_ERR_IO           = -6,
    LS_RADIO_ERR_TIMEOUT      = -7,
    LS_RADIO_ERR_STOPPED      = -8,
    LS_RADIO_ERR_NO_MEMORY    = -9,
    LS_RADIO_ERR_EXISTS       = -10,
} ls_radio_err_t;

typedef enum {
    LS_RADIO_RX_IQ_U8  = 1u << 0,
    LS_RADIO_RX_PACKET = 1u << 1,
    LS_RADIO_TX_PACKET = 1u << 2,
    /* Short recordings with gaps between them, never a stream. An endpoint
       has this INSTEAD of LS_RADIO_RX_IQ_U8, so no receiver that needs a
       stream can be given one. Configure, gain, start, retune and stop are
       the same calls; reading is ls_radio_iq_read_look. */
    LS_RADIO_RX_IQ_LOOKS = 1u << 3,
} ls_radio_cap_t;

typedef enum {
    LS_RADIO_IQ_FORMAT_NONE           = 0,
    LS_RADIO_IQ_FORMAT_U8_INTERLEAVED = 1u << 0,
    LS_RADIO_IQ_FORMAT_S16_INTERLEAVED = 1u << 1,   /* looks only */
} ls_radio_iq_format_t;

typedef enum {
    LS_RADIO_PACKET_FORMAT_NONE = 0,
    LS_RADIO_PACKET_FORMAT_RAW  = 1u << 0,
    LS_RADIO_PACKET_FORMAT_FSK  = 1u << 1,
    LS_RADIO_PACKET_FORMAT_LORA = 1u << 2,
} ls_radio_packet_format_t;

typedef enum {
    LS_RADIO_GAIN_AUTO = 0,
    LS_RADIO_GAIN_MANUAL,
} ls_radio_gain_mode_t;

typedef enum {
    LS_RADIO_DUPLEX_UNSPECIFIED = 0,
    LS_RADIO_DUPLEX_HALF,
    LS_RADIO_DUPLEX_FULL,
} ls_radio_duplex_t;

typedef struct {
    uint64_t min_hz;
    uint64_t max_hz;
} ls_radio_range_t;

typedef struct {
    uint32_t required_caps;
    uint64_t min_hz;
    uint64_t max_hz;
    uint32_t sample_rate_hz;
    uint32_t iq_format;
    uint32_t packet_format;
    const char *preferred_endpoint_id;
} ls_radio_requirements_t;

typedef struct {
    uint64_t center_hz;
    uint32_t sample_rate_hz;
    uint32_t bandwidth_hz;
    ls_radio_gain_mode_t gain_mode;
    int gain_tenths_db;
} ls_radio_iq_config_t;

/* Host transport evidence only. No device clock, sample sequence or complete
 * hardware-loss counter exists on RTL USB. Epochs never wrap into a match. */
typedef struct {
    bool known, fifo_reset_known, counters_saturated;
    uint64_t epoch, ring_rejected_bytes, transfer_error_events;
    uint64_t submission_error_events, flush_discarded_bytes;
} ls_radio_iq_transport_t;
typedef struct {
    bool known;
    uint64_t read_started_us, read_finished_us, context_epoch;
    uint64_t configured_center_hz;
    uint32_t nominal_rate_hz;
    ls_radio_iq_transport_t transport;
} ls_radio_iq_read_receipt_t;

/* Where samples from ls_radio_iq_read_look belong. */
#define LS_RADIO_LOOK_CLIPPED 1u     /* the converter was at its limit in this look */
typedef struct {
    uint32_t look;                   /* counts every look of the run, lost ones included */
    uint32_t lost;                   /* looks lost since the run began */
    uint16_t step;                   /* place in the sweep, 0 when staying */
    uint16_t flags;                  /* LS_RADIO_LOOK_* */
    uint32_t first_pair, pairs;      /* of these samples in the look; its length */
    uint64_t center_hz;              /* what the device says it was tuned to */
    uint32_t sample_rate_hz, bandwidth_hz;
    int gain_step;                   /* index of the device's gain table, NOT dB */
    uint64_t arrival_us;             /* host clock, last piece of the look */
    uint32_t device_us;              /* device clock at the start of the look */
} ls_radio_look_t;

/* Optional device-side RX diagnostics. HackRF GET_M0_STATE v1.06 layout.
 * Counters are bytes, not IQ pairs. A failed query means unknown, not zero.
 * Read after stopping RX so the diagnostic cannot disturb sample collection. */
typedef struct {
    uint16_t usb_api, requested_mode, request_flag;
    uint32_t active_mode, m0_count, m4_count;
    uint32_t num_shortfalls, longest_shortfall, shortfall_limit;
    uint32_t threshold, next_mode, error;
} ls_radio_iq_health_t;

#define LS_RADIO_PACKET_SYNC_MAX 8

typedef struct {
    uint64_t center_hz;
    uint32_t bandwidth_hz;
    uint32_t bitrate;
    uint32_t deviation_hz;
    uint32_t format;
    uint8_t sync_word[LS_RADIO_PACKET_SYNC_MAX];
    size_t sync_word_bytes;
    size_t max_payload_bytes;
} ls_radio_packet_config_t;

/* Front-end controls: settings of the receiver's analog end that outlast a
 * session and belong to the device, not to the app holding it. The values
 * and what each means are radio_frontend.h's; the registry only carries
 * them to the driver. A driver says which it answers in fe_ctls. */
typedef enum {
    LS_RADIO_FE_BIAS_T = 0,        /* DC on the antenna port: 0 off, 1 on   */
    LS_RADIO_FE_PPM,               /* reference correction, -200..200       */
    LS_RADIO_FE_DIGITAL_AGC,       /* RTL2832 demod AGC: 0 follow, 1 on, 2 off */
    LS_RADIO_FE_OFFSET_TUNING,     /* tune off centre to avoid DC: 0/1      */
    LS_RADIO_FE_AMP,               /* RF amp: 0 by gain, 1 off, 2 on        */
    LS_RADIO_FE_LNA_DB,            /* fixed LNA stage, -1 by gain           */
    LS_RADIO_FE_VGA_DB,            /* fixed baseband stage, -1 by gain      */
    LS_RADIO_FE_DIRECT_SAMPLING,   /* 0 off, 1 I branch, 2 Q branch         */
    LS_RADIO_FE_CTLS
} ls_radio_fe_ctl_t;
#define LS_RADIO_FE_BIT(c) (1u << (c))

typedef struct {
    uint8_t *data;
    size_t capacity;
    size_t bytes;
    int rssi_tenths_dbm;
    int snr_tenths_db;
    uint64_t timestamp_us;
    bool crc_ok;
} ls_radio_packet_t;

/* Driver callbacks return ls_radio_err_t values. cancel_read must be safe to
 * call concurrently with read and must make a blocked read return promptly. */
typedef struct {
    ls_radio_err_t (*iq_configure)(void *driver_ctx,
                                   const ls_radio_iq_config_t *requested,
                                   ls_radio_iq_config_t *actual);
    ls_radio_err_t (*iq_set_gain)(void *driver_ctx,
                                  ls_radio_gain_mode_t mode,
                                  int tenths_db,
                                  int *actual_tenths_db);
    ls_radio_err_t (*iq_start)(void *driver_ctx);
    ls_radio_err_t (*iq_read)(void *driver_ctx, void *dst, size_t bytes,
                              uint32_t timeout_ms, size_t *read_bytes);
    ls_radio_err_t (*iq_retune)(void *driver_ctx, uint64_t center_hz,
                                bool fast, uint64_t *actual_hz);
    ls_radio_err_t (*iq_stop)(void *driver_ctx);
    ls_radio_err_t (*packet_rx_configure)(
        void *driver_ctx, const ls_radio_packet_config_t *requested,
        ls_radio_packet_config_t *actual);
    ls_radio_err_t (*packet_rx_start)(void *driver_ctx);
    ls_radio_err_t (*packet_rx_read)(void *driver_ctx,
                                     ls_radio_packet_t *packet,
                                     uint32_t timeout_ms);
    ls_radio_err_t (*packet_rx_stop)(void *driver_ctx);
    void (*cancel_read)(void *driver_ctx);
    /* Recover is transport-specific, but invocation and accounting are keyed
     * by the endpoint service. It is only called while the endpoint is idle. */
    ls_radio_err_t (*recover)(void *driver_ctx);
    ls_radio_err_t (*iq_get_health)(void *driver_ctx, ls_radio_iq_health_t *out);
    /* Optional: tell the tuner its reference runs ppm fast (positive) or slow. */
    ls_radio_err_t (*iq_set_ppm)(void *driver_ctx, int ppm);
    bool (*iq_transport_status)(void *driver_ctx, ls_radio_iq_transport_t *out);
    /* Optional front-end control, no lease needed: write sets *value, read
     * fills it from the device where it can (a register read back), else
     * from what was last set. Serialized with the other control calls. */
    ls_radio_err_t (*fe_ctl)(void *driver_ctx, ls_radio_fe_ctl_t ctl,
                             bool write, int *value);
    /* Optional: the tuner's own gain steps in tenths of a dB, ascending, at
     * most max of them; answers how many, 0 when it has no table. */
    int (*fe_gains)(void *driver_ctx, int *tenths, int max);
    /* Optional: the device's lowest-power state with the device still
     * attached - stream stopped, tuner and converters powered down (a
     * T-Display-P4 cannot switch the USB-A port's 5 V, so this is the only
     * "off" an idle dongle has). Called by ls_radio_endpoint_idle_tick only
     * while nothing streams from it and no other call is in flight. The
     * driver wakes itself inside the next control call (configure, gain,
     * start, retune, ppm) and restores what was configured, so a holder that
     * sat idle never sees the difference. in_standby answers without
     * touching the device (it may be called under the registry lock). */
    ls_radio_err_t (*standby)(void *driver_ctx);
    bool (*in_standby)(void *driver_ctx);
    /* LS_RADIO_RX_IQ_LOOKS: required instead of iq_read. */
    ls_radio_err_t (*iq_read_look)(void *driver_ctx, int16_t *iq, size_t pairs,
                                   uint32_t timeout_ms, size_t *got, ls_radio_look_t *look);
    ls_radio_err_t (*iq_timing)(void *, bool timed, uint32_t first_us, uint32_t every_us, uint16_t jitter_us);
    /* Optional: walk steps centres from start_hz, one look each, over and over. */
    ls_radio_err_t (*iq_sweep)(void *driver_ctx, uint64_t start_hz, uint32_t step_hz, uint16_t steps);
} ls_radio_driver_ops_t;

typedef struct {
    const char *endpoint_id;
    const char *name;
    uint32_t capabilities;
    ls_radio_duplex_t duplex;
    uint32_t iq_formats;
    uint32_t packet_formats;
    const ls_radio_range_t *frequency_ranges;
    size_t frequency_range_count;
    bool tuner_model_known; /* model-derived bounds, not calibrated RF proof */
    const ls_radio_range_t *sample_rate_ranges;
    size_t sample_rate_range_count;
    const ls_radio_driver_ops_t *ops;
    void *driver_ctx;
    uint32_t fe_ctls;              /* LS_RADIO_FE_BIT()s fe_ctl answers     */
} ls_radio_endpoint_t;

typedef struct {
    char endpoint_id[LS_RADIO_ENDPOINT_ID_MAX];
    char name[LS_RADIO_ENDPOINT_NAME_MAX];
    uint32_t capabilities;
    ls_radio_duplex_t duplex;
    uint32_t iq_formats;
    uint32_t packet_formats;
    ls_radio_range_t frequency_ranges[LS_RADIO_MAX_FREQUENCY_RANGES];
    size_t frequency_range_count;
    bool tuner_model_known;
    ls_radio_range_t sample_rate_ranges[LS_RADIO_MAX_RATE_RANGES];
    size_t sample_rate_range_count;
    bool present;
    bool leased;
    bool streaming;
    bool paused;
    char owner[LS_RADIO_OWNER_MAX];
    bool configured;
    ls_radio_iq_config_t actual_iq;
    ls_radio_packet_config_t actual_packet;
    uint64_t bytes_read;
    uint64_t packets_read;
    /* Metadata only: process-lifetime tokens never wrap back into a match.
     * Context changes include attempted controls (unknown driver side effects).
     * A control in flight or token exhaustion makes the context unknown. */
    bool diagnostic_context_known;
    bool diagnostic_counter_known;
    uint64_t diagnostic_context_epoch;
    uint64_t diagnostic_counter_epoch;
    ls_radio_err_t last_error;
    /* Control operations - configure, gain, start, retune - that
       have failed with LS_RADIO_ERR_IO in a row, since the last one that
       succeeded or the last attach. Reads do not count: this measures
       whether the device answers requests, not whether samples arrive. */
    uint32_t control_io_errors;
    uint32_t fe_ctls;              /* LS_RADIO_FE_BIT()s the driver answers */
    bool standby_capable;          /* the driver has a standby to go to     */
    bool standby;                  /* it is there now                       */
    uint32_t idle_ms;              /* how long nothing has streamed from it */
    uint32_t standby_in_ms;        /* until the idle tick puts it there; 0
                                      when it is there, streaming or unable */
    uint32_t standbys;             /* times the idle tick put it there      */
} ls_radio_endpoint_info_t;

/* How long an endpoint may sit idle, powered, before the idle tick puts it
   in standby: with no holder at all, and with a holder that has stopped
   streaming (an app that kept its lease, or a dashboard STOP). */
#define LS_RADIO_STANDBY_FREE_MS 5000u
#define LS_RADIO_STANDBY_HELD_MS 30000u

/* The SDR watchdog: every endpoint with a standby that has sat idle past the
   limit above goes there. Blocks for the driver's USB control transfers, so
   it runs on a service task (radio_health_tick calls it), never the UI. */
void ls_radio_endpoint_idle_tick(void);

ls_radio_err_t ls_radio_endpoint_register(const ls_radio_endpoint_t *endpoint);
ls_radio_err_t ls_radio_endpoint_unregister(const char *endpoint_id);

size_t ls_radio_endpoint_count(void);
ls_radio_err_t ls_radio_endpoint_info(size_t index,
                                      ls_radio_endpoint_info_t *out);
ls_radio_err_t ls_radio_endpoint_get(const char *endpoint_id,
                                     ls_radio_endpoint_info_t *out);
/* Nonblocking metadata read for UI. No registry allocation; BUSY leaves out
   untouched so callers can retain their last snapshot. */
/* As try_get, waiting up to ms for the registry: for a first look that has
   no earlier answer to fall back on. */
ls_radio_err_t ls_radio_endpoint_get_within(const char *endpoint_id,
                                            ls_radio_endpoint_info_t *out, uint32_t ms);
ls_radio_err_t ls_radio_endpoint_try_get(const char *endpoint_id,
                                         ls_radio_endpoint_info_t *out);
bool ls_radio_endpoint_available(
    const ls_radio_requirements_t *requirements);
int ls_radio_endpoint_subscribe(ls_radio_endpoint_event_fn callback,
                                void *user);
ls_radio_err_t ls_radio_endpoint_recover(const char *endpoint_id);
/* A dashboard stop retains the lease, but blocks watch/retry starts until
 * explicitly allowed again. Refuse a changed owner instead of stopping it. */
ls_radio_err_t ls_radio_endpoint_pause(const char *endpoint_id,
                                      const char *owner, bool paused);
/* Bumped on every attach and every detach. An app that has stopped
   retrying a receiver that will not answer watches this to learn that
   something changed, without touching the device it has given up on. */
uint32_t ls_radio_endpoint_generation(void);

/* A front-end control on a present endpoint, whoever holds it (see
 * ls_radio_fe_ctl_t). UNAVAILABLE when it is not attached, UNSUPPORTED when
 * the driver does not answer that control. Blocks for the driver's USB
 * control transfers: not from the UI task (radio_frontend.h queues them). */
ls_radio_err_t ls_radio_endpoint_fe(const char *endpoint_id,
                                    ls_radio_fe_ctl_t ctl, bool write,
                                    int *value);
/* The tuner's gain table, as fe_gains. 0 when absent or there is none. */
int ls_radio_endpoint_fe_gains(const char *endpoint_id, int *tenths, int max);

/* One observer of every IQ read that succeeds, whoever made it: the bytes as
 * the app got them, with the centre and rate in force. Called on the
 * reader's task after the read, so it must only look and return - copy a
 * snapshot when asked for one, never block. NULL removes it. */
typedef void (*ls_radio_iq_tap_fn)(const char *endpoint_id,
                                   const uint8_t *iq, size_t bytes,
                                   uint64_t center_hz, uint32_t rate_hz);
void ls_radio_endpoint_set_iq_tap(ls_radio_iq_tap_fn tap);

ls_radio_err_t ls_radio_acquire(const char *owner,
                                const ls_radio_requirements_t *requirements,
                                ls_radio_session_t **out);
void ls_radio_release(ls_radio_session_t *session);

ls_radio_err_t ls_radio_iq_configure(ls_radio_session_t *session,
                                     const ls_radio_iq_config_t *requested,
                                     ls_radio_iq_config_t *actual);
ls_radio_err_t ls_radio_iq_set_gain(ls_radio_session_t *session,
                                    ls_radio_gain_mode_t mode,
                                    int tenths_db,
                                    int *actual_tenths_db);
/* Correct the tuner for a reference crystal that runs ppm fast (positive) or
 * slow, as measured against something of known frequency. Not while
 * streaming; the tuner is retuned to its current centre. UNSUPPORTED where the
 * endpoint cannot. The correction outlasts the session, until the device is
 * replugged. */
ls_radio_err_t ls_radio_iq_set_ppm(ls_radio_session_t *session, int ppm);
ls_radio_err_t ls_radio_iq_start(ls_radio_session_t *session);
ls_radio_err_t ls_radio_iq_read(ls_radio_session_t *session, void *dst,
                                size_t bytes, uint32_t timeout_ms,
                                size_t *read_bytes);
/* Keep the caller's timeout while letting a search cancel between waits. */
static inline ls_radio_err_t ls_radio_iq_read_cancel(ls_radio_session_t *session, void *dst,
    size_t bytes, uint32_t timeout_ms, size_t *read_bytes, bool (*stop)(void *), void *arg)
{
    ls_radio_err_t e;
    *read_bytes = 0;
    do {
        if (stop && stop(arg)) return LS_RADIO_ERR_STOPPED;
        uint32_t slice = stop && timeout_ms > 20 ? 20 : timeout_ms;
        e = ls_radio_iq_read(session,dst,bytes,slice,read_bytes);
        timeout_ms -= slice;
    } while (e == LS_RADIO_ERR_TIMEOUT && timeout_ms);
    return e;
}
ls_radio_err_t ls_radio_iq_read_observed(ls_radio_session_t *session, void *dst,
    size_t bytes, uint32_t timeout_ms, size_t *read_bytes,
    ls_radio_iq_read_receipt_t *receipt);
/* Recheck after DSP before crediting a stamped block. Metadata only. */
bool ls_radio_iq_receipt_current(ls_radio_session_t *session,
    const ls_radio_iq_read_receipt_t *receipt);
ls_radio_err_t ls_radio_iq_retune(ls_radio_session_t *session,
                                  uint64_t center_hz, bool fast,
                                  uint64_t *actual_hz);
ls_radio_err_t ls_radio_iq_stop(ls_radio_session_t *session);

/* For an endpoint with LS_RADIO_RX_IQ_LOOKS. Up to `pairs` I/Q pairs (int16,
 * full scale 32767) of ONE look: samples of two looks never come in one read.
 * Read again while look->first_pair + *got < look->pairs. TIMEOUT when no look
 * came. The taps below see none of this: they expect a stream of bytes. */
ls_radio_err_t ls_radio_iq_read_look(ls_radio_session_t *session, int16_t *iq,
                                     size_t pairs, uint32_t timeout_ms,
                                     size_t *got, ls_radio_look_t *look);
/* Device clock modulo 2^32. Schedule within 500 ms, every_us=0 for
 * one look. Untimed plans can randomise the start by up to jitter_us. */
ls_radio_err_t ls_radio_iq_timing(ls_radio_session_t *, bool timed, uint32_t first_us,
                                  uint32_t every_us, uint16_t jitter_us);
/* Sweep start_hz, start_hz + step_hz, ... `steps` centres, one look on each,
 * before or during streaming. steps 1 stays. A retune ends the sweep. */
ls_radio_err_t ls_radio_iq_sweep(ls_radio_session_t *session, uint64_t start_hz,
                                 uint32_t step_hz, uint16_t steps);

/* The capture tap, separate from RF LAB's ls_radio_endpoint_set_iq_tap: one
   listener sees a copy of every I/Q read, on the reading task, after the
   read and before the reader does: endpoint id, the tuning the samples were
   read with, the bytes. NULL tuning and data mark the end of a stream. It
   must only copy and return (TIME MACHINE, ls_tmach.h). NULL removes it. */
typedef void (*ls_radio_iq_capture_fn)(const char *endpoint_id,
                                       const ls_radio_iq_config_t *tuning,
                                       const void *data, size_t bytes);
void ls_radio_endpoint_set_capture_tap(ls_radio_iq_capture_fn tap);
ls_radio_err_t ls_radio_iq_get_health(ls_radio_session_t *session,
                                      ls_radio_iq_health_t *out);

ls_radio_err_t ls_radio_packet_rx_configure(
    ls_radio_session_t *session,
    const ls_radio_packet_config_t *requested,
    ls_radio_packet_config_t *actual);
ls_radio_err_t ls_radio_packet_rx_start(ls_radio_session_t *session);
ls_radio_err_t ls_radio_packet_rx_read(ls_radio_session_t *session,
                                       ls_radio_packet_t *packet,
                                       uint32_t timeout_ms);
ls_radio_err_t ls_radio_packet_rx_stop(ls_radio_session_t *session);

const char *ls_radio_err_name(ls_radio_err_t error);

#ifdef __cplusplus
}
#endif

#endif
