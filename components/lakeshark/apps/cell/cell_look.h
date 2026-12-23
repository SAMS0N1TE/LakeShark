/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_CELL_LOOK_H
#define LS_CELL_LOOK_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "lte_crs.h"
#include "lte_mib.h"
#include "lte_sib1.h"
#ifdef __cplusplus
extern "C" {
#endif
/* One look at one channel: every cell in a capture centred on it, each with
 * its level, its MIB and, from a capture wide enough, its SIB1. */
typedef struct {
    int pci, cfo_hz, frame_start;
    bool tdd;
    float sinr_db, level_dbfs;          /* level: one reference element in the capture as received */
    bool mib_read, mib_sure;            /* sure: two messages agree, or a SIB1 followed */
    lte_mib_result_t mib;
    bool sib1_tried, sib1_read;
    lte_sib1_result_t sib1;
} cell_seen_t;
typedef struct {
    int count;
    cell_seen_t cell[LTE_CELLS_MAX];
    unsigned unread;                    /* strong enough for SIB1, and not read yet */
    uint32_t resample_ms, find_ms, mib_ms, sib1_ms;
} cell_look_t;
enum { CELL_STEP_FILTER, CELL_STEP_FIND, CELL_STEP_MIB, CELL_STEP_SIB1 };
typedef struct {
    lte_sync_yield_fn yield; void *arg; /* true stops the look */
    void (*step)(int step);             /* may be NULL */
    uint32_t (*ms)(void);               /* a clock for the times, may be NULL */
} cell_look_io_t;
/* Working memory for a look at `rate` of at most 80 ms, and soft SIB1 bits of
 * the cells still being read. Both belong in PSRAM. */
#define CELL_LOOK_MEMORIES 8
size_t cell_look_workspace_size(uint32_t rate);
typedef struct { lte_sib1_memory_t cell[CELL_LOOK_MEMORIES]; uint32_t used[CELL_LOOK_MEMORIES], clock; } cell_look_memory_t;
/* iq is interleaved complex U8 at `rate`: 1.92 MS/s, or 2 to 20 MS/s. hz marks
 * the channel in `memory`, which may be NULL. duplex is the LTE_SYNC_ kinds to
 * look for. The oscillator search covers cfo_centre +- cfo_span. False when
 * stopped or the capture is too short; out is then empty. */
bool cell_look(const uint8_t *iq, size_t samples, uint32_t rate, uint32_t hz, unsigned duplex,
               int cfo_centre, int cfo_span, void *workspace, cell_look_memory_t *memory,
               const cell_look_io_t *io, cell_look_t *out);
#ifdef __cplusplus
}
#endif
#endif
