#ifndef LS_SKYVIEW_H
#define LS_SKYVIEW_H
#include "ls_tui_ui.h"
#include "ls_gps.h"
#ifdef __cplusplus
extern "C" {
#endif
/* ASCII sky instrument shared by GPS and FALLS. Selected is an input only. */
void ls_skyview_draw(tui_surface *sf, tui_rect area, const ls_gps_state_t *gps, int selected);
/* Hit result: satellite index, -2 previous, -3 next, -1 no hit. */
int ls_skyview_touch(int col, int row);
/* The same dial as a spirit level: the bubble stands on the high side. The
   rim is 15 degrees off level, or 45, or 90, whichever holds the reading. */
void ls_level_dial_draw(tui_surface *sf, tui_rect area, float pitch, float roll, uint8_t hue);
#ifdef __cplusplus
}
#endif
#endif
