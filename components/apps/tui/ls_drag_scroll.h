/* Drag to scroll a list: a finger that goes down inside the list and moves
   up or down carries the list with it, a row per row's height in cells.
   Call once a frame from draw, before the rows are laid out. A finger that
   stays on its cell is left alone, so it still arrives as a tap. */
#ifndef LS_DRAG_SCROLL_H
#define LS_DRAG_SCROLL_H

#include <stdbool.h>
#include "ls_tui_touch.h"
#include "tuilib/tui_core.h"
#include "esp_timer.h"

typedef struct {
    bool held;        /* this finger went down inside the list */
    bool moved;       /* and has carried it at least one row */
    int start_first;  /* the first row when it went down */
    int64_t lift_us;  /* when the last drag that moved the list let go */
    int64_t seen_us;  /* the last frame this list saw the finger held */
} ls_drag_scroll_t;

/* Updates *first (clamped to 0..total-visible) while a drag is under way.
   True on the frames the list follows a finger. */
static inline bool ls_drag_scroll(ls_drag_scroll_t *d, tui_rect list, int row_cells,
                                  int *first, int total, int visible)
{
    int sc, sr, c, r;
    if (!ls_tui_touch_held(&sc, &sr, &c, &r)) {
        /* The lift is the last frame the finger was seen, not this one: a
           view that took over mid-drag (a key opened a reader) can bring
           the list back long after, and that tap is not the lift. */
        if (d->held && d->moved) d->lift_us = d->seen_us;
        d->held = d->moved = false;
        return false;
    }
    if (!d->held) {
        if (!tui_rect_contains(list, sc, sr)) return false;
        d->held = true; d->moved = false; d->start_first = *first;
    }
    d->seen_us = esp_timer_get_time();
    if (row_cells < 1) row_cells = 1;
    const int rows = (sr - r) / row_cells;
    if (!rows && !d->moved) return false;
    d->moved = true;
    int f = d->start_first + rows;
    const int last = total > visible ? total - visible : 0;
    if (f > last) f = last;
    if (f < 0) f = 0;
    *first = f;
    return true;
}

/* True for a tap that is really the lift of a drag: one landing while the
   list is being carried or just after it let go. The screen ignores it. */
static inline bool ls_drag_scroll_tap_is_lift(const ls_drag_scroll_t *d)
{
    if (d->held) return d->moved;
    return d->lift_us && esp_timer_get_time() - d->lift_us < 250000;
}

/* The same list with rows too small for a finger: one held on it and moved
   chooses the row it is over. A list longer than its window scrolls for a
   finger that moves at once, and chooses for one that rested on its cell
   first; on the first or last row shown it goes on while the finger stays.
   The lift leaves the choice and opens nothing. */
typedef struct {
    ls_drag_scroll_t drag;
    bool picking;               /* the finger is choosing, not scrolling */
    int64_t down_us, step_us;   /* when it went down; its last rest, then its last step past an edge */
    int seen, seen_rows;        /* ls_slide_view: the row chosen and the window at the last draw */
} ls_slide_pick_t;
#define LS_SLIDE_REST_US 250000
#define LS_SLIDE_STEP_US 120000

#ifdef __cplusplus
extern "C" {
#endif
/* One copy for every list, in ls_tui_ui.c. */
bool ls_slide_pick_run(ls_slide_pick_t *p, tui_rect list, int row_cells, int *first,
                       int total, int visible, int *sel, bool *scrolled);
/* ls_slide_pick for a list that keeps its own place: a row chosen some other
   way comes into the window, and *first stays within the list. */
bool ls_slide_view(ls_slide_pick_t *p, tui_rect list, int row_cells, int *first,
                   int total, int visible, int *sel);
/* The same for rows of uneven height: the cell row under the finger, and -1
   or 1 in *step each time it has waited on the first or the last one. */
bool ls_slide_lines(ls_slide_pick_t *p, tui_rect area, int *line, int *step);
#ifdef __cplusplus
}
#endif

/* True on the frames a held finger is choosing: *sel and *first follow it. */
static inline bool ls_slide_pick(ls_slide_pick_t *p, tui_rect list, int row_cells, int *first,
                                 int total, int visible, int *sel, bool *scrolled)
{
    return ls_slide_pick_run(p, list, row_cells, first, total, visible, sel, scrolled);
}

/* The same, true for a scroll as well: from then on the list stays where the
   finger left it, and does not run back to the row chosen before. */
static inline bool ls_slide_list(ls_slide_pick_t *p, tui_rect list, int row_cells, int *first,
                                 int total, int visible, int *sel)
{
    bool scrolled;
    return ls_slide_pick_run(p, list, row_cells, first, total, visible, sel, &scrolled) || scrolled;
}

/* True for a tap that is really the lift of a slide or a scroll. */
static inline bool ls_slide_pick_tap_is_lift(const ls_slide_pick_t *p)
{
    return ls_drag_scroll_tap_is_lift(&p->drag);
}

#endif /* LS_DRAG_SCROLL_H */
