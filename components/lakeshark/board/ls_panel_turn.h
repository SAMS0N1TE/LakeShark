/* SPDX-License-Identifier: GPL-3.0-or-later
 * A picture turned on a square panel: drawn upright, turned on its way to the
 * glass. A quarter is the screen rotation: logical up is at the glass's own
 * top (0), left (1), bottom (2) or right edge (3). Pure, for the host tests. */
#pragma once
#include "ls_panel_ws.h"

typedef struct { int x, y, w, h; } ls_turn_rect_t;

/* Where a pixel of the upright picture goes on an n by n glass. */
static inline void ls_turn_point(int quarter, int n, int x, int y, int *gx, int *gy)
{
    switch (quarter & 3) {
    case 1:  *gx = y;         *gy = n - 1 - x; break;
    case 2:  *gx = n - 1 - x; *gy = n - 1 - y; break;
    case 3:  *gx = n - 1 - y; *gy = x;         break;
    default: *gx = x;         *gy = y;         break;
    }
}

/* Whole rows [y0, y1) of the upright picture, on the glass. */
static inline ls_turn_rect_t ls_turn_rows(int quarter, int n, int y0, int y1)
{
    switch (quarter & 3) {
    case 1:  return (ls_turn_rect_t){ y0, 0, y1 - y0, n };
    case 2:  return (ls_turn_rect_t){ 0, n - y1, n, y1 - y0 };
    case 3:  return (ls_turn_rect_t){ n - y1, 0, y1 - y0, n };
    default: return (ls_turn_rect_t){ 0, y0, n, y1 - y0 };
    }
}

/* The rows the pixel engine is asked for. It works in blocks of 16 or 32, and
   when the last one is a sliver that exactly fills the DMA's 1536-bit FIFO
   (32 x 3 pixels here) the job never ends: the IDF's guard for that hardware
   fault (DIG-734) tests "less than". Whole blocks leave no sliver. The rows
   added are ones the glass already shows. */
static inline void ls_turn_blocks(int n, int *y0, int *y1)
{
    const int more = -(*y1 - *y0) & 15;
    *y1 += more;
    if (*y1 > n) { *y0 -= *y1 - n; *y1 = n; }
    if (*y0 < 0) *y0 = 0;
}

/* The touch map that answers in the upright picture. */
static inline ls_panel_ws_touch_map_t ls_turn_touch(int quarter, ls_panel_ws_touch_map_t m)
{
    switch (quarter & 3) {
    case 1:  return (ls_panel_ws_touch_map_t){ !m.swap_xy, !m.mirror_y, m.mirror_x };
    case 2:  return (ls_panel_ws_touch_map_t){ m.swap_xy, !m.mirror_x, !m.mirror_y };
    case 3:  return (ls_panel_ws_touch_map_t){ !m.swap_xy, m.mirror_y, !m.mirror_x };
    default: return m;
    }
}
