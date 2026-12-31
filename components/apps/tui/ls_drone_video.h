/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DRONES' search for digital video links between 2400 and 2483.5 MHz by the length of their symbols
 * (app-sdk/lib/lap_ofdm.h), in raw looks of the ESP32-C6. Receive only. It says what kind of signal is there: width,
 * middle, level and how often. Nothing is demodulated, and no maker is named.
 *
 * It listens for some seconds, then the C6 goes back to Wi-Fi and Bluetooth for longer. A signal counts when a look of
 * 1 ms at 16 MS/s finds it, several more on that spot agree, and all of that happens again in a later turn. Wider than
 * such a look, or near the band's edges, looks at 40 MS/s have to find it at the same place too: a signal folded in from
 * outside the band moves then. */
#ifndef LS_DRONE_VIDEO_H
#define LS_DRONE_VIDEO_H
#include "ls_drone_watch.h"
#include "../../../app-sdk/include/lakeshark_app.h"
#include "../../../app-sdk/lib/lap_ofdm.h"
#ifdef __cplusplus
extern "C" {
#endif
#define LS_DV_CONTACTS 4
#define LS_DV_LISTEN_US 2500000
#define LS_DV_REST_US   7500000
#define LS_DV_LOOKS 16                  /* on one spot, at each rate */

typedef struct { uint32_t centre_hz, rate_hz, step_hz; uint16_t steps; } ls_dv_plan_t;
typedef struct {
    float mhz, width, db;               /* width: the carriers'; db of full scale */
    unsigned key;                       /* the MHz it was first heard at */
    unsigned turns, bursts;             /* bursts: looks that had it */
    unsigned turn;                      /* the last one */
    bool sync;                          /* short bursts with mirrored symbols */
    int64_t first_us, last_us;
} ls_dv_contact_t;
typedef enum { LS_DV_SCAN, LS_DV_STAY, LS_DV_WIDE } ls_dv_phase_t;
typedef struct {
    lap_ofdm_work_t work;
    lap_ofdm_hit_t hit;
    lap_ofdm_visit_t visit;
    lap_ofdm_say_t narrow;
    ls_dv_phase_t phase;
    bool centred;                       /* this visit has moved onto the signal's middle */
    ls_dv_plan_t plan;
    unsigned serial;                    /* counts the plans: another one, ask the C6 again */
    unsigned tried;                     /* a bit for each step of the sweep that had its visit in this turn */
    unsigned again;                     /* contacts still to be looked at first in this turn */
    int64_t until;
    unsigned turn;                      /* counts them */
    ls_dv_contact_t c[LS_DV_CONTACTS];
    unsigned looks, candidates, visits; /* since it was made: every look, what stood out in one, what 16 looks bore out */
} ls_dv_search_t;
/* A turn begins; the contacts stay. */
void ls_dv_turn(ls_dv_search_t *s, int64_t now);
/* One look at the plan. The contact it completed, seen in two turns or more, or NULL. iq is changed. */
const ls_dv_contact_t *ls_dv_look(ls_dv_search_t *s, int16_t *iq, const lap_c6_look_t *l, int64_t now);
bool ls_dv_over(const ls_dv_search_t *s, int64_t now);
/* 10 for 9 MHz of carriers: the width of the channel. */
int  ls_dv_channel_mhz(float width);

/* The worker, on core 0 under everything else. Both calls from the page; stop comes back when it is gone. */
void ls_drone_video_start(void);
void ls_drone_video_stop(void);
bool ls_drone_video_running(void);
/* The switch. Until it is touched: on where the board has joined no network, because every turn takes the C6 from it. */
bool ls_drone_video_on(void);
void ls_drone_video_set(bool on);
/* The C6 is ours at this moment: Remote ID waits its turn, nobody took it. */
bool ls_drone_video_holds(void);
typedef struct { bool hears; uint32_t lo_mhz, hi_mhz; int64_t last_us; unsigned looks; char reason[48]; } ls_drone_video_state_t;
void ls_drone_video_state(ls_drone_video_state_t *out);
/* "15 kHz OFDM, 9 bursts in 12 s" for the entry of the watch's list with this middle; its name says the width. */
void ls_drone_video_reason(uint64_t centre_hz, char *out, size_t n);
#ifdef __cplusplus
}
#endif
#endif
