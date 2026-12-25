/* An app's menu bar in its desk window (API 2.19): lap_menu_bar draws it on
   the window's bar row, before the desk's own titles, so the window has one
   bar. A build without the desk answers LAP_SYS_EUNSUPPORTED. */
#ifndef LS_LAP_MENU_H
#define LS_LAP_MENU_H
#include <stdbool.h>
#include "ls_tui_ui.h"        /* LS_TUI_HAS_COMPACT */

#if LS_TUI_HAS_COMPACT
/* The app's draw is over: the menu that is down goes over everything, or is
   put away when the app did not ask for its bar this frame. */
void ls_lap_menu_frame_end(tui_surface *sf);
/* Keys and clicks (absolute cells) before the app gets them. */
bool ls_lap_menu_key(ls_tk_t k, char ch);
bool ls_lap_menu_tap(int col, int row);
bool ls_lap_menu_down(void);
void ls_lap_menu_forget(void);
#else
static inline void ls_lap_menu_frame_end(tui_surface *sf) { (void)sf; }
static inline bool ls_lap_menu_key(ls_tk_t k, char ch) { (void)k; (void)ch; return false; }
static inline bool ls_lap_menu_tap(int col, int row) { (void)col; (void)row; return false; }
static inline bool ls_lap_menu_down(void) { return false; }
static inline void ls_lap_menu_forget(void) {}
#endif
#endif
