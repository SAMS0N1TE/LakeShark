/* Where a find stands: how loud it was along the road, drawn from above with the place that fits best (app-sdk/lib,
   lap_spot) and how far off that may be. LIST and HUNT's detail draw it. UI task only. */
#ifndef WD_PLACE_H
#define WD_PLACE_H
#include "wd_core.h"
#include "../ls_tui_ui.h"
/* r: at least 24 x 7. Takes the lock itself. */
void wd_place_draw(tui_surface *sf, tui_rect r, uint8_t kind, const uint8_t addr[6], uint32_t now);
#endif
