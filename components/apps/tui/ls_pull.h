/* One stroke belongs to its landing surface until lift. All dimensions
   here are grid pixels, including the margins around a handle. */
#pragma once
#include "ls_tui_touch.h"
#include "ls_tui.h"
#include "ls_slide.h"
#include <stdlib.h>

enum { LS_TRAY_BARS = 8 };

/* A closed hem at the last row ends at the glass edge, including the
   margin beyond the grid. A hem in an inset pane ends at its own row. */
static inline bool ls_pull_closed_landing(int y, int bottom, int ch)
{
    int end = bottom * ch;
#if LS_HAS_SLIDES
    int rows;
    ls_tui_geometry(NULL, &rows, NULL, NULL);
    if (bottom == rows) {
        int glass_h, inset_y;
        ls_tui_turned(NULL, &glass_h);
        ls_tui_inset(NULL, &inset_y);
        end = glass_h - inset_y;
    }
#endif
    return y >= end - LS_TRAY_BARS - 32 && y < end;
}

static inline bool ls_pull_handle(int x,int y,int center,int width,int top,int ch)
{
    (void)x; (void)center; (void)width;
    return y>=top+ch-34 && y<top+ch;
}

static inline int ls_pull_depth(bool open,int dy,int height)
{
    int d=(open?height:0)-dy;
    return d<0?0:d>height?height:d;
}

static inline bool ls_pull_commit(bool open,int dy,int height)
{
    int v=ls_tui_touch_velocity();
    return (open?dy:-dy)*4>=height || (open?v:-v)>350;
}

/* The colour changes 8 px beyond the decision in either direction.
   Release still uses distance and velocity, independently of the colour. */
static inline bool ls_pull_lit(bool lit, bool open, int dy, int height)
{
    const int distance=open?dy:-dy;
    return open ? distance<height/4+(lit?8:-8)
                : distance>=height/4+(lit?-8:8);
}

/* Keep the swell and the tray's motion on the same clock. */
enum { LS_PULL_TRAVEL = 40, LS_PULL_SETTLE_US = 180000 };

static inline int ls_pull_progress(int64_t elapsed)
{
    if (elapsed >= LS_PULL_SETTLE_US) return 256;
    const int t = (int)(elapsed * 256 / LS_PULL_SETTLE_US);
    return (t * t * (768 - 2 * t)) >> 16;
}

static inline int ls_pull_step(int from, int to, int progress)
{
    return (from * (256 - progress) + to * progress + 128) >> 8;
}

/* pane's first row belongs to the app. A fractional pull moves the body
   up into that row. The finger is in grid pixels and travel caps at 40. */
#ifdef __cplusplus
extern "C" {
#endif
void ls_tui_slide_rows(tui_rect pane, int shift, int finger, int travel, bool lit, int page, int pages);
bool ls_tui_tray_priority(void);
#ifdef __cplusplus
}
#endif

static inline uint8_t ls_slide_bar_colour(int hue, bool lit, bool tip)
{
    if (!lit) return tip ? TUI_WHITE : TUI_BLACK | TUI_BRIGHT;
    return tip ? hue | TUI_BRIGHT : hue;
}
