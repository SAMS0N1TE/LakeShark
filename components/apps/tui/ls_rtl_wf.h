/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A PICTURE OF THE BAND FROM THE RTL-SDR AT ITS FULL RATE: one tune wide for a
 * live view, several side by side for a sweep.
 *
 * A live view is averaged transforms of one tune, its points shared out over
 * the columns by width. A narrow one is decimated first (five CIC stages) and
 * tuned a quarter of the rate off, so the receiver's own zero is not in it.
 *
 * A sweep's rate is chosen so that a whole number of points falls under each
 * column and every tune lands on one grid: the tunes join without a doubled or
 * an empty column. Only the middle 80 % of a tune is used. What slope is left
 * there is the receiver's filter, the same in every tune, and is learned
 * across them and taken off.
 *
 * Levels are dB of full scale less the gain, so a row does not move when the
 * gain does. Pure arithmetic: no I/O, no ESP-IDF. */
#ifndef LS_RTL_WF_H
#define LS_RTL_WF_H
#include <stdbool.h>
#include <stdint.h>

#define LS_RTL_COLS   640
#define LS_RTL_N_MAX  2048
#define LS_RTL_STAGES 5                  /* of the decimator */
#define LS_RTL_GROUPS 64                 /* the filter's shape, places across a tune */
#define LS_RTL_EMPTY  (-190.0f)          /* a column nothing was measured in; LR_CHIP_WF_EMPTY */
#define LS_RTL_LIVE_MAX 2400000u         /* the widest one tune shows */

typedef struct {
    uint32_t lo, hi, rate;
    int cols, n;                         /* points of a transform */
    int steps;                           /* tunes to a row; 1 is a live view */
    int per;                             /* sweep: points under a column */
    int r;                               /* live: samples to one of the transform's */
    int32_t shift;                       /* live: tuned this much under the middle */
} ls_rtl_plan_t;
bool ls_rtl_plan(ls_rtl_plan_t *p, uint32_t lo, uint32_t hi, int cols);
uint32_t ls_rtl_tune(const ls_rtl_plan_t *p, int k);

typedef struct {
    ls_rtl_plan_t p;
    int looks;                           /* transforms in acc */
    float re[LS_RTL_N_MAX], im[LS_RTL_N_MAX], win[LS_RTL_N_MAX], acc[LS_RTL_N_MAX];
    float cw[LS_RTL_N_MAX], sw[LS_RTL_N_MAX];
    uint16_t at[LS_RTL_N_MAX];           /* where the transform leaves each point */
    int tables;                          /* the n they are for */
    /* the decimator, and what it has made */
    float zr[LS_RTL_N_MAX], zi[LS_RTL_N_MAX];
    uint32_t ir[LS_RTL_STAGES], ii[LS_RTL_STAGES], cr[LS_RTL_STAGES], ci[LS_RTL_STAGES];
    int got, wait;
    unsigned turn;
    float dc_i, dc_q; int dc_seen;
    float shape[LS_RTL_GROUPS];          /* dB, learned */
    unsigned seen;
    float col[LS_RTL_COLS];
} ls_rtl_wf_t;

/* A new plan. What was learned of the filter stays. */
void ls_rtl_begin(ls_rtl_wf_t *w, const ls_rtl_plan_t *p);
/* One unbroken run of u8 pairs, `most` transforms of it at most. */
void ls_rtl_feed(ls_rtl_wf_t *w, const uint8_t *iq, int pairs, int most);
/* The run was broken: a decimated look must start again. */
void ls_rtl_broken(ls_rtl_wf_t *w);
/* The live row so far, and the next one begun. False with no transform in it. */
bool ls_rtl_live_row(ls_rtl_wf_t *w, float gain_db, float *db);
/* Tune k is done: its columns of the row. False with no transform in it. */
bool ls_rtl_step(ls_rtl_wf_t *w, int k, float gain_db, float *db);
/* Forward transform of re/im in place; point i stands at at[i]. */
void ls_rtl_fft(ls_rtl_wf_t *w);

/* The gain for AUTO, one for the whole picture so that a sweep's tunes keep
   one level: down as soon as the converter clips, up when there is room and
   none of that lately. */
typedef struct { int at, hold, row; } ls_rtl_agc_t;
int  ls_rtl_agc_tenths(const ls_rtl_agc_t *a);
void ls_rtl_agc_reset(ls_rtl_agc_t *a);
/* After a row: the largest sample (0..128) and clipped samples in a thousand.
   True when the gain is another one from here on. */
bool ls_rtl_agc_row(ls_rtl_agc_t *a, int peak, int clip_pm);
/* The largest sample of a run and the clipped ones in a thousand; every
   fourth byte is looked at. */
int  ls_rtl_peak(const uint8_t *iq, int pairs, int *clip_pm);
#endif
