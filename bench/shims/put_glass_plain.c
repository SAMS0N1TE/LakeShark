/* For bench targets without ls_tui.c: glass is a plain cell here. */
#include "ls_tui.h"
#include <stddef.h>

tui_surface *ls_tui_surface(void) { return NULL; }

void ls_tui_slide_rows(tui_rect pane, int shift, int finger, int travel, bool lit, int page, int pages)
{
    (void)pane; (void)shift; (void)finger; (void)travel; (void)lit; (void)page; (void)pages;
}
void ls_tui_tray_mark(void) {}

void ls_tui_put_glass(tui_surface *sf, tui_rect clip, int x, int y, int16_t ch, uint8_t attr)
{
    if (x < clip.x || y < clip.y || x >= clip.x + clip.w || y >= clip.y + clip.h) return;
    if (!tui_rect_contains(tui_surface_rect(sf), x, y)) return;
    sf->back[y * sf->w + x] = (tui_cell){ ch, attr };
}
