/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_wide: compare the widths and centres of signals in repeated sweeps with 2.4 GHz Wi-Fi channels.
 *
 *     lap_wide_begin(&w, bins);
 *     for each of 24 sweeps or more: lap_wide_row(&w, dbm);            one level per bin
 *     lap_wide_say_t s[LAP_WIDE_SAYS];
 *     int n = lap_wide_find(&w, 2400.0f, 1.006f, s, LAP_WIDE_SAYS);    s[i].kind, .mhz, .width, .busy, .dbm
 *     n = lap_wide_again(&past, s, n);                                 the same again from the last two such rounds
 *
 * A slow sweep can cross a channel between packets. Estimate the sustained level of each bin
 * over the last sweeps (40 percent occupancy) and measure each peak relative to its own level. Compare its width and
 * centre with a typical 20 MHz Wi-Fi channel. Intermittent traffic can look narrow and two
 * overlapping signals can look like one. These shapes alone cannot identify a transmitter.
 * See bench/tests/test_lap_wide.c. */
#ifndef LAP_WIDE_H
#define LAP_WIDE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define LAP_WIDE_BINS 96
#define LAP_WIDE_KEPT 48                /* sweeps looked at, the last ones */
#define LAP_WIDE_GATE 12                /* dB over the band's quiet level: a signal */
#define LAP_WIDE_SIDE 10                /* dB under its own level: beside it */
#define LAP_WIDE_CLEAR 10               /* dB a signal stands over the gate before its width counts */
#define LAP_WIDE_ROWS 16                /* fewer sweeps than this say nothing */
#define LAP_WIDE_BUSY 40                /* per cent of the sweeps a signal is there */
enum { LAP_WIDE_OTHER,                  /* wide, of no known shape: two networks side by side, 40 MHz Wi-Fi */
       LAP_WIDE_WIFI,                   /* as wide as Wi-Fi and on one of its channels */
       LAP_WIDE_NARROW,                 /* 7 to 12 MHz */
       LAP_WIDE_OFFSET };               /* as wide as Wi-Fi, on none of its channels */
typedef struct { int8_t dbm[LAP_WIDE_KEPT][LAP_WIDE_BINS]; uint8_t rows, bins, at; } lap_wide_t;     /* rows: up to 255 */
typedef struct { uint8_t kind, busy; float mhz, width, dbm; } lap_wide_say_t;   /* busy: per cent of the time */
/* What the last two rounds of sweeps found. Wi-Fi that sends little has ragged sides once in a while, a signal of that
 * shape has them again and again. */
#define LAP_WIDE_SAYS 4
typedef struct { lap_wide_say_t was[2][LAP_WIDE_SAYS]; uint8_t n[2]; } lap_wide_past_t;
void lap_wide_begin(lap_wide_t *w, unsigned bins);
void lap_wide_row(lap_wide_t *w, const float *dbm);
/* The level, dBm, that a bin was at or over in `percent` of the sweeps: 100 is its lowest. */
int lap_wide_held(const lap_wide_t *w, unsigned bin, int percent);
/* The strongest first. */
int lap_wide_find(const lap_wide_t *w, float first_mhz, float step_mhz, lap_wide_say_t *out, int max);
/* Leaves in `say` those that one of the last two rounds had as well, and remembers this round. */
int lap_wide_again(lap_wide_past_t *past, lap_wide_say_t say[LAP_WIDE_SAYS], int n);
#ifdef __cplusplus
}
#endif
#endif
