/* Whose cell it is when its own message was not read: a receiver that cannot
   read names still hears the channel and the sector number, and what was read
   earlier, or who holds the channel, gives the name. Pure, over the rows of
   the cell list. */
#ifndef LS_CELL_WHO_H
#define LS_CELL_WHO_H
#include "cell_book.h"

typedef enum {
    CELL_WHO_NOBODY,
    CELL_WHO_CHANNEL,       /* one carrier holds this channel all over the US */
    CELL_WHO_BESIDE,        /* another cell on the same channel near here was read */
    CELL_WHO_EARLIER,       /* this same sector was read at another time */
    CELL_WHO_READ,          /* it said so itself */
} cell_who_how_t;
typedef struct {
    cell_who_how_t how;
    const char *name;               /* "" for nobody */
    const cell_entry_t *from;       /* the entry the name was read from, NULL without one */
} cell_who_t;
cell_who_t cell_who(const cell_entry_t *rows, unsigned n, const cell_entry_t *e);

/* The best cell of each carrier among those with now[i] set, the strongest
   carrier first. `nameless` counts the cells no name was found for. */
typedef struct { const char *name; const cell_entry_t *best; unsigned cells; bool sure, by_frequency; } cell_carrier_t;
unsigned cell_carriers(const cell_entry_t *rows, const bool *now, unsigned n, cell_carrier_t *out, unsigned max, unsigned *nameless);
#endif
