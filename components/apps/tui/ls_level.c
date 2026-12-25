#include "ls_level.h"

#include <string.h>

#include "ls_i18n.h"
#include "ls_tui.h"
#include "ls_radio_panel.h"
#include "ls_tui_ui.h"

enum { KEY_W = 5 };
#ifndef ESP_PLATFORM
void (*ls_level_probe)(const char *, tui_rect, tui_rect, tui_rect, bool);
#endif

bool ls_tui_real_keys(void)
{
    return ls_tui_is_wide() && !ls_tui_compact() && ls_tui_keyboard_mode();
}

static int s_dpi = 331;         /* the T-Display's AMOLED until told otherwise (ls_tui.h) */
void ls_tui_set_dpi(int dpi) { if (dpi > 0) s_dpi = dpi; }
int ls_tui_rows_mm(int tenths)
{
    int ch = 0;
    ls_tui_geometry(NULL, NULL, NULL, &ch);
    const int per = 254 * (ch > 0 ? ch : 17);
    return (tenths * s_dpi + per - 1) / per;
}

int ls_level_gap(int h, int dead)
{
    const int apart = ls_tui_rows_mm(LS_LEVEL_APART) - dead, pitch = ls_tui_rows_mm(LS_LEVEL_PITCH) - h;
    const int gap = apart > pitch ? apart : pitch;
    return gap > 1 ? gap : 1;
}
int ls_level_stack(int rows, int n, int most, int *h, int *gap)
{
    for (int k = n; k > 0; k--)
        for (int c = most < 6 ? 6 : most; c >= 6; c--) {
            int g = ls_level_gap(c, 2);
            if (k * c + (k - 1) * g > rows) continue;
            if (k > 1 && (k * c + (k - 1) * (g + 1)) <= rows) g++;      /* a spare row goes between them */
            *h = c; *gap = g;
            return k;
        }
    *h = *gap = 0;
    return 0;
}

int ls_level_rows(void) { return ls_tui_compact() ? 1 : ls_tui_real_keys() ? 2 : 3; }

static void key(tui_surface *sf, tui_rect k, char sign, uint8_t hue, bool live)
{
    ls_fill_dither(sf, k, LS_DITHER_LIGHT, live ? hue : LS_FAINT_FG);
    if (k.h >= 3)
        for (int x = 0; x < k.w; x++) {
            tui_put_char(sf, k, k.x + x, k.y, '=', TUI_ATTR(live ? hue : LS_FAINT_FG, TUI_BLACK));
            tui_put_char(sf, k, k.x + x, k.y + k.h - 1, '=', TUI_ATTR(live ? hue : LS_FAINT_FG, TUI_BLACK));
        }
    tui_put_char(sf, k, k.x + k.w / 2, k.y + (k.h - 1) / 2, sign, live ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
}

void ls_level_draw(ls_level_t *l, tui_surface *sf, tui_rect a, const char *name,
                   const char *value, float frac, uint8_t hue, bool live)
{
    l->down = l->up = l->bar = tui_rect_make(0, -1, 0, 0);
    hue &= 7;
    if (a.h < 1 || a.w < 16) return;
    if (ls_tui_compact() || a.h < 2) {
        ls_slider1_draw(sf, tui_rect_make(a.x, a.y, a.w, 1), name, value, frac, hue, live, &l->down, &l->up, NULL, &l->bar);
        LS_LEVEL_NOTE(name, l->down, l->up, l->bar, false);
        return;
    }
    tui_rect r = a;
    if (!ls_tui_real_keys()) {
        const tui_rect down = tui_rect_make(a.x, a.y, KEY_W, a.h), up = tui_rect_make(a.x + a.w - KEY_W, a.y, KEY_W, a.h);
        key(sf, down, '-', hue, live);
        key(sf, up, '+', hue, live);
        if (live) { l->down = down; l->up = up; }
        r = tui_rect_make(a.x + KEY_W + 1, a.y, a.w - 2 * KEY_W - 2, a.h);
    }
    tui_put_str(sf, r, r.x, r.y, ls_tr(name), live ? TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
    tui_put_str(sf, r, r.x + r.w - (int)strlen(value), r.y, value, live ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
    r.y++; r.h--;
    const int segs = r.w / 2;
    const int lit = (int)((frac < 0 ? 0 : frac > 1 ? 1 : frac) * (float)segs + 0.5f);
    for (int i = 0; i < segs; i++)
        for (int y = 0; y < r.h; y++)
            tui_put_char(sf, r, r.x + 2 * i, r.y + y, LS_TUI_TRACE(8), TUI_ATTR(live && i < lit ? hue | TUI_BRIGHT : LS_FAINT_FG, TUI_BLACK));
    if (live) l->bar = r;
    LS_LEVEL_NOTE(name, l->down, l->up, l->bar, false);
}

static float at(tui_rect bar, int col)
{
    if (bar.w < 2) return 0;
    const float f = (float)(col - bar.x) / (float)(bar.w - 1);
    return f < 0 ? 0 : f > 1 ? 1 : f;
}
int ls_level_follow(ls_level_t *l, float *frac)
{
    const int ev = ls_slider_drag(&l->drag, l->bar.w ? &l->bar : &l->was, 1);
    if (ev != LS_SLIDER_IDLE) *frac = at(l->drag.rect, l->drag.col);
    return ev;
}
bool ls_level_touch(ls_level_t *l, int col, int row, int *step, float *frac)
{
    *step = 0; *frac = -1;
    if (ls_slider_drag_tap_is_lift(&l->drag)) return true;
    if (tui_rect_contains(l->down, col, row)) *step = -1;
    else if (tui_rect_contains(l->up, col, row)) *step = 1;
    else if (tui_rect_contains(l->bar, col, row)) *frac = at(l->bar, col);
    else return false;
    return true;
}
void ls_level_hide(ls_level_t *l)
{
    l->was = l->bar;
    l->down = l->up = l->bar = tui_rect_make(0, -1, 0, 0);
}
