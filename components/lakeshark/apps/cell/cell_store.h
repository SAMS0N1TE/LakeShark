/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_CELL_STORE_H
#define LS_CELL_STORE_H
#include "cell_book.h"
#include "cell_look.h"
#ifdef __cplusplus
extern "C" {
#endif
/* The board's one book of cells: CELL WATCH fills it from either receiver and
 * WARDRIVE reads it. Safe from any task. Nothing is allocated before the first
 * cell or cell_store_open. */
bool cell_store_open(void);
/* Files one look at hz. gain_db is what the receiver added, so levels compare
 * across gains and receivers. Returns how many cells are new. */
unsigned cell_store_look(uint32_t hz, uint8_t source, float gain_db, const cell_look_t *look);
/* Copies of the entries a list shows, in its order. */
unsigned cell_store_list(int order, int show, cell_entry_t *out, unsigned max);
/* An entry's newest levels since the start, oldest first (cell_book_levels). */
unsigned cell_store_levels(uint16_t id, cell_sample_t *out, unsigned max);
/* What was heard at or after an uptime, in pieces (cell_book_since). */
unsigned cell_store_since(uint32_t uptime_s, unsigned *from, cell_entry_t *out, uint8_t *again, unsigned max);
/* Steps whenever something was filed, loaded or cleared. */
uint32_t cell_store_revision(void);
cell_counts_t cell_store_counts(uint32_t heard_since);
uint32_t cell_store_uptime(void);
/* SD card work, for a worker task only: the saved cells once after boot, and
 * back when they changed, at most every minute unless forced. */
void cell_store_load(void);
bool cell_store_save(bool now);
/* Drops everything, the saved file with the next save. */
void cell_store_clear(void);
/* Takes the flags off one cell, or off every cell with hz 0: looked at. */
void cell_store_seen(uint32_t hz, unsigned pci);
#ifdef __cplusplus
}
#endif
#endif
