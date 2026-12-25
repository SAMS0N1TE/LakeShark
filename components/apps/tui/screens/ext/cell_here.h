/* What is different here since the last visit, and where a tower stands: over
   the rows of the cell list, the visits and the bearings of cell_store. Pure. */
#ifndef LS_CELL_HERE_H
#define LS_CELL_HERE_H
#include "cell_store.h"
#include "../../../../../app-sdk/lib/lap_cross.h"

#define CELL_LOST 24
typedef struct {
    bool visit, before;         /* a visit goes on; there was an earlier one here */
    uint32_t last_at;           /* unix seconds of that one, 0 no clock */
    unsigned news, lost, up, down, same;
    struct { uint32_t key; int16_t level10; } gone[CELL_LOST];      /* the first `lost` of them, the strongest first */
} cell_here_t;
/* how[i], db10[i]: LAP_VISIT_* of row i, 0 when there is nothing to say of it.
   source: the receiver in use, CELL_BY_*. A cell is lost only when its band was
   searched whole in this visit with that receiver, and new only when it was so
   in the last one; and only one well above the weakest that visit heard, for
   those at the edge come and go by themselves. */
void cell_here(const cell_entry_t *rows, unsigned n, const lap_visit_t *now, const lap_visit_t *last, uint8_t source,
               cell_here_t *out, uint8_t *how, int16_t *db10);
/* Was the band of this channel searched whole in that visit, with any receiver? */
bool cell_looked(const lap_visit_t *visit, uint32_t hz);

typedef struct {
    int lines;                  /* bearings to this tower's sectors, 0 none */
    cell_bearing_t best;        /* the nearest place's, the surest of them */
    bool crossed;               /* two places or more: at.lat, at.lon, at.error_m */
    lap_cross_t at;
} cell_mast_t;
/* Everything the bearings say about the tower of this cell: its sectors on any channel.
   lat, lon: here, for which bearing is the nearest; have: false without a fix. */
void cell_mast(const cell_entry_t *e, const cell_bearing_t *b, unsigned n, bool have, double lat, double lon, cell_mast_t *out);
#endif
