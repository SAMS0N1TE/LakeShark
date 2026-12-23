/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_LTE_UPSAMPLE_H
#define LS_LTE_UPSAMPLE_H
#include <stddef.h>
#include <stdint.h>
#include "lte_sync.h"
#ifdef __cplusplus
extern "C" {
#endif
/* The LR2021's raw I/Q (576 kS/s complex int8 behind its 513 kHz filter) as the
 * complex U8 at 1.92 MS/s the cell search takes: 10/3, linear phase. What the
 * filter cut away stays empty, so only the middle 34 of an LTE carrier's
 * subcarriers are there: enough for sync, reference signals and a strong MIB. */
#define LTE_UPSAMPLE_RATE 576000u
#define LTE_UPSAMPLE_TAPS 48
/* Input pairs that give `out` output samples, and what `in` pairs give. */
size_t lte_upsample_input(size_t out);
size_t lte_upsample_count(size_t in);
size_t lte_upsample_workspace_size(void);
/* Takes the capture's DC out and scales it as a whole. *dbfs, when given, gets
 * the mean power of the output against a full-scale tone. Returns the output
 * samples, 0 when stopped or without room. */
size_t lte_upsample_s8(const int8_t *input, size_t pairs, uint8_t *output, size_t capacity,
                       void *workspace, float *dbfs, lte_sync_yield_fn yield, void *arg);
#ifdef __cplusplus
}
#endif
#endif
