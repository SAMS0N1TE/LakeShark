/* FM's STATION page in WFM: the RDS station card and the stereo deck. */
#ifndef FM_RDS_VIEW_H
#define FM_RDS_VIEW_H

#include "../../ls_options.h"
#include "../../ls_tui.h"

#ifdef __cplusplus
extern "C" {
#endif

void fm_rds_draw(tui_surface *sf, tui_rect area);
/* The VFO glass's one-line station name and type, "" with no RDS. */
void fm_rds_glass_line(char *out, int n);
/* Stereo pilot locked, for the glass rail. */
/* The station's own name from RDS, trimmed; "" without one. */
void fm_rds_station(char *out, int n);
bool fm_rds_stereo(void);
bool fm_rds_synced(void);
const ls_opt_ctx_t *fm_wfm_settings(void);
/* The receiver page shows its own gain (scr_fm.c). */
bool fm_gain_on_page(void);

#ifdef __cplusplus
}
#endif

#endif
