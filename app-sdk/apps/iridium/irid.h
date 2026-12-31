/* IRIDIUM's engine: finds the satellites' bursts on the ring alert channel,
   sorts them into satellites and reads each pass from its Doppler curve.

   Every Iridium satellite calls on 1626.270833 MHz several times in 4.32 s.
   A call starts with 2.56 ms of plain carrier before its data; that carrier is
   what is measured here: when, and how far off the channel. Nothing of what is
   sent is read. Pure sums, no firmware calls: bench/tests/test_iridium_app.c. */
#ifndef IRID_H
#define IRID_H
#include <stdbool.h>
#include <stdint.h>
#include "lap_fft.h"
#include "lap_pass.h"

#define IRID_RING_HZ   1626270833u      /* the channel every satellite calls on */
#define IRID_REACH_HZ  56000.0f         /* looked at to each side: Doppler 37 kHz, the rest for the radio's own error */
#define IRID_FOLLOW_S  547.3f           /* eleven satellites share an orbit of 6020 s */
#define IRID_LOG   512
#define IRID_SATS  6
#define IRID_OBS   96
#define IRID_PASSES 40

typedef struct { float t, hz, snr; int sat; } irid_burst_t;     /* seconds since the start, off the channel, over the noise; whose, 0 nobody's */

typedef struct {                        /* one satellite being heard */
    int id;                             /* 1, 2, ... in the order they came; below 0 until it is sure to be one; 0 is a free place */
    int bursts, n;
    lap_pass_obs_t o[IRID_OBS];
    float gap;                          /* readings are kept this far apart */
    float first, last, last_hz, best;
    lap_pass_t fit;                     /* t0 on the clock of the bursts */
    bool fitted, told;                  /* fit is good for something; its nearest was reported */
    float tried;
    int tried_n;
} irid_sat_t;

typedef struct {                        /* a pass that is over, small enough to keep */
    uint32_t when;                      /* when it was nearest, Unix seconds, 0 without a clock */
    float t0;                           /* the same since the start of listening, for this run only */
    uint16_t km, km_err, bursts, seconds;
    uint8_t top, top_err, best, sure;
} irid_pass_t;

enum { IRID_NONE, IRID_NEAREST, IRID_OVER };    /* what irid_tick has to tell */

typedef struct {
    lap_fft_t fft;
    int n, hop, held, lo, hi;           /* points, step, pairs waiting, first and last bin looked at */
    float rate, bin_hz, zero;           /* zero: the channel's bin */
    int16_t iq[2 * LAP_FFT_MAX];
    float p[LAP_FFT_MAX], floor[LAP_FFT_MAX], seen[LAP_FFT_MAX];    /* seen: strongest lately, falling back */
    uint32_t blocks;
    double t;                           /* seconds, end of the last block */
    bool synced;
    float over;                         /* power ratio a burst must stand over the noise */
    int run, run_at;                    /* a carrier that is up: blocks, bin */
    float run_p, run_hz, run_t, run_snr;
    uint32_t steady;                    /* carriers that stayed: not a satellite */
    uint32_t bursts;
    irid_burst_t log[IRID_LOG];         /* a ring; bursts is how many ever went in */
    irid_sat_t sat[IRID_SATS];
    int ids;
    bool offset_known;
    float offset;                       /* how far off this radio is, learned from sure passes */
    float next_t, next_err;             /* the one after the last sure pass; err 0 for none */
    float spacing;                      /* between the last two in one orbit, 0 unknown */
    irid_pass_t over_now;               /* the one IRID_OVER is about */
    int nearest;                        /* the satellite IRID_NEAREST is about */
} irid_t;

void irid_clear(irid_t *r);
/* A radio begins, or begins again: what was heard so far stays. center: where
   it is tuned. False when the rate is of no use. */
bool irid_start(irid_t *r, uint32_t rate_hz, uint32_t center_hz, float over_db);
/* pairs of I/Q; seconds is the time of the first one, on any steady clock. */
void irid_feed(irid_t *r, const int16_t *iq, int pairs, double seconds, bool gap);
/* What irid_feed calls for a burst it found. */
void irid_burst(irid_t *r, float t, float hz, float snr);
/* Once a frame: works on the passes. Returns IRID_*, again until IRID_NONE. */
int irid_tick(irid_t *r, float now);
const irid_burst_t *irid_ago(const irid_t *r, int back);        /* 0 the newest, NULL beyond the ring */
/* The one to look at: the next to be nearest, or one that just was; NULL for none. */
const irid_sat_t *irid_best(const irid_t *r, float now);
int irid_rate(const irid_t *r, float now, float seconds);       /* bursts in the last `seconds` */
/* Seconds since a kept pass. False without a time for it, and for one later than
   the clock: the clock was changed since, so nobody knows how long ago it was. */
bool irid_since(const irid_pass_t *v, uint32_t now, uint32_t *seconds);
/* How much of what a sure answer needs has been heard, 0..1. */
float irid_ready(const irid_sat_t *s);
float irid_floor_db(const irid_t *r);
#endif
