/* Things that follow the finger (API 1.1: lap_touch, lap_cell_px): a sheet
   that comes up from the bottom of the app, and pages side by side.

   The board keeps the left edge of the glass for going back: a swipe in from
   it arrives in key() as LAP_KEY_BACK, and an app that answers true to it has
   used it up. Both of these leave that edge alone, and lap_sheet_key closes
   the sheet on it. */
#ifndef LAP_SLIDE_H
#define LAP_SLIDE_H
#include <stdbool.h>
#include <stdint.h>
#include "lakeshark_app.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- a bottom sheet ----

       static lap_sheet_t sheet;                    // zeroed
       ...last in draw():
       int x, y, w;
       if (lap_sheet_draw(&sheet, 12, "OPTIONS", attr, &x, &y, &w)) draw_my_keys(x, y, w);
       ...first in key() and touch():
       if (lap_sheet_key(&sheet, k)) return true;
       if (lap_sheet_touch(&sheet, col, row)) return true;

   Closed, its two-row handle stands on the last rows of the app: keep them
   free (LAP_SHEET_HANDLE). A finger on the handle pulls the sheet up and
   follows; let go past the middle, or with a flick, and it opens. A tap on
   the handle does the same. Where the owner hides the app's keys the board has
   its own sheet at the very bottom of the glass, so give yours a key as well
   (lap_sheet_set). */
#define LAP_SHEET_HANDLE 2
typedef struct {
    float up;                       /* 0 closed .. 1 open */
    bool open, held, moved;
    float from, speed;
    int16_t y0, last;
    int top, rows;                  /* where it stands now */
    uint32_t ms;
} lap_sheet_t;
void lap_sheet_set(lap_sheet_t *s, bool open);
/* Draws it `rows` tall, faces and all, over what is there. True when any of
   the contents show: draw them at x, y, w. Rows below the app are clipped. */
bool lap_sheet_draw(lap_sheet_t *s, int rows, const char *title, uint8_t attr, int *x, int *y, int *w);
bool lap_sheet_key(lap_sheet_t *s, lap_key_t key);          /* BACK closes it */
/* True when the tap was the handle's, or beside an open sheet: that closes
   it. A tap on the contents is left to the app. */
bool lap_sheet_touch(lap_sheet_t *s, int col, int row);

/* ---- pages side by side ----

       static lap_pages_t pages;                    // zeroed; pages.at is the page
       ...in draw():
       lap_pages_step(&pages, 3, top, bottom);
       for (int p = 0, x; p < 3; p++) if (lap_pages_x(&pages, p, &x)) draw_page(p, x);

   draw_page starts everything x columns to the right (x can be negative; the
   cells outside the app are clipped). A finger that went down on rows top to
   bottom-1 takes the page along sideways; a flick or a third of the width
   turns it. Then a tap in the same rows is no tap: lap_pages_moving. */
typedef struct {
    int at;                         /* the page, settled or on its way in */
    float off;                      /* columns from its place */
    bool held, drag;
    int16_t x0, y0, last;
    float speed;
    uint32_t ms;
    int n;
    int w;                          /* columns of the last picture */
} lap_pages_t;
void lap_pages_step(lap_pages_t *p, int n, int top, int bottom);
bool lap_pages_x(const lap_pages_t *p, int page, int *x);
void lap_pages_go(lap_pages_t *p, int page);                 /* slides there */
static inline bool lap_pages_moving(const lap_pages_t *p) { return p->drag || p->off > 0.5f || p->off < -0.5f; }

#ifdef __cplusplus
}
#endif
#endif
