/* A desk window's chrome for an app whose every action is already a key.

   The handheld screens of the radio apps run on letters: M monitor, S scan,
   O options. In a desk window they want a menu bar, one toolbar of real keys
   and a context menu instead of a key strip and hint rows. This gives them
   that without a second copy of their logic: each menu row and toolbar key
   stands for a key the app already answers (or a command of its own), and a
   choice is handed to the app's own key handler.

   One app draws at a time on the desk, so the frame keeps one popup and one
   set of toolbar hits; a frame begun by another app closes the popup.
   Only a build with the desk has it (LS_TUI_HAS_COMPACT); the state is in
   PSRAM on the board. */
#ifndef LS_DESKFRAME_H
#define LS_DESKFRAME_H

#include "ls_deskui.h"

#if LS_TUI_HAS_COMPACT

#ifdef __cplusplus
extern "C" {
#endif

/* What a menu row or a toolbar key stands for:
   a character (< 0x100) is handed to the app as LS_TK_CHAR,
   LS_DF_KEY(k) is the key k (LS_TK_ENTER, LS_TK_LEFT...),
   LS_DF_CMD + n is the app's own command n (its `cmd`). */
#define LS_DF_TK 0x100
#define LS_DF_KEY(k) (LS_DF_TK + (int)(k))
#define LS_DF_CMD 0x200

typedef struct {
    const char *const *menus;           /* the app's own menu titles; the desk's follow them */
    int nmenus;
    /* Fill menu `which` (0..nmenus-1, or a context menu number the app
       passed to ls_df_menu_at) with ls_dui_menu_item rows. */
    void (*fill)(int which, ls_dui_menu_t *m);
    bool (*key)(ls_tk_t k, char ch);    /* the app's own key handler */
    void (*cmd)(int n);                 /* LS_DF_CMD + n; may be NULL */
    uint8_t hue;
} ls_df_app_t;

/* The menu bar on a's first row and, with `toolbar`, the toolbar row under
   it. Answers what is left of a for the body. Call first in the frame. */
tui_rect ls_df_begin(tui_surface *sf, tui_rect a, const ls_df_app_t *app, bool toolbar);
/* The bar's end (the first free cell after the titles) and its row. */
int ls_df_bar_end(void);
/* Words or a small VFD at the right end of the menu bar: right-aligned,
   left out when they would touch the titles. `vfd` draws the text on glass. */
void ls_df_bar_note(tui_surface *sf, const char *text, uint8_t ink, bool vfd);
/* One key on the toolbar, after the last one. A gap of a cell between keys;
   ls_df_gap() leaves a wider one between groups. Off keys are greyed and
   take no clicks. Keys that do not fit are left out (they are in a menu). */
void ls_df_tool(tui_surface *sf, const char *label, int id, bool on, bool off, uint8_t hue);
void ls_df_gap(void);
/* The toolbar's free cells after the last key (for a field or a readout). */
tui_rect ls_df_tool_rest(void);
/* The popup, over everything: call last in the frame. */
void ls_df_end(tui_surface *sf);

/* This app drew the frame last (and the desk is on): its keys and clicks go
   through ls_df_key / ls_df_touch. Ask this in key and touch handlers, where
   ls_dui_desk() (a draw-time answer) is false. */
bool ls_df_on(const ls_df_app_t *app);
/* Open menu `which` at col,row (a context menu: no bar title). */
void ls_df_menu_at(int which, int col, int row);
/* An open popup takes every key; Alt + a title's first letter and F10 open
   the bar. True when the key was the frame's. */
bool ls_df_key(ls_tk_t k, char ch);
/* The bar, the popup and the toolbar. False when the click is the body's. */
bool ls_df_touch(int col, int row);
/* Hand an id to the app as a choice would. */
void ls_df_run(int id);

/* Art made for the handheld's black screen (dials, scopes, block letters,
   pixel pictures, ASCII scenes) on its own black glass: `r` is cleared to
   black (when `clear`) and kept black by the desk, and until ls_df_art_end
   the scheme's ink mapping is off, so the art draws in its own colours and
   looks the same in every scheme. Labels that belong to the art go inside.
   Nests; a no-op off the desk. */
void ls_df_art_begin(tui_surface *sf, tui_rect r, bool clear);
void ls_df_art_end(void);

/* A label and its value on one row of a form: the label in the face's
   words, the value from column `vx` (a cell past the longest label). */
void ls_df_kv(tui_surface *sf, tui_rect clip, int x, int y, int vx, const char *label, const char *value,
              uint8_t ink);

#ifdef __cplusplus
}
#endif

#endif /* LS_TUI_HAS_COMPACT */

/* `call` draws art made for the black screen into `r`: in a desk window on
   its own black glass (ls_df_art_begin / _end), elsewhere as it always was. */
#if LS_TUI_HAS_COMPACT
#define LS_DF_ART(sf, r, call) do { const bool art_ = ls_dui_desk(); \
    if (art_) { ls_df_art_begin((sf), (r), true); } \
    { call; } \
    if (art_) { ls_df_art_end(); } } while (0)
/* The same as a pair, around a stretch of drawing; always balanced. */
#define LS_DF_ART_BEGIN(sf, r) ls_df_art_begin((sf), (r), true)
#define LS_DF_ART_END() ls_df_art_end()
#else
#define LS_DF_ART(sf, r, call) do { call; } while (0)
#define LS_DF_ART_BEGIN(sf, r) ((void)0)
#define LS_DF_ART_END() ((void)0)
#endif
#endif /* LS_DESKFRAME_H */
