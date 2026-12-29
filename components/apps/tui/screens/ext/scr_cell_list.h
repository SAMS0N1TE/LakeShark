/* CELL WATCH's list of cells and the page of one: the same for the RTL-SDR
   and for HIGH RATE, over the board's book of cells (cell_store.h). */
#ifndef SCR_CELL_LIST_H
#define SCR_CELL_LIST_H
#include "../../ls_tui.h"
#include "../../ls_tui_screen.h"
#include "cell_store.h"

/* What the search is doing now, for the head of the page. */
typedef struct {
    bool busy, bad, reading_name;   /* bad: note is a fault */
    const char *radio, *phase, *note;
    uint32_t hz;                /* 0: idle */
    unsigned at, stops, round;  /* channel at of stops; round from 0 */
    int gain_db;                /* 0: not shown */
    unsigned here, named;       /* cells on this channel in the last look */
    bool fix, names;            /* names: this receiver reads operator and number */
    /* A bit for each cell_bands row: what a search walks (0: not known), what
       it measured, what it could not, and the one it is on. */
    uint32_t bands, done, missed, reading;
    uint32_t since;             /* uptime seconds the last search began, 0 none */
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
/* Sideways: the next (1) or previous (-1) sheet of a page, tab of the list. */
bool cell_list_turn(int by);
/* The cell whose page is open, NULL on the list. */
const cell_entry_t *cell_list_open(void);
void cell_list_back(void);
bool cell_list_close_reads(void);
/* Where MAP should go for it: its tower when bearings cross, else where it was
   strongest. */
bool cell_list_place(double *lat, double *lon, bool *tower);
/* The sheet of what each receiver reads. */
bool cell_list_reads(void);
void cell_list_reads_set(bool on);
/* The book in one line for the bottom row: "CELLS 14  NAMED 9  ...". */
void cell_list_line(char *out, size_t n);
int cell_list_note_row(void);           /* the screen row the note was last drawn on */
int cell_list_order(void);
void cell_list_set_order(int order);
#endif
