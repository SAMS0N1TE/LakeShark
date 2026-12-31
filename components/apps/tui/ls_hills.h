/* Hills: a row of levels as dots standing on the floor of a rectangle, two
   columns and four rows a cell, each cell in the colour of its height. The
   spectrum of MIX-RF and RTL_TCP, and any graph of the last few minutes. */
#ifndef LS_HILLS_H
#define LS_HILLS_H

#include "ls_braille.h"
#include "ls_tui_ui.h"

static inline uint8_t ls_hills_heat(float v)
{
    const int c = v > 0.86f ? TUI_WHITE | TUI_BRIGHT : v > 0.7f ? TUI_RED | TUI_BRIGHT : v > 0.52f ? TUI_YELLOW | TUI_BRIGHT :
                  v > 0.36f ? TUI_GREEN | TUI_BRIGHT : v > 0.2f ? TUI_CYAN | TUI_BRIGHT : TUI_CYAN;
    return ls_ink_hue(TUI_ATTR(c, TUI_BLACK));
}
static inline float ls_hills_at(const float *v, int n, float at)
{
    const int i = (int)at;
    if (i >= n - 1) return v[n - 1];
    return v[i] + (v[i + 1] - v[i]) * (at - i);
}
/* The same for one of `dots` marks across the values: with fewer marks than
   values the loudest a mark stands for, so a narrow peak is never between two. */
static inline float ls_hills_mark(const float *v, int n, int mark, int dots)
{
    const float step = (float)(n - 1) / (dots - 1), at = mark * step;
    if (step <= 1) return ls_hills_at(v, n, at);
    int i = (int)(at - step / 2 + 0.999f), end = (int)(at + step / 2);
    if (i < 0) i = 0;
    if (end > n - 1) end = n - 1;
    float most = v[i];
    while (++i <= end) if (v[i] > most) most = v[i];
    return most;
}
/* `top` (or NULL) leaves a dot where the loudest was; `flat` is one colour
   for all of it, 0 for the colour of the height. */
static inline void ls_hills(tui_surface *sf, tui_rect r, const float *v, const float *top, int n, float lo, float hi, uint8_t flat)
{
    if (r.w < 2 || r.h < 1 || n < 2 || hi <= lo) return;
    ls_ink_keep(r);
    const int dots = r.h * 4;
    for (int x = 0; x < r.w; x++) {
        int up[2], hold[2];
        for (int k = 0; k < 2; k++) {
            const float f = (ls_hills_mark(v, n, x * 2 + k, r.w * 2) - lo) / (hi - lo);
            up[k] = f <= 0 ? 0 : f >= 1 ? dots : (int)(f * dots + 0.5f);
            const float g = top ? (ls_hills_mark(top, n, x * 2 + k, r.w * 2) - lo) / (hi - lo) : 0;
            hold[k] = g <= 0 ? 0 : g >= 1 ? dots : (int)(g * dots + 0.5f);
        }
        for (int y = 0; y < r.h; y++) {
            const int base = (r.h - 1 - y) * 4;
            uint8_t bits = 0, held = 0;
            for (int k = 0; k < 2; k++) {
                if (up[k] > base) bits |= ls_braille_column((unsigned)(up[k] - base > 4 ? 4 : up[k] - base), k);
                if (hold[k] > base && hold[k] <= base + 4 && hold[k] > up[k] + 1) held |= ls_braille_dot((unsigned)(hold[k] - base - 1), k);
            }
            if (!bits && !held) continue;
            ls_braille_put(sf, r, r.x + x, r.y + y, (int16_t)(0x2800 | bits | held),
                           !bits ? ls_ink_hue(TUI_ATTR(TUI_WHITE, TUI_BLACK)) : flat ? flat : ls_hills_heat((base + 2.0f) / dots));
        }
    }
}
#endif
