#ifndef LS_NXDN_VIEW_H
#define LS_NXDN_VIEW_H

#include <stdbool.h>
#include <stddef.h>

#include "ls_tui_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

bool nxdn_view_draw(tui_surface *sf, tui_rect area, char *hint, size_t cap, bool voice, tui_rect *wf);

#ifdef __cplusplus
}
#endif

#endif
