/* API 2.16: the LTE cells around the board, behind lap_cell_* (ls_lap_cell.c).
 * One search and one book of cells for everyone: CELL WATCH, WARDRIVE and the
 * apps. An app asks here; the lap_io worker passes it on, so nothing waits on
 * the screen task. The bench has a search of its own with made-up cells
 * (bench/shims/ls_lap_cell_sim.c). */
#ifndef LS_LAP_CELL_H
#define LS_LAP_CELL_H
#include <stdbool.h>
#include <stdint.h>
#include "../../lakeshark/apps/cell/cell_book.h"
/* What the search says of itself. */
typedef struct {
    bool busy, receiver, failed;
    uint8_t phase;              /* LAP_CELL_* */
    uint8_t band;               /* a cell_bands row */
    uint32_t hz, elapsed_ms;
    uint16_t step, steps, found;
    char text[64];
} ls_lap_cell_state_t;
bool ls_lap_cell_be_request(int band, uint32_t hz);     /* band -1: every one; hz: that channel only */
void ls_lap_cell_be_stop(void);
void ls_lap_cell_be_state(ls_lap_cell_state_t *out);
unsigned ls_lap_cell_be_list(int order, int show, cell_entry_t *out, unsigned max);
unsigned ls_lap_cell_be_levels(uint16_t id, cell_sample_t *out, unsigned max);
uint32_t ls_lap_cell_be_revision(void);
uint32_t ls_lap_cell_be_uptime(void);
cell_counts_t ls_lap_cell_be_counts(void);

bool ls_lap_cell_service(void);         /* lap_io worker, with the app's slot selected */
void ls_lap_cell_end(void);             /* the app closed: its search stops */
bool ls_lap_cell_wanted(void);          /* an app's search is asked for; any task */
void ls_lap_cell_set_wake(void (*wake)(void));
#endif
