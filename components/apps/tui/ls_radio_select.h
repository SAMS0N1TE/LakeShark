/* RADIO: which radio an app uses, chosen the same way in every app.

   Every app that touches a radio carries one RADIO button on 'r', with the
   radio's real name on it, and that button opens one list: every radio the
   board knows, in the same order, each saying whether it is the one in use,
   ready, or why not. A radio that is missing or cannot do the job stays in
   the list with its reason rather than being left out, and choosing it
   changes nothing. The two USB dongles are the exception: an RTL-SDR or a
   HackRF that has not been plugged in this boot is not listed, so a board
   without one shows only what it has. One that was, and has dropped off
   the bus, stays with its reason while it comes back. So do the CC1101,
   nRF24 and NFC, which ride on the T-MixRF keyboard board: not listed until
   it has been attached this boot.

   The choice is per job (radio_choice.h) and survives a reboot. What runs is
   the saved radio when it is fitted and can do the job, otherwise the first
   one in the job's own order that can - ls_rsel_effective - and the button,
   the list and the receiver all ask that one question. */

#ifndef LS_RADIO_SELECT_H
#define LS_RADIO_SELECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "radio_choice.h"
#include "ls_tui_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The device's own name: "RTL-SDR", "HackRF", the LoRa socket's chip
   ("SX1262", "LR2021"; "LoRa" when none answered), "CC1101", "nRF24", "NFC",
   "Wi-Fi", "Bluetooth", "GPS". Never NULL. */
const char *ls_rsel_name(ls_rsel_radio_t r);

/* NULL when the radio is fitted and answering, else why it is not. */
const char *ls_rsel_absent(ls_rsel_radio_t r);

/* The radio is really there. ls_rsel_absent says whether an app may start it,
   and a board with a socket for a GPS may always be asked to; this is false
   until that socket has spoken since power on, so that a page can say
   "nothing heard" and not "searching". A soldered receiver is always there. */
bool ls_rsel_heard(ls_rsel_radio_t r);

/* NULL when the radio can do the job in this firmware, else why not. Says
   nothing about whether it is fitted: that is ls_rsel_absent. */
void ls_rsel_fm_context(uint32_t hz, bool nfm);
/* The LoRa chip here is an SX1262 whose sign I/Q FM can use. */
bool ls_rsel_sx_iq(void);
const char *ls_rsel_cant(ls_rsel_job_t job, ls_rsel_radio_t r);

/* The saved choice, or the job's default when nothing is saved. */
ls_rsel_radio_t ls_rsel_get(ls_rsel_job_t job);
/* Save a choice. Only a change reaches the settings write queue. */
void ls_rsel_set(ls_rsel_job_t job, ls_rsel_radio_t r);

/* What will actually be used now: the saved choice when it is fitted and
   can do the job, otherwise the first that can in the job's order. When
   none can, the job's first radio, so there is always a name to show. */
ls_rsel_radio_t ls_rsel_effective(ls_rsel_job_t job);

/* What the choice comes to on this board now, without asking a tracker:
   the saved radio when it can be used, otherwise the fallback. For an app
   deciding what to start, where ls_rsel_effective would only repeat what is
   already running. */
ls_rsel_radio_t ls_rsel_resolved(ls_rsel_job_t job);

/* The radio that would hear `hz` for `job` on this board now (for the FM
   job `narrow` is a mode the LoRa chip's I/Q carries: NFM, AM, pagers), or
   LS_RSEL_NONE when no fitted radio can. Leaves the FM app's own context
   as it was. For FREQS, which asks before it hands a frequency over. */
ls_rsel_radio_t ls_rsel_hears(ls_rsel_job_t job, uint32_t hz, bool narrow);

/* For an app whose own state already says which radio is in use - a slot
   that is running, a capture source - so the button and the list cannot
   disagree with it. While set, ls_rsel_effective returns what it returns,
   unless that is LS_RSEL_NONE. NULL removes it. */
void ls_rsel_track(ls_rsel_job_t job, ls_rsel_radio_t (*in_use)(void));
/* Removes those that lie in these n bytes: an app about to leave memory (ls_mod.c). */
void ls_rsel_untrack_in(const void *at, size_t n);
/* No list up: lets go of the last owner's functions. */
void ls_rsel_let_go(void);

/* The one picker, titled RADIO. `done` is called with the radio chosen, and
   only when it can be used. Choosing one that cannot leaves the list open
   with the reason written above it, and changes nothing. */
void ls_rsel_open(ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen));
void ls_rsel_open_capture(ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen), uint32_t hz);
void ls_rsel_open_current(ls_rsel_job_t job, ls_rsel_radio_t current,
                          void (*done)(ls_rsel_radio_t chosen), uint32_t hz);
/* A fixed protocol radio: other devices stay visible with a refusal reason. */
void ls_rsel_open_fixed(ls_rsel_radio_t radio, void (*done)(ls_rsel_radio_t chosen));
/* The same picker with rows of the app's own below the radios, for a choice
   that is not a radio (REC's mesh traffic log). `extra_done` gets the row's
   index among the extras; the saved radio is left alone. */
typedef struct { const char *label, *detail; } ls_rsel_extra_t;
void ls_rsel_open_with(ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen),
                       const ls_rsel_extra_t *extra, int n, void (*extra_done)(int row));
/* Append CAPTURE after the existing extras when a receive frequency is selected.
   Pass zero when the page has no eligible selection. */
void ls_rsel_open_with_capture(ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen),
                               const ls_rsel_extra_t *extra, int n, void (*extra_done)(int row),
                               uint32_t hz);

/* The SDR a receiver holds right now, by the owner name it acquired with
   ("fm", "p25", "adsb"), or LS_RSEL_NONE. What a tracker answers for a
   receiver: the dongle it really has, not the one it was asked for. */
ls_rsel_radio_t ls_rsel_sdr_held_by(const char *owner);

/* { "RADIO", <name of the effective radio>, 'r' }. */
ls_btn_t ls_rsel_button(ls_rsel_job_t job);

/* Ask the running SDR receiver to start again, so it takes the endpoint now
   chosen. Does nothing when no SDR receiver is running. */
void ls_rsel_restart_sdr(void);

/* NO RTL-SDR. A receiver whose radio is the RTL-SDR said only "CARRIER
   OFFLINE  IQ 0 B/s" with no dongle in the port; now its receiver area says
   so, and offers the LoRa chip with one tap where it can do the job.

   Absent means definitively not there, not starting: a dongle never seen
   this boot counts as missing only once the USB host has had
   LS_RSEL_SDR_BOOT_GRACE_US to enumerate it, and one that was here and has
   dropped off (a replug, a recovery's VBUS cycle) only after
   LS_RSEL_SDR_GONE_AFTER_US without it. */
#define LS_RSEL_SDR_BOOT_GRACE_US (10 * 1000000LL)
#define LS_RSEL_SDR_GONE_AFTER_US (4 * 1000000LL)
typedef enum {
    LS_RSEL_SDR_HERE = 0,      /* present, or the job is not on the RTL-SDR */
    LS_RSEL_SDR_STARTING,      /* not there yet, and too soon to say so     */
    LS_RSEL_SDR_NONE,          /* not plugged in this boot                  */
    LS_RSEL_SDR_GONE,          /* was here, has dropped off the bus         */
} ls_rsel_sdr_state_t;
/* The rule alone: `since` is the caller's, 0 until the dongle goes missing. */
ls_rsel_sdr_state_t ls_rsel_sdr_rule(bool present, bool seen, int64_t now_us, int64_t *since);
/* The rule for a job: HERE unless the job's radio is the RTL-SDR. */
ls_rsel_sdr_state_t ls_rsel_sdr_missing(ls_rsel_job_t job);
/* What to plug in for a page that is an SDR's alone: "RTL-SDR or HackRF",
   and with a W16 on the port that it is not the one that is meant. */
const char *ls_rsel_sdr_need(bool hackrf);
/* The message, in up to `rows` rows of width `w` at x,y inside `a`; the rows
   it used, 0 when there is nothing to say. What is missing, then "or tap
   here to use the LR2021" - or, where the chip cannot take the job as it is
   set, the app's `offer` (NULL for none, and then why not, wrapped over the
   rows left). One row: as much of that as fits. */
int ls_rsel_sdr_missing_draw(tui_surface *sf, tui_rect a, int x, int y, int w, int rows,
                             ls_rsel_job_t job, const char *offer);
/* A tap on the last drawn message: runs the app's `offer` if that is what was
   drawn (the saved radio is left alone), otherwise chooses the LoRa chip for
   the job and calls `done` with it. True when the tap was on the message. */
bool ls_rsel_sdr_missing_touch(int x, int y, ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen),
                               void (*offer)(void));

/* What the board answers when ls_radio_select asks. ls_radio_select_hw.c on
   the device; the bench has its own, which it can set. */
typedef struct {
    bool present[LS_RSEL_RADIOS];
    uint32_t lora_caps;          /* ls_lora_caps()                  */
    bool lora_lr20xx;            /* the socket holds an LR20xx part */
    bool sx_iq;                 /* the build takes sign I/Q from the SX1262 */
    const char *lora_name;       /* ls_lora_chip_name()             */
    char sdr_owner[2][16];       /* who holds the RTL-SDR, the HackRF; "" for nobody */
    bool sdr_seen[2];            /* the RTL-SDR, the HackRF was plugged in at some point this boot */
    bool mixrf_unknown;          /* the keyboard board not probed yet, or probing */
    bool gps_unheard;            /* the GPS is an add-on, and nothing has come from it since power on */
    bool mixrf_seen;             /* the keyboard board is on, or was at some point this boot */
} ls_rsel_hw_t;
void ls_rsel_hw(ls_rsel_hw_t *out);
void ls_rsel_hw_restart(void);
/* Drop what ls_rsel remembers about the board, so the next question asks it
   again. For a test that changes the board under it. */
void ls_rsel_forget(void);

#ifdef __cplusplus
}
#endif

#endif /* LS_RADIO_SELECT_H */
