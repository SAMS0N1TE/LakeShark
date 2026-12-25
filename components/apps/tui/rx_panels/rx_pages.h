/* The decoded pages list and the page behind it: a panel of the RX HEAD,
   moved here from the FM screen so the RADIO head and FM draw the same one.

   The list reads a source (count, at) newest first; the view state holds the
   selection on its message as new pages push it down (see rx_pages_refind).
   UP / OPEN n/m / DOWN keys under it, three rows a page in portrait, one in
   landscape; tapping a page twice opens it. */
#ifndef RX_PAGES_H
#define RX_PAGES_H

#include "../ls_tui_ui.h"
#include "apps/fm/fm_state.h"
#include "../ls_drag_scroll.h"
#include "../ls_square_tune.h"
#include "rx_tape.h"

typedef struct {
    int  (*count)(void);
    const fm_page_t *(*at)(int i);    /* newest first */
} rx_pages_src_t;

typedef struct {
    int  sel, top;            /* selection, first list row shown           */
    bool open;                /* the full view of the selected page        */
    tui_rect list, back;      /* where the list and BACK landed, for taps  */
    tui_rect hit[4];          /* UP, OPEN, DOWN, FULL                      */
    bool can_full;            /* the caller has more than the list: FULL key */
    bool full;                /* FULL: the list takes the caller's whole pane */
    int64_t  sel_ts;          /* the selected message, held across arrivals */
    uint32_t sel_addr;
    bool held, missing;
    /* The square glass: the finger carrying the list, the page its top row
       holds while newer ones arrive, the open page's keys. */
    ls_drag_scroll_t drag;
    int64_t  top_ts;
    uint32_t top_addr;
    int rows;
    tui_rect sq_bar, free;     /* free: the rows with nothing in them */
    ls_sq_key_t sq_key[3];
    int  row_h;               /* rows a message takes in a list the caller draws; 0 the usual */
} rx_pages_t;

int  rx_pages_row_h(void);
int  rx_pages_at_row(const rx_pages_t *v, tui_rect r, int row);
void rx_pages_refind(rx_pages_t *v, const rx_pages_src_t *src);
void rx_pages_remember(rx_pages_t *v, const rx_pages_src_t *src);
void rx_pages_move(rx_pages_t *v, const rx_pages_src_t *src, int delta);
/* The UP / OPEN / DOWN keys (and FULL / SPLIT when can_full) at the bottom of
   area; returns the rows used. */
int  rx_pages_controls(rx_pages_t *v, const rx_pages_src_t *src, tui_surface *sf, tui_rect area);
void rx_pages_detail(rx_pages_t *v, const rx_pages_src_t *src, tui_surface *sf, tui_rect pane);
/* The list in area, titled; `empty` (may be NULL) is a second line under
   "listening..." while there is nothing yet. */
void rx_pages_list(rx_pages_t *v, const rx_pages_src_t *src, tui_surface *sf, tui_rect area,
                   const char *title, const char *empty);
/* The square glass's whole page: the codewords as they come (tape and counts
   may be NULL), the pages three rows each under a finger, one tap to open;
   the open page over the others from its address. */
void rx_pages_square(rx_pages_t *v, const rx_pages_src_t *src, const rx_tape_t *tape, const rx_pager_counts_t *pc,
                     tui_surface *sf, tui_rect area, const char *empty);
/* Sideways on an open page: the next one. */
bool rx_pages_swipe(rx_pages_t *v, const rx_pages_src_t *src, int dx);
/* Keys and taps the list takes; false for anything else. */
bool rx_pages_key(rx_pages_t *v, const rx_pages_src_t *src, ls_tk_t k);
bool rx_pages_touch(rx_pages_t *v, const rx_pages_src_t *src, int col, int row);

#endif
