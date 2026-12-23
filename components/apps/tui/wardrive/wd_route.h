/* A drive's route on black glass: the road as driven, and along it what was
   heard, a bead where it was strongest. For a desk window, where the route,
   the list and the picked find stand side by side; the handheld has MAP and
   the 3D page. UI task only. */
#ifndef WD_ROUTE_H
#define WD_ROUTE_H

#include <stdbool.h>
#include <stdint.h>

#include "../tuilib/tui_core.h"
#include "../ls_tui_ui.h"

#if LS_TUI_HAS_COMPACT
/* The running (or last) drive. `order` is the list beside it, n long: only
   its finds are drawn. `sel` is the picked device, -1 none, and
   sel_name what to write beside it. */
void wd_route_live(tui_surface *sf, tui_rect r, const uint16_t *order, int n, int sel, const char *sel_name, bool imperial, uint8_t (*hue)(int kind, int sec));
/* The strongest find drawn near this cell, as an index into `order`; -1 none. */
int  wd_route_hit(const uint16_t *order, int n, int col, int row);
/* A saved drive's route, read from its GPX a slice a call. */
void wd_route_saved(tui_surface *sf, tui_rect r, const char *stem, bool imperial);
/* Close the file a half-read route holds. */
void wd_route_leave(void);
#endif

#endif
