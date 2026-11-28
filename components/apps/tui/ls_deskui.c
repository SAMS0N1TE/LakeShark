/* See ls_deskui.h. */
#include "ls_deskui.h"

#if LS_TUI_HAS_COMPACT

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "ls_box.h"
#include "ls_input_ev.h"

/* Weak: a bench test that links the kit alone has no input layer. */
extern uint8_t ls_tui_input_mods(void) __attribute__((weak));
extern const char *ls_tr(const char *en) __attribute__((weak));
static const char *kit_tr(const char *s) { return ls_tr && s ? ls_tr(s) : s; }
/* Weak too: the art helpers lean on the kit in ls_tui_ui.c, which a bench
   test that links this file alone does not have. */
extern tui_rect ls_dui_glass(tui_surface *sf, tui_rect r) __attribute__((weak));
extern void ls_ink_keep(tui_rect r) __attribute__((weak));
extern bool ls_dui_desk(void) __attribute__((weak));

/* ------------------------------------------------------ the right button -- */

static bool (*s_context)(int col, int row);
static int s_context_screen = -1;

void ls_dui_context_claim(bool (*fn)(int col, int row))
{
    s_context = fn;
    s_context_screen = ls_tui_screen_current();
}

bool ls_dui_context_fire(int col, int row)
{
    if (!s_context || s_context_screen != ls_tui_screen_current()) return false;
    return s_context(col, row);
}

/* ------------------------------------------------------------ the pointer -- */

static int16_t s_ptr_col = -1, s_ptr_row = -1;

void ls_dui_pointer_set(int col, int row) { s_ptr_col = (int16_t)col; s_ptr_row = (int16_t)row; }
bool ls_dui_pointer(int *col, int *row)
{
    if (col) *col = s_ptr_col;
    if (row) *row = s_ptr_row;
    return s_ptr_col >= 0 && s_ptr_row >= 0;
}
bool ls_dui_over(tui_rect r) { return s_ptr_col >= 0 && tui_rect_contains(r, s_ptr_col, s_ptr_row); }

/* ---------------------------------------------------- the desk's own menus -- */

static ls_dui_shellbar_t s_shellbar;
static int8_t s_shell_open = -1;
static const char *const SHELL_TITLES[LS_DUI_SHELL_TITLES] = { "Desk", "Window", "Help" };

void ls_dui_shellbar_begin(int open)
{
    s_shellbar.drawn = false;
    s_shellbar.x[0] = -1;
    s_shell_open = (int8_t)open;
}
const ls_dui_shellbar_t *ls_dui_shellbar(void) { return &s_shellbar; }

/* ------------------------------------------------------------ text field -- */

void ls_dui_edit_set(ls_dui_edit_t *e, const char *text, int max)
{
    if (max < 1 || max > LS_DUI_TEXT - 1) max = LS_DUI_TEXT - 1;
    e->max = (uint8_t)max;
    size_t n = text ? strlen(text) : 0;
    if (n > (size_t)max) n = (size_t)max;
    if (n) memcpy(e->text, text, n);
    e->text[n] = 0;
    e->len = e->caret = (uint8_t)n;
}

bool ls_dui_edit_key(ls_dui_edit_t *e, ls_tk_t k, char ch)
{
    switch (k) {
    case LS_TK_CHAR:
        if ((unsigned char)ch < 32 || (unsigned char)ch > 126) return false;
        if (e->len >= e->max) return true;                    /* full: taken, and nothing happens */
        memmove(e->text + e->caret + 1, e->text + e->caret, (size_t)(e->len - e->caret) + 1);
        e->text[e->caret++] = ch;
        e->len++;
        return true;
    case LS_TK_BACKSPACE:
        if (!e->caret) return true;
        memmove(e->text + e->caret - 1, e->text + e->caret, (size_t)(e->len - e->caret) + 1);
        e->caret--;
        e->len--;
        return true;
    case LS_TK_DELETE:
        if (e->caret >= e->len) return true;
        memmove(e->text + e->caret, e->text + e->caret + 1, (size_t)(e->len - e->caret));
        e->len--;
        return true;
    case LS_TK_LEFT: if (e->caret) e->caret--; return true;
    case LS_TK_RIGHT: if (e->caret < e->len) e->caret++; return true;
    case LS_TK_HOME: e->caret = 0; return true;
    case LS_TK_END: e->caret = e->len; return true;
    default: return false;
    }
}

/* The first character shown: the caret is always inside the field. */
static int edit_off(const ls_dui_edit_t *e, int room, bool focus)
{
    if (!focus || room < 1) return 0;
    return e->caret >= room ? e->caret - room + 1 : 0;
}

void ls_dui_edit_draw(tui_surface *sf, tui_rect clip, int x, int y, int w,
                      const ls_dui_edit_t *e, bool focus, uint8_t ink)
{
    if (!sf || w < 3) return;
    const int room = w - 2, off = edit_off(e, room, focus);
    const uint8_t well = ls_ink(LS_INK_STRONG, TUI_ATTR(ink, TUI_BLACK));
    const uint8_t rim = ls_ink(LS_INK_RULE, LS_ATTR_FAINT);
    tui_put_char(sf, clip, x, y, '[', focus ? TUI_ATTR(ink | TUI_BRIGHT, TUI_BLACK) : rim);
    tui_put_char(sf, clip, x + w - 1, y, ']', focus ? TUI_ATTR(ink | TUI_BRIGHT, TUI_BLACK) : rim);
    for (int i = 0; i < room; i++) {
        const int k = off + i;
        const char c = k < e->len ? e->text[k] : ' ';
        /* The caret is an inverse cell, steady: nothing blinks on a timer. */
        tui_put_char(sf, clip, x + 1 + i, y, c, focus && k == e->caret ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, ink & 0x07)) : well);
    }
}

void ls_dui_edit_click(ls_dui_edit_t *e, int x, int w, int col)
{
    int k = edit_off(e, w - 2, true) + col - (x + 1);
    if (k < 0) k = 0;
    if (k > e->len) k = e->len;
    e->caret = (uint8_t)k;
}

/* ------------------------------------------------------------- clipboard -- */

static EXT_RAM_BSS_ATTR char s_clip[LS_DUI_TEXT];

void ls_dui_clip_set(const char *text) { snprintf(s_clip, sizeof(s_clip), "%s", text ? text : ""); }
const char *ls_dui_clip_get(void) { return s_clip; }

bool ls_dui_edit_paste(ls_dui_edit_t *e)
{
    bool any = false;
    for (const char *c = s_clip; *c; c++) {
        if (e->len >= e->max) break;
        if (ls_dui_edit_key(e, LS_TK_CHAR, *c)) any = true;
    }
    return any;
}

/* ----------------------------------------------------------------- menus -- */

static bool chooses(const ls_dui_item_t *it) { return !(it->flags & (LS_DUI_OFF | LS_DUI_SEP | LS_DUI_HEAD)); }

static int step(const ls_dui_popup_t *p, int from, int d)
{
    for (int k = 0, i = from; k < p->n; k++) {
        i += d;
        if (i < 0) i = p->n - 1;
        if (i >= p->n) i = 0;
        if (chooses(&p->items[i])) return i;
    }
    return from;
}

void ls_dui_popup_open(ls_dui_popup_t *p, const ls_dui_item_t *items, int n, int x, int y, int bar, uint8_t hue)
{
    memset(p, 0, sizeof(*p));
    p->items = items;
    p->n = n;
    p->x = x;
    p->y = y;
    p->bar = bar;
    p->hue = hue;
    p->open = n > 0;
    p->sel = -1;
    /* The ticked one is where a chooser starts; a menu starts on its first. */
    for (int i = 0; i < n && p->sel < 0; i++) if ((items[i].flags & LS_DUI_CHECK) && chooses(&items[i])) p->sel = i;
    if (p->sel < 0) p->sel = step(p, -1, 1);
}

void ls_dui_popup_draw(tui_surface *sf, tui_rect area, ls_dui_popup_t *p)
{
    if (!p->open || !sf) return;
    int lw = 4, kw = 0;
    for (int i = 0; i < p->n; i++) {
        const int a = p->items[i].label ? (int)strlen(p->items[i].label) : 0;
        const int b = p->items[i].keys ? (int)strlen(p->items[i].keys) : 0;
        if (a > lw) lw = a;
        if (b > kw) kw = b;
    }
    int w = 2 + 2 + lw + (kw ? 2 + kw : 0) + 1, h = p->n + 2;
    if (w > area.w) w = area.w;
    if (h > area.h) h = area.h;
    if (h < 3) return;
    int x = p->x, y = p->y;
    if (x + w > area.x + area.w) x = area.x + area.w - w;
    /* No room below: above where it was asked for, when that is better. */
    if (y + h > area.y + area.h) y = p->bar < 0 && p->y - h >= area.y ? p->y - h : area.y + area.h - h;
    if (x < area.x) x = area.x;
    if (y < area.y) y = area.y;
    const tui_rect box = tui_rect_make(x, y, w, h);
    p->box = box;
    const int rows = h - 2;
    if (p->sel >= 0 && p->sel < p->first) p->first = p->sel;
    if (p->sel >= p->first + rows) p->first = p->sel - rows + 1;
    if (p->first > p->n - rows) p->first = p->n - rows > 0 ? p->n - rows : 0;
    /* The scheme's Menu colours; a hue is kept only where the menu is on the ground it was chosen for. */
    const uint8_t face = ls_ink(LS_INK_MENU, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    const bool ground = TUI_ATTR_BG(face) == TUI_BLACK;
    const uint8_t edge = ground ? TUI_ATTR(p->hue | TUI_BRIGHT, TUI_BLACK) : face;
    const uint8_t low = ground ? TUI_ATTR(p->hue, TUI_BLACK) : face;
    const uint8_t off = ground ? ls_ink(LS_INK_DIM, LS_ATTR_FAINT) : face;
    ls_ink_unkeep(box);                  /* a menu over a scope is still the scheme's */
    tui_fill(sf, box, ' ', face);
    for (int i = 1; i < w - 1; i++) {
        ls_box_put(sf, box, x + i, y, LS_BOX_H, edge);
        ls_box_put(sf, box, x + i, y + h - 1, LS_BOX_H, low);
    }
    for (int i = 1; i < h - 1; i++) {
        ls_box_put(sf, box, x, y + i, LS_BOX_V, edge);
        ls_box_put(sf, box, x + w - 1, y + i, LS_BOX_V, low);
    }
    ls_box_put(sf, box, x, y, LS_BOX_DR, edge);
    ls_box_put(sf, box, x + w - 1, y, LS_BOX_DL, edge);
    ls_box_put(sf, box, x, y + h - 1, LS_BOX_UR, low);
    ls_box_put(sf, box, x + w - 1, y + h - 1, LS_BOX_UL, low);
    /* More above or below than the box shows. */
    if (p->first) ls_box_put(sf, box, x + w - 3, y, LS_SHAPE_UP, edge);
    if (p->first + rows < p->n) ls_box_put(sf, box, x + w - 3, y + h - 1, LS_SHAPE_DOWN, edge);
    const tui_rect in = tui_rect_make(x + 1, y + 1, w - 2, rows);
    /* The bar follows the pointer, as a menu's does, when the pointer moves. */
    {
        static int16_t seen_c = -1, seen_r = -1;
        int pc, pr;
        if (ls_dui_pointer(&pc, &pr) && (pc != seen_c || pr != seen_r) && tui_rect_contains(in, pc, pr)) {
            const int i = p->first + pr - in.y;
            if (i >= 0 && i < p->n && chooses(&p->items[i])) p->sel = i;
        }
        seen_c = (int16_t)pc; seen_r = (int16_t)pr;
    }
    for (int r = 0; r < rows && p->first + r < p->n; r++) {
        const int i = p->first + r, ry = in.y + r;
        const ls_dui_item_t *it = &p->items[i];
        if (it->flags & LS_DUI_SEP) {
            for (int k = 0; k < in.w; k++) ls_box_put(sf, in, in.x + k, ry, LS_BOX_H, ground ? ls_ink(LS_INK_RULE, LS_ATTR_FAINT) : face);
            continue;
        }
        const bool on = i == p->sel && chooses(it);
        const uint8_t hue = it->hue ? it->hue : p->hue;
        uint8_t ink = it->flags & LS_DUI_OFF ? off
                    : it->flags & LS_DUI_HEAD ? (ground ? TUI_ATTR(hue, TUI_BLACK) : face) : face;
        uint8_t key = it->flags & LS_DUI_OFF ? off : ground ? TUI_ATTR(hue, TUI_BLACK) : face;
        if (on) {
            /* The bar under the pointer: the one solid thing in a menu. */
            ink = key = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, p->hue & 0x07));
            tui_fill(sf, tui_rect_make(in.x, ry, in.w, 1), ' ', ink);
        }
        if (it->flags & LS_DUI_CHECK)
            ls_box_put(sf, in, in.x + 1, ry, LS_SHAPE_CHECK,
                       on ? ink : ground ? ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)) : face);
        if (it->label) tui_put_str(sf, tui_rect_make(in.x, ry, in.w - (kw ? kw + 2 : 0), 1), in.x + 3 - ((it->flags & LS_DUI_HEAD) ? 2 : 0), ry, it->label, ink);
        if (it->keys) tui_put_str(sf, in, in.x + in.w - 1 - (int)strlen(it->keys), ry, it->keys, key);
    }
}

int ls_dui_popup_key(ls_dui_popup_t *p, ls_tk_t k, char ch)
{
    if (!p->open) return LS_DUI_NONE;
    const int rows = p->box.h > 2 ? p->box.h - 2 : 1;
    switch (k) {
    case LS_TK_UP: case LS_TK_WHEEL_UP: p->sel = step(p, p->sel, -1); return LS_DUI_NONE;
    case LS_TK_DOWN: case LS_TK_WHEEL_DOWN: p->sel = step(p, p->sel, 1); return LS_DUI_NONE;
    case LS_TK_HOME: p->sel = step(p, -1, 1); return LS_DUI_NONE;
    case LS_TK_END: p->sel = step(p, p->n, -1); return LS_DUI_NONE;
    case LS_TK_PGUP: case LS_TK_PGDN:
        for (int i = 1; i < rows; i++) {
            const int to = step(p, p->sel, k == LS_TK_PGUP ? -1 : 1);
            if ((k == LS_TK_PGUP) == (to > p->sel)) break;       /* not round the end */
            p->sel = to;
        }
        return LS_DUI_NONE;
    case LS_TK_LEFT: return p->bar >= 0 ? LS_DUI_PREV : LS_DUI_NONE;
    case LS_TK_RIGHT: return p->bar >= 0 ? LS_DUI_NEXT : LS_DUI_NONE;
    case LS_TK_ESC: p->open = false; return LS_DUI_CLOSED;
    case LS_TK_ENTER:
        if (p->sel < 0 || p->sel >= p->n || !chooses(&p->items[p->sel])) return LS_DUI_NONE;
        p->open = false;
        return p->items[p->sel].id;
    case LS_TK_CHAR: {
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
        for (int n = 0, i = p->sel; n < p->n; n++) {
            i = (i + 1) % p->n;
            char c = p->items[i].label ? p->items[i].label[0] : 0;
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            if (c == ch && chooses(&p->items[i])) { p->sel = i; break; }
        }
        return LS_DUI_NONE;
    }
    default: return LS_DUI_NONE;
    }
}

int ls_dui_popup_tap(ls_dui_popup_t *p, int col, int row)
{
    if (!p->open) return LS_DUI_NONE;
    if (!tui_rect_contains(p->box, col, row)) { p->open = false; return LS_DUI_CLOSED; }
    const int i = p->first + row - (p->box.y + 1);
    if (row <= p->box.y || row >= p->box.y + p->box.h - 1 || i < 0 || i >= p->n || !chooses(&p->items[i]))
        return LS_DUI_NONE;
    p->sel = i;
    p->open = false;
    return p->items[i].id;
}

void ls_dui_bar_draw(tui_surface *sf, tui_rect row, const char *const *titles, int n, int open,
                     uint8_t hue, int16_t *x)
{
    int at = row.x;
    const uint8_t face = ls_ink(LS_INK_MENU, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    const bool ground = TUI_ATTR_BG(face) == TUI_BLACK;
    if (!ground) tui_fill(sf, row, ' ', face);
    /* The app's titles, then the desk's own three when there is room. */
    int shell = 0;
    for (int i = 0; i < LS_DUI_SHELL_TITLES; i++) shell += (int)strlen(SHELL_TITLES[i]) + 2;
    for (int i = 0; i < n; i++) shell += (int)strlen(titles[i]) + 2;
    const bool desk = ls_ink_on && shell + 1 <= row.w;
    s_shellbar.drawn = ls_ink_on;
    s_shellbar.y = (int16_t)row.y;
    s_shellbar.x[0] = -1;
    for (int i = 0; i < n + (desk ? LS_DUI_SHELL_TITLES : 0); i++) {
        const bool own = i < n;
        const char *title = own ? titles[i] : SHELL_TITLES[i - n];
        const int w = (int)strlen(title) + 2;
        if (own) x[i] = (int16_t)at;
        else s_shellbar.x[i - n] = (int16_t)at;
        const bool on = own ? i == open : i - n == s_shell_open;
        const bool over = !on && ls_dui_over(tui_rect_make(at, row.y, w, 1));
        const uint8_t ink = on ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, hue & 0x07))
                          : over ? ls_ink(LS_INK_SELECT_DIM, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)) : face;
        if (on || over) tui_fill(sf, tui_rect_intersect(row, tui_rect_make(at, row.y, w, 1)), ' ', ink);
        tui_put_str(sf, row, at + 1, row.y, title, ink);
        /* The letter Alt takes, picked out. */
        if (!on && !over && ground) tui_put_char(sf, row, at + 1, row.y, title[0], TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
        at += w;
    }
    if (desk) s_shellbar.x[LS_DUI_SHELL_TITLES] = (int16_t)at;
    x[n] = (int16_t)at;
}

int ls_dui_bar_hit(const int16_t *x, int n, int col)
{
    for (int i = 0; i < n; i++) if (col >= x[i] && col < x[i + 1]) return i;
    return -1;
}

/* ------------------------------------------------- a menu, built by rows -- */

void ls_dui_menu_begin(ls_dui_menu_t *m) { m->n = 0; }

ls_dui_item_t *ls_dui_menu_item(ls_dui_menu_t *m, const char *label, const char *keys, int id, int flags)
{
    if (m->n >= LS_DUI_MENU_ITEMS) return NULL;
    ls_dui_item_t *it = &m->items[m->n];
    memset(it, 0, sizeof(*it));
    if (label) { snprintf(m->label[m->n], sizeof(m->label[0]), "%s", label); it->label = m->label[m->n]; }
    if (keys) { snprintf(m->keys[m->n], sizeof(m->keys[0]), "%s", keys); it->keys = m->keys[m->n]; }
    it->id = (int16_t)id;
    it->flags = (uint8_t)flags;
    m->n++;
    return it;
}

void ls_dui_menu_rule(ls_dui_menu_t *m) { ls_dui_menu_item(m, NULL, NULL, -1, LS_DUI_SEP); }

void ls_dui_menu_open(ls_dui_menu_t *m, int x, int y, int bar, uint8_t hue)
{
    ls_dui_popup_open(&m->pop, m->items, m->n, x, y, bar, hue);
}

/* ------------------------------------------------- an app's own menu bar -- */

void ls_dui_appbar_draw(tui_surface *sf, tui_rect row, ls_dui_appbar_t *b, const char *const *titles, int n,
                        uint8_t hue, void (*build)(ls_dui_menu_t *m, int which))
{
    if (n > LS_DUI_APPBAR_MAX) n = LS_DUI_APPBAR_MAX;
    b->titles = titles;
    b->n = n;
    b->row = row;
    b->hue = hue;
    b->build = build;
    ls_dui_bar_draw(sf, row, titles, n, b->menu.pop.open ? b->menu.pop.bar : -1, hue, b->x);
}

void ls_dui_appbar_popup(tui_surface *sf, tui_rect area, ls_dui_appbar_t *b)
{
    ls_dui_popup_draw(sf, area, &b->menu.pop);
}

bool ls_dui_appbar_is_open(const ls_dui_appbar_t *b) { return b->menu.pop.open; }

void ls_dui_appbar_open(ls_dui_appbar_t *b, int which)
{
    if (!b->n || !b->build) return;
    if (which < 0) which = b->n - 1;
    if (which >= b->n) which = 0;
    ls_dui_menu_begin(&b->menu);
    b->build(&b->menu, which);
    ls_dui_menu_open(&b->menu, b->x[which], b->row.y + 1, which, b->hue);
}

void ls_dui_appbar_context(ls_dui_appbar_t *b, int which, int x, int y)
{
    if (!b->build) return;
    ls_dui_menu_begin(&b->menu);
    b->build(&b->menu, which);
    ls_dui_menu_open(&b->menu, x, y, -1, b->hue);
}

static int appbar_result(ls_dui_appbar_t *b, int r)
{
    if (r == LS_DUI_PREV) { ls_dui_appbar_open(b, b->menu.pop.bar - 1); return LS_DUI_NONE; }
    if (r == LS_DUI_NEXT) { ls_dui_appbar_open(b, b->menu.pop.bar + 1); return LS_DUI_NONE; }
    return r >= 0 ? r : LS_DUI_NONE;
}

int ls_dui_appbar_key(ls_dui_appbar_t *b, ls_tk_t k, char ch)
{
    if (b->menu.pop.open) return appbar_result(b, ls_dui_popup_key(&b->menu.pop, k, ch));
    if (k == LS_TK_CHAR && ls_tui_input_mods && (ls_tui_input_mods() & LS_IMOD_ALT) && ch) {
        const char low = (char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
        for (int i = 0; i < b->n; i++) {
            char t = b->titles[i][0];
            if (t >= 'A' && t <= 'Z') t = (char)(t + 32);
            if (t == low) { ls_dui_appbar_open(b, i); return LS_DUI_NONE; }
        }
    }
    return LS_DUI_PASS;
}

int ls_dui_appbar_tap(ls_dui_appbar_t *b, int col, int row)
{
    if (b->menu.pop.open) {
        const int bar = b->menu.pop.bar;
        const int r = ls_dui_popup_tap(&b->menu.pop, col, row);
        if (r == LS_DUI_CLOSED && row == b->row.y) {
            const int i = ls_dui_bar_hit(b->x, b->n, col);
            if (i >= 0 && i != bar) ls_dui_appbar_open(b, i);
            return LS_DUI_NONE;
        }
        return appbar_result(b, r);
    }
    if (b->n && row == b->row.y) {
        const int i = ls_dui_bar_hit(b->x, b->n, col);
        if (i >= 0) { ls_dui_appbar_open(b, i); return LS_DUI_NONE; }
        return LS_DUI_PASS;
    }
    return LS_DUI_PASS;
}

/* --------------------------------------- a handheld key row, desk form -- */

static ls_dui_keys_t *s_keys;               /* the one the menu being built belongs to */

static void keys_menu(ls_dui_menu_t *m, int which)
{
    (void)which;
    if (!s_keys) return;
    for (int i = 0; i < s_keys->n; i++) {
        char plain[40];
        int k = 0;
        for (const char *s = s_keys->lab[i]; *s && k < (int)sizeof(plain) - 1; s++) {
            if (s[0] == '&' && s[1]) s++;
            plain[k++] = *s;
        }
        plain[k] = 0;
        ls_dui_menu_item(m, plain, s_keys->sc[i][0] ? s_keys->sc[i] : NULL, i, s_keys->off[i] ? LS_DUI_OFF : 0);
    }
}

/* "NEW" + "NOTE" -> "&New note", the key's letter marked where it falls. */
static void keys_label(char *out, size_t cap, const ls_btn_t *b)
{
    char t[40];
    snprintf(t, sizeof(t), "%s%s%s", b->label ? b->label : "", b->value && b->value[0] ? " " : "",
             b->value ? b->value : "");
    for (int i = 0; t[i]; i++)
        if (i && t[i] >= 'A' && t[i] <= 'Z') t[i] = (char)(t[i] + 32);
    int hot = -1;
    const char key = (char)(b->key >= 'a' && b->key <= 'z' ? b->key - 32 : b->key);
    for (int i = 0; key && t[i] && hot < 0; i++) {
        const char c = (char)(t[i] >= 'a' && t[i] <= 'z' ? t[i] - 32 : t[i]);
        if (c == key) hot = i;
    }
    size_t o = 0;
    for (int i = 0; t[i] && o + 2 < cap; i++) {
        if (i == hot) out[o++] = '&';
        out[o++] = t[i];
    }
    out[o] = 0;
}

int ls_dui_keys_draw(tui_surface *sf, tui_rect a, ls_dui_keys_t *k, const char *title, const ls_btn_t *b, int n,
                     uint8_t hue)
{
    static const char *titles[1];
    if (n > LS_DUI_KEYS_MAX) n = LS_DUI_KEYS_MAX;
    k->n = n;
    k->hits.n = 0;
    s_keys = k;
    for (int i = 0; i < n; i++) {
        ls_btn_t one = b[i];
        one.label = kit_tr(b[i].label);
        one.value = kit_tr(b[i].value);
        keys_label(k->lab[i], sizeof(k->lab[i]), &one);
        k->sc[i][0] = 0;
        if (b[i].key > ' ' && b[i].key < 127)
            snprintf(k->sc[i], sizeof(k->sc[i]), "%c", b[i].key >= 'a' && b[i].key <= 'z' ? b[i].key - 32 : b[i].key);
        k->off[i] = b[i].dim;
    }
    titles[0] = title;
    ls_dui_appbar_draw(sf, tui_rect_make(a.x, a.y, a.w, 1), &k->bar, titles, 1, hue, keys_menu);
    const tui_rect tb = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, 1);
    int x = tb.x;
    for (int i = 0; i < n; i++) {
        const int step = ls_dui_tbtn(sf, tb, x, k->lab[i], i,
                                     LS_DUI_B_BASE | (b[i].dim ? LS_DUI_B_OFF : 0) | (b[i].on ? LS_DUI_B_ON : 0), &k->hits);
        if (!step) break;
        x += step;
    }
    return 3;
}

void ls_dui_keys_popup(tui_surface *sf, tui_rect area, ls_dui_keys_t *k)
{
    s_keys = k;
    ls_dui_appbar_popup(sf, area, &k->bar);
}

int ls_dui_keys_key(ls_dui_keys_t *k, ls_tk_t tk, char ch)
{
    s_keys = k;
    return ls_dui_appbar_key(&k->bar, tk, ch);
}

int ls_dui_keys_tap(ls_dui_keys_t *k, int col, int row)
{
    s_keys = k;
    const int r = ls_dui_appbar_tap(&k->bar, col, row);
    if (r != LS_DUI_PASS) return r;
    const int h = ls_dui_hits_at(&k->hits, col, row);
    return h >= 0 ? h : LS_DUI_PASS;
}

/* ------------------------------------------------------- keys on a toolbar -- */

int ls_dui_tool(tui_surface *sf, tui_rect row, int x, const char *label, int cmd, bool on, bool off, uint8_t hue,
                ls_dui_hits_t *hits)
{
    tui_rect r;
    if (x + (int)strlen(label) + 2 > row.x + row.w) return 0;
    const int w = ls_dui_key(sf, row, x, row.y, label, on, off, hue, &r);
    if (!off && hits && hits->n < LS_DUI_HITS) { hits->r[hits->n] = r; hits->cmd[hits->n] = (int16_t)cmd; hits->n++; }
    return w + 1;
}

int ls_dui_hits_at(const ls_dui_hits_t *hits, int col, int row)
{
    for (int i = 0; i < hits->n; i++)
        if (tui_rect_contains(hits->r[i], col, row)) return hits->cmd[i];
    return -1;
}

/* ------------------------------------------------------- push buttons -- */

/* "&Install": the letter after & is the accelerator; "&&" is an ampersand. */
static int label_cells(const char *s)
{
    int n = 0;
    for (; s && *s; s++) {
        if (s[0] == '&' && s[1]) s++;
        n++;
    }
    return n;
}

int ls_dui_button_width(const char *label) { return label_cells(label) + 4; }

int ls_dui_button(tui_surface *sf, tui_rect clip, int x, int y, int w, const char *label, int flags,
                  tui_rect *hit)
{
    const int need = ls_dui_button_width(label);
    if (w < need) w = need;
    const tui_rect r = tui_rect_make(x, y, w, 1);
    const tui_rect row = tui_rect_intersect(clip, r);
    if (hit) *hit = row;
    if (!sf || row.w <= 0) return w;
    const bool off = (flags & LS_DUI_B_OFF) != 0, on = !off && (flags & LS_DUI_B_ON);
    const bool over = !off && ls_dui_over(row);
    const bool lit = !off && (flags & LS_DUI_B_FOCUS);
    const uint8_t dim = ls_ink(LS_INK_DIM, LS_ATTR_FAINT);
    const uint8_t face = off ? dim
                       : lit ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLUE))
                       : on ? ls_ink(LS_INK_KEY_ON, TUI_ATTR(TUI_BLACK, TUI_GREEN))
                       : over ? ls_ink(LS_INK_SELECT_DIM, TUI_ATTR(TUI_BLACK, TUI_CYAN))
                       : ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_WHITE));
    tui_fill(sf, row, ' ', face);
    const uint8_t bg = (uint8_t)(face & 0xF0);
    /* The accelerator in the scheme's key-letter ink on a resting face; on
       a band (lit, latched, hovered, or a scheme whose keys are a band) it
       keeps the band's words. */
    const uint8_t accel = (lit || on || over || bg) ? face
                        : (uint8_t)(bg | (ls_ink(LS_INK_ACCEL, TUI_ATTR(TUI_RED, TUI_BLACK)) & 0x0F));
    int cx = x + (w - label_cells(label)) / 2;
    for (const char *s = label; s && *s; s++) {
        bool key = false;
        if (s[0] == '&' && s[1]) { s++; key = s[0] != '&' && !off; }
        tui_put_char(sf, row, cx++, y, *s, key ? accel : face);
    }
    const bool frame = (flags & (LS_DUI_B_FRAME | LS_DUI_B_BASE)) != 0, roof = (flags & LS_DUI_B_FRAME) != 0;
    if (off && !frame) {
        tui_put_char(sf, row, x, y, '[', dim);
        tui_put_char(sf, row, x + w - 1, y, ']', dim);
        return w;
    }
    const uint8_t hi = off ? dim : (uint8_t)(bg | (ls_ink(LS_INK_HILITE, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)) & 0x0F));
    const uint8_t lo = off ? dim : (uint8_t)(bg | (ls_ink(LS_INK_SHADOW, TUI_ATTR(TUI_BLACK | TUI_BRIGHT, TUI_BLACK)) & 0x0F));
    if (frame) {
        /* The whole rectangle: the light line along the bottom of the row
           above, the dark one along the top of the row below, so the
           button stands up off the face on all four sides. The default
           one's dark sides are the strong ink, a deeper shadow. */
        const bool def = (flags & LS_DUI_B_DEFAULT) && !off && !on;
        const uint8_t deep = (uint8_t)(bg | (ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)) & 0x0F));
        const uint8_t top = on ? lo : hi, bot = on ? hi : def ? deep : lo;
        const uint8_t eh = (uint8_t)(top & 0x0F), eb = (uint8_t)(bot & 0x0F);
        for (int i = 0; i < w; i++) {
            if (roof) ls_box_put(sf, clip, x + i, y - 1, LS_EDGE_B, eh);
            ls_box_put(sf, clip, x + i, y + 1, LS_EDGE_T, eb);
        }
        ls_box_put(sf, row, x, y, LS_EDGE_L, top);
        ls_box_put(sf, row, x + w - 1, y, LS_EDGE_R, bot);
        ls_ink_mark(roof ? tui_rect_make(x, y - 1, w, 3) : tui_rect_make(x, y, w, 2), LS_INK_K_FILL);
        return w;
    }
    if ((flags & LS_DUI_B_DEFAULT) && !on) {
        ls_box_put(sf, row, x, y, LS_BOX_DBL_V, lo);
        ls_box_put(sf, row, x + w - 1, y, LS_BOX_DBL_V, lo);
    } else {
        ls_box_put(sf, row, x, y, LS_EDGE_L, on ? lo : hi);
        ls_box_put(sf, row, x + w - 1, y, LS_EDGE_R, on ? hi : lo);
    }
    ls_ink_mark(r, LS_INK_K_FILL);
    return w;
}

int ls_dui_tbtn(tui_surface *sf, tui_rect row, int x, const char *label, int cmd, int flags,
                ls_dui_hits_t *hits)
{
    const int w = ls_dui_button_width(label);
    if (x + w > row.x + row.w) return 0;
    tui_rect r;
    const tui_rect clip = flags & LS_DUI_B_FRAME ? tui_rect_make(row.x, row.y - 1, row.w, 3)
                        : flags & LS_DUI_B_BASE ? tui_rect_make(row.x, row.y, row.w, 2) : row;
    ls_dui_button(sf, clip, x, row.y, 0, label, flags, &r);
    if (!(flags & LS_DUI_B_OFF) && hits && hits->n < LS_DUI_HITS) {
        hits->r[hits->n] = r;
        hits->cmd[hits->n] = (int16_t)cmd;
        hits->n++;
    }
    return w + (flags & (LS_DUI_B_FRAME | LS_DUI_B_BASE) ? 2 : 1);
}

int ls_dui_tsep(tui_surface *sf, tui_rect row, int x)
{
    if (x + 2 > row.x + row.w) return 0;
    ls_box_put(sf, row, x, row.y, LS_EDGE_R, ls_ink(LS_INK_SHADOW, TUI_ATTR(TUI_BLACK | TUI_BRIGHT, TUI_BLACK)));
    ls_box_put(sf, row, x + 1, row.y, LS_EDGE_L, ls_ink(LS_INK_HILITE, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)));
    ls_ink_mark(tui_rect_make(x, row.y, 2, 1), LS_INK_K_FILL);
    return 3;
}

int ls_dui_buttons(tui_surface *sf, tui_rect row, const char *const *labels, int n, int def, uint32_t off,
                   int minw, int flags, int cmd0, ls_dui_hits_t *hits)
{
    const int gap = flags & LS_DUI_B_FRAME ? 2 : 1;
    int total = 0;
    for (int i = 0; i < n; i++) {
        int w = ls_dui_button_width(labels[i]);
        if (w < minw) w = minw;
        total += w + (i ? gap : 0);
    }
    int x = row.x + row.w - total;
    if (x < row.x) x = row.x;
    const int left = x;
    for (int i = 0; i < n; i++) {
        int w = ls_dui_button_width(labels[i]);
        if (w < minw) w = minw;
        const bool o = (off >> i) & 1u;
        tui_rect r;
        ls_dui_button(sf, gap == 2 ? tui_rect_make(row.x, row.y - 1, row.w, 3) : row, x, row.y, w, labels[i], flags | (i == def ? LS_DUI_B_DEFAULT : 0) | (o ? LS_DUI_B_OFF : 0), &r);
        if (!o && hits && hits->n < LS_DUI_HITS && r.w > 0) {
            hits->r[hits->n] = r;
            hits->cmd[hits->n] = (int16_t)(cmd0 + i);
            hits->n++;
        }
        x += w + gap;
    }
    return left;
}

/* ------------------------------------------------------ art on glass -- */

tui_rect ls_dui_art(tui_surface *sf, tui_rect inside)
{
    const tui_rect in = ls_dui_glass ? ls_dui_glass(sf, tui_rect_make(inside.x - 1, inside.y - 1, inside.w + 2, inside.h + 2))
                                     : tui_rect_make(inside.x, inside.y, 0, 0);
    return in.w ? in : ls_dui_art_ground(sf, inside);
}

tui_rect ls_dui_art_ground(tui_surface *sf, tui_rect r)
{
    if (!sf || r.w <= 0 || r.h <= 0) return tui_rect_make(r.x, r.y, 0, 0);
    tui_fill(sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    ls_dui_art_begin(sf, r, false);     /* named to the desk; the caller draws in literals */
    ls_dui_art_end();
    return r;
}

static int s_art_depth;
static bool s_art_ink;

void ls_dui_art_begin(tui_surface *sf, tui_rect r, bool clear)
{
    if (s_art_depth++) {                        /* nested: the outer one has the inks off */
        if (ls_ink_on || !ls_ink_keep || r.w < 1 || r.h < 1) return;
        if (clear && sf) tui_fill(sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
        ls_ink_keep(r);
        return;
    }
    s_art_ink = ls_ink_on;
    if (!ls_ink_on || !ls_ink_keep || !(ls_dui_desk && ls_dui_desk()) || r.w < 1 || r.h < 1) return;
    if (clear && sf) tui_fill(sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    ls_ink_keep(r);
    ls_ink_on = false;              /* the art's own inks: ls_ink / ls_ink_hue hand them back as drawn */
}

void ls_dui_art_end(void)
{
    if (s_art_depth <= 0) return;
    if (--s_art_depth == 0) ls_ink_on = s_art_ink;
}

/* ------------------------------------------------- progress and quiet -- */

void ls_dui_progress(tui_surface *sf, tui_rect clip, int x, int y, int w, int permille, const char *text)
{
    if (!sf || w < 4) return;
    const tui_rect in = tui_rect_intersect(clip, ls_dui_field(sf, clip, x, y, w));
    if (in.w <= 0) return;
    const int span = w - 2;
    int done = 0;
    if (permille >= 0) {
        if (permille > 1000) permille = 1000;
        done = (int)(((long)span * permille + 500) / 1000);
    }
    const uint8_t well = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const uint8_t band = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLUE));
    if (done > 0) tui_fill(sf, tui_rect_intersect(in, tui_rect_make(x + 1, y, done, 1)), ' ', band);
    char pct[8];
    if (!text) {
        if (permille >= 0) snprintf(pct, sizeof(pct), "%d%%", permille / 10);
        else pct[0] = 0;
        text = pct;
    }
    int n = (int)strlen(text);
    if (n > span) n = span;
    const int tx = x + 1 + (span - n) / 2;
    for (int i = 0; i < n; i++) {
        const int cx = tx + i;
        tui_put_char(sf, in, cx, y, text[i], cx < x + 1 + done ? band : well);
    }
}

void ls_dui_empty(tui_surface *sf, tui_rect r, const char *line, const char *sub)
{
    if (!sf || r.w < 4 || r.h < 1 || !line) return;
    const int rows = sub && *sub ? 2 : 1;
    int y = r.y + (r.h - rows) / 2;
    if (r.h >= 6) y = r.y + (r.h - rows) / 3;           /* a little above the middle, as a list's is */
    const uint8_t q = ls_ink(LS_INK_DIM, LS_ATTR_DIM);
    const char *lines[2] = {line, sub};
    for (int k = 0; k < rows; k++, y++) {
        int n = (int)strlen(lines[k]);
        if (n > r.w - 2) n = r.w - 2;
        char buf[160];
        snprintf(buf, sizeof(buf), "%.*s", n, lines[k]);
        tui_put_str(sf, r, r.x + (r.w - n) / 2, y, buf, k ? q : ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK)));
    }
}

tui_rect ls_dui_prop(tui_surface *sf, tui_rect r, int x, int y, int lw, const char *label,
                     const char *value, int fw, uint8_t vattr)
{
    if (!sf || y < r.y || y >= r.y + r.h) return tui_rect_make(x, y, 0, 0);
    char lab[48];
    snprintf(lab, sizeof(lab), "%s:", label ? label : "");
    int n = (int)strlen(lab);
    if (n > lw - 1) n = lw - 1;
    lab[n > 0 ? n : 0] = 0;
    tui_put_str(sf, r, x + lw - 1 - n, y, lab, ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK)));
    const int fx = x + lw;
    if (fw <= 0) fw = r.x + r.w - fx;
    if (fw < 3) return tui_rect_make(fx, y, 0, 0);
    const tui_rect in = tui_rect_intersect(r, ls_dui_field(sf, r, fx, y, fw));
    if (value) tui_put_str(sf, in, in.x, y, value, vattr);
    return in;
}

/* ----------------------------------------------------------------- table -- */

void ls_dui_table_layout(ls_dui_table_t *t, tui_rect r, const ls_dui_col_t *cols, int n, uint32_t shown)
{
    if (n > LS_DUI_COLS) n = LS_DUI_COLS;
    t->band_row = -1;
    t->head = tui_rect_make(r.x, r.y, r.w > 2 ? r.w - 2 : 0, r.h > 0 ? 1 : 0);
    t->body = tui_rect_make(r.x, r.y + 1, r.w > 2 ? r.w - 2 : 0, r.h > 1 ? r.h - 1 : 0);
    t->strip = tui_rect_make(r.x + r.w - 2, r.y + 1, 2, r.h > 1 ? r.h - 1 : 0);
    t->rows = t->body.h > 0 ? t->body.h : 1;
    const int room = t->body.w - 1;                 /* a cell of margin at the left for the cursor mark */
    /* Drop what does not fit, the least wanted first. A flexing column that
       is never dropped keeps all it wants while there is another to drop:
       a name cut to make room for an empty notes column helps nobody. */
    for (;;) {
        int need = 0, worst = -1;
        for (int i = 0; i < n; i++) {
            if (!(shown >> i & 1)) continue;
            need += ((cols[i].flags & LS_DUI_FLEX) && cols[i].drop ? cols[i].min : cols[i].w) + 1;
            if (cols[i].drop && (worst < 0 || cols[i].drop > cols[worst].drop)) worst = i;
        }
        if (need <= room || worst < 0) break;
        shown &= ~(1u << worst);
    }
    int used = 0, last_flex = -1;
    for (int i = 0; i < n; i++) {
        t->x[i] = -1;
        t->w[i] = 0;
        if (!(shown >> i & 1)) continue;
        t->w[i] = (cols[i].flags & LS_DUI_FLEX) && cols[i].drop ? cols[i].min : cols[i].w;
        used += t->w[i] + 1;
        if (cols[i].flags & LS_DUI_FLEX) last_flex = i;
    }
    /* Too narrow even so: the flexing ones give way, down to their least.
       Slack: each flexing column up to what it wants, the rest to the last
       of them. */
    int slack = room - used;
    for (int i = n - 1; i >= 0 && slack < 0; i--) {
        if (!(shown >> i & 1) || !(cols[i].flags & LS_DUI_FLEX)) continue;
        int less = t->w[i] - cols[i].min;
        if (less > -slack) less = -slack;
        if (less > 0) { t->w[i] = (uint8_t)(t->w[i] - less); slack += less; }
    }
    for (int i = 0; i < n && slack > 0; i++) {
        if (!(shown >> i & 1) || !(cols[i].flags & LS_DUI_FLEX)) continue;
        int more = cols[i].w - t->w[i];
        if (more > slack) more = slack;
        if (more > 0) { t->w[i] = (uint8_t)(t->w[i] + more); slack -= more; }
    }
    if (slack > 0 && last_flex >= 0) t->w[last_flex] = (uint8_t)(t->w[last_flex] + slack > 250 ? 250 : t->w[last_flex] + slack);
    int at = t->body.x + 1;
    for (int i = 0; i < n; i++) {
        if (!(shown >> i & 1)) continue;
        t->x[i] = (int16_t)at;
        at += t->w[i] + 1;
    }
}

void ls_dui_table_head(tui_surface *sf, const ls_dui_table_t *t, const ls_dui_col_t *cols, int n,
                       int sort_col, bool desc, uint8_t hue)
{
    /* A header is a row of buttons: the scheme's Button face, the one under the pointer lit.
       The rows under it are a list view's: on the well's ground (white on silver). */
    ls_ink_well(t->body);
    const uint8_t cap = ls_ink(LS_INK_KEY, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    const bool band = TUI_ATTR_BG(cap) != TUI_BLACK;
    if (band) tui_fill(sf, tui_rect_make(t->head.x, t->head.y, t->head.w + t->strip.w, 1), ' ', cap);
    for (int i = 0; i < n && i < LS_DUI_COLS; i++) {
        if (t->x[i] < 0) continue;
        const bool on = i == sort_col;
        const int len = (int)strlen(cols[i].title), w = t->w[i];
        const tui_rect clip = tui_rect_intersect(t->head, tui_rect_make(t->x[i], t->head.y, w, 1));
        const bool over = ls_dui_over(clip);
        const uint8_t ink = over ? ls_ink(LS_INK_SELECT_DIM, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK))
                          : band ? cap : on ? TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK) : cap;
        if (over) tui_fill(sf, clip, ' ', ink);
        int x = t->x[i];
        if ((cols[i].flags & LS_DUI_RIGHT) && len + (on ? 1 : 0) < w) x += w - len - (on ? 1 : 0);
        tui_put_str(sf, clip, x, t->head.y, cols[i].title, ink);
        if (on && len < w) ls_box_put(sf, clip, x + len, t->head.y, desc ? LS_SHAPE_DOWN : LS_SHAPE_UP, ink);
    }
}

void ls_dui_table_cell(tui_surface *sf, const ls_dui_table_t *t, const ls_dui_col_t *cols, int col,
                       int r, const char *text, uint8_t attr)
{
    if (col < 0 || col >= LS_DUI_COLS || t->x[col] < 0 || r < 0 || r >= t->body.h) return;
    const int w = t->w[col], len = (int)strlen(text);
    const tui_rect clip = tui_rect_intersect(t->body, tui_rect_make(t->x[col], t->body.y + r, w, 1));
    int x = t->x[col];
    if ((cols[col].flags & LS_DUI_RIGHT) && len < w) x += w - len;
    if (r == t->band_row) attr = t->band_attr;
    tui_put_str(sf, clip, x, t->body.y + r, text, attr);
    /* Cut short: the last cell says there is more. */
    if (len > w && w > 1) tui_put_char(sf, clip, t->x[col] + w - 1, t->body.y + r, '~', r == t->band_row ? attr : LS_ATTR_FAINT);
}

uint8_t ls_dui_line(tui_surface *sf, tui_rect line, bool on, bool focus)
{
    const bool over = ls_dui_over(line);
    if (!on && !over) return 0;
    const uint8_t a = on && focus ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_WHITE))
                                  : ls_ink(LS_INK_SELECT_DIM, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT));
    tui_fill(sf, line, ' ', a);
    return a;
}

bool ls_dui_table_row(tui_surface *sf, ls_dui_table_t *t, int r, bool on, bool focus)
{
    const tui_rect line = tui_rect_make(t->body.x, t->body.y + r, t->body.w, 1);
    const bool over = ls_dui_over(line);
    const uint8_t a = ls_dui_line(sf, line, on, focus);
    t->band_row = (int16_t)(a ? r : -1);
    t->band_attr = a;
    if (on) ls_box_put(sf, t->body, t->body.x, line.y, LS_SHAPE_RIGHT, a);
    return over;
}

void ls_dui_table_clamp(ls_dui_table_t *t, int total)
{
    if (t->first > total - t->rows) t->first = total - t->rows;
    if (t->first < 0) t->first = 0;
}

void ls_dui_table_follow(ls_dui_table_t *t, int sel, int total)
{
    if (sel < t->first) t->first = sel;
    if (sel >= t->first + t->rows) t->first = sel - t->rows + 1;
    ls_dui_table_clamp(t, total);
}

void ls_dui_table_strip(tui_surface *sf, const ls_dui_table_t *t, int total, uint8_t hue)
{
    const tui_rect s = t->strip;
    if (s.h < 2) return;
    const uint8_t lit = TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK);
    const int x = s.x + 1;
    ls_box_put(sf, s, x, s.y, LS_SHAPE_UP, t->first ? lit : LS_ATTR_FAINT);
    ls_box_put(sf, s, x, s.y + s.h - 1, LS_SHAPE_DOWN, t->first + t->rows < total ? lit : LS_ATTR_FAINT);
    const int span = s.h - 2;
    if (span < 1) return;
    for (int i = 0; i < span; i++) ls_box_put(sf, s, x, s.y + 1 + i, LS_BOX_DASH_V, LS_ATTR_FAINT);
    if (total <= t->rows) return;
    /* The thumb: a doubled line, as long as the window is of the list. */
    int len = t->rows * span / total, top = (int)((long)t->first * span / total);
    if (len < 1) len = 1;
    if (top + len > span) top = span - len;
    for (int i = 0; i < len; i++) ls_box_put(sf, s, x, s.y + 1 + top + i, LS_BOX_DBL_V, TUI_ATTR(hue, TUI_BLACK));
}

int ls_dui_table_hit(const ls_dui_table_t *t, int n, int col, int row, int *what)
{
    if (tui_rect_contains(t->strip, col, row)) {
        *what = row < t->strip.y + t->strip.h / 2 ? -1 : 1;
        return LS_DUI_T_STRIP;
    }
    if (tui_rect_contains(t->head, col, row)) {
        for (int i = 0; i < n && i < LS_DUI_COLS; i++)
            if (t->x[i] >= 0 && col >= t->x[i] && col < t->x[i] + t->w[i]) { *what = i; return LS_DUI_T_HEAD; }
        return LS_DUI_T_NONE;
    }
    if (tui_rect_contains(t->body, col, row)) {
        *what = t->first + row - t->body.y;
        return LS_DUI_T_ROW;
    }
    return LS_DUI_T_NONE;
}

/* -------------------------------------------------------------- one key -- */

int ls_dui_key(tui_surface *sf, tui_rect clip, int x, int y, const char *label, bool on, bool off,
               uint8_t hue, tui_rect *hit)
{
    const int w = (int)strlen(label) + 2;
    /* A key is the scheme's Button face; latched on, its title colours;
       under the pointer it lights. The hue stays on its brackets. */
    const bool over = !off && ls_dui_over(tui_rect_intersect(clip, tui_rect_make(x, y, w, 1)));
    const uint8_t dim = ls_ink(LS_INK_DIM, LS_ATTR_FAINT);
    const uint8_t edge = off ? dim : TUI_ATTR(over ? hue | TUI_BRIGHT : hue, TUI_BLACK);
    const uint8_t ink = off ? dim : on ? ls_ink(LS_INK_KEY_ON, TUI_ATTR(TUI_BLACK, hue & 0x07))
                      : over ? ls_ink(LS_INK_SELECT_DIM, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK))
                      : ls_ink(LS_INK_KEY, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    tui_put_char(sf, clip, x, y, '[', edge);
    tui_put_str(sf, clip, x + 1, y, label, ink);
    tui_put_char(sf, clip, x + w - 1, y, ']', edge);
    if (hit) *hit = tui_rect_intersect(clip, tui_rect_make(x, y, w, 1));
    return w;
}

#endif /* LS_TUI_HAS_COMPACT */
