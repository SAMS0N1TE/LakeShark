/* HOME's pages for a finger, and the action the user gave the right edge.
   Boards with slide controls (ls_slide_ui.c). UI task only. */
#ifndef SCR_HOME_H
#define SCR_HOME_H
#include "../../ls_app.h"
#include "../../ls_slide.h"

#if LS_HAS_SLIDES
#define LS_SIDE_LAST    "@last"
#define LS_SIDE_HOME    "@home"
#define LS_SIDE_PAGE    "@page"
#define LS_SIDE_OPTIONS "@options"
#define LS_SIDE_MUTE    "@mute"
#define LS_SIDE_DARK    "@screen off"
#define LS_SIDE_LOCK    "@lock"

/* One of the above, or an app's id. */
const char *ls_home_side(void);
/* The list to choose it from, over whatever is open. */
void ls_home_side_choose(void);
/* The app opened from HOME most lately, `but` this one. */
const ls_app_t *ls_home_recent(const ls_app_t *but);

/* A finger may turn pages: not while rearranging. */
bool ls_home_turns(void);
bool ls_home_deep(void);
/* To the page on the right (1) or left (-1). False: there is none. */
bool ls_home_turn(int dir);
/* Draw that page's whole screen into `sf` and stay on this one. The key hits
   are that page's until HOME is drawn again. */
bool ls_home_peek(int dir, tui_surface *sf, bool *titled);
/* The cells that differ from page to page: the last page drawn, and the last
   one peeked at. The rest of HOME stands still. */
tui_rect ls_home_window(void);
tui_rect ls_home_peeked(void);
/* Changes when what the pages hold does. */
uint32_t ls_home_look(void);
#endif
#endif
