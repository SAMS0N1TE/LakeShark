/* A desk window's chrome for an app whose every action is already a key:
   see ls_deskframe.h. */
#include "ls_deskframe.h"

#if LS_TUI_HAS_COMPACT

#include <stdio.h>
#include <string.h>

#include "ls_tui_screen.h"
#include "ls_tui_touch.h"
#include "ls_input_ev.h"

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#define DF_PSRAM EXT_RAM_BSS_ATTR
#else
#define DF_PSRAM
#endif

#define DF_MENUS 8

typedef struct {
    const ls_df_app_t *app;
    tui_rect area, bar, tools;
    int16_t bar_x[DF_MENUS + 1];
    int nbar;
    int tool_x;             /* where the next toolbar key goes */
    int note_x;             /* the bar's notes end here (right to left) */
    ls_dui_hits_t hits;
    ls_dui_menu_t menu;
    bool drawn;
} df_t;

DF_PSRAM static df_t s_df;

tui_rect ls_df_begin(tui_surface *sf, tui_rect a, const ls_df_app_t *app, bool toolbar)
{
    if (s_df.app != app) s_df.menu.pop.open = false;
    s_df.app = app;
    s_df.area = a;
    s_df.hits.n = 0;
    s_df.drawn = a.w >= 20 && a.h >= 4;
    s_df.nbar = app->nmenus < DF_MENUS ? app->nmenus : DF_MENUS;
    s_df.bar = tui_rect_make(a.x, a.y, a.w, 1);
    s_df.tools = toolbar && a.h >= 6 ? tui_rect_make(a.x, a.y + 1, a.w, 1) : tui_rect_make(a.x, -1, 0, 0);
    s_df.tool_x = a.x + 1;
    if (!s_df.drawn) return a;
    ls_dui_bar_draw(sf, s_df.bar, app->menus, s_df.nbar,
                    s_df.menu.pop.open ? s_df.menu.pop.bar : -1, app->hue, s_df.bar_x);
    s_df.note_x = a.x + a.w - 1;
    const int top = s_df.tools.h ? 2 : 1;
    return tui_rect_make(a.x, a.y + top, a.w, a.h - top);
}

bool ls_df_on(const ls_df_app_t *app)
{
    return ls_tui_compact() && app && s_df.app == app && s_df.drawn;
}

int ls_df_bar_end(void)
{
    const ls_dui_shellbar_t *sb = ls_dui_shellbar();
    int end = s_df.bar_x[s_df.nbar];
    if (sb && sb->drawn && sb->x[0] >= 0 && sb->x[LS_DUI_SHELL_TITLES] > end) end = sb->x[LS_DUI_SHELL_TITLES];
    return end;
}

void ls_df_bar_note(tui_surface *sf, const char *text, uint8_t ink, bool vfd)
{
    if (!s_df.drawn || !text || !*text) return;
    const int w = (int)strlen(text) + (vfd ? 2 : 0);
    const int x = s_df.note_x - w;
    if (x <= ls_df_bar_end() + 1) return;
    if (vfd) ls_dui_vfd(sf, tui_rect_make(x, s_df.bar.y, w, 1), text, LS_DUI_VFD_CYAN | LS_DUI_VFD_SMALL);
    else tui_put_str(sf, s_df.bar, x, s_df.bar.y, text, ink);
    s_df.note_x = x - 2;
}

void ls_df_tool(tui_surface *sf, const char *label, int id, bool on, bool off, uint8_t hue)
{
    if (!s_df.drawn || !s_df.tools.h || !label) return;
    const int w = ls_dui_tool(sf, s_df.tools, s_df.tool_x, label, id, on, off, hue, &s_df.hits);
    if (w > 0) s_df.tool_x += w;
    else s_df.tool_x = s_df.tools.x + s_df.tools.w;      /* the rest go to the menus: keep the order */
}

void ls_df_gap(void) { s_df.tool_x += 2; }

tui_rect ls_df_tool_rest(void)
{
    if (!s_df.tools.h) return tui_rect_make(0, -1, 0, 0);
    const int end = s_df.tools.x + s_df.tools.w - 1;
    return tui_rect_make(s_df.tool_x, s_df.tools.y, end > s_df.tool_x ? end - s_df.tool_x : 0, 1);
}

void ls_df_end(tui_surface *sf)
{
    if (s_df.drawn) ls_dui_popup_draw(sf, s_df.area, &s_df.menu.pop);
}

static void open_bar(int which)
{
    if (!s_df.app || s_df.nbar <= 0) return;
    if (which < 0) which = s_df.nbar - 1;
    if (which >= s_df.nbar) which = 0;
    ls_dui_menu_begin(&s_df.menu);
    s_df.app->fill(which, &s_df.menu);
    ls_dui_menu_open(&s_df.menu, s_df.bar_x[which], s_df.bar.y + 1, which, s_df.app->hue);
}

void ls_df_menu_at(int which, int col, int row)
{
    if (!s_df.app) return;
    ls_dui_menu_begin(&s_df.menu);
    s_df.app->fill(which, &s_df.menu);
    if (s_df.menu.n) ls_dui_menu_open(&s_df.menu, col, row, -1, s_df.app->hue);
}

void ls_df_run(int id)
{
    const ls_df_app_t *app = s_df.app;
    if (!app || id < 0) return;
    if (id >= LS_DF_CMD) { if (app->cmd) app->cmd(id - LS_DF_CMD); }
    else if (id >= LS_DF_TK) { if (app->key) app->key((ls_tk_t)(id - LS_DF_TK), 0); }
    else if (app->key) app->key(LS_TK_CHAR, (char)id);
}

static void result(int r)
{
    if (r == LS_DUI_PREV) open_bar(s_df.menu.pop.bar - 1);
    else if (r == LS_DUI_NEXT) open_bar(s_df.menu.pop.bar + 1);
    else if (r >= 0) ls_df_run(r);
}

bool ls_df_key(ls_tk_t k, char ch)
{
    if (!s_df.app) return false;
    if (s_df.menu.pop.open) { result(ls_dui_popup_key(&s_df.menu.pop, k, ch)); return true; }
    if (k == LS_TK_CHAR && (ls_tui_input_mods() & LS_IMOD_ALT) && ch) {
        char low = ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : ch;
        for (int i = 0; i < s_df.nbar; i++) {
            char t = s_df.app->menus[i][0];
            if (t >= 'A' && t <= 'Z') t = (char)(t + 32);
            if (t == low) { open_bar(i); return true; }
        }
    }
    return false;
}

bool ls_df_touch(int col, int row)
{
    if (!s_df.app || !s_df.drawn) return false;
    if (s_df.menu.pop.open) {
        const int bar = s_df.menu.pop.bar;
        const int r = ls_dui_popup_tap(&s_df.menu.pop, col, row);
        if (r == LS_DUI_CLOSED && row == s_df.bar.y) {
            const int i = ls_dui_bar_hit(s_df.bar_x, s_df.nbar, col);
            if (i >= 0 && i != bar) open_bar(i);
        } else result(r);
        return true;
    }
    if (row == s_df.bar.y && tui_rect_contains(s_df.bar, col, row)) {
        const int i = ls_dui_bar_hit(s_df.bar_x, s_df.nbar, col);
        if (i >= 0) open_bar(i);
        return true;
    }
    if (s_df.tools.h && row == s_df.tools.y) {
        const int id = ls_dui_hits_at(&s_df.hits, col, row);
        if (id >= 0) ls_df_run(id);
        return true;
    }
    return false;
}

/* The kit's art block (ls_deskui.h): one place names art to the desk. */
void ls_df_art_begin(tui_surface *sf, tui_rect r, bool clear) { ls_dui_art_begin(sf, r, clear); }
void ls_df_art_end(void) { ls_dui_art_end(); }

void ls_df_kv(tui_surface *sf, tui_rect clip, int x, int y, int vx, const char *label, const char *value,
              uint8_t ink)
{
    if (y < clip.y || y >= clip.y + clip.h) return;
    if (label) tui_put_str(sf, clip, x, y, label, ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK)));
    if (value) tui_put_str(sf, tui_rect_intersect(clip, tui_rect_make(vx, y, clip.x + clip.w - vx, 1)), vx, y, value, ink);
}

#endif /* LS_TUI_HAS_COMPACT */
