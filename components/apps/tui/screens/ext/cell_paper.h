/* The survey as a file to hand on: when, with which receiver, the bands that
   were searched and those that were not, the cells, and what changed since the
   last visit. Pure: the caller gathers it and says where it goes. */
#ifndef LS_CELL_PAPER_H
#define LS_CELL_PAPER_H
#include "cell_here.h"
#include <stdio.h>

typedef struct {
    const char *made_by;                /* "LakeShark 3.8.0" */
    uint32_t unix_s, uptime_s;          /* the clock, 0 not set */
    uint8_t source;                     /* the receiver in use, CELL_BY_* */
    bool place;                         /* the person asked for it: where, and where each cell was strongest */
    bool fix; double lat, lon;
    unsigned region;                    /* CELL_REGION_*, the one in force */
    const lap_visit_t *now, *last;      /* cell_store_visit(0) and (1), NULL without */
    const cell_entry_t *cell; unsigned n;       /* the book's sure ones, in the order to print */
    const cell_here_t *here; const uint8_t *how; const int16_t *db10;   /* cell_here() over the same rows */
} cell_paper_t;

/* The rows searched whole on this visit, a bit each, and with what: by[row] is
   CELL_BY_*. A row inside a wider one that was searched counts with it. */
uint32_t cell_paper_searched(const cell_paper_t *p, uint8_t by[32]);
/* How many cells the report will list. */
unsigned cell_paper_cells(const cell_paper_t *p);
/* Single writer. On success saved holds the stem shared by both files. */
bool cell_paper_files(const cell_paper_t *p, const char *dir, const char *stem, char saved[64]);
/* False when the file took less than all of it. */
bool cell_paper_text(const cell_paper_t *p, FILE *f);
bool cell_paper_csv(const cell_paper_t *p, FILE *f);
#endif
