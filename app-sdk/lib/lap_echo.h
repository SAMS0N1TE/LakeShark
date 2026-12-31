/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_echo: see things move by the light of an LTE phone tower. Receive only.
 *
 * Every LTE tower sends the same known reference tones all day long. A car or a
 * person nearby throws a weak copy of them back, shifted in frequency by its
 * speed. This library follows one tower in the I/Q of an RTL-SDR, takes away
 * all that stands still, and gives a line of "how much moves, how fast" twenty
 * times a second, and the speed of a car that has driven past.
 *
 * Give it the I/Q of one cell: centre = the channel, 1.92 MS/s, FIXED gain (a
 * gain step looks like a mover). Its PCI comes from lap_cells() (API 2.16).
 *
 *     lap_echo_t *e = malloc(lap_echo_bytes());
 *     lap_echo_start(e, cell.pci, cell.hz);
 *     // in every frame:
 *     while ((n = lap_rx_read(rx, iq, 2048, &m)) > 0) lap_echo_feed(e, iq, n, m.first_sample);
 *     lap_echo_work(e, 4000);
 *     lap_echo_status(e, &st);              // looking for the tower / watching; what moves now
 *     lap_echo_line(e, st.lines - 1, &l);   // the newest line of the picture
 *     if (st.passes != seen) lap_echo_pass(e, 0, &p);   // the last car: p.mph
 *
 * Lost samples do no harm as long as `first` is right: meta.first_sample is.
 * Nothing here allocates, draws or calls the firmware, so it also runs on a PC
 * (see app-sdk/tests/test_echo.py) and on a recording.
 *
 * What it can not know, so do not print it: how far away the road is, and which
 * way the car went. The sign of a shift says "path getting shorter or longer",
 * and the path is tower to car to you. */
#ifndef LAP_ECHO_H
#define LAP_ECHO_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define LAP_ECHO_RATE 1920000       /* samples a second it needs */
#define LAP_ECHO_BINS 153           /* bins of a line: bin 76 is still, a step is LAP_ECHO_STEP_HZ */
#define LAP_ECHO_STILL 76
#define LAP_ECHO_STEP_HZ 1.953125f
#define LAP_ECHO_SLOW_HZ 0.390625f  /* the same for lap_echo_slow, whose lines come ten a second */
#define LAP_ECHO_KEEP 128           /* lines kept, 6.4 s (12.8 s of the slow ones) */
#define LAP_ECHO_LINES_S 20         /* lines a second */
#define LAP_ECHO_PASSES 32          /* passes kept */

typedef struct lap_echo lap_echo_t;

enum { LAP_ECHO_SEEKING = 0,        /* looking for the tower's beat */
       LAP_ECHO_CHECKING,           /* found one, making sure it is this cell */
       LAP_ECHO_SETTLING,           /* locked; learning what stands still (about a second) */
       LAP_ECHO_WATCHING };         /* lines come */

typedef struct {
    int state;                      /* LAP_ECHO_* */
    int tries;                      /* searches without this cell since the start or the last lock */
    float quality_db;               /* reference tones over everything else on them; good from about 8 */
    float floor_db;                 /* the noise of a line under the tower's direct signal, dB (negative) */
    float offset_hz;                /* receiver's frequency error against the tower */
    float drift_ppm;                /* sample clock against the tower */
    float lost;                     /* 0..1 of the last second that did not arrive */
    float moving_db;                /* strongest mover of the last half second over the floor, 0 when none */
    float moving_hz;                /* and its shift */
    float weight[2];                /* energy of what moved in the last 2 s: slow (4..22 Hz), fast (over 22 Hz) */
    float slow_db, slow_hz;         /* the same for what walks (1.5 to 30 Hz), over slow_floor_db */
    float slow_floor_db;
    uint32_t lines, slow_lines;     /* made since the start */
    uint32_t passes;                /* cars since the start */
    int fitting;                    /* 0..100 % of the speed search it is on, -1 idle */
} lap_echo_status_t;

typedef struct {
    double t;                       /* seconds since the first sample fed, middle of the line */
    uint8_t db4[LAP_ECHO_BINS];     /* over the floor, in quarter dB, 0..255 */
    uint8_t heard;                  /* 0..100 % of its samples arrived; under 20 the line is empty */
} lap_echo_line_t;

typedef struct {
    double t;                       /* when it was right beside, as lap_echo_line_t.t */
    float mph;
    float score;                    /* how well the curve fits: 0.7 is the least accepted, 2 is good */
    float peak_db;                  /* the echo at its strongest under the direct signal, dB (negative) */
    float explained;                /* 0..1 of what was bright lies on the curve */
    int several;                    /* more than one mover at a time: do not show mph, it may be anything */
    uint32_t number;                /* 1, 2, 3... */
    float v, c, d;                  /* the curve, for lap_echo_curve */
} lap_echo_pass_t;

size_t lap_echo_bytes(void);        /* memory it needs, 8-byte aligned (about 150 KB) */
/* Begin (again) with one cell. pci 0..503, hz its channel. 0, or -1 for bad values. */
int lap_echo_start(lap_echo_t *e, int pci, double hz);
/* I/Q as lap_rx_read gives it. first: the number of its first pair since the
   stream began. Returns how many new lines there are. */
int lap_echo_feed(lap_echo_t *e, const int16_t *iq, int pairs, uint64_t first);
/* The speed search, in pieces: call it once a frame with a budget in curves
   (4000 is a few ms on the board). 1 when a new pass is ready, else 0. It
   only works when something fast went by. */
int lap_echo_work(lap_echo_t *e, int curves);
int lap_echo_fitting(const lap_echo_t *e);
void lap_echo_status(const lap_echo_t *e, lap_echo_status_t *out);
/* A line by its number, 0 .. status.lines - 1; the last LAP_ECHO_KEEP are kept.
   1 copied, 0 not there. */
int lap_echo_line(const lap_echo_t *e, uint32_t number, lap_echo_line_t *out);
/* The same for people: 1.3 s behind every line, bins of LAP_ECHO_SLOW_HZ, 10 lines a second. */
int lap_echo_slow(const lap_echo_t *e, uint32_t number, lap_echo_line_t *out);
/* A pass, 0 the newest. 1 copied, 0 not there. */
int lap_echo_pass(const lap_echo_t *e, int back, lap_echo_pass_t *out);
/* The shift in Hz of a pass's curve at time t, to draw it over the lines. */
float lap_echo_curve(const lap_echo_t *e, const lap_echo_pass_t *p, double t);

/* How clean a channel is, before any lock and in under one per cent of the board: every symbol begins
   with a copy of its end, and copy says how alike the two are, 0..1. A lock needs LAP_ECHO_COPY;
   noise alone reads under 0.07. In dB: 10 log10(copy / (1 - copy)). All towers on the channel count.
   memset it to 0, then give it every block; 1 when copy is new, about four times a second. */
#define LAP_ECHO_COPY 0.3f
typedef struct { float copy; uint32_t readings; int slots, block; float re[960], im[960], pw[960]; } lap_echo_air_t;
int lap_echo_air(lap_echo_air_t *a, const int16_t *iq, int pairs, uint64_t first);
#ifdef __cplusplus
}
#endif
#endif
