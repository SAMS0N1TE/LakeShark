/* METERS' European view: the Wireless M-Bus meters heard (ls_wmbus.h), a row
   each, and the channel's level while there are none. scr_meters.c owns the
   screen, its frame and its keys; this fills the inside. */

#ifndef METERS_EU_H
#define METERS_EU_H

#include "../../ls_tui_ui.h"
#include "../../ls_wmbus.h"

/* Take what the receiver has now, once a frame. True when a meter was heard
   since the last call. */
bool meu_refresh(int64_t now_us);
const exp_wmbus_live_t *meu_live(void);

/* "LISTENING", "FINDING FRAME SIZE", "FRAME TOO LONG", "OPENING RADIO". */
const char *meu_state(void);
/* "3 METERS", or "METERS 9-16/34" of a list `rows` high that scrolls. */
void meu_title(char *out, size_t n, int rows);

void meu_draw(tui_surface *sf, tui_rect in, bool on, const char *why, int64_t now_us);
void meu_scroll(int by);             /* rows; pages with MEU_PAGE */
#define MEU_PAGE 1000
/* A tap that ends a drag of the list. */
bool meu_tap_is_drag(void);
void meu_forget(void);

#endif /* METERS_EU_H */
