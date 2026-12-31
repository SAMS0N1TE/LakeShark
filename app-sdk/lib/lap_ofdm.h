/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_ofdm: find OFDM with 15 kHz carrier spacing in short raw I/Q looks, and say how wide it is and where.
 *
 *     lap_ofdm_visit_begin(&v);
 *     for each look at one centre:  lap_ofdm_look(w, iq, pairs, rate, &hit);
 *                                   lap_ofdm_visit_add(&v, &hit, centre_hz, us);
 *     lap_ofdm_say_t s;
 *     if (lap_ofdm_visit_says(&v, &s))  s.mhz, s.width, s.db, s.hits of s.looks
 *
 * Each OFDM symbol begins with a copy of its own end (the cyclic prefix). The product of the samples with those one
 * symbol length later adds up there and nowhere else. At 15 kHz spacing that length is 66.7 us; Wi-Fi has 3.2 or
 * 12.8 us, Bluetooth, Zigbee and DSSS have no such copy. LTE and 5G cells use 15 kHz too: a caller looks where no
 * cell may be, as between 2400 and 2483.5 MHz. The copy is found, no carrier is demodulated and no bit is read.
 *
 * Sources: J.-J. van de Beek, M. Sandell, P. O. Borjesson, "ML Estimation of Time and Frequency Offset in OFDM
 * Systems", IEEE Trans. Signal Processing 45(7), 1997. 3GPP TS 36.211, 5.6 and 6.12 for the symbol lengths. That
 * Zadoff-Chu symbols read the same forwards and backwards follows from their definition (TS 36.211, 5.5.1); that
 * some drones send bursts of 8 or 9 such symbols, two of them Zadoff-Chu: N. Schiller et al., "Drone Security and
 * the Mysterious Case of DJI's DroneID", NDSS 2023. Own code, nothing was ported. */
#ifndef LAP_OFDM_H
#define LAP_OFDM_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define LAP_OFDM_PAIRS 16384
#define LAP_OFDM_BLOCKS 2200            /* of half a microsecond: 1.1 ms */
#define LAP_OFDM_FOLD 143               /* blocks in one symbol with its prefix */
#define LAP_OFDM_BINS 128
#define LAP_OFDM_LOOKS 48
typedef struct {
    float re[LAP_OFDM_BLOCKS], im[LAP_OFDM_BLOCKS], e[LAP_OFDM_BLOCKS];
    float t2[LAP_OFDM_FOLD], sort[LAP_OFDM_FOLD];
} lap_ofdm_work_t;                      /* 27 KB, any memory */
typedef struct {
    bool found;                         /* this look alone; a visit wants several */
    bool sync;                          /* a burst shorter than the look with two or more mirrored symbols */
    uint8_t symbols;                    /* that carry the copy */
    uint8_t bins;                       /* of the spectrum below */
    float ratio;                        /* the peak over the middle of all other places */
    float share;                        /* 0..1, of the power in the look */
    float turn;                         /* carrier offset in parts of 15 kHz, 0..1 */
    float power;                        /* of the signal alone, full scale 1 */
    uint32_t rate;
    float spec[LAP_OFDM_BINS];          /* of the signal alone, from -rate/2 up */
} lap_ofdm_hit_t;
/* iq is signed 16 bit I,Q and is changed: the mean is taken out. rate: 16, 20 or 40 MS/s. False for bad input. */
bool lap_ofdm_look(lap_ofdm_work_t *w, int16_t *iq, unsigned pairs, uint32_t rate, lap_ofdm_hit_t *out);

typedef struct {
    float turn[LAP_OFDM_LOOKS], power[LAP_OFDM_LOOKS];
    uint8_t good[LAP_OFDM_LOOKS];
    float spec[LAP_OFDM_BINS];          /* of the looks found */
    unsigned looks, hits, syncs;
    uint32_t rate, centre_hz;
    uint8_t bins;
    int64_t first_us, last_us;
} lap_ofdm_visit_t;
typedef struct {
    float mhz, width;                   /* occupied; width is a lower limit when `cut` */
    float db;                           /* of full scale, the middle one of the looks that had it */
    unsigned looks, hits;               /* hits: looks that agree on the carrier offset */
    bool cut;                           /* it goes on past an edge of the look: look again at a higher rate */
    bool burst;                         /* most were short bursts with mirrored symbols */
} lap_ofdm_say_t;
void lap_ofdm_visit_begin(lap_ofdm_visit_t *v);
void lap_ofdm_visit_add(lap_ofdm_visit_t *v, const lap_ofdm_hit_t *h, uint32_t centre_hz, int64_t us);
/* True when at least LAP_OFDM_AGREE looks found it at one carrier offset and it is LAP_OFDM_NARROW MHz wide or more. */
#define LAP_OFDM_AGREE 4
#define LAP_OFDM_NARROW 6.0f
bool lap_ofdm_visit_says(const lap_ofdm_visit_t *v, lap_ofdm_say_t *out);
#ifdef __cplusplus
}
#endif
#endif
