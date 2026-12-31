/* SPDX-License-Identifier: GPL-3.0-or-later
   The C6's looks turned into rows on a task of their own. A look is fifteen
   transforms; two of them on the UI task made a frame 102 ms long. Everything
   here is called from the UI task and takes no longer than copying a row. */
#ifndef LS_C6_RUN_H
#define LS_C6_RUN_H

#include "ls_c6_wf.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One look into iq (2 * LAP_C6_PAIRS words): how many pairs, 0 while there is
   none, negative LAP_RX_E*. Called on the worker. */
typedef int (*ls_c6_poll_fn)(int16_t *iq, lap_c6_look_t *look);

typedef struct {
    float    db[LS_C6_WF_BINS];
    uint32_t row_us;
    bool     clipped;
} ls_c6_row_t;

typedef struct {
    unsigned looks;                      /* of this plan */
    uint32_t row_us;
    uint16_t gain;                       /* the step the C6 was on */
    int      error;                      /* the last poll's, 0 when it answered */
} ls_c6_run_status_t;

/* Starts the worker, or gives a running one another plan: the look it is at is
   given up and no row of the old plan comes out after this. False without
   memory; never false for one already running. */
bool ls_c6_run_start(const ls_c6_wf_plan_t *plan, ls_c6_poll_fn poll);
/* Back only when the worker is gone, so its memory and the code it ran in may
   go too. It waits for one transform at most. */
void ls_c6_run_stop(void);
/* The oldest row not taken yet. The worker rests while nobody takes any, and
   the C6 goes back to Wi-Fi by itself (c6_client.c, 3 s without a poll). */
bool ls_c6_run_row(ls_c6_row_t *out);
bool ls_c6_run_status(ls_c6_run_status_t *out);
/* The simulator has no tasks: two looks, on the caller. */
void ls_c6_run_turn(void);

#ifdef __cplusplus
}
#endif
#endif
