/* lap_menu_bar: an app's menus as a table of rows, handed over at each draw.

   Nothing of the table is kept: the bar needs the titles, and a menu that is
   down is built again from the rows of the frame being drawn, so a tick or a
   greyed row changes while it is open. A choice waits for the next call. */
#include <stdlib.h>
#include <string.h>

#include "ls_lap_api.h"
#include "ls_lap_menu.h"
#include "ls_tui_touch.h"
#include "../../../app-sdk/include/lakeshark_app.h"

#if LS_TUI_HAS_COMPACT && !defined(LS_LAP_NO_DESK)
#include "ls_deskui.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define NEW(n) heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define NEW(n) calloc(1, n)
#endif

typedef struct {
    ls_dui_menu_t menu;
    char title[LAP_MENU_TITLES][16];
    const char *titles[LAP_MENU_TITLES];
    int16_t x[LAP_MENU_TITLES + 1];
    tui_rect bar;
    int n, want, pick;          /* want: the title to open at the next draw, -1 none */
    uint32_t frame;             /* the last one the app asked for its bar in */
} menu_t;
static menu_t *s_m;             /* one app at a time has the live window */

static void text(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    for (; src && i + 1 < cap && ls_lap_api_readable(src + i, 1) && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

/* The rows of menu `which`: those after its title, up to the next one. */
static void build(const lap_menu_t *rows, int n, int which)
{
    ls_dui_menu_begin(&s_m->menu);
    int at = -1;
    for (int i = 0; i < n; i++) {
        const lap_menu_t r = rows[i];
        if (r.flags & LAP_MENU_TITLE) { at++; continue; }
        if (at != which) continue;
        if (r.flags & LAP_MENU_RULE) { ls_dui_menu_rule(&s_m->menu); continue; }
        char label[44], keys[12];
        text(label, sizeof(label), r.label);
        text(keys, sizeof(keys), r.keys);
        ls_dui_menu_item(&s_m->menu, label, keys[0] ? keys : NULL, r.id,
                         (r.flags & LAP_MENU_OFF || r.id < 1 || r.id > 32000 ? LS_DUI_OFF : 0) | (r.flags & LAP_MENU_CHECK ? LS_DUI_CHECK : 0));
    }
}

static void result(int r)
{
    if (r == LS_DUI_PREV) s_m->want = (s_m->menu.pop.bar + s_m->n - 1) % s_m->n;
    else if (r == LS_DUI_NEXT) s_m->want = (s_m->menu.pop.bar + 1) % s_m->n;
    else if (r > 0) s_m->pick = r;
}

int lap_menu_bar(const lap_menu_t *rows, int n)
{
    tui_surface *sf;
    tui_rect area, bar;
    if (!ls_lap_api_canvas(&sf, &area) || n < 1 || n > LAP_MENU_ROWS ||
        !ls_lap_api_readable(rows, sizeof(*rows) * (size_t)n) || !(rows[0].flags & LAP_MENU_TITLE)) return LAP_SYS_EINVAL;
    if (!ls_lap_api_desk_menu_row(&bar)) return LAP_SYS_EUNSUPPORTED;
    if (!s_m && !(s_m = NEW(sizeof(*s_m)))) return LAP_SYS_ELIMIT;
    if (!s_m->n) s_m->want = -1;
    s_m->frame = ls_lap_api_frame();
    s_m->bar = bar;
    s_m->n = 0;
    for (int i = 0; i < n && s_m->n < LAP_MENU_TITLES; i++) {
        if (!(rows[i].flags & LAP_MENU_TITLE)) continue;
        text(s_m->title[s_m->n], sizeof(s_m->title[0]), rows[i].label);
        s_m->titles[s_m->n] = s_m->title[s_m->n];
        s_m->n++;
    }
    ls_dui_popup_t *p = &s_m->menu.pop;
    const uint8_t hue = TUI_CYAN;
    const int down = s_m->want >= 0 ? s_m->want : p->open ? p->bar : -1;
    const bool ink = ls_ink_on;
    ls_ink_on = true;                               /* the bar is the window's: the scheme's colours */
    ls_dui_bar_draw(sf, bar, s_m->titles, s_m->n, down, hue, s_m->x);
    ls_ink_on = ink;
    if (down >= s_m->n) p->open = false;
    else if (down >= 0) {
        build(rows, n, down);
        if (s_m->want >= 0) ls_dui_menu_open(&s_m->menu, s_m->x[down], bar.y + 1, down, hue);
        else if ((p->n = s_m->menu.n) <= p->sel) p->sel = p->n - 1;
    }
    s_m->want = -1;
    const int pick = s_m->pick;
    s_m->pick = 0;
    return pick;
}

bool ls_lap_menu_down(void) { return s_m && s_m->n && s_m->menu.pop.open; }

int lap_menu_is_open(void)
{
    return ls_lap_api_inside() && s_m && (s_m->menu.pop.open || s_m->want >= 0);
}

void ls_lap_menu_frame_end(tui_surface *sf)
{
    if (!s_m || !s_m->n) return;
    if (s_m->frame != ls_lap_api_frame()) { s_m->n = 0; s_m->menu.pop.open = false; return; }
    if (!s_m->menu.pop.open || !sf) return;
    const tui_rect a = ls_lap_api_area();
    const bool ink = ls_ink_on;
    ls_ink_on = true;
    ls_dui_popup_draw(sf, tui_rect_make(s_m->bar.x, s_m->bar.y + 1, s_m->bar.w, a.y + a.h - s_m->bar.y - 1), &s_m->menu.pop);
    ls_ink_on = ink;
}

bool ls_lap_menu_key(ls_tk_t k, char ch)
{
    if (!s_m || !s_m->n) return false;
    if (s_m->menu.pop.open) { result(ls_dui_popup_key(&s_m->menu.pop, k, ch)); return true; }
    if (k != LS_TK_CHAR || !ch || !(ls_tui_input_mods() & LS_IMOD_ALT)) return false;
    for (int i = 0; i < s_m->n; i++)
        if ((s_m->title[i][0] | 32) == (ch | 32)) { s_m->want = i; return true; }
    return false;
}

bool ls_lap_menu_tap(int col, int row)
{
    if (!s_m || !s_m->n) return false;
    const int title = row == s_m->bar.y ? ls_dui_bar_hit(s_m->x, s_m->n, col) : -1;
    if (!s_m->menu.pop.open) {
        if (title >= 0) s_m->want = title;
        return title >= 0;
    }
    const int bar = s_m->menu.pop.bar, r = ls_dui_popup_tap(&s_m->menu.pop, col, row);
    if (r != LS_DUI_CLOSED) result(r);
    else if (title >= 0 && title != bar) s_m->want = title;
    return true;
}

void ls_lap_menu_forget(void)
{
    free(s_m);
    s_m = NULL;
}

#else

#if LS_TUI_HAS_COMPACT      /* a test without the desk's widgets */
void ls_lap_menu_frame_end(tui_surface *sf) { (void)sf; }
bool ls_lap_menu_key(ls_tk_t k, char ch) { (void)k; (void)ch; return false; }
bool ls_lap_menu_tap(int col, int row) { (void)col; (void)row; return false; }
bool ls_lap_menu_down(void) { return false; }
void ls_lap_menu_forget(void) {}
#endif
int lap_menu_bar(const lap_menu_t *rows, int n)
{
    (void)rows; (void)n;
    return LAP_SYS_EUNSUPPORTED;
}
int lap_menu_is_open(void) { return 0; }

#endif
