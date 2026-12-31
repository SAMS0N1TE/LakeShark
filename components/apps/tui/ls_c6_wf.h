/* SPDX-License-Identifier: GPL-3.0-or-later
   The C6 as a waterfall source: what to ask the coprocessor for, and how its
   looks become rows. A look is 16,380 samples with a gap before the next, so a
   row says what was there for a fifth of a millisecond, never "all the time".

   LIVE stays on one centre. SWEEP walks a range in steps and uses only the
   middle of each look, where the C6's filter is flat. */
#ifndef LS_C6_WF_H
#define LS_C6_WF_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "../../../app-sdk/include/lakeshark_app.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LS_C6_WF_LO     2400000000u      /* the band SWEEP offers whole */
#define LS_C6_WF_HI     2483500000u
#define LS_C6_WF_MIN    1950000000u      /* centres the C6 tunes, c6_client.c */
#define LS_C6_WF_MAX    2700000000u
#define LS_C6_WF_FFT    1024
#define LS_C6_WF_BINS   568              /* a column a pixel on the widest upright glass */
#define LS_C6_WF_STEPS  6
#define LS_C6_WF_GAIN   42               /* the step the 2.4 GHz looks were proven on */
#define LS_C6_WF_GAIN_MAX 79

typedef struct {
    bool     sweep;
    uint32_t lo, hi;                     /* what a row covers, Hz */
    uint32_t rate, centre, step;         /* centre of look 0, then `step` apart */
    uint16_t steps, fft, bins;
} ls_c6_wf_plan_t;

/* LIVE: `span` is 16, 40 or 80 MHz; anything else becomes the nearest that
   holds it. The centre moves inside what the C6 tunes, never past it. False,
   with a sentence in `why`, when the frequency is not the C6's at all. */
bool ls_c6_wf_live(uint32_t centre, uint32_t span, int columns, ls_c6_wf_plan_t *out, const char **why);
/* SWEEP: the slowest rate that covers lo..hi in three looks, for the finest
   columns; wider ranges take more looks at 80 MS/s. */
bool ls_c6_wf_sweep(uint32_t lo, uint32_t hi, int columns, ls_c6_wf_plan_t *out, const char **why);

typedef struct {
    ls_c6_wf_plan_t plan;
    float re[LS_C6_WF_FFT], im[LS_C6_WF_FFT], acc[LS_C6_WF_FFT];
    float win[LS_C6_WF_FFT], cs[LS_C6_WF_FFT * 3 / 4], sn[LS_C6_WF_FFT * 3 / 4];
    float row[LS_C6_WF_BINS];            /* dB of full scale, strongest bin a column */
    int16_t iq[2 * LAP_C6_PAIRS];
    uint16_t table;                      /* the size win/cs/sn are for */
    unsigned next, number, lost, looks;
    uint32_t started, row_us, filter;    /* device clock: look 0, and row to row */
    uint16_t gain;
    bool clipped, clip_row;
    atomic_bool cancel;                  /* set from another task: the look ends at its next transform, without a row */
} ls_c6_wf_t;

void ls_c6_wf_begin(ls_c6_wf_t *w, const ls_c6_wf_plan_t *plan);
/* One look from w->iq. True when it finished a row; w->row then holds it. */
bool ls_c6_wf_look(ls_c6_wf_t *w, const lap_c6_look_t *look);

/* The channels drawn on the scale. */
typedef enum { LS_C6_MARK_OFF, LS_C6_MARK_WIFI, LS_C6_MARK_ZIGBEE, LS_C6_MARK_BLE, LS_C6_MARK__COUNT } ls_c6_mark_t;
const char *ls_c6_mark_name(ls_c6_mark_t kind);
int ls_c6_mark_count(ls_c6_mark_t kind);
/* Channel i of a kind: its number, middle and width in Hz. */
bool ls_c6_mark_at(ls_c6_mark_t kind, int i, int *channel, uint32_t *hz, uint32_t *width);

#ifdef __cplusplus
}
#endif
#endif
