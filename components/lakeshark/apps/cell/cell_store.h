/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_CELL_STORE_H
#define LS_CELL_STORE_H
#include "cell_book.h"
#include "cell_look.h"
#include "../../../../app-sdk/lib/lap_visits.h"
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
void cell_store_name(uint32_t hz, uint8_t source, const cell_look_t *look);
/* Copies of the entries a list shows, in its order. */
unsigned cell_store_list(int order, int show, cell_entry_t *out, unsigned max);
/* Copy cells and both visits under the same lock. Returns 0, 1 or 2 visits. */
unsigned cell_store_snapshot(cell_entry_t out[CELL_BOOK_MAX],unsigned *n,lap_visit_t *now,lap_visit_t *last);
/* An entry's newest levels since the start, oldest first (cell_book_levels). */
unsigned cell_store_levels(uint16_t id, cell_sample_t *out, unsigned max);
/* What was heard at or after an uptime, in pieces (cell_book_since). */
unsigned cell_store_since(uint32_t uptime_s, unsigned *from, cell_entry_t *out, uint8_t *again, unsigned max);
/* Steps whenever something was filed, loaded or cleared. */
uint32_t cell_store_revision(void);
cell_counts_t cell_store_counts(uint32_t heard_since);
uint32_t cell_store_uptime(void);
/* Which region's bands a search takes and names (cell_core.h): the setting,
 * kept across restarts, CELL_REGION_AUTO until it was set. refresh works AUTO
 * out again and puts the result in force; every search begins with it. */
unsigned cell_store_region(void);
void cell_store_set_region(unsigned region);
void cell_store_region_refresh(void);
/* What was heard here, visit by visit (lap_visits.h): 0 the one going on, 1 the
 * one before it at this place, and so on back. false when there is none. */
bool cell_store_visit(int back, lap_visit_t *out);
/* Steps when a visit began or ended, so a screen reads them again. */
uint32_t cell_store_visits_revision(void);
/* A cell in a visit: its channel in 100 kHz, FDD or TDD, its sector number. */
#define CELL_VISIT_KEY(hz,tdd,pci) ((uint32_t)((hz)/100000)<<11 | (uint32_t)((tdd)?1:0)<<10 | (uint32_t)(pci))
#define CELL_VISIT_HZ(key) (((key)>>11)*100000u)
#define CELL_VISIT_PCI(key) ((key)&1023u)
/* A cell_bands row searched whole during the visit stands among its cells:
 * only then does a cell that is missing, or one more than before, mean anything. */
#define CELL_VISIT_BAND(row) (0xF0000000u|(uint32_t)(row))
#define CELL_VISIT_IS_BAND(key) ((key)>>28==15)
void cell_store_searched(unsigned row, uint8_t source);
/* Bearings taken from known places, true north, by any app that writes
 * them to the card. Read again whenever they changed. */
#define CELL_BEARINGS 64
typedef struct { double lat, lon; uint32_t hz, at; float deg, sigma; uint16_t pci; } cell_bearing_t;
unsigned cell_store_bearings(cell_bearing_t *out, unsigned max);
bool cell_bearing_parse(const char *line, cell_bearing_t *out);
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
