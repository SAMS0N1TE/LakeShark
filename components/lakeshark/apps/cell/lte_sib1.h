/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_LTE_SIB1_H
#define LS_LTE_SIB1_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "lte_mib.h"
#include "lte_code.h"
#ifdef __cplusplus
extern "C" {
#endif
/* What a cell broadcasts about itself in SystemInformationBlockType1
 * (TS 36.331). It is sent in the clear to every phone and is not
 * authenticated: a transmitter can claim any identity. */
#define LTE_SIB1_PLMNS 6
typedef struct { uint16_t mcc, mnc; uint8_t mnc_digits; bool reserved; } lte_plmn_t;
typedef struct {
    int plmns;
    lte_plmn_t plmn[LTE_SIB1_PLMNS];
    uint32_t cell_id;           /* 28 bits: eNodeB number and sector */
    uint16_t tac;
    int band, q_rxlevmin_dbm;
    bool barred, intra_freq_reselection, csg, tdd;
    int tdd_config, tdd_special; /* -1 on an FDD cell */
    int schedules;              /* SI messages, and the SIB types in them: */
    uint32_t sib_mask;          /* bit n is SIB n, SIB2 always */
    int si_window_ms, value_tag;
} lte_sib1_t;
/* A BCCH-DL-SCH message. False for any other message, a truncated one or
 * a value the standard does not allow; out is then all zero. */
bool lte_sib1_parse(const uint8_t *message, size_t bytes, lte_sib1_t *out);
/* "310-410 313-100", as many whole operators as fit; returns how many. */
int lte_sib1_operators(const lte_sib1_t *info, char *text, size_t size);

typedef struct {
    lte_sib1_t info;
    int sfn, occasions;         /* where it decoded, and how many were tried */
    int cfi, aggregation, rb_start, n_prb, tbs, rv, combined;
    bool distributed;
    int message_bytes;
    uint8_t message[280];
} lte_sib1_result_t;
size_t lte_sib1_workspace_size(void);
/* Assemble subframe 5 from disjoint frequency ranges at the same SFN mod 8.
 * Each range has its own timing, oscillator phase and channel estimate. */
bool lte_sib1_slices_begin(void *workspace, const lte_mib_result_t *mib, int pci, bool tdd);
bool lte_sib1_slice(void *workspace, const uint8_t *iq, size_t samples, uint32_t rate,
                    double predicted, int uncertainty, int centre, int cfo, int first, int end,
                    lte_sync_yield_fn yield, void *arg);
bool lte_sib1_slices_end(void *workspace, int sfn, lte_sib1_result_t *out,
                         bool *grant_ok, lte_sync_yield_fn yield, void *arg);
/* Soft bits kept from one capture of a cell to the next: SIB1 stays the same
 * for minutes, so transmissions seconds apart add up like those of one 80 ms
 * period. Zero it to start; a different cell or block size starts it again,
 * and it starts again by itself when many additions have not helped. */
typedef struct {
    int pci, bits, combined;
    uint32_t channel;           /* the caller's own mark, compared like pci */
    float d[3][LTE_TURBO_MAX+4];
} lte_sib1_memory_t;
/* Reads SIB1 from a raw capture (interleaved complex U8 at `rate`), using the
 * sync result and MIB already confirmed in it. frame_start is the first 10 ms
 * boundary in raw samples, from lte_resample_input_position. The channel may be
 * wider than the capture: subcarriers the receiver did not take are erased and
 * the code has to make up for them. FDD or TDD, normal cyclic prefix.
 * Only a message whose control and data CRCs both hold and that parses is
 * returned; nothing on failure or cancellation. */
bool lte_sib1_find(const uint8_t *iq, size_t samples, uint32_t rate,
                   const lte_sync_result_t *cell, const lte_mib_result_t *mib, double frame_start,
                   void *workspace, lte_sib1_result_t *out,
                   lte_sync_yield_fn yield, void *arg);
/* One even frame's subframe 5. start is its offset in this look, in
 * input pairs. pilot_db, when supplied, measures pilot power over residual
 * power in captured tones when a control grant passes. Otherwise it is NaN. */
bool lte_sib1_subframe(const uint8_t *iq,size_t samples,uint32_t rate,
                       const lte_sync_result_t *cell,const lte_mib_result_t *mib,double start,
                       void *workspace,lte_sib1_memory_t *memory,uint32_t hz,lte_sib1_result_t *out,
                       float *pilot_db,lte_sync_yield_fn yield,void *arg);
/* The same, adding to what earlier captures of this cell left in memory.
 * A result clears it. out->combined counts across the captures. */
bool lte_sib1_find_more(const uint8_t *iq, size_t samples, uint32_t rate,
                        const lte_sync_result_t *cell, const lte_mib_result_t *mib, double frame_start,
                        void *workspace, lte_sib1_memory_t *memory, uint32_t channel, lte_sib1_result_t *out,
                        lte_sync_yield_fn yield, void *arg);
#ifdef __cplusplus
}
#endif
#endif
