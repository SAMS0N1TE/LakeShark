#pragma once
/* The square glass's typing keys, for the keyboard over a screen and the one
   docked under NOTES. Ten keys share 45 columns in the middle of the glass, so a key is four and a
   half: its line falls in the middle of a cell or on a cell's edge by turns,
   and every key is 45 px by 51 with its letter over the centre. No gap
   anywhere: a touch between two letters belongs to one of them. */
#include <string.h>
#include "ls_box.h"
#include "ls_tui_ui.h"

#define LS_SQ_KEY_H 3
#define LS_SQ_KEYS_W 45
static inline bool ls_sq_keys_fit(int w) { return w >= LS_SQ_KEYS_W && w < LS_SQ_KEYS_W + 5; }
static inline tui_rect ls_sq_keys_mid(tui_rect a)
{ return tui_rect_make(a.x + (a.w - LS_SQ_KEYS_W) / 2, a.y, LS_SQ_KEYS_W, a.h); }
/* A key from tenth u0 to tenth u1 of the row at y. Returns what it takes of
   the glass. */
static __attribute__((noinline)) tui_rect ls_sq_key(tui_surface *sf, tui_rect a, int y, int u0, int u1, const char *label, uint8_t hue, bool lit)
{
    const int x0 = a.x + (u0 * 9 + 1) / 2, x1 = a.x + (u1 * 9 + 1) / 2, n = (int)strlen(label);
    const tui_rect r = tui_rect_make(x0, y, x1 - x0, LS_SQ_KEY_H);
    const uint8_t on = TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT);
    if (lit) tui_fill(sf, r, ' ', on);
    else for (int x = x0; x < x1; x++) ls_box_put(sf, a, x, y, LS_EDGE_T, TUI_ATTR(hue, TUI_BLACK));
    if (u0 && !lit)                           /* the line on its left */
        for (int k = 1; k < LS_SQ_KEY_H; k++)
            ls_box_put(sf, a, a.x + u0 * 9 / 2, y + k, u0 & 1 ? LS_BOX_V : LS_EDGE_L, TUI_ATTR(LS_FAINT_FG, TUI_BLACK));
    tui_put_str(sf, a, a.x + ((u0 + u1) * 9 - 2 * n + 1) / 4, y + 1, label,
                lit ? on : TUI_ATTR((n == 1 ? TUI_WHITE : hue) | TUI_BRIGHT, TUI_BLACK));
    return r;
}
