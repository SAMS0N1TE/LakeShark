/* The page log (ls_pager_log.h) as a page: arrivals on a clock, the addresses
   paged most as lanes on the same clock, and the pages with their whole text,
   by time. In the "talk" module. */
#ifndef LS_PAGER_VIEW_H
#define LS_PAGER_VIEW_H

#include "ls_tui_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* False: the module is not on the board, or there is no room. */
bool ls_pager_draw(tui_surface *sf, tui_rect r);
bool ls_pager_key(ls_tk_t k, char ch);
bool ls_pager_touch(int col, int row);
void ls_pager_find(const char *word);

#ifdef __cplusplus
}
#endif
#endif
