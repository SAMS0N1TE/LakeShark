#ifndef FM_APRS_VIEW_H
#define FM_APRS_VIEW_H
#include "../../ls_tui_screen.h"
#include "../../ls_options.h"
extern const ls_opt_ctx_t fm_aprs_options;
const ls_opt_ctx_t *fm_aprs_settings(void);
void fm_aprs_draw(tui_surface *sf, tui_rect area);
bool fm_aprs_key(ls_tk_t key, char ch);
bool fm_aprs_touch(int col, int row);
tui_rect fm_aprs_free(void);   /* the square glass: rows with nothing in them */
bool fm_aprs_swipe(int dx);      /* the square glass, sideways: the next one */
#endif
