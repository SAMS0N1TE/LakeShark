/* SPDX-License-Identifier: GPL-3.0-or-later
   Messages between the P4 and its Wi-Fi coprocessor for looks at the raw
   radio samples. One header for both sides: the coprocessor image copies it
   (c6_firmware/sdr). Little endian on both chips, packed.

   Nothing here is about one chip: bands, rates, filters, gain steps and the
   longest look are what the coprocessor says in HELLO.

   A look is one short recording, 16,380 pairs on a C6 and a C5. The coprocessor sends
   it in pieces, then the next one: there is always a gap between two looks. */
#ifndef LS_C6_SDR_WIRE_H
#define LS_C6_SDR_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define LS_C6SDR_TO_C6   0x4C530201u     /* esp_hosted custom message numbers */
#define LS_C6SDR_TO_P4   0x4C530202u
#define LS_C6SDR_MAJOR   1               /* another major: do not talk */
#define LS_C6SDR_MINOR   0
#define LS_C6SDR_MSG_MAX 8166u           /* esp_hosted 2.12.9 custom data limit */
/* Hosted copies a custom event into the queue, a protobuf field and the
   encoded reply. All three can be live together. Leave room for framing
   in one SDIO packet and keep a full IQ10 look within the P4's bitmap. */
#define LS_C6SDR_BODY    1360u
_Static_assert(32 * (LS_C6SDR_BODY / 10 * 4) >= 16380, "too many pieces in a look");
#define LS_C6SDR_BANDS   4u
#define LS_C6SDR_RATES   8u
#define LS_C6SDR_FILTERS 16u
#define LS_C6SDR_LEASE_MS 2000u          /* silence of the P4 that ends a run */

enum {                                   /* P4 to coprocessor */
    LS_C6SDR_HELLO = 1, LS_C6SDR_RUN, LS_C6SDR_CREDIT, LS_C6SDR_STOP,
    LS_C6SDR_CONFIRM, LS_C6SDR_MEMORY, LS_C6SDR_STATS, LS_C6SDR_TX, LS_C6SDR_PULSE,
    LS_C6SDR_LOOK = 0x20,                /* coprocessor to P4, unasked */
    LS_C6SDR_ENDED = 0x21,
    LS_C6SDR_REPLY = 0x80,               /* or-ed to the op it answers */
};
enum { LS_C6SDR_OK = 0, LS_C6SDR_E_UNSUPPORTED = -1, LS_C6SDR_E_RANGE = -2, LS_C6SDR_E_MEMORY = -3,
       LS_C6SDR_E_RADIO = -4, LS_C6SDR_E_LEASE = -5, LS_C6SDR_E_STOPPED = -6, LS_C6SDR_E_BUSY = -7 };
enum { LS_C6SDR_CAP_LOOKS = 1, LS_C6SDR_CAP_MEMORY = 2, LS_C6SDR_CAP_TRIAL = 4, LS_C6SDR_CAP_TIMED = 8,
       LS_C6SDR_CAP_STATS = 16, LS_C6SDR_CAP_TX = 32 };
enum { LS_C6SDR_IQ10 = 0, LS_C6SDR_IQ8 };
enum { LS_C6SDR_F_CLIPPED = 1 };         /* samples at the converter's limit */
#define LS_C6SDR_GAIN_AUTO (-1)

typedef struct __attribute__((packed)) {
    uint8_t major, op;
    uint16_t bytes;                      /* after this header */
    uint32_t seq;                        /* copied into the answer */
} ls_c6sdr_hdr_t;

typedef struct __attribute__((packed)) {
    uint32_t min_khz, max_khz;           /* both 0: end of the list */
    uint32_t fixed_khz;                  /* automatic gain is no good from here up; 0: it is everywhere */
    uint16_t fixed_gain, reserved;       /* the step to take there instead */
} ls_c6sdr_band_t;

typedef struct __attribute__((packed)) {
    uint8_t minor, chip;                 /* chip: 6 = ESP32-C6, 5 = ESP32-C5. For the name only */
    uint8_t caps, trial;                 /* LS_C6SDR_CAP_*; 1 = this image waits for CONFIRM */
    uint32_t boot;                       /* another number after every start */
    uint16_t max_pairs;                  /* a multiple of 4 */
    uint8_t formats;                     /* bit mask */
    uint8_t max_gain, running;
    uint8_t reserved[3];
    uint32_t run, next_look, free_bytes;
    char image[24];
    ls_c6sdr_band_t band[LS_C6SDR_BANDS];
    uint32_t rate_khz[LS_C6SDR_RATES];   /* samples a millisecond, highest first, 0 ends */
    uint16_t filter_100khz[LS_C6SDR_FILTERS];   /* widest first, 0 ends */
} ls_c6sdr_hello_t;                      /* later minors may add behind this */

typedef struct __attribute__((packed)) {
    uint32_t run;                        /* never 0; a new number for every change */
    uint32_t start_khz, step_khz;        /* all steps in one band */
    uint32_t rate_khz;
    uint16_t steps;                      /* 1: stay */
    uint16_t pairs;
    uint8_t format, timed;               /* timed 1: first_us and every_us count. Needs CAP_TIMED */
    int16_t gain;                        /* table index, not dB, or GAIN_AUTO */
    uint32_t filter_khz;                 /* 0: the widest that fits the rate */
    uint16_t jitter_us;                  /* random pause before each look */
    uint16_t reserved;
    uint32_t until;                      /* looks 0 .. until-1 may be sent */
    uint32_t first_us, every_us;         /* coprocessor clock of look 0, then one every so often (0: at once) */
} ls_c6sdr_run_t;

/* Each segment uses the C6 channel raster. The sender cannot declare
 * a narrower occupied bandwidth, change the clock or supply raw registers. */
typedef struct {
    uint32_t first_us;
    uint16_t dwell_us;
    uint8_t channel, steps, repeats, backoff_db, count, listen;
    uint8_t packet_bytes, power_dbm;
    uint16_t reserved;
    union { uint8_t envelope[32], payload[32]; };  /* additional attenuation in dB per 32 us */
} ls_c6sdr_wave_t;
typedef struct {
    uint32_t run, boot;
    ls_c6sdr_wave_t wave;
    uint32_t sum;
} ls_c6sdr_tx_t;
typedef struct {
    int32_t status;
    uint32_t run, boot, first_us, off_us, rx_us, bursts;
} ls_c6sdr_report_t;
#define LS_C6_TX_LEASE 100000u
#define LS_C6_TX_GAP 10000u
static inline uint32_t ls_c6_center(unsigned channel) { return 2407000u + channel * 5000u; }
static inline bool ls_c6_tx_valid(const ls_c6sdr_wave_t *p)
{
    if (!p->channel || !p->steps || !p->repeats || p->repeats > 8 || p->listen > 1 ||
        p->reserved || p->count > sizeof(p->envelope)) return false;
    /* Reserve 11 MHz on either side even for a keyed single tone. */
    if (ls_c6_center(p->channel) < 2400000u + 11000u ||
        ls_c6_center(p->channel + p->steps - 1) + 11000u > 2483500u) return false;
    if (p->packet_bytes)
        return p->packet_bytes <= sizeof(p->payload) && !p->count && !p->listen &&
               !p->backoff_db && !p->dwell_us && p->steps == 1 && p->channel <= 11 &&
               (p->power_dbm == 2 || p->power_dbm == 5 || p->power_dbm == 7);
    if (p->power_dbm || p->backoff_db < 16 || p->backoff_db > 20) return false;
    if (p->count) {
        if (p->steps != 1 || p->dwell_us != p->count * 32u) return false;
        for (unsigned i=0; i<p->count; i++) if (p->envelope[i] > 24) return false;
    } else if (p->dwell_us < 1000 || p->dwell_us > 50000) return false;
    return p->steps * p->repeats * (p->dwell_us + LS_C6_TX_GAP) <= 300000u;
}

typedef struct __attribute__((packed)) { uint32_t run, until; } ls_c6sdr_credit_t;
typedef struct __attribute__((packed)) { int32_t status; uint32_t run, boot; } ls_c6sdr_status_t;

typedef struct __attribute__((packed)) {
    uint32_t free_now, free_lowest, largest;
    uint32_t static_end;                 /* first address after static data */
    uint32_t bank_used, bank_blocks;     /* bytes and blocks in use in the capture bank */
    uint32_t buffer_at;                  /* where a 64 KiB aligned block was had, 0: not */
} ls_c6sdr_memory_t;

/* Cumulative since boot. Queued means Hosted accepted the piece locally.
   Timings describe the last attempt and use only the coprocessor clock. */
typedef struct __attribute__((packed)) {
    uint32_t runs, tuned, triggers, done, stale, overrun, valid, varied;
    uint32_t queued, refused, sent, dump_us, queue_us, dump_reg;
    int32_t late_us, error;
} ls_c6sdr_stats_t;

typedef struct __attribute__((packed)) {
    uint32_t run, boot, look, time_us;
    uint32_t center_khz, filter_khz, rate_khz;   /* what was really set */
    uint32_t skipped;                    /* looks of this run the coprocessor could not send */
    uint16_t pairs, step;
    uint8_t piece, pieces, format, flags;
    uint16_t gain;
    uint16_t bytes;                      /* sample bytes in this piece */
    uint32_t offset;                     /* of those in the look */
    uint32_t sum;                        /* ls_c6sdr_sum with this field 0 */
} ls_c6sdr_look_t;

_Static_assert(sizeof(ls_c6sdr_hdr_t) + sizeof(ls_c6sdr_look_t) + LS_C6SDR_BODY <= LS_C6SDR_MSG_MAX, "piece too long");

static inline bool ls_c6sdr_has_rate(const ls_c6sdr_hello_t *a, uint32_t khz)
{
    for (unsigned i = 0; i < LS_C6SDR_RATES && a->rate_khz[i]; i++) if (a->rate_khz[i] == khz) return true;
    return false;
}
/* The band that holds all of first..last, or -1. */
static inline int ls_c6sdr_band(const ls_c6sdr_hello_t *a, uint64_t first, uint64_t last)
{
    for (unsigned i = 0; i < LS_C6SDR_BANDS && a->band[i].max_khz; i++)
        if (first >= a->band[i].min_khz && last <= a->band[i].max_khz) return (int)i;
    return -1;
}
/* The step to run with when somebody wants automatic gain up to last. */
static inline int ls_c6sdr_auto_gain(const ls_c6sdr_hello_t *a, int band, uint64_t last)
{
    const uint32_t from = a->band[band].fixed_khz;
    return from && last >= from ? a->band[band].fixed_gain : LS_C6SDR_GAIN_AUTO;
}
/* The filter for a wish in kHz: the narrowest that is as wide, for 0 the
   widest that still fits the rate. */
static inline uint32_t ls_c6sdr_filter(const ls_c6sdr_hello_t *a, uint32_t want_khz, uint32_t rate_khz)
{
    uint32_t best = 0;
    for (unsigned i = 0; i < LS_C6SDR_FILTERS && a->filter_100khz[i]; i++) {
        const uint32_t f = a->filter_100khz[i] * 100u;
        if (want_khz ? f >= want_khz || !best : !best || best > rate_khz) best = f;
    }
    return best;
}
static inline size_t ls_c6sdr_look_bytes(unsigned format, size_t pairs)
{
    return format == LS_C6SDR_IQ8 ? pairs * 2 : pairs / 4 * 10;     /* IQ10: 4 pairs in 10 bytes */
}

/* The bus has a CRC of its own. This catches pieces put together wrong. */
static inline uint32_t ls_c6sdr_sum(uint32_t s, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t w;
    for (; n >= 4; p += 4, n -= 4) { memcpy(&w, p, 4); s = ((s << 5) | (s >> 27)) + w; }
    if (n) { w = 0; memcpy(&w, p, n); s = ((s << 5) | (s >> 27)) + w; }
    return s;
}

/* Four pairs of signed 10-bit values, I0 Q0 I1 Q1 ..., low bits first. */
static inline void ls_c6sdr_pack10(uint8_t out[10], const int16_t v[8])
{
    for (int h = 0; h < 2; h++, out += 5, v += 4) {
        const uint32_t a = (uint32_t)(v[0] & 1023) | (uint32_t)(v[1] & 1023) << 10 | (uint32_t)(v[2] & 1023) << 20;
        const uint32_t b = (uint32_t)(v[3] & 1023);
        out[0] = (uint8_t)a; out[1] = (uint8_t)(a >> 8); out[2] = (uint8_t)(a >> 16);
        out[3] = (uint8_t)(a >> 24 | b << 6);
        out[4] = (uint8_t)(b >> 2);
    }
}
/* To 16-bit full scale. */
static inline void ls_c6sdr_unpack10(int16_t v[8], const uint8_t in[10])
{
    for (int h = 0; h < 2; h++, in += 5, v += 4) {
        const uint32_t a = (uint32_t)in[0] | (uint32_t)in[1] << 8 | (uint32_t)in[2] << 16 | (uint32_t)in[3] << 24;
        const uint32_t b = (uint32_t)in[3] >> 6 | (uint32_t)in[4] << 2;
        v[0] = (int16_t)(a << 6); v[1] = (int16_t)(a >> 10 << 6);
        v[2] = (int16_t)(a >> 20 << 6); v[3] = (int16_t)(b << 6);
    }
}

#endif
