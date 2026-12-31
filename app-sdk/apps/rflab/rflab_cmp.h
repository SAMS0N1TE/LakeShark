/* RF LAB: which is better. A run is ten seconds of readings under a name; two of
   them, or a run and the signal now, are compared: how much more SNR, whether that
   is real, and whether it came from the signal or from the noise. No radio here. */
#ifndef RFLAB_CMP_H
#define RFLAB_CMP_H
#include "lap_ab.h"
#include "rflab_meas.h"

#define CMP_COLS 128
#define CMP_RUNS 12
#define CMP_SECS 10                     /* a run */
#define CMP_AUTO INT16_MIN              /* automatic gain */

typedef struct {
    uint64_t hz;                        /* what was measured, and how */
    uint32_t rate, bw;
    int32_t off;
    int16_t gain, reserved;             /* tenths of a dB, or CMP_AUTO */
    char radio[12];
} cmp_how_t;
typedef struct {
    cmp_how_t how;
    char name[16];
    uint32_t date;                      /* yyyymmdd and hhmm, 0 without a clock */
    uint16_t time, secs, times, spare;  /* secs: how long it measured; times: again so often */
    float snr, snr_err, sig, sig_err, noise, noise_err;     /* dB, dBFS */
    float drift;                        /* the furthest it was off when measured again, dB of SNR */
    float clip;                         /* percent of the samples at the rails */
    int16_t spec[CMP_COLS];             /* tenths of a dBFS */
} cmp_run_t;

/* One measurement while it is being made: feed it readings. */
typedef struct { lap_ab_t snr, sig, noise; float lin[CMP_COLS], clip; int n; } cmp_take_t;
void cmp_begin(cmp_take_t *t, int seconds);
void cmp_feed(cmp_take_t *t, const rflab_result_t *r, uint32_t bw, const float *spec, uint32_t now_ms, float forget);     /* forget: 0 averages all, 0.2 follows */
void cmp_end(const cmp_take_t *t, cmp_run_t *out);      /* the numbers and the spectrum, not name, time, how */
/* What stands in the channel over the noise in it. */
void cmp_levels(const rflab_result_t *r, uint32_t bw, float *snr, float *sig, float *noise);

typedef struct { lap_ab_answer_t snr, sig, noise; bool levels; } cmp_two_t;
const char *cmp_fits(const cmp_how_t *a, const cmp_how_t *b);   /* NULL, or what is different */
cmp_two_t cmp_two(const cmp_run_t *a, const cmp_run_t *b);      /* b against a; levels: signal and noise apart say something too */
const char *cmp_why(const cmp_two_t *c);
#endif
