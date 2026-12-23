/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_LTE_CRS_H
#define LS_LTE_CRS_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "lte_sync.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Cells by their reference signals. The sync symbols say when a frame starts,
 * and which cell sent them best; that is not always the cell whose broadcast
 * arrives best, because the sectors of a mast send those symbols on the same
 * tones at the same moment. Reference signals differ from sector to sector, so
 * once the timing is known all 504 identities can be measured directly,
 * strongest first, each taken out of the capture before the next is looked
 * for. */
typedef struct {
    int pci, cfo_hz, frame_start;
    float share;                /* 0..1 of the pilot power that is this cell's */
    float sinr_db;              /* over everything else on those tones */
    float level_dbfs;           /* one reference element, against a full-scale tone */
} lte_cell_found_t;
#define LTE_CELLS_MAX 8
size_t lte_crs_workspace_size(void);
/* iq is 1.92 MS/s complex U8, frame_start and cfo_hz as lte_sync gives them.
 * FDD, normal cyclic prefix. Returns how many cells, 0 on cancellation. */
int lte_crs_scan(const uint8_t *iq, size_t samples, int frame_start, int cfo_hz, void *workspace,
                 lte_cell_found_t *out, int max, lte_sync_yield_fn yield, void *arg);
/* Both steps: every timing in the capture, and the cells at each, strongest
 * first. The frequency search covers fo_centre +- fo_span Hz. */
size_t lte_cells_workspace_size(void);
int lte_cells_find(const uint8_t *iq, size_t samples, void *workspace, lte_cell_found_t *out, int max,
                   lte_sync_yield_fn yield, void *arg, int fo_centre, int fo_span);
#ifdef __cplusplus
}
#endif
#endif
