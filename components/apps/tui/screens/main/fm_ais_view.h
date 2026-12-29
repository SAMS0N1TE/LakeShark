#ifndef FM_AIS_VIEW_H
#define FM_AIS_VIEW_H
#include "../../ls_tui_screen.h"
#include "../../ls_options.h"
extern const ls_opt_ctx_t fm_ais_options;
const ls_opt_ctx_t *fm_ais_settings(void);
void fm_ais_draw(tui_surface *sf, tui_rect area);
bool fm_ais_key(ls_tk_t key, char ch);
bool fm_ais_touch(int col, int row);
tui_rect fm_ais_free(void);   /* the square glass: rows with nothing in them */
bool fm_ais_swipe(int dx);       /* the square glass, sideways: the next one */
#endif
