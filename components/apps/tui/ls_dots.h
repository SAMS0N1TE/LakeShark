/* A small canvas of braille dots, two by four to a cell: plots, places and
   shapes too fine for characters. Header only, so a module needs no new
   firmware export; the cells are the caller's (EXT_RAM_BSS_ATTR). A cell has
   one colour, the last one put in it. */
#ifndef LS_DOTS_H
#define LS_DOTS_H
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "ls_braille.h"

typedef struct { uint8_t bits, at; } ls_dot_cell_t;
typedef struct { ls_dot_cell_t *c; int w, h; } ls_dots_t;      /* w, h in cells */

/* `cap` cells at `buf`, cleared, as w x h; smaller when they do not hold it. */
static inline ls_dots_t ls_dots_on(ls_dot_cell_t *buf, int cap, int w, int h)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > cap) w = cap;
    if (w * h > cap) h = cap / w;
    memset(buf, 0, (size_t)(w * h) * sizeof(*buf));
    return (ls_dots_t){ buf, w, h };
}
static inline void ls_dots_put(ls_dots_t *d, int x, int y, uint8_t at)
{
    static const uint8_t BIT[4][2] = { { 1, 8 }, { 2, 16 }, { 4, 32 }, { 64, 128 } };
    if (x < 0 || y < 0 || x >= d->w * 2 || y >= d->h * 4) return;
    ls_dot_cell_t *c = &d->c[y / 4 * d->w + x / 2];
    c->bits |= BIT[y & 3][x & 1];
    c->at = at;
}
/* Every `step`th dot of the line: 1 is solid. */
static inline void ls_dots_line(ls_dots_t *d, int x0, int y0, int x1, int y1, int step, uint8_t at)
{
    const int dx = abs(x1 - x0), dy = abs(y1 - y0), n = dx > dy ? dx : dy;
    if (n > 4096) return;
    for (int i = 0; i <= n; i++)
        if (i % step == 0) ls_dots_put(d, n ? x0 + (x1 - x0) * i / n : x0, n ? y0 + (y1 - y0) * i / n : y0, at);
}
static inline void ls_dots_ring(ls_dots_t *d, int cx, int cy, int r, int step, uint8_t at)
{
    int x = r, y = 0, e = 1 - r, k = 0;
    while (r > 0 && x >= y) {
        if (k++ % step == 0) {
            ls_dots_put(d, cx + x, cy + y, at); ls_dots_put(d, cx - x, cy + y, at);
            ls_dots_put(d, cx + x, cy - y, at); ls_dots_put(d, cx - x, cy - y, at);
            ls_dots_put(d, cx + y, cy + x, at); ls_dots_put(d, cx - y, cy + x, at);
            ls_dots_put(d, cx + y, cy - x, at); ls_dots_put(d, cx - y, cy - x, at);
        }
        y++;
        if (e < 0) e += 2 * y + 1;
        else { x--; e += 2 * (y - x) + 1; }
    }
}
static inline void ls_dots_draw(tui_surface *sf, tui_rect clip, int x, int y, const ls_dots_t *d)
{
    for (int i = 0; i < d->w * d->h; i++)
        if (d->c[i].bits) ls_braille_glyph_put(sf, clip, x + i % d->w, y + i / d->w, (int16_t)(0x2800 | d->c[i].bits), d->c[i].at);
}
#endif
