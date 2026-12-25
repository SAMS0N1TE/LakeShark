/* The aircraft and ground stations on a VDL2 channel (rx/vdl2_air.h), a lane
   each on the last ten minutes. In the "talk" module. */
#ifndef LS_VDL2_VIEW_H
#define LS_VDL2_VIEW_H
#include "ls_tui_ui.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Rows used, 0 with nothing heard or no room. */
int ls_vdl2_draw(tui_surface *sf, tui_rect r);
#ifdef __cplusplus
}
#endif
#endif
