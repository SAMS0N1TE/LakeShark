/* CELL WATCH's list of cells and the page of one: the same for the RTL-SDR
   and for HIGH RATE, over the board's book of cells (cell_store.h). */
#ifndef SCR_CELL_LIST_H
#define SCR_CELL_LIST_H
#include "../../ls_tui.h"
#include "../../ls_tui_screen.h"
#include "cell_store.h"

/* What the search is doing now, for the head of the page. */
typedef struct {
    bool busy, bad;             /* bad: note is a fault */
    const char *radio, *phase, *note;
    uint32_t hz;                /* 0: idle */
    unsigned at, stops, round;  /* channel at of stops; round from 0 */
    int gain_db;                /* 0: not shown */
    unsigned here, named;       /* cells on this channel in the last look */
    bool fix, names;            /* names: this receiver reads operator and number */
} cell_now_t;
void cell_list_enter(void);
void cell_list_draw(tui_surface *sf, tui_rect area, const cell_now_t *now);
/* The same book in a desk window (ls_dui_desk): the picked cell is the open one. */
void cell_list_desk(tui_surface *sf, tui_rect area, const cell_now_t *now);
bool cell_list_desk_key(ls_tk_t k, char ch);
bool cell_list_desk_touch(int col, int row);
int cell_list_showing(void);            /* CELL_SHOW_* */
bool cell_list_key(ls_tk_t k, char ch);
bool cell_list_touch(int col, int row);
/* The cell whose page is open, NULL on the list. */
const cell_entry_t *cell_list_open(void);
void cell_list_back(void);
/* The book in one line for the bottom row: "CELLS 14  NAMED 9  ...". */
void cell_list_line(char *out, size_t n);
int cell_list_order(void);
void cell_list_set_order(int order);
#endif
