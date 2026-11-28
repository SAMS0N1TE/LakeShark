/* An app's menu bar and toolbar in a desk window, from its keys.

       File  View  Party   Desk  Window  Help                 3 with you
       [Start] [Roster] [Radar] [Pings] [Files] [Mark] [>>]
       ...the app's body...

   For a screen that already does everything by its keys: each menu row and
   each toolbar key stands for a key, and choosing it hands that key to the
   screen's own key handler, so nothing is done twice and nothing is lost.
   The desk's own menus (Desk, Window, Help) hang from the same bar
   (ls_dui_bar_draw), so the window has ONE menu bar. Keys that do not fit
   the toolbar go behind a [>>] key that drops the rest as a menu.

   Header only: every screen that includes it keeps its own bar and menu
   (in PSRAM), so two apps never share an open menu. Desk builds only. */
#ifndef LS_DESK_APPBAR_H
#define LS_DESK_APPBAR_H

#include "ls_deskui.h"
#include "ls_tui_ui.h"

#if LS_TUI_HAS_COMPACT

#include "ls_input_ev.h"
#include "ls_tui_touch.h"
#include "esp_attr.h"
#include <stdio.h>
#include <string.h>

/* A menu row's id: a letter key, a named key (LS_TK_ENTER...), or one of the
   app's own commands (handed to ls_dab_t.cmd). */
#define LS_DAB_CH(c)  ((int)(unsigned char)(c))
#define LS_DAB_TK(k)  (0x10000 | (int)(k))
#define LS_DAB_CMD(n) (0x20000 | (int)(n))
#define LS_DAB_MORE   0x3ffff                 /* the toolbar's [>>] */

typedef struct {
    const char *const *menus;                 /* the app's titles, left of Desk Window Help */
    int n_menus;
    void (*fill)(int menu, ls_dui_menu_t *m); /* the rows of menu `menu`, made when it drops */
    bool (*key)(ls_tk_t k, char ch);          /* the screen's key handler */
    void (*cmd)(int id);                      /* LS_DAB_CMD rows, or NULL */
    uint8_t hue;
} ls_dab_t;

static EXT_RAM_BSS_ATTR struct {
    const ls_dab_t *d;                        /* who drew the bar last */
    ls_dui_menu_t menu;
    ls_dui_hits_t hits;
    tui_rect bar, tools;
    int16_t x[8];
    const ls_btn_t *more;                     /* the keys behind [>>], as last drawn */
    int n_more;
    ls_btn_t more_copy[16];
    int more_id[16];
} s_dab;

/* A handheld key's label as a desk button says it: "RADIO" reads "Radio";
   short words ("MAP", "GPS", "3D") and anything not all capitals stay. */
static inline void ls_dab_case(char *t)
{
    for (char *w = t; *w;) {
        char *e = w;
        bool caps = true;
        while (*e && *e != ' ') { if (*e >= 'a' && *e <= 'z') caps = false; e++; }
        int letters = 0;
        for (char *c = w; c < e; c++) letters += *c >= 'A' && *c <= 'Z';
        if (caps && letters >= 4)
            for (char *c = w + 1; c < e; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
        w = *e ? e + 1 : e;
    }
}

static inline void ls_dab_run(const ls_dab_t *d, int id)
{
    s_dab.menu.pop.open = false;
    if (id < 0) return;
    if (id == LS_DAB_MORE) return;
    if ((id & 0x30000) == 0x20000) { if (d->cmd) d->cmd(id & 0xffff); return; }
    if ((id & 0x30000) == 0x10000) { d->key((ls_tk_t)(id & 0xffff), 0); return; }
    d->key(LS_TK_CHAR, (char)id);
}

static inline void ls_dab_open(const ls_dab_t *d, int which)
{
    if (which < 0) which = d->n_menus - 1;
    if (which >= d->n_menus) which = 0;
    ls_dui_menu_begin(&s_dab.menu);
    d->fill(which, &s_dab.menu);
    ls_dui_menu_open(&s_dab.menu, s_dab.x[which], s_dab.bar.y + 1, which, d->hue);
}

/* The toolbar's overflow, dropped under the [>>] key. */
static inline void ls_dab_open_more(const ls_dab_t *d, int x)
{
    ls_dui_menu_begin(&s_dab.menu);
    for (int i = 0; i < s_dab.n_more; i++) {
        const ls_btn_t *b = &s_dab.more_copy[i];
        char t[44], k[4] = {0};
        snprintf(t, sizeof(t), "%s", b->label ? b->label : "");
        ls_dab_case(t);
        if (b->value) snprintf(t + strlen(t), sizeof(t) - strlen(t), "  %s", b->value);
        if (b->key > ' ') { k[0] = (char)(b->key >= 'a' && b->key <= 'z' ? b->key - 32 : b->key); }
        const int id = s_dab.more_id[i];
        ls_dui_menu_item(&s_dab.menu, t, k[0] ? k : NULL, id, (b->dim || id < 0 ? LS_DUI_OFF : 0) | (b->on ? LS_DUI_CHECK : 0));
    }
    ls_dui_menu_open(&s_dab.menu, x, s_dab.tools.y + 1, -1, d->hue);
}

/* Draw the bar on a's top row and the keys on the next (none when n is 0);
   `right` is a short note at the bar's right end. Answers the body. */
static inline tui_rect ls_dab_frame_ids(tui_surface *sf, tui_rect a, const ls_dab_t *d, const ls_btn_t *keys,
                                        const int *ids, int n, const char *right)
{
    s_dab.d = d;
    s_dab.hits.n = 0;
    s_dab.n_more = 0;
    s_dab.bar = tui_rect_make(a.x, a.y, a.w, 1);
    ls_dui_bar_draw(sf, s_dab.bar, d->menus, d->n_menus, s_dab.menu.pop.open ? s_dab.menu.pop.bar : -1, d->hue, s_dab.x);
    if (right && right[0]) {
        const int x = a.x + a.w - (int)strlen(right) - 1;
        if (x > s_dab.x[d->n_menus] + 2 + 21)
            tui_put_str(sf, s_dab.bar, x, a.y, right, ls_ink(LS_INK_MENU, TUI_ATTR(TUI_WHITE, TUI_BLACK)));
    }
    a.y++; a.h--;
    if (n <= 0) { s_dab.tools = tui_rect_make(a.x, a.y, 0, 0); return a; }
    s_dab.tools = tui_rect_make(a.x, a.y, a.w, 1);
    tui_fill(sf, s_dab.tools, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    int x = a.x + 1;
    for (int i = 0; i < n; i++) {
        char t[40];
        snprintf(t, sizeof(t), "%s", keys[i].label ? keys[i].label : "");
        ls_dab_case(t);
        /* "OPTIONS FOX HUNT": the window's title already says whose */
        if (keys[i].value && strcmp(t, "Options")) snprintf(t + strlen(t), sizeof(t) - strlen(t), " %s", keys[i].value);
        /* the rest goes behind [>>] when this one and the [>>] would not both fit */
        const int need = (int)strlen(t) + 3 + (i < n - 1 ? 5 : 0);
        if (x + need > a.x + a.w) {
            for (int j = i; j < n && s_dab.n_more < 16; j++) {
                s_dab.more_id[s_dab.n_more] = ids ? ids[j] : keys[j].key ? LS_DAB_CH(keys[j].key) : -1;
                s_dab.more_copy[s_dab.n_more++] = keys[j];
            }
            x += ls_dui_tool(sf, s_dab.tools, x, ">>", LS_DAB_MORE, s_dab.menu.pop.open && s_dab.menu.pop.bar < 0, false,
                             d->hue, &s_dab.hits);
            break;
        }
        const uint8_t hue = keys[i].dim ? TUI_WHITE : d->hue;
        const int id = ids ? ids[i] : keys[i].key ? LS_DAB_CH(keys[i].key) : -1;
        x += ls_dui_tool(sf, s_dab.tools, x, t, id, keys[i].on, keys[i].dim || id < 0, hue, &s_dab.hits);
    }
    a.y++; a.h--;
    return a;
}

static inline tui_rect ls_dab_frame(tui_surface *sf, tui_rect a, const ls_dab_t *d, const ls_btn_t *keys, int n,
                                    const char *right)
{
    return ls_dab_frame_ids(sf, a, d, keys, NULL, n, right);
}

/* After the body: the menu that is down, over everything. */
static inline void ls_dab_end(tui_surface *sf, tui_rect a, const ls_dab_t *d)
{
    if (s_dab.d == d) ls_dui_popup_draw(sf, a, &s_dab.menu.pop);
}

static inline void ls_dab_result(const ls_dab_t *d, int r)
{
    if (r == LS_DUI_PREV && s_dab.menu.pop.bar >= 0) ls_dab_open(d, s_dab.menu.pop.bar - 1);
    else if (r == LS_DUI_NEXT && s_dab.menu.pop.bar >= 0) ls_dab_open(d, s_dab.menu.pop.bar + 1);
    else if (r >= 0) ls_dab_run(d, r);
}

/* A click: true when it was the bar's, the toolbar's or the open menu's. */
static inline bool ls_dab_touch(const ls_dab_t *d, int col, int row)
{
    if (s_dab.d != d) return false;
    if (s_dab.menu.pop.open) {
        const int bar = s_dab.menu.pop.bar;
        const int r = ls_dui_popup_tap(&s_dab.menu.pop, col, row);
        if (r == LS_DUI_CLOSED && row == s_dab.bar.y) {
            const int i = ls_dui_bar_hit(s_dab.x, d->n_menus, col);
            if (i >= 0 && i != bar) ls_dab_open(d, i);
        } else ls_dab_result(d, r);
        return true;
    }
    if (row == s_dab.bar.y && col >= s_dab.bar.x && col < s_dab.bar.x + s_dab.bar.w) {
        const int i = ls_dui_bar_hit(s_dab.x, d->n_menus, col);
        if (i >= 0) ls_dab_open(d, i);
        return true;
    }
    if (s_dab.tools.h && row == s_dab.tools.y) {
        const int id = ls_dui_hits_at(&s_dab.hits, col, row);
        if (id == LS_DAB_MORE) ls_dab_open_more(d, col);
        else if (id >= 0) ls_dab_run(d, id);
        return true;
    }
    return false;
}

/* A key: true when the open menu took it, or Alt and a title's letter
   dropped that menu (F10 drops the first). */
static inline bool ls_dab_key(const ls_dab_t *d, ls_tk_t k, char ch)
{
    if (s_dab.d != d) return false;
    if (s_dab.menu.pop.open) { ls_dab_result(d, ls_dui_popup_key(&s_dab.menu.pop, k, ch)); return true; }
    if (k == LS_TK_F10) { ls_dab_open(d, 0); return true; }
    if (k == LS_TK_CHAR && (ls_tui_input_mods() & LS_IMOD_ALT)) {
        const char want = (char)(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
        for (int i = 0; i < d->n_menus; i++) {
            const char c = d->menus[i][0];
            if ((char)(c >= 'a' && c <= 'z' ? c - 32 : c) == want) { ls_dab_open(d, i); return true; }
        }
    }
    return false;
}

/* The screen left, or the desk dropped the layout: no menu stays down. */
static inline void ls_dab_close(void) { s_dab.menu.pop.open = false; }

/* Art made for the handheld's black screen (a dial, a scope, a campfire, a
   plot) in a desk window: black glass round `r` and the scheme's inks off
   while it draws, so it looks the same in every scheme. Begin answers where
   to draw; End puts the scheme back. Off the desk both do nothing. */
/* Both go through the kit's art block (ls_dui_art_begin / _end), the one
   place art is named to the desk. */
static bool s_dab_art_off;                    /* Begin opened an art block */
static inline tui_rect ls_dab_art_begin(tui_surface *sf, tui_rect r)
{
    if (!ls_ink_on || r.w < 3 || r.h < 3) return r;
    const tui_rect in = ls_dui_glass(sf, r);
    ls_dui_art_begin(sf, in, true);
    s_dab_art_off = true;
    return in;
}
static inline void ls_dab_art_end(void) { if (s_dab_art_off) { ls_dui_art_end(); s_dab_art_off = false; } }
/* The same without a frame: a black strip kept for a one-row graph. */
static inline void ls_dab_art_strip(tui_surface *sf, tui_rect r)
{
    if (!ls_ink_on) return;
    ls_dui_art_begin(sf, r, true);
    s_dab_art_off = true;
}

#else
static inline tui_rect ls_dab_art_begin(tui_surface *sf, tui_rect r) { (void)sf; return r; }
static inline void ls_dab_art_end(void) {}
static inline void ls_dab_art_strip(tui_surface *sf, tui_rect r) { (void)sf; (void)r; }
#endif /* LS_TUI_HAS_COMPACT */
#endif /* LS_DESK_APPBAR_H */
