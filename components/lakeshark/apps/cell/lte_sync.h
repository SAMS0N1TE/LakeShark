/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_LTE_SYNC_H
#define LS_LTE_SYNC_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* LTE normal CP, 1.92 MS/s. PSS/SSS yields PCI, not subscriber identity,
 * PLMN, tracking area, cell global identity, or proof of a simulator. */
typedef struct { int pci,hits,pairs,cfo_hz;float pss_score,sss_score;bool tdd; } lte_sync_result_t;
typedef bool (*lte_sync_yield_fn)(void *arg);
size_t lte_sync_workspace_size(void);
/* First 10 ms frame boundary in the most recently searched IQ, or -1.
 * Valid only after a successful find using this same workspace. */
int lte_sync_frame_start(const void *workspace);
bool lte_sync_find(const uint8_t *iq,size_t samples,void *workspace,
                   lte_sync_result_t *out,lte_sync_yield_fn yield,void *arg);
/* The same search for the kinds of cell a frequency can hold: FDD, TDD (where
 * up and down share the channel and the two sync symbols sit further apart),
 * or both, which looks for TDD only where no FDD cell was found. */
#define LTE_SYNC_FDD 1u
#define LTE_SYNC_TDD 2u
bool lte_sync_find_duplex(const uint8_t *iq,size_t samples,void *workspace,
                          lte_sync_result_t *out,lte_sync_yield_fn yield,void *arg,unsigned duplex);
/* Every cell that reaches three consistent SSS observations in one capture,
 * strongest first (neighbouring sectors on one carrier differ in N_ID(2) or
 * in timing). Each carries the 10 ms frame boundary in this capture. The PSS
 * search covers fo_centre +- fo_span Hz in 5 kHz steps (fo_span 40000 around 0
 * is the whole oscillator range; the dongle's known error needs far less).
 * Returns whether any was found; nothing partial on cancellation. */
#define LTE_SYNC_MAX_CELLS 4
typedef struct { lte_sync_result_t r; int frame_start; } lte_sync_cell_t;
typedef struct { int count; lte_sync_cell_t cell[LTE_SYNC_MAX_CELLS]; } lte_sync_set_t;
bool lte_sync_find_cells(const uint8_t *iq,size_t samples,void *workspace,lte_sync_set_t *out,
                         lte_sync_yield_fn yield,void *arg,int fo_centre,int fo_span);
/* What one short look holds, from 280 samples (0.15 ms) up: each cell whose
 * two sync symbols are both in it, seen once. That is a sighting and no proof;
 * lte_looks.h asks for the same cell in more than one look. frame_start is
 * where its 10 ms frame began, mostly before the look, so below 0. The search
 * may reach +-80 kHz, for a crystal nobody has corrected. */
typedef struct { int pci, half, frame_start, cfo_hz; float pss_score, sss_score; bool tdd; float sss_dbfs; } lte_sync_seen_t;
int lte_sync_look(const uint8_t *iq,size_t samples,void *workspace,lte_sync_seen_t *out,int max,
                  lte_sync_yield_fn yield,void *arg,unsigned duplex,int fo_centre,int fo_span);
/* Number of retained PSS candidates above threshold after a valid short look. */
unsigned lte_sync_look_peaks(const void *workspace);
/* Where the primary sync symbol comes every 5 ms, from the whole capture at
 * once: the half frames are added up, so a cell too weak to show in any one of
 * them still stands out. pos is that symbol's first sample modulo 9600, nid2
 * the strongest of the three it could be, z how far it is above the rest of
 * the half millisecond grid in standard deviations. Strongest first; echoes of
 * a peak (the sequence shifts in time with a frequency error) are left out.
 * Widens the frequency search only while nothing has been found. */
#define LTE_SYNC_MAX_TIMINGS 4
typedef struct { int pos, nid2, fo; float z; } lte_sync_timing_t;
size_t lte_sync_timing_workspace_size(void);
int lte_sync_timings(const uint8_t *iq,size_t samples,void *workspace,lte_sync_timing_t *out,int max,
                     lte_sync_yield_fn yield,void *arg,int fo_centre,int fo_span);
#ifdef __cplusplus
}
#endif
#endif
