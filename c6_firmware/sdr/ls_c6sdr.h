/* SPDX-License-Identifier: GPL-3.0-or-later
   The coprocessor's side of a run of looks: what is asked, what is sent, and
   giving the radio back. No register and no RTOS call in here, so the PC
   tests run this same file against a made-up radio. */
#ifndef LS_C6SDR_H
#define LS_C6SDR_H
#include "c6_sdr_wire.h"

typedef struct {
    void *ctx;
    uint64_t (*now_us)(void *);
    uint32_t (*random)(void *);
    void (*pause_us)(void *, uint32_t us);
    /* Notes what the radio did, takes it and the memory. On an error nothing
       has changed. Answers LS_C6SDR_OK or an LS_C6SDR_E_*. */
    int (*claim)(void *);
    int (*tune)(void *, uint32_t khz, uint32_t rate_khz, int gain, uint32_t filter_khz);
    /* pairs words: I bits 0..9, Q bits 10..19 (mirrored), gain bits 20..27. */
    void (*prepare)(void *, unsigned pairs); /* prime the buffer before the timed wait */
    /* For timed looks, enter capture this early to set up the registers.
       trigger_us carries the requested time in and the observed time out. */
    uint16_t arm_us;
    int (*capture)(void *, uint32_t rate_khz, unsigned pairs, const uint32_t **words, uint32_t *trigger_us);
    uint8_t *look_message;               /* one frame, accessible after capture returns */
    void (*restore)(void *);             /* everything as claim found it */
    bool (*send)(void *, const void *msg, size_t bytes);
    uint32_t (*free_bytes)(void *);      /* cheap: goes into every HELLO */
    void (*memory)(void *, ls_c6sdr_memory_t *);
    int (*confirm)(void *);              /* this image is good */
    int (*packet_claim)(void *, const ls_c6sdr_wave_t *);
    /* A slow Wi-Fi handoff needs a fresh P4 heartbeat before first key. */
    bool (*tx_ready)(void *, uint32_t run);
    int (*packet)(void *, const uint8_t *, unsigned);
    int (*tone)(void *, unsigned channel, unsigned backoff_db);
    int (*attenuate)(void *, unsigned extra_db);
    void (*off)(void *);
} ls_c6sdr_hw_t;

typedef struct {
    const ls_c6sdr_hw_t *hw;
    ls_c6sdr_hello_t about;              /* what HELLO answers; run fields are kept here */
    ls_c6sdr_run_t plan;
    ls_c6sdr_stats_t stats;
    uint32_t look, skipped;
    uint64_t heard_us;                   /* last word from the P4 */
    uint32_t tuned_khz, filter_khz;
    bool claimed, prepared;
    ls_c6sdr_wave_t wave;
    ls_c6sdr_report_t report;
    uint64_t pulse, cooldown, deadline;
    uint32_t last_tx;
    bool transmitting, keyed;
} ls_c6sdr_t;

#define LS_C6_TONE_MAX_QDB 127u

/* The PHY library replaces negative signed calibration results with zero.
 * Use the strongest representable attenuation for that ambiguous value. */
static inline int ls_c6sdr_tone_qdb(unsigned floor_qdb, unsigned on, unsigned step, unsigned q,
                                   unsigned second, unsigned step2, unsigned q2)
{
    if (on != 1 || step || second || step2 || q2) return -1;
    if (!q) q = LS_C6_TONE_MAX_QDB;
    return q >= floor_qdb && q <= LS_C6_TONE_MAX_QDB ? (int)q : -1;
}

void ls_c6sdr_init(ls_c6sdr_t *s, const ls_c6sdr_hw_t *hw, const ls_c6sdr_hello_t *about);
/* One message from the P4. Same task as ls_c6sdr_step. */
void ls_c6sdr_message(ls_c6sdr_t *s, const void *data, size_t len);
/* At most one look. True when there is more to do now; false: wait for a
   message, at most 100 ms, then call again (the lease). */
bool ls_c6sdr_step(ls_c6sdr_t *s);

/* A new image gets one start. begin runs first in app_main, before Wi-Fi,
   Bluetooth and the link: it selects the OLD image again, so that whatever
   happens next, the following start is the old one. Only confirm changes
   that. */
typedef enum { LS_C6_BOOT_TRIAL, LS_C6_BOOT_KEPT, LS_C6_BOOT_UNREADABLE } ls_c6boot_state_t;
typedef struct {
    uint8_t starts;
    bool pending;
} ls_c6boot_count_t;
typedef struct {
    void *ctx;
    ls_c6boot_state_t (*load)(void *, ls_c6boot_count_t *);
    bool (*save)(void *, ls_c6boot_count_t);
    bool (*select_other)(void *);        /* checks the other image, then selects it */
    bool (*keep)(void *);                /* remember this image and select it */
    void (*restart)(void *);
} ls_c6trial_ops_t;
typedef struct {
    const ls_c6trial_ops_t *ops;
    bool on, no_way_back, linked, watching, recorded;
    ls_c6boot_count_t count;
    uint64_t start_ms, link_ms;
} ls_c6trial_t;
#define LS_C6TRIAL_LINK_MS  60000u       /* from the first link to the P4 */
#define LS_C6TRIAL_START_MS 120000u      /* no link at all */
#define LS_C6_BOOT_LIMIT    3u
#define LS_C6_BOOT_GOOD_MS  5000u        /* time since the first successful Hosted RPC */
void ls_c6trial_begin(ls_c6trial_t *t, const ls_c6trial_ops_t *ops, uint64_t now_ms, bool fault_reset);
void ls_c6trial_link(ls_c6trial_t *t, uint64_t now_ms);
void ls_c6trial_tick(ls_c6trial_t *t, uint64_t now_ms);
bool ls_c6trial_confirm(ls_c6trial_t *t);
/* The kept boot's independent deadline. Returns true while it needs polling. */
bool ls_c6boot_tick(ls_c6trial_t *t, uint64_t now_ms, uint64_t hosted_ms);
#endif
