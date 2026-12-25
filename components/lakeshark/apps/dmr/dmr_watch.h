/* DMR on the symbol stream the P25 receiver is already producing.
 *
 * DMR and P25 Phase 1 C4FM are both 4FSK at 4800 symbols per second, so a
 * receiver hunting for a P25 frame sync on a DMR channel has every DMR burst
 * pass through it and throws all of them away. This watches that same stream
 * and reports what it sees. It never steers the radio and never touches the
 * P25 decoder's state.
 *
 * It can be fed two ways. dmr_watch_symbol() takes symbols already timed
 * and sliced by someone else - the P25 frame-sync loop. dmr_watch_samples()
 * takes the C4FM discriminator output and recovers timing and levels itself
 * (dmr_symsync), then goes back over each burst it frames and re-slices it
 * at the phase and levels its sync says are best. Once samples have arrived
 * symbols are ignored, so the two never interleave in one framer.
 *
 * Polarity is not known in advance, and cannot be read off a sync: voice
 * and data syncs are each other's negation. Both are framed; whichever
 * produces a checked block - an LC, CSBK or data header CRC, or an embedded
 * LC - fixes the polarity, and from then on the other is only listened to
 * for a checked block of its own.
 */
#ifndef LS_DMR_WATCH_H
#define LS_DMR_WATCH_H

#include <stdbool.h>
#include <stdint.h>

#include "dmr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DMR_CALL_TIMEOUT_US 1500000      /* no burst for this long ends a call */

typedef enum {
    DMR_END_NONE = 0,
    DMR_END_TERMINATOR,                  /* Terminator with LC              */
    DMR_END_TIMEOUT,                     /* the slot went quiet             */
    DMR_END_REPLACED,                    /* a different call took the slot  */
} dmr_end_t;

typedef struct {
    dmr_lc_t lc;
    uint8_t colour_code;
    bool have_lc, active, encrypted;
    int64_t start_us, last_us, end_us;
    bool group;                          /* FLCO 0; else unit to unit       */
    bool late_entry;                     /* identity from embedded LC only  */
    bool corrected;                      /* identity needed RS correction   */
    uint8_t end_reason;                  /* dmr_end_t                       */
    uint32_t voice_bursts;
    dmr_alias_t alias;
    bool have_gps;
    dmr_gps_t gps;
} dmr_call_t;

typedef struct {
    uint32_t         bursts;        /* bursts framed                       */
    uint32_t         slot_type_ok;  /* Slot Type inside its Golay radius   */
    uint32_t         bptc_ok;
    uint32_t         bptc_fail;
    uint32_t         lc_ok;         /* LC whose masked RS parity was exact */
    uint32_t         symbols;

    bool             inverted;      /* polarity of the last framed burst   */
    dmr_sync_class_t last_class;
    uint8_t          last_sync_errors;
    uint8_t          colour_code;

    bool             have_lc;
    dmr_lc_t         lc;            /* last full LC that passed parity     */
    int64_t          lc_us;         /* when that was, esp_timer clock      */

    dmr_tracker_t    tracker;
    dmr_call_t       call[2];
    /* When a voice burst last landed in each slot, whether or not anything
       ever said whose it was. A call object needs link control; this does
       not, and on a system that encrypts its LC it is the only evidence
       that a slot is carrying speech at all. */
    int64_t          voice_us[2];
    uint32_t         unknown_slot;

    /* Checked blocks other than an exact full LC. None of these alone says
       a channel is DMR - see dmr_watch_verdict(). Each also fixes the
       polarity. */
    uint32_t         lc_fixed;      /* full LC after one-octet RS fix      */
    uint32_t         emb_lc_ok;     /* embedded LC, Hamming and checksum   */
    uint32_t         emb_lc_fail;   /* four fragments that did not check   */
    uint32_t         csbk_ok;
    uint32_t         data_hdr_ok;
    uint32_t         voice_bursts;  /* B-F found by counting from a sync   */

    /* What the slicer thinks the outer symbols sit at. Wide and roughly
       symmetric about zero is an open eye; both near zero, or near each
       other, is noise being sliced as if it were signal. Zero on the
       symbol path, which brings its own thresholds. */
    float            sync_hi, sync_lo;

    int8_t           polarity;      /* -1 unknown, 0 normal, 1 inverted    */
    bool             from_samples;  /* timing recovered here, not by P25   */
    uint32_t         refined;       /* bursts re-sliced at the sync's phase */
    uint32_t         false_sync;    /* syncs made of inner symbols (dmr_watch.c
                                       short_eye), refused or not           */
    uint32_t         voice_lost;    /* B-F of a superframe given up part way */
    /* Voice bursts received and not played: no slot was being listened to,
       the other one was, or the polarity was still open. */
    uint32_t         unheard_idle, unheard_other, unheard_open;

    bool             have_csbk;
    dmr_csbk_t       csbk;
    uint8_t          csbk_slot;     /* 0 unknown (mobile, no CACH)         */
    int64_t          csbk_us;

    bool             have_data_hdr;
    dmr_data_header_t data_hdr;
    uint8_t          data_hdr_slot;
    int64_t          data_hdr_us;
} dmr_watch_t;

/* Returns 1/2 for a repeater CACH; mobile sync has no slot identity. */
unsigned dmr_cach_slot(const uint8_t cach[3]);

/* Both framers are reset and every counter cleared. */
void dmr_watch_reset(void);

/* One 4FSK symbol from the demodulator, with the slicer thresholds it was
 * measured against - the same center/umid/lmid the P25 path maintains, so
 * this tracks the receiver's AGC rather than keeping its own. Ignored once
 * dmr_watch_samples() has been fed. */
void dmr_watch_symbol(int symbol, int center, int umid, int lmid);

/* C4FM discriminator output, 48 kHz (10 samples a symbol), after the RRC
 * matched filter - what dsp_process_iq() returns in DEMOD_C4FM. */
void dmr_watch_samples(const int16_t *samples, int count);

/* Receive corrections, each on its own so one signal can be heard and
 * counted with and without it. SYNC refuses a sync whose symbols are the
 * inner ones; FIT cuts bursts B-F at the phase and levels of their own 144
 * symbols instead of burst A's. SYNC is on from the start, FIT is not. */
#define DMR_FIX_SYNC 1u
#define DMR_FIX_FIT  2u
void     dmr_watch_set_fix(unsigned fix);
unsigned dmr_watch_fix(void);

/* A copy of the published state. Returns false if nothing has been fed. */
bool dmr_watch_get(dmr_watch_t *out);

/* ------------------------------------------------------------- voice ---
 * Decoded speech leaves here as 20 ms frames of 8 kHz mono, in the order
 * they were sent: three to a burst, so a slot delivers 60 ms of audio in
 * the 30 ms its burst occupies. A frame is always handed over, silence
 * included, so the sink is never starved mid-call.
 *
 * Nothing is synthesised until a slot is selected: the vocoder is the
 * expensive part of this app, and two conversations cannot be listened to
 * at once. Selection is the caller's policy (dmr_listen.h computes it);
 * this only carries it out. */
/* What a frame carries besides the audio: enough for a sink to label a
 * recording without going back to the call state for every 20 ms. The
 * identity is 0 until the call's link control arrives, which on a late
 * entry is up to a superframe in. */
typedef struct {
    unsigned slot;              /* 1 or 2                                 */
    uint32_t talkgroup;         /* LC destination, or 0                   */
    uint32_t source;            /* LC source radio ID, or 0               */
    bool     group;             /* FLCO 0: a talkgroup, not a unit call   */
    /* An active call whose link control was read: the identity above is
       this call's. False on a late entry before its LC, on a system that
       encrypts the LC, and after the call has timed out. */
    bool     named;
    /* True only for an active call whose link control was read and does
       not say encrypted, in a burst whose EMB does not either. False -
       encrypted, or nothing has named the call - is silence unless the
       noise switch is on, and the recorder refuses it on this alone. */
    bool     clear;
    /* Voice that is not `clear` - a call that says encrypted, or one that
       nothing has named - synthesised because the noise switch is on, with
       a Basic Privacy key set: the PCM is whatever that key made of it.
       Speech if the key matches, a rasp if it does not - nothing in the
       bits says which, so a recorder keeps this only because the operator
       asked it to. */
    bool     descrambled;
} dmr_voice_info_t;

typedef void (*dmr_voice_fn)(const dmr_voice_info_t *info, const int16_t *pcm,
                             int n, void *ctx);

void dmr_watch_set_voice(dmr_voice_fn fn, void *ctx);

/* 1 or 2 to listen to that slot, 0 for neither. Switching resets the new
 * slot's vocoder, so it does not start inside the last call's spectrum. */
void dmr_watch_listen_slot(unsigned slot);
unsigned dmr_watch_listening_slot(void);

/* Synthesise an encrypted call instead of writing silence for it. `clear`
 * in the info stays false whatever comes out, so a recorder refuses the
 * call unless it has been told to honour `descrambled` as well. With no
 * Basic Privacy key the result is noise: the keystream is untouched and
 * the vocoder is given the bits as they arrived. With a key set
 * (dmr_voice_set_bp_key) the voice path takes the BP scramble off first.
 * Off by default; dmr_listen.h's hear_encrypted has to let the slot
 * through too. */
void dmr_watch_hear_encrypted(bool on);

/* What the counters add up to. Only link control counts: an exact full LC
 * (24 bits of RS parity under a data-type mask) on its own, or two weaker
 * ones - embedded LCs (Hamming rows, column parity and a 5-bit checksum) or
 * full LCs that needed an RS octet fixed - which noise does not produce
 * twice. A control channel has neither: there it is three CSBKs or data
 * headers whose 16-bit CRC is right. */
typedef enum {
    DMR_VERDICT_NOTHING = 0,             /* no bursts at all                */
    DMR_VERDICT_NOT_DMR,                 /* syncs, nothing checked          */
    DMR_VERDICT_DMR,
} dmr_verdict_t;

dmr_verdict_t dmr_watch_verdict(const dmr_watch_t *w);

/* The `dmr` report: counters, verdict and both slots' calls, as text. */
size_t dmr_watch_format(const dmr_watch_t *w, int64_t now_us,
                        char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* LS_DMR_WATCH_H */
