#ifndef FM_SAME_VIEW_H
#define FM_SAME_VIEW_H
#include "../../ls_tui_screen.h"
#include "../../ls_options.h"
const ls_opt_ctx_t *fm_same_settings(void);
void fm_same_enter(void);
void fm_same_draw(tui_surface *sf, tui_rect area);
bool fm_same_key(ls_tk_t key, char ch);
bool fm_same_touch(int col, int row);
tui_rect fm_same_free(void);   /* the square glass: rows with nothing in them */
bool fm_same_swipe(int dx);      /* the square glass, sideways: the next alert, else the next transmitter */
#endif
