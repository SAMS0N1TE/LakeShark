/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_LTE_LOOKS_H
#define LS_LTE_LOOKS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lte_mib.h"
#include "lte_sync.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Cells from a receiver that cannot stream: it delivers looks of about a
 * millisecond with gaps of any length between them. No look can hold two sync
 * occasions, so a cell counts only once two looks agree about it, in its
 * number, in the clock error and, where the device says when it took them, in
 * the timing of its frames; and its broadcast only once two looks agree about
 * that. A look taken at a random moment holds both sync symbols of a cell 18
 * times in 100 and its broadcast too 5 times in 100, so an empty channel is
 * only called empty after lte_looks_enough() of them.
 *
 * Acquisition needs looks spread across the signal's 5 ms phase. Random
 * starts or staggered appointments cover gaps between earlier looks. */
#define LTE_LOOKS_CELLS 16
typedef struct {
    int pci, cfo_hz;                    /* cfo of the best look */
    bool tdd;
    unsigned seen;                      /* looks it was in */
    unsigned last;                      /* the newest of them */
    float sss_dbfs;                     /* latest coherent SSS level per tone */
    float score;                        /* the best SSS match, 0..1 */
    double frame_us;                    /* when a frame of it began, by the device's clock; below 0 not known */
    lte_mib_result_t mib;               /* valid once mibs is not 0, sure from 2 on */
    unsigned mibs;
    double mib_us;                      /* frame time of last accepted broadcast */
} lte_looks_cell_t;
typedef struct {
    double end_us;                      /* end of the last timed look */
    unsigned looks, n;                  /* taken on this channel; entries, sure or not */
    unsigned pss_looks, sss_looks, pbch_looks; /* threshold crossings, SSS matches, PBCH CRCs */
    lte_looks_cell_t cell[LTE_LOOKS_CELLS];
} lte_looks_t;
void lte_looks_begin(lte_looks_t *l);
size_t lte_looks_workspace_size(void);
/* One look, 1.92 MS/s complex U8 centred on the channel, 280 to 10240 samples.
 * at_us: the device's own clock at the look's first sample, good to 20 us; below
 * 0 when it does not say or nobody has measured how exact it is, and then only
 * the number and the clock error have to agree. Timed looks must be in order
 * and must not overlap. duplex: LTE_SYNC_FDD, LTE_SYNC_TDD or both. The clock error is searched over
 * cfo_centre +- cfo_span until two looks agreed about a cell, and near that
 * one's afterwards. Returns how many cells are sure. */
unsigned lte_looks_add(lte_looks_t *l, const uint8_t *iq, size_t samples, double at_us, void *workspace,
                       unsigned duplex, int cfo_centre, int cfo_span, lte_sync_yield_fn yield, void *arg);
/* The k-th sure cell, the one in the most looks first; NULL past the last. */
const lte_looks_cell_t *lte_looks_cell(const lte_looks_t *l, unsigned k);
/* How many looks of `samples` it takes until a cell that is strong enough was in
 * two of them with the given chance (0.95), or its broadcast was. 0 when a look
 * is too short to ever hold it. */
unsigned lte_looks_enough(size_t samples, double chance, bool broadcast);
#ifdef __cplusplus
}
#endif
#endif
