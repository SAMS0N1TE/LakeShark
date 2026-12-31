/* See ls_picker.h. The list, the filter, and the rows you can hit. */
#include "ls_picker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ls_tui_ui.h"
#include "ls_key_face.h"
#include "ls_drag_scroll.h"
#include "ls_i18n.h"
#include "ls_tray.h"
#include "esp_attr.h"
#include "esp_timer.h"

#define A(fg, bg) TUI_ATTR((fg), (bg))

#define DIM_FG LS_DIM_FG

static bool s_open;
static tui_rect s_dock;
static bool s_docked;
bool ls_picker_docked(void) { return s_docked; }
void ls_picker_dock(tui_rect area)
{
    s_dock = area;
    s_docked = true;
}
static const ls_picker_form_t *s_form;     /* ls_picker_form: the owner's own desk form */
void ls_picker_form(const ls_picker_form_t *form) { s_form = form; }
static void (*s_header)(tui_surface *, tui_rect);
static bool s_fixed_rows;
void ls_picker_fixed_rows(void) { s_fixed_rows = true; }
void ls_picker_header(void (*draw)(tui_surface *, tui_rect)) {s_header=draw;}
static void (*s_preview)(tui_surface *, tui_rect);
void ls_picker_preview(void (*draw)(tui_surface *, tui_rect)) { s_preview = draw; }
/* Long enough for a list named for what it is about and the radio doing
   it: "WATERFALL OPTIONS / RTL-SDR". */
static EXT_RAM_BSS_ATTR char s_title[40];
static char s_why[48];
static EXT_RAM_BSS_ATTR char s_note[80];

/* PSRAM: together these are a few kilobytes and they are read by the
   drawing task, never from an interrupt or with the cache down. As
   plain statics they spent internal .bss this board does not have -
   the same pressure that once left the largest DMA block at 176
   bytes and the panel dark. */
static EXT_RAM_BSS_ATTR char s_label[LS_PICKER_MAX][LS_PICKER_TEXT];
static EXT_RAM_BSS_ATTR char s_detail[LS_PICKER_MAX][LS_PICKER_DETAIL];
static int  s_n;

static bool s_keep_open;
static ls_picker_done_t s_done;
static void (*s_on_back)(void);
static void (*s_on_step)(int index, int dir);
static void (*s_navigate)(int index, int dir);
enum { STEP_NUMBER=1, STEP_WORD };
static EXT_RAM_BSS_ATTR uint8_t s_stepper[LS_PICKER_MAX];
static EXT_RAM_BSS_ATTR bool s_off[LS_PICKER_MAX];

#define FILTER_MAX 16
static char s_filter[FILTER_MAX + 1];
static int  s_flen;
static int  s_order[LS_PICKER_MAX];
static int  s_shown;
static int  s_cur;     /* index into s_order */
static int  s_top;     /* first visible, index into s_order */
/* How many rows the last draw actually fitted. A page is this, and
   it cannot be known before the list has been given its rectangle. */
static int  s_nvis;
/* A finger dragged on the rows moves the window by itself; the cursor is
   left where it was until a key moves it, and then the window follows it. */
static ls_drag_scroll_t s_drag;
static bool s_free;

#define ROWS_MAX 32
EXT_RAM_BSS_ATTR static tui_rect s_hit_row[ROWS_MAX];
static int      s_hit_row_at[ROWS_MAX];   /* which s_order entry it shows */
static int      s_hit_rows;
EXT_RAM_BSS_ATTR static tui_rect s_hit_dec[ROWS_MAX], s_hit_inc[ROWS_MAX];
static tui_rect s_hit_prev, s_hit_next, s_hit_close, s_hit_back;
static uint8_t s_hit_split[ROWS_MAX], s_hit_back_split;
int ls_picker_body_top(void)
{
    return s_hit_close.w ? s_hit_close.y+s_hit_close.h : 0;
}

/* The tray is a view of s_order. A group, swipe or filter never changes
   the index that the owner gets back. */
static EXT_RAM_BSS_ATTR struct {
    const char *group[LS_PICKER_MAX], *inside;
    uint8_t view[LS_PICKER_MAX], kind[LS_PICKER_MAX];
    bool active[LS_PICKER_MAX];
    uint8_t slots[LS_PICKER_MAX], spans[LS_PICKER_MAX], starts[LS_PICKER_MAX+1];
    int depth, selected, count, page, pages, top, height;
    int pixels, finger, travel, release_pixels, release_travel;
    int64_t released;
    bool panel, options, groups, follow, cursor;
    bool dragging, settling, close_after, lit;
} tray;
static void refilter(void);
void ls_picker_kind(int row, ls_pick_kind_t kind, bool active)
{
    if (row<0 || row>=LS_PICKER_MAX) return;
    tray.active[row]=active;
    if (tray.kind[row]==kind) return;
    tray.kind[row]=kind;
    refilter();
}
uint8_t ls_picker_hue(ls_pick_kind_t kind)
{
    static const uint8_t HUE[] = {
        [LS_PICK_SET]=TUI_CYAN|TUI_BRIGHT, [LS_PICK_SWITCH]=TUI_CYAN|TUI_BRIGHT,
        [LS_PICK_INFO]=DIM_FG, [LS_PICK_OPEN]=TUI_MAGENTA|TUI_BRIGHT,
        [LS_PICK_DO]=TUI_YELLOW|TUI_BRIGHT, [LS_PICK_ERASE]=TUI_RED|TUI_BRIGHT,
    };
    return HUE[kind];
}
void ls_picker_options(int depth, bool settings)
{
    tray.options = settings;
    tray.depth = depth;
}
void ls_picker_group(const char *name)
{
    if (s_n) tray.group[s_n-1] = name;
}

/* ------------------------------------------------------------------ open -- */

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* Case-insensitive substring. Not strcasestr: it is not in every libc this
   builds against, and the strings here are short enough that the naive walk
   is not worth an #ifdef. */
static bool contains(const char *hay, const char *needle)
{
    if (!needle[0]) return true;
    for (const char *h = hay; *h; h++) {
        const char *a = h, *b = needle;
        while (*a && *b && lower(*a) == lower(*b)) { a++; b++; }
        if (!*b) return true;
    }
    return false;
}

static void refilter(void)
{
    s_shown = 0;
    for (int i = 0; i < s_n; i++) {
        if (!contains(s_label[i], s_filter)) continue;
        /* By kind, and as added within one: every list has the same order. */
        int at = s_shown++;
        for (; at && tray.kind[s_order[at-1]] > tray.kind[i]; at--) s_order[at] = s_order[at-1];
        s_order[at] = i;
    }

    if (s_cur >= s_shown) s_cur = s_shown - 1;
    if (s_cur < 0) s_cur = 0;
    s_top = tray.page = 0;
    tray.follow = true;
    tray.inside = NULL;
    s_free = false;
}

void ls_picker_open(const char *title, ls_picker_done_t on_done)
{
    memset(&tray, 0, sizeof(tray));
    tray.selected = -1;
    tray.follow = true;
    s_form = NULL;
    s_docked = false;
    s_drag = (ls_drag_scroll_t){0};
    s_hit_rows = 0;
    s_hit_prev.w = s_hit_next.w = s_hit_close.w = s_hit_back.w = 0;
    snprintf(s_title, sizeof(s_title), "%s", title ? title : "CHOOSE");
    s_why[0] = 0;
    s_note[0] = 0;
    s_keep_open=false;
    s_done = on_done;
    s_preview = NULL;
    s_on_back = NULL;
    s_header = NULL;
    s_fixed_rows = false;
    s_on_step = NULL;
    s_navigate = NULL;
    memset(s_stepper, 0, sizeof(s_stepper));
    memset(s_off, 0, sizeof(s_off));
    s_n = 0;
    s_flen = 0;
    s_filter[0] = 0;
    s_cur = 0;
    s_top = 0;
    s_free = false;
    s_shown = 0;
    s_open = true;
}

bool ls_picker_add(const char *label, const char *detail)
{
    if (s_n >= LS_PICKER_MAX) return false;
    /* A translation is already one byte a cell (ls_i18n.h) and is kept as
       it is; anything else is folded. */
    const char *tl = ls_tr(label), *td = ls_tr(detail);
    snprintf(s_label[s_n], LS_PICKER_TEXT, "%s", tl ? tl : "");
    snprintf(s_detail[s_n], LS_PICKER_DETAIL, "%s", td ? td : "");
    /* Place and node names can be UTF-8. Folded once here, the rows line up
       and typing "Lodz" on the keyboard finds Łódź. */
    if (tl == label) tui_utf8_fold_str(s_label[s_n]);
    if (td == detail) tui_utf8_fold_str(s_detail[s_n]);
    s_n++;
    refilter();
    return true;
}

void ls_picker_as(ls_pick_kind_t kind)
{
    ls_picker_kind(s_n - 1, kind, false);
}

void ls_picker_empty_reason(const char *why)
{
    snprintf(s_why, sizeof(s_why), "%s", why ? why : "");
}

void ls_picker_note(const char *text)
{
    snprintf(s_note, sizeof(s_note), "%s", text ? text : "");
}

int ls_picker_current(void)
{
    return s_cur >= 0 && s_cur < s_shown ? s_order[s_cur] : -1;
}

void ls_picker_select(int index)
{
    tray.selected = index;
    tray.follow = true;
    s_free = false;
    for (int i = 0; i < s_shown; i++)
        if (s_order[i] == index) { s_cur = i; return; }
}

void ls_picker_set_detail(int index, const char *detail)
{
    if (index < 0 || index >= s_n) return;
    snprintf(s_detail[index], LS_PICKER_DETAIL, "%s", detail ? ls_tr(detail) : "");
}

void ls_picker_off(int index, bool off)
{
    if (index >= 0 && index < LS_PICKER_MAX) s_off[index] = off;
}

void ls_picker_back(void (*on_back)(void)) { s_on_back = on_back; }
bool ls_picker_has_back(void) { return s_on_back != NULL; }

void ls_picker_stepper(int index, void (*on_step)(int index, int dir))
{
    if (index < 0 || index >= LS_PICKER_MAX) return;
    s_stepper[index] = on_step ? STEP_NUMBER : 0;
    if (on_step) s_on_step = on_step;
}

void ls_picker_navigation(void (*navigate)(int index, int dir)) { s_navigate=navigate; }

void ls_picker_close(void) { s_form = NULL; s_navigate=NULL; s_open = false; s_done = NULL; s_on_back = NULL; s_on_step = NULL; }
/* What a closed list still points at belongs to the app that opened it, and that
   may be a module about to go (ls_mod.c). */
void ls_picker_forget(void) { if (!s_open) { s_header = NULL; s_preview = NULL; } }
void ls_picker_keep_open(void) { s_keep_open=true; }

void ls_picker_stepper_words(int index, void (*on_step)(int index,int dir))
{
    ls_picker_stepper(index,on_step);
    if (index>=0 && index<s_n && on_step) s_stepper[index]=STEP_WORD;
}

static void go_back(void)
{
    if (tray.inside) {
        tray.inside = NULL;
        s_top = tray.page = 0;
        tray.follow = tray.cursor = s_free = false;
        return;
    }
    void (*cb)(void) = s_on_back;
    ls_picker_close();
    if (cb) cb();
}

static void step(int oi, int dir)
{
    if (oi < 0 || oi >= s_shown) return;
    const int idx = s_order[oi];
    if (s_stepper[idx] && s_on_step) s_on_step(idx, dir);
}
bool ls_picker_active(void) { return s_open; }
bool ls_picker_filtered(void) { return s_flen > 0; }
bool ls_picker_is(ls_picker_done_t on_done) { return s_open && on_done && s_done == on_done; }

static void accept(void)
{
    if (s_cur < 0 || s_cur >= s_shown) { ls_picker_close(); return; }
    const int idx = s_order[s_cur];
    const ls_picker_done_t cb = s_done;
    if(!s_keep_open) ls_picker_close();
    if (cb) cb(idx);
}

void ls_picker_choose(int index)
{
    if (!s_open) return;
    if (index < 0) { go_back(); return; }
    ls_picker_select(index);
    if (ls_picker_current() == index) accept();
}

/* ------------------------------------------------------------------ draw -- */

/* A row is five cells tall, which is a decision and not a default. */

#define ROW_H 5

#define ROW_STEP (ROW_H - 1)

static int rows_visible(int body_h)
{
    int n = (body_h - 1) / (s_header ? 6 : ROW_STEP);
    if (n > ROWS_MAX) n = ROWS_MAX;
    return n > 0 ? n : 0;
}

/* Preserve the field's shade under the letters. Switch chips keep their
   own background. The cell feed still carries the original words. */
#ifndef ESP_PLATFORM
static void put_over(tui_surface *sf, tui_rect r, int x, int y,
                     const char *text, uint8_t attr)
{
    const int n = (int)strlen(text);
    if (n <= 0) return;
    tui_rect clip = tui_rect_intersect(r, tui_surface_rect(sf));
    if (!tui_rect_contains(clip, x, y)) return;
    const tui_cell field = sf->back[y * sf->w + x];
    const bool shade = !TUI_ATTR_BG(attr) &&
        ((uint8_t)field.ch == (uint8_t)LS_TUI_SHADE_25 || (uint8_t)field.ch == (uint8_t)LS_TUI_SHADE_50);
    if (shade) attr = A(TUI_ATTR_FG(attr), TUI_ATTR_FG(field.attr));
    const int cells = tui_utf8_cells(text, n);
    const int left = x > clip.x ? x-1 : x;
    const int end = x+cells < clip.x+clip.w ? x+cells+1 : clip.x+clip.w;
    if (left < x) tui_put_char(sf, clip, left, y, ' ', attr);
    if (end > x+cells) tui_put_char(sf, clip, end-1, y, ' ', attr);
    tui_put_str(sf, clip, x, y, text, attr);
    if (shade) {
        for (int i = left; i < end; i++)
            sf->back[y*sf->w+i].face = (uint8_t)field.ch == (uint8_t)LS_TUI_SHADE_50
                                         ? TUI_PAPER_MEDIUM : TUI_PAPER_LIGHT;
    }
}

#endif

/* How a value reads at a glance, the same in every OPTIONS list as on the
   SETTINGS pages: a switch that is on is a green pill, one that is off a
   grey one; anything else is plain words. */
static uint8_t value_attr(const char *v)
{
    static const char *const ON[] = { "on", "ON", "On", "yes", "YES", "enabled", "armed", "ARMED" };
    static const char *const OFF[] = { "off", "OFF", "Off", "no", "NO", "disabled" };
    for (unsigned i = 0; i < sizeof(ON) / sizeof(ON[0]); i++)
        if (!strcmp(v, ON[i])) return A(TUI_BLACK, TUI_GREEN | TUI_BRIGHT);
    for (unsigned i = 0; i < sizeof(OFF) / sizeof(OFF[0]); i++)
        if (!strcmp(v, OFF[i])) return A(TUI_WHITE, TUI_BLACK | TUI_BRIGHT);
    return A(TUI_WHITE, TUI_BLACK);
}

#ifndef ESP_PLATFORM
static void draw_row(tui_surface *sf, tui_rect a, int slot, int oi, bool sel)
{
    /* A row the TFT camera sits on ends short of it, or starts past it. */
    tui_rect hole;
    if(ls_tui_cutout(&hole) && a.y<hole.y+hole.h && a.y+a.h>hole.y &&
       a.x+a.w>hole.x && hole.x+hole.w>a.x) {
        const int end=a.x+a.w;
        if(hole.x>a.x+a.w/2) a.w=hole.x-a.x-1;
        else {a.x=hole.x+hole.w+1;a.w=end-a.x;}
    }
    const int idx = s_order[oi];
    const uint8_t hue = sel ? (TUI_GREEN | TUI_BRIGHT) : TUI_CYAN;
    const uint8_t text = !s_docked ? A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)
                       : sel ? A(TUI_BLACK, hue) : A(hue, TUI_BLACK);

    ls_panel_box(sf, a, NULL, hue);
    tui_rect f = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    if (f.w <= 0 || f.h <= 0) return;
    ls_fill_dither(sf, f, sel ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, hue);

    if(s_header && s_stepper[idx]) {
        put_over(sf,f,f.x+1,f.y,s_label[idx],text);
        f.y++;f.h--; /* label above, three full rows of filled level keys */
    } else put_over(sf, f, f.x + 1, f.y + (f.h-1)/2, s_label[idx], text);

    /* A level: < and > as two solid keys the full height of the row at its
       right end, the value between them. */
    if (slot < ROWS_MAX) s_hit_dec[slot].w = s_hit_inc[slot].w = 0;
    if (s_stepper[idx] && f.w >= 30) {
        /* Both art modes use large keys; headers need wider numeric values. */
        const int kw = (s_header || s_preview) ? 8 : 5;
        /* The value's box grows to the value, up to what the keys and the
           label leave: a name (a detector rule, a profile) cut to eight
           letters could not be told from the next one. */
        int vw = s_header ? 10 : s_preview ? 6 : 12;
        const int want = (int)strlen(s_detail[idx]) + 2;
        const int room = f.w - 2 * kw - (s_header ? 1 : (int)strlen(s_label[idx]) + 3);
        if (want > vw) vw = want < room ? want : room > vw ? room : vw;
        const uint8_t key = A(TUI_BLACK, TUI_CYAN | TUI_BRIGHT);
        const tui_rect inc = tui_rect_make(f.x + f.w - kw, f.y, kw, f.h);
        const tui_rect dec = tui_rect_make(inc.x - vw - kw, f.y, kw, f.h);
        tui_fill(sf, inc, ' ', key);
        tui_fill(sf, dec, ' ', key);
        tui_put_char(sf, f, inc.x + kw / 2, f.y + (f.h-1)/2, '>', key);
        tui_put_char(sf, f, dec.x + kw / 2, f.y + (f.h-1)/2, '<', key);
        tui_fill(sf, tui_rect_make(dec.x + kw, f.y, vw, f.h), ' ', A(TUI_WHITE, TUI_BLACK));
        char v[LS_PICKER_DETAIL];
        snprintf(v, sizeof(v), "%.*s", vw - 2, s_detail[idx]);
        tui_put_str(sf, f, dec.x + kw + (vw - (int)strlen(v)) / 2, f.y + (f.h-1)/2, v,
                    A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        if (slot < ROWS_MAX) {
            /* The whole row's height, a column either side: a thumb, not a cell. */
            s_hit_dec[slot] = tui_rect_make(dec.x - 1, a.y, kw + 1, a.h);
            s_hit_inc[slot] = tui_rect_make(inc.x, a.y, kw + 1, a.h);
            s_hit_row[slot] = a;
            s_hit_row_at[slot] = oi;
            if (slot + 1 > s_hit_rows) s_hit_rows = slot + 1;
        }
        return;
    }

    /* What is left after the label and a space between them. A detail
       longer than that is cut to fit rather than dropped: half a
       sentence still says more than none, and the label - the part
       that has to be right - is never touched. */
    int dn = (int)strlen(s_detail[idx]);
    const int room = f.w - 2 - (int)strlen(s_label[idx]) - 2;
    char cut[LS_PICKER_DETAIL];
    snprintf(cut, sizeof(cut), "%s", s_detail[idx]);
    if (dn > room) {
        /* Cut at a word, not in the middle of one. */
        dn = room > 0 ? room : 0;
        int sp = dn;
        while (sp > 0 && cut[sp] != ' ') sp--;
        if (sp > dn / 2) dn = sp;
        while (dn > 0 && cut[dn - 1] == ' ') dn--;
    }
    if (dn > 0) {
        cut[dn] = 0;
        put_over(sf, f, f.x + f.w - 1 - dn, f.y + (f.h-1)/2, cut, value_attr(cut));
    }

    if (slot < ROWS_MAX) {
        s_hit_row[slot] = a;
        s_hit_row_at[slot] = oi;
        if (slot + 1 > s_hit_rows) s_hit_rows = slot + 1;
    }
}

static void draw_button(tui_surface *sf, tui_rect bar, int count, int index,
                        const char *label, bool loud, tui_rect *out)
{
    *out = ls_key_slot(bar, count, index);
    const int split = ls_key_split(bar.w, count, index);
    if (out->w < 3 || out->h < 3) { out->w = 0; return; }
    const char *word = ls_tr(label);
    if ((int)strlen(word) > ls_key_room(*out,split)) word = label;
    ls_key_paint(sf, *out, word, NULL, loud ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN,
                     loud, "sheet", split);
}

#endif

/* THE DESK FORM: a popup menu over the app, not a page of thumb rows.

   One row an item: the label, the detail right-aligned, the selection bar
   in blue. A level row carries its value between two small keys. The keys
   along the bottom are the touch form's (BACK, PAGE UP/DN, CLOSE) at one
   row. Typing still filters; every rect drawn is the rect hit. */
static void draw_compact(tui_surface *sf, tui_rect area)
{
    const uint8_t text = A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim = A(DIM_FG, TUI_BLACK);
    const uint8_t sel = A(TUI_WHITE | TUI_BRIGHT, TUI_BLUE);
    const uint8_t sel_dim = A(TUI_YELLOW | TUI_BRIGHT, TUI_BLUE);

    /* As wide as the longest row asks, inside the window. */
    int want = (int)strlen(s_title) + 8;
    for (int i = 0; i < s_shown; i++) {
        const int idx = s_order[i];
        int w = (int)strlen(s_label[idx]) + (int)strlen(s_detail[idx]) + 6;
        if (s_stepper[idx]) w += 8;
        if (w > want) want = w;
    }
    if (want < 40) want = 40;
    const int note_rows = s_note[0] && s_flen == 0 ? 1 : 0;
    const int filt_rows = s_flen > 0 ? 1 : 0;
    const bool side = s_header && area.w >= want + 4 + 38;
    const bool prev = s_preview && area.w >= want + 4 + (side ? 38 : 0) + 44;
    int w = want + (side ? 38 : 0) + (prev ? 44 : 0);
    if (w > area.w - 2) w = area.w - 2;
    int rows = s_shown > 0 ? s_shown : 1;
    const int chrome = 4 + note_rows + filt_rows;      /* frames, gap, keys */
    if (rows > area.h - 2 - chrome) rows = area.h - 2 - chrome;
    if (rows > ROWS_MAX) rows = ROWS_MAX;
    if (rows < 1) return;
    int h = rows + chrome;
    if ((side || prev) && h < 16 && area.h - 2 >= 16) h = 16;
    const tui_rect box = tui_rect_make(area.x + (area.w - w) / 2,
                                       area.y + (area.h - h) / 3, w, h);
    ls_dialog1_frame(sf, box, s_title, TUI_CYAN);
    tui_rect in = tui_rect_make(box.x + 1, box.y + 1, box.w - 2, box.h - 2);
    if (side) {
        s_header(sf, tui_rect_make(in.x, in.y, 36, in.h));
        in.x += 38; in.w -= 38;
    }
    if (prev) {
        s_preview(sf, tui_rect_make(in.x + in.w - 43, in.y, 43, in.h));
        in.w -= 44;
    }

    int y = in.y;
    if (filt_rows) {
        char line[FILTER_MAX + 8];
        snprintf(line, sizeof(line), "/%s", s_filter);
        tui_put_str(sf, in, in.x + 1, y, line, A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        char count[24];
        snprintf(count, sizeof(count), ls_tr("%d of %d"), s_shown, s_n);
        tui_put_str(sf, in, in.x + in.w - 1 - (int)strlen(count), y, count, dim);
        y++;
    }
    if (note_rows) {
        char line[sizeof(s_note)];
        snprintf(line, sizeof(line), "%.*s", in.w - 2 > 0 ? in.w - 2 : 0, s_note);
        tui_put_str(sf, in, in.x + 1, y++, line, A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }

    s_nvis = rows;
    /* The rows are a list box's: on the well's ground in a desk window. */
    ls_ink_well(tui_rect_make(in.x, y, in.w, rows));
    if (s_cur < s_top) s_top = s_cur;
    if (s_cur >= s_top + rows) s_top = s_cur - rows + 1;
    if (s_top > s_shown - rows) s_top = s_shown - rows;
    if (s_top < 0) s_top = 0;

    if (s_shown <= 0) {
        tui_put_str(sf, in, in.x + 1, y, s_why[0] ? s_why : ls_tr("nothing here"), dim);
    }
    for (int i = 0; i < rows && s_top + i < s_shown; i++) {
        const int oi = s_top + i, idx = s_order[oi];
        const bool on = oi == s_cur;
        const tui_rect row = tui_rect_make(in.x, y + i, in.w, 1);
        if (on) tui_fill(sf, row, ' ', sel);
        tui_put_str(sf, row, row.x + 1, row.y, s_label[idx], on ? sel : text);
        s_hit_dec[i].w = s_hit_inc[i].w = 0;
        int right = row.x + row.w - 1;
        if (s_stepper[idx]) {
            /* [<] value [>] at the right end: the keys step, the row stays. */
            char v[LS_PICKER_DETAIL];
            snprintf(v, sizeof(v), "%.14s", s_detail[idx]);
            const int vw = 16;
            const tui_rect inc = tui_rect_make(right - 3, row.y, 3, 1);
            const tui_rect dec = tui_rect_make(inc.x - vw - 3, row.y, 3, 1);
            const uint8_t cap = A(TUI_BLACK, TUI_WHITE);
            tui_put_str(sf, row, dec.x, row.y, " < ", cap);
            tui_put_str(sf, row, inc.x, row.y, " > ", cap);
            tui_put_str(sf, row, dec.x + 3 + (vw - (int)strlen(v)) / 2, row.y, v,
                        on ? sel_dim : A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
            s_hit_dec[i] = dec;
            s_hit_inc[i] = inc;
        } else if (s_detail[idx][0]) {
            const int room = row.w - 4 - (int)strlen(s_label[idx]);
            char d[LS_PICKER_DETAIL];
            snprintf(d, sizeof(d), "%.*s", room > 0 ? room : 0, s_detail[idx]);
            tui_put_str(sf, row, right - (int)strlen(d), row.y, d, on ? sel_dim : A(TUI_CYAN, TUI_BLACK));
        }
        s_hit_row[i] = row;
        s_hit_row_at[i] = oi;
        s_hit_rows = i + 1;
    }

    const bool paged = s_shown > rows;
    if (paged) {
        char pos[28];
        int last = s_top + rows;
        if (last > s_shown) last = s_shown;
        snprintf(pos, sizeof(pos), ls_tr(" %d-%d of %d "), s_top + 1, last, s_shown);
        tui_put_str(sf, box, box.x + box.w - 2 - (int)strlen(pos), box.y, pos, A(TUI_CYAN, TUI_BLACK));
    }
    /* The keys, one row, on the bottom line inside the frame. */
    const int ky = box.y + box.h - 2;
    int kx = in.x + 1;
    if (s_on_back) {
        const ls_btn_t b = { .label = "< BACK", .key = 0 };
        const int kw = ls_key1_draw(sf, box, kx, ky, &b, false);
        s_hit_back = tui_rect_make(kx, ky, kw, 1);
        kx += kw + 1;
    }
    if (paged) {
        const ls_btn_t up = { .label = "PAGE UP" }, dn = { .label = "PAGE DN" };
        int kw = ls_key1_draw(sf, box, kx, ky, &up, false);
        s_hit_prev = tui_rect_make(kx, ky, kw, 1);
        kx += kw + 1;
        kw = ls_key1_draw(sf, box, kx, ky, &dn, false);
        s_hit_next = tui_rect_make(kx, ky, kw, 1);
        kx += kw + 1;
    }
    const ls_btn_t close = { .label = "CLOSE" };
    const int cw = ls_key1_width(&close);
    const int cx = box.x + box.w - 2 - cw;
    ls_key1_draw(sf, box, cx, ky, &close, false);
    s_hit_close = tui_rect_make(cx, ky, cw, 1);
    if (cx - kx > 24)
        tui_put_str(sf, box, kx + 1, ky, ls_tr("type to filter"), dim);
}

#ifndef ESP_PLATFORM
/* The note, at most two lines of w, broken at a space. The row under it. */
static int draw_note(tui_surface *sf, tui_rect inner, int x, int y, int w)
{
    const int n = (int)strlen(s_note);
    int cut = n;
    if (n > w) {
        cut = w;
        while (cut > 0 && s_note[cut] != ' ') cut--;
        if (cut <= 0) cut = w;
    }
    char line[sizeof(s_note)];
    snprintf(line, sizeof(line), "%.*s", cut, s_note);
    const uint8_t warn = A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    tui_put_str(sf, inner, x, y++, line, warn);
    if (cut < n)
        tui_put_str(sf, inner, x, y++, s_note + cut + (s_note[cut] == ' '), warn);
    return y;
}

#endif

static bool same_group(int i, const char *name)
{
    return name && tray.group[i] && !strcmp(tray.group[i],name);
}

static int group_count(const char *name)
{
    int count = 0;
    for (int i=0; i<s_shown; ++i) count += same_group(s_order[i],name);
    return count;
}

/* Store only ordinals into the filtered list. No copies of labels, values
   or callbacks, including while live settings refresh behind a group. */
static void tray_view(void)
{
    const bool sections=tray.group[0] && group_count(tray.group[0])!=s_shown;
    const int idx = ls_picker_current();
    if (sections && tray.follow && idx>=0 && group_count(tray.group[idx])>1 &&
        (tray.cursor || (tray.options && tray.selected>=0)))
        tray.inside = tray.group[idx];
    tray.groups = sections && !tray.inside;
    tray.count = 0;
    for (int i=0; i<s_shown; ++i) {
        const int row = s_order[i];
        if (tray.inside && !same_group(row,tray.inside)) continue;
        if (tray.groups) {
            int k=0;
            while (k<tray.count && !same_group(s_order[tray.view[k]],tray.group[row])) ++k;
            if (k<tray.count) continue;
        }
        tray.view[tray.count++] = (uint8_t)i;
    }
}

static void tray_page(int page)
{
    if (page<0) page=0;
    if (page>=tray.pages) page=tray.pages-1;
    tray.page=page;
    s_top=tray.starts[page];
}

void ls_picker_swipe(int dx, int dy)
{
    if (!tray.panel || !tray.pages) return;
    if (!dx) {
        if (dy>0) ls_picker_close();
        return;
    }
    if (dx>0 && !tray.page && (s_on_back || tray.inside)) {
        go_back();
        return;
    }
    tray_page(tray.page+(dx<0?1:-1));
    if (tray.count) s_cur=tray.view[s_top];
    tray.follow=tray.cursor=false;
    s_free=true;
}

int ls_picker_tray_top(void)
{
    return tray.panel?tray.top:-1;
}

void ls_picker_pull(int dy, int finger, bool lift, int ch)
{
    if (!tray.panel || !tray.height || ch<=0) return;
    const int extent=tray.height*ch;
    if (!tray.dragging) {
        if (dy<10) return;
        tray.travel=0;
        tray.lit=true;
    }
    tray.dragging=!lift;
    tray.settling=lift;
    tray.pixels=ls_pull_depth(true,dy,extent);
    tray.finger=finger;
    tray.lit=ls_pull_lit(tray.lit,true,dy,extent);
    if (dy>tray.travel) tray.travel=dy<LS_PULL_TRAVEL?dy:LS_PULL_TRAVEL;
    if (lift) {
        tray.close_after=ls_pull_commit(true,dy,extent);
        tray.release_pixels=tray.pixels;
        tray.release_travel=tray.travel;
        tray.released=esp_timer_get_time();
    }
}

/* Keep the source text for filtering, keyboard focus and the full caption.
   Keep meaningful short names on small glass and units with numbers. */
static const char *short_word(const char *word, int width)
{
    static const char *const short_form[][2] = {
#include "ls_picker_words.inc"
    };
    if ((int)strlen(word)>width) {
        int lo=0, hi=(int)(sizeof(short_form)/sizeof(short_form[0]));
        while (lo<hi) {
            int mid=(lo+hi)/2, cmp=strcmp(word,short_form[mid][0]);
            if (!cmp) { word=short_form[mid][1]; break; }
            if (cmp<0) hi=mid;
            else lo=mid+1;
        }
    }
    return word;
}

static void key_word(char *out, const char *word, int width)
{
    word=short_word(word,width);
    int n=(int)strlen(word);
    if (n>width) {
        int whole=0;
        for (int i=1;i<=width;i++)
            if (strchr(" ,/(:",word[i])) whole=i;
        if (whole>0) {
            n=whole;
            if (n>2 && word[n-2]==' ' && word[n-1]=='a') n-=2;
        }
        else {
            /* An unbroken user name keeps both its distinguishing ends. */
            int left=width/2;
            snprintf(out,LS_PICKER_DETAIL,"%.*s~%s",left,word,word+n-(width-left-1));
            return;
        }
    }
    if (n<(int)strlen(word)) while (n && strchr(" ,/:",word[n-1])) --n;
    snprintf(out,LS_PICKER_DETAIL,"%.*s",n,word);
}

/* A name over two lines, broken at a space, when it fits that way. */
static bool name_lines(char *a, char *b, const char *name, int w)
{
    for (int i=w;i>0;i--) if (name[i]==' ' && (int)strlen(name+i+1)<=w) {
        snprintf(a,LS_PICKER_DETAIL,"%.*s",i,name);
        snprintf(b,LS_PICKER_DETAIL,"%s",name+i+1);
        return true;
    }
    return false;
}

/* The two lines of a key. True when both are the name. */
static bool key_lines(char *a, char *b, const char *name, const char *value, int w, int kind)
{
    if (w>=LS_PICKER_DETAIL) w=LS_PICKER_DETAIL-1;
    if (w<2) { a[0]=b[0]=0; return false; }
    if (!strncmp(name,"A point every",sizeof("A point every")-1)) {
        /* The square panel gets the unit with the value. The tall panels
           get it in the label. Use the same short unit on both. */
        const char *unit=strchr(name,',');
        unit=unit ? unit+1 : strchr(value,' ');
        if (unit) {
            const bool seconds=!strcmp(unit," seconds");
            const char *short_unit=seconds ? "s" : !strcmp(unit," feet") ? "ft" :
                                   !strcmp(unit," metres") ? "m" : NULL;
            if (short_unit) {
                key_word(a,seconds ? "TIME STEP" : "DIST STEP",w);
                snprintf(b,LS_PICKER_DETAIL,"%.*s %s",(int)strcspn(value," "),value,short_unit);
                return false;
            }
        }
    }
    /* A band is identified by both limits. If the channel pair
       fits, put it under the band and frequency. Otherwise give the
       frequency range its own line and keep the full band ID. */
    const char *mhz = strstr(value," MHz ");
    const char *band = strstr(name," / ");
    if (mhz && band && (int)strlen(value)>w) {
        const char *channels=strchr(mhz+5,' ');
        snprintf(a,LS_PICKER_DETAIL,"%s %.*s",band+3,(int)(mhz-value),value);
        if (channels && (int)strlen(a)<=w && (int)strlen(channels+1)<=w)
            snprintf(b,LS_PICKER_DETAIL,"%s",channels+1);
        else {
            key_word(a,band+3,w);
            snprintf(b,LS_PICKER_DETAIL,"%.*s",(int)(mhz-value),value);
        }
        return false;
    }
    if (!*value && kind==LS_PICK_OPEN) value=">";
    if (!strcmp(value,">") && (int)strlen(name)>w) value="";
    if (!strncmp(value,"[ON]",4)) value="on";
    else if (!strncmp(value,"[off]",5)) value="off";
    if (strstr(value," to ") && strstr(value," MHz")) {
        unsigned lo,hi;
        if (sscanf(value,"%u to %u MHz",&lo,&hi)==2) {
            key_word(a,name,w);
            snprintf(b,LS_PICKER_DETAIL,"%u-%u MHz",lo,hi);
            if ((int)strlen(b)>w) snprintf(b,LS_PICKER_DETAIL,"%u-%u",lo,hi);
            return false;
        }
    }
    if (!*value && (int)strlen(name)>w && name_lines(a,b,name,w)) return true;
    /* What is under an action or a list gives way to its whole name. */
    if (kind>=LS_PICK_OPEN && (int)strlen(short_word(name,w))>w && name_lines(a,b,name,w)) return true;
    key_word(a,name,w);
    /* Only a complete value or its explicit short form belongs here.
       Never apply the name fitter to a number, filename or help text. */
    value=short_word(value,w);
    const int n=(int)strlen(value);
    if (n<=w) snprintf(b,LS_PICKER_DETAIL,"%s",value);
    else if (n>4 && n-4<=w && !strcmp(value+n-4," MHz") &&
             (int)strspn(value,"0123456789.")==n-4)
        snprintf(b,LS_PICKER_DETAIL,"%.*s",n-4,value);
    else if (kind==LS_PICK_SET)   /* a name somebody typed */
        snprintf(b,LS_PICKER_DETAIL,"%.*s~%s",w/2,value,value+n-(w-w/2-1));
    else {
        b[0]=0;                   /* no room for it: the name may have both */
        if ((int)strlen(short_word(name,w))>w && name_lines(a,b,name,w)) return true;
    }
    return false;
}

/* A level is two columns wide. When that would leave one cell at the end
   of the row and the next key is a level too, it takes the cell. */
static int tray_span(int n, int left)
{
    const int i=s_order[tray.view[n]];
    if (s_stepper[i]!=STEP_NUMBER || tray.groups) return 1;
    const int next=n+1<tray.count?s_order[tray.view[n+1]]:-1;
    return left==3 && next>=0 && s_stepper[next]==STEP_NUMBER?3:2;
}

/* Lay the keys out in their own order, page by page. */
static void tray_pack(ls_tray_grid_t g, bool back)
{
    const int capacity=g.cols*g.rows;
    int slot=back, page=0;
    tray.starts[0]=0;
    for (int n=0;n<tray.count;n++) {
        int span=tray_span(n,g.cols-slot%g.cols);
        if (span>1 && slot%g.cols==g.cols-1) slot++;
        if (slot>=capacity) {
            tray.starts[++page]=n;
            slot=back;
            span=tray_span(n,g.cols-slot);
        }
        tray.slots[n]=slot;
        tray.spans[n]=span;
        slot+=span;
    }
    tray.pages=page+1;
    tray.starts[tray.pages]=tray.count;
    if (tray.follow) {
        for (int i=0;i<tray.count;i++) if (tray.view[i]==s_cur) {
            int at=0;
            while (tray.starts[at+1]<=i) at++;
            tray.page=at;
            break;
        }
        tray.follow=false;
    }
    tray_page(tray.page);
}

#ifdef LSSIM_AIR
/* What a row of a list that is not open would put on its key. */
static int s_room[2];
void ls_picker_trace_key(const char *name, const char *value, int kind, bool wide)
{
    char a[LS_PICKER_DETAIL], b[LS_PICKER_DETAIL];
    const int w=s_room[wide];
    if (!w) return;
    const bool both=key_lines(a,b,ls_tr(name),value,w,kind);
    printf("layout-face %d %d %d\t%s\t%s\t%s\t%s\n",w,kind,both,ls_tr(name),value,a,b);
}
#endif

/* Cells before - and after +: a key that starts or stops well inside a cell
   needs one more to keep them off its frame. */
static int level_edge(int split) { return 1+((split&15)>3 || (split>>4)>3); }

static void draw_tray(tui_surface *sf,tui_rect a)
{
    int cw, ch;
    ls_tui_geometry(NULL,NULL,&cw,&ch);
    if (cw<=0 || cw>15) cw=10;
    if (ch<=0) ch=17;
    const int available=a.h-1;
    ls_tray_grid_t g=ls_tray_grid(a.w,available);
    if (g.rows>2 && ls_tui_is_wide() && !ls_tui_is_square()) g.rows=2;
    tray_view();
    const bool back=s_on_back || tray.inside;
    const bool follow=tray.follow;
    tray_pack(g,back);
    /* Half the pixels of a square hold a third row, though half its cells
       do not: only the fringe stands above the middle. */
    if (tray.pages>1 && ls_tui_is_square() && g.rows==2 && g.head+3*g.key<=(sf->h+1)/2) {
        g.rows=3;
        tray.follow=follow;
        tray_pack(g,back);
    }
    if (tray.pages==1) g.rows=tray.count?tray.slots[tray.count-1]/g.cols+1:1;
    tray.height=ls_tray_height(g);
    const int extent=tray.height*ch;
    tray.top=a.y+a.h-tray.height-1;
    if (!tray.dragging && !tray.settling) {
        tray.pixels=extent;
        tray.travel=0;
    }
    if (tray.settling) {
        const int t=ls_pull_progress(esp_timer_get_time()-tray.released);
        tray.pixels=ls_pull_step(tray.release_pixels,tray.close_after?0:extent,t);
        tray.travel=ls_pull_step(tray.release_travel,0,t);
        if (t==256) {
            tray.settling=false;
            if (tray.close_after) { ls_picker_close(); return; }
        }
    }
    const int rows=tray.pixels/ch, shift=tray.pixels%ch;
    a.y+=a.h-rows;
    a.h=rows;
    /* The side camera insets the dock even below the lens. On the tight
       eight-column tray, use that clear space to add one cell per key. */
    tui_rect hole;
    if (g.cols==8 && a.x>=g.cols/2 && a.w+1==13*g.cols &&
        a.x+a.w+g.cols/2<=sf->w && ls_tui_cutout(&hole) && a.y>hole.y+hole.h) {
        a.x-=g.cols/2;
        a.w+=g.cols;
    }
    const tui_rect hem=tui_rect_make(a.x,a.y-1,a.w,rows+1);
    const int finger=tray.dragging||tray.settling?tray.finger:-1;
    ls_tui_slide_rows(hem,shift,finger,tray.travel,tray.lit,tray.page,tray.pages);
    if (!rows) return;
    ls_ink_unkeep(a);
    tui_fill(sf,a,' ',A(TUI_WHITE,TUI_BLACK));

    if (rows==tray.height) ls_tray_trace(a,g,tray.page,tray.pages);
#ifdef LSSIM_AIR
    s_room[0]=s_room[1]=99;
    for (int i=0;i<g.cols;i++) for (int s=0;s<2 && i+s<g.cols;s++) {
        int split;
        const tui_rect key=ls_tray_slot(a,g,i,s+1,&split);
        const int n=ls_key_capacity(key,split,cw)-s*2*(ls_tray_end_cells(cw)+level_edge(split));
        if (n<s_room[s]) s_room[s]=n;
    }
#endif
    s_hit_close=tui_rect_make(a.x,a.y,a.w,g.head);
    char title[96];
    const char *detail=s_note[0]?s_note:s_why;
    if (s_flen) snprintf(title,sizeof(title),"/%s",s_filter);
    else if (*detail) snprintf(title,sizeof(title),"%s",detail);
    else snprintf(title,sizeof(title),"%s%s%s",s_title,tray.inside?" > ":"",tray.inside?tray.inside:"");
    if (rows>=g.head) ls_tray_heading(sf,a,g.head,title,tray.page,tray.pages);
    if (back) {
        int split;
        tui_rect r=ls_tray_slot(a,g,0,1,&split);
        if (r.y<a.y+a.h) {
            ls_key_paint(sf,r,"BACK",NULL,TUI_GREEN|TUI_BRIGHT,false,"navigation",split);
            s_hit_back=r;
            s_hit_back_split=split;
#ifdef LSSIM_AIR
            if (rows==tray.height && getenv("LSSIM_LAYOUT"))
                printf("layout-cell 0 -1 %d 0 0 %d,%d\tBACK\t\tBACK\t\n",TUI_GREEN|TUI_BRIGHT,r.x,r.y);
#endif
        }
    }

    const int end=tray.starts[tray.page+1];
    s_nvis=end-s_top;
    const int selected=tray.selected;
    for (int k=s_top;k<end;k++) {
        const int oi=tray.view[k], i=s_order[oi], span=tray.spans[k];
        int split;
        const tui_rect key=ls_tray_slot(a,g,tray.slots[k],span,&split);
        if (key.y>=a.y+a.h) break;
        const char *name=s_label[i], *value=s_detail[i];
        uint8_t hue=ls_picker_hue((ls_pick_kind_t)tray.kind[i]);
        bool lit=(!tray.options && selected==i) || (tray.cursor && oi==s_cur);
        char number[24];
        const bool group=tray.groups && group_count(tray.group[i])>1;
        if (group) {
            name=tray.group[i];
            snprintf(number,sizeof(number),"%d >",group_count(name));
            value=number;
            hue=ls_picker_hue(LS_PICK_OPEN);
            lit=selected>=0 && selected<s_n && same_group(selected,name);
            if (lit && !tray.options) value=s_label[selected];
        } else if (tray.active[i] || (selected<0 && value_attr(value)==A(TUI_BLACK,TUI_GREEN|TUI_BRIGHT))) lit=true;
        if (s_off[i] && !group) { hue=DIM_FG; lit=false; }
        const int room=ls_key_capacity(key,split,cw);
        const int ends=span>1?ls_tray_end_cells(cw):0;
        const int edge=level_edge(split), taken=ends ? 2*(ends+edge) : 0;
        char first[LS_PICKER_DETAIL], second[LS_PICKER_DETAIL];
        const bool both=key_lines(first,second,name,value,room-taken,
                                 group || (tray.kind[i]==LS_PICK_SET && (!tray.options || s_off[i])) ?
                                 LS_PICK_INFO : tray.kind[i]);
        if (tray.options || tray.groups || s_docked) {
            for (char *c=first;*c;c++) if (*c>='a' && *c<='z') *c-='a'-'A';
            const bool numeric=strpbrk(second,"0123456789")!=NULL;
            for (char *c=second;*c;c++) {
                if (both) {
                    if (*c>='a' && *c<='z') *c-='a'-'A';
                } else if (!numeric) *c=lower(*c);
            }
        }
#ifdef LSSIM_AIR
        if (rows==tray.height) {
            ls_tray_value(name,both?"":value,second,room-taken);
            /* page slot, kind (-2 a group), hue, lit, two-line name, corner */
            if (getenv("LSSIM_LAYOUT"))
                printf("layout-cell %d %d %d %d %d %d,%d\t%s\t%s\t%s\t%s\n",tray.slots[k],group ? -2 : tray.kind[i],
                       hue,lit,both,key.x,key.y,name,value,first,second);
        }
#endif
        ls_key_paint(sf,key,first,second,hue,lit,"sheet",split);
        if (both) ls_key_one_ink(sf,key);
        const int hit=s_hit_rows++;
        s_hit_dec[hit]=(tui_rect){0};
        s_hit_inc[hit]=(tui_rect){0};
        if (ends && !s_off[i]) {
            const int y=key.y+(key.h-2)/2, h=2;
            tui_rect dec=tui_rect_make(key.x+edge,y,ends,h);
            tui_rect inc=tui_rect_make(key.x+key.w-edge-ends,y,ends,h);
            ls_tray_end(sf,dec,hue,'-',cw);
            ls_tray_end(sf,inc,hue,'+',cw);
            s_hit_dec[hit]=dec;
            s_hit_inc[hit]=inc;
        }
        s_hit_row[hit]=key;
        s_hit_split[hit]=split;
        s_hit_row_at[hit]=oi;
    }
#ifdef LSSIM_AIR
    if (getenv("LSSIM_LAYOUT")) {
        int oy;
        ls_tui_inset(NULL,&oy);
        printf("layout-erase %d,%d\n",oy+a.y*ch,a.h*ch);
        printf("layout-menu keys %d %d %d %d %d %d %d\n",
               tray.count,s_hit_rows,tray.pages,tray.depth+1+!!tray.inside,a.y,tray.page,s_top);
        for (int j=0;j<s_n;j++)
            printf("layout-entry %d\t%s\t%s\t%s\n",j,tray.group[j]?tray.group[j]:"",s_label[j],s_detail[j]);
        for (int j=0;j<s_hit_rows;j++) {
            const int i=s_order[s_hit_row_at[j]];
            const char *route=tray.groups && group_count(tray.group[i])>1?"group":
                              s_off[i]?"off":tray.kind[i]==LS_PICK_OPEN?"menu":
                              s_stepper[i]==STEP_WORD?"choice":s_stepper[i]?"level":"item";
            printf("layout-hit %d\nlayout-route %s\n",i,route);
        }
    }
#endif
}

void ls_picker_panel(tui_surface *sf, tui_rect area)
{
    if (!s_open || area.w < 16 || area.h < 7) return;
    s_hit_rows=0;
    s_hit_prev.w=s_hit_next.w=s_hit_close.w=s_hit_back.w=0;
    /* Voice has its own two-page selector on glass too. */
    if (s_form) { s_form->draw(sf,area); return; }
    if (ls_tui_compact()) {
        draw_compact(sf,area);
        return;
    }
    tray.panel=true;
    draw_tray(sf,s_docked ? s_dock : area);
}

#ifndef ESP_PLATFORM
/* The standalone, full-height list may include an instrument or a preview.
   The screen router always uses the panel above. */
void ls_picker_draw(tui_surface *sf, tui_rect area)
{
    if (!s_open || area.w < 16 || area.h < 7) return;
    if (s_form || ls_tui_compact() || s_docked || area.h<=sf->h/2 || ls_tui_is_square()) {
        ls_picker_panel(sf,area);
        return;
    }
    const uint8_t dim = A(DIM_FG, TUI_BLACK);
    s_hit_rows = 0;
    s_hit_prev.w = s_hit_next.w = s_hit_close.w = s_hit_back.w = 0;
#ifdef LSSIM_AIR
    /* Both full-width picker paths clear their rectangle. Retire only
       keys wholly behind it. A dock or custom form may be translucent. */
    if (!s_docked && getenv("LSSIM_LAYOUT")) {
        int ch,oy;
        ls_tui_geometry(NULL,NULL,NULL,&ch);
        ls_tui_inset(NULL,&oy);
        printf("layout-erase %d,%d\n",oy + area.y * ch,area.h * ch);
    }
#endif
    ls_ink_unkeep(area);                 /* over a scope the picker is still the scheme's */
    tui_fill(sf, area, ' ', A(TUI_WHITE, TUI_BLACK));
    ls_panel_box(sf, area, s_title, TUI_CYAN);

    bool side_header=s_header && area.w>=90 && s_shown>1;
    if(side_header) {
        s_header(sf,tui_rect_make(area.x+1,area.y+2,36,area.h-3));
        area.x+=38;area.w-=38;
    }
    /* --- what is being filtered on, when anything is ------------------- */
    int y = area.y + 1;
    if(s_header && !side_header && area.h>=24) {
        int hh=area.h-8-s_shown*8;
        if(hh<7)hh=7;
        if(hh>area.h-18)hh=area.h-18;
        s_header(sf,tui_rect_make(area.x+1,y,area.w-2,hh));
        y+=hh+1;
    }
    if (s_flen > 0) {
        char line[FILTER_MAX + 8];
        snprintf(line, sizeof(line), "/%s", s_filter);
        tui_put_str(sf, area, area.x + 2, y, line,
                    A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        char count[24];
        snprintf(count, sizeof(count), ls_tr("%d of %d"), s_shown, s_n);
        const int cn = (int)strlen(count);
        if (area.w - 2 - cn > (int)strlen(line) + 3)
            tui_put_str(sf, area, area.x + area.w - 2 - cn, y, count, dim);
        y++;
    }

    /* --- the note, at most two lines, broken at a space ---------------- */
    if (s_note[0] && s_flen == 0) {
        const tui_rect inner = tui_rect_make(area.x + 1, area.y + 1, area.w - 2, area.h - 2);
        y = draw_note(sf, inner, area.x + 2, y, area.w - 4);
    }

    /* --- the buttons, anchored to the bottom --------------------------- */
    /* A short landscape list has room for two columns of full keys. */
    const bool short_list = area.w >= 90 && area.h <= 16;
    const bool grid = s_docked || short_list;
    const int btn_h = area.h < 12 ? 3 : 4;
    const int btn_y = area.y + area.h - btn_h - (grid ? 0 : 1);
    tui_rect body = tui_rect_make(area.x + 1, y, area.w - 2, btn_y - y + (grid ? 1 : -1));

    if (s_preview) {
        tui_rect preview = body;
        if (body.w >= 90) {
            body.w -= 44;
            preview.x = body.x + body.w + 1;
            preview.w = 43;
            s_preview(sf, preview);
        } else if (body.h >= 40) {
            body.h -= 24;
            preview.y = body.y + body.h + 1;
            preview.h = 23;
            s_preview(sf, preview);
        }
    }
    const int across = grid && body.w >= 90 && s_shown > 1 ? 2 : 1;
    const int pitch = grid && body.h < 13 && !s_header ? 3 : s_header ? 6 : ROW_STEP;
    int nvis = grid ? (body.h - 1) / pitch * across : rows_visible(body.h);
    if (nvis > ROWS_MAX) nvis = ROWS_MAX;
    if (nvis <= 0) return;
    s_nvis = nvis;              /* what a page is worth, see page() */

    if (s_shown > nvis &&
        ls_drag_scroll(&s_drag, body, pitch / across, &s_top, s_shown, nvis)) s_free = true;
    if (!s_free) {
        if (s_cur < s_top) s_top = s_cur;
        if (s_cur >= s_top + nvis) s_top = s_cur - nvis + 1;
    }
    if (s_top > s_shown - nvis) s_top = s_shown - nvis;
    if (s_top < 0) s_top = 0;

    if (s_shown <= 0) {
        ls_panel_notice(sf, body, s_title,
                        s_why[0] ? s_why : "nothing here",
                        s_flen > 0 ? "BKSP clears the filter" : NULL);
    } else {
        int step = pitch;
        if (grid && nvis > 0) {
            step = (body.h - 1) / (nvis / across);
        } else if (!s_fixed_rows && s_shown < nvis) {
            step = (body.h - 1) / s_shown;
            if (step > 8) step = 8;
            if (step < (s_header?6:ROW_STEP)) step = s_header?6:ROW_STEP;
        }
        for (int i = 0; i < nvis && s_top + i < s_shown; i++) {
            int w = body.w / across;
            int x = body.x + (i % across) * (body.w - w);
            if (across == 2 && !(i % across) && s_top + i + 1 == s_shown) {
                /* Match the grid to within one cell and keep both margins equal. */
                w += (body.w - w) & 1;
                x = body.x + (body.w - w) / 2;
            }
            draw_row(sf, tui_rect_make(x, body.y + (i / across) * step, w, step + 1),
                     i, s_top + i, (s_top + i) == s_cur);
            if (grid) s_hit_row[i].h = step;  /* the shared border belongs to the next row */
        }
    }

    /* Paging exists for the thumb. The arrow keys are the same gesture for
       whoever has a keyboard, and neither is drawn when everything fits. */
    const bool paged = s_shown > nvis;

    if (paged) {
        char pos[28];
        int last = s_top + nvis;
        if (last > s_shown) last = s_shown;
        snprintf(pos, sizeof(pos), ls_tr(" %d-%d of %d "), s_top + 1, last, s_shown);
        const int pn = (int)strlen(pos);
        /* Right end of the top border, clear of the title on the left. */
        int end = area.x + area.w;
        tui_rect hole;
        if (ls_tui_cutout(&hole) && area.y >= hole.y && area.y < hole.y+hole.h &&
            hole.x > area.x + area.w/2 && hole.x < end) end=hole.x;
        if (end - area.x - 2 - pn > (int)strlen(s_title) + 4)
            tui_put_str(sf, area, end - 2 - pn, area.y, pos,
                        A(TUI_CYAN, TUI_BLACK));
    }
    /* Named for what they do. PAGE UP and PAGE DN move a page, and a button
       that says UP has to mean the thing the UP key means. BACK, on a list
       opened from another, comes first: it is the way out most wanted. */
    const char *names[4];
    tui_rect *hits[4];
    int n = 0;
    if (s_on_back) { names[n] = "< BACK"; hits[n++] = &s_hit_back; }
    if (paged) {
        names[n] = "PAGE UP"; hits[n++] = &s_hit_prev;
        names[n] = "PAGE DN"; hits[n++] = &s_hit_next;
    }
    names[n] = "CLOSE"; hits[n++] = &s_hit_close;
    const tui_rect bar = tui_rect_make(area.x+1, btn_y, area.w-2, btn_h);
    for (int i = 0; i < n; i++)
        draw_button(sf, bar, n, i, names[i], hits[i] == &s_hit_back, hits[i]);
}

#endif

/* ----------------------------------------------------------------- input -- */

static void move(int dz)
{
    if (s_shown <= 0) return;
    s_free = false;
    tray.follow = tray.cursor = true;
    s_cur += dz;
    if (s_cur < 0) s_cur = 0;
    if (s_cur >= s_shown) s_cur = s_shown - 1;
}

/* A page is a screenful, not four. */

static void page(int dir)
{
    if (s_shown <= 0) return;
    if (tray.panel) { ls_picker_swipe(-dir,0); return; }
    const int n = s_nvis > 1 ? s_nvis : 1;

    /* The WINDOW moves, and the cursor comes with it to the top of the new
       one. Moving the cursor by n instead looks equivalent and is not: the
       draw scrolls the list to the cursor, so a cursor landing one row past
       the bottom of the window scrolls it by exactly one row. That is a
       press of PAGE DN that advances the list by a single entry, which is
       the fault this was written to cure, wearing a different hat. */
    s_free = false;
    s_top += dir * n;
    if (s_top > s_shown - n) s_top = s_shown - n;
    if (s_top < 0) s_top = 0;

    s_cur = s_top;
    if (s_cur >= s_shown) s_cur = s_shown - 1;
}

bool ls_picker_key(ls_tk_t key, char ch)
{
    if (s_open && s_form) return s_form->key(key, ch);
    if (!s_open) return false;

    if (s_docked && (key == LS_TK_MENU || (key == LS_TK_CHAR && !s_flen && (ch == 'x' || ch == 'X')))) return false;
    if (key == LS_TK_CHAR) {
        /* Typing filters. This is the search a text field would have
           given, on the one input device that can spell - and it costs
           nothing on the days there is no keyboard, because a list nobody
           types at is just a list. */
        if (ch >= ' ' && ch < 127 && s_flen < FILTER_MAX) {
            s_filter[s_flen++] = ch;
            s_filter[s_flen] = 0;
            refilter();
        }
        return true;
    }
    /* On a level, LEFT and RIGHT are its < and >; elsewhere they page. */
    const bool level = s_cur >= 0 && s_cur < s_shown && s_stepper[s_order[s_cur]];
    switch (key) {
    case LS_TK_UP:    move(-1); return true;
    case LS_TK_DOWN:  move(1);  return true;
    case LS_TK_LEFT:  if (level) step(s_cur, -1); else if(s_navigate) s_navigate(s_order[s_cur],-1); else page(-1); return true;
    case LS_TK_RIGHT: if (level) step(s_cur, 1);  else if(s_navigate) s_navigate(s_order[s_cur],1); else page(1); return true;
    case LS_TK_ENTER: accept();  return true;
    case LS_TK_ESC:   go_back(); return true;
    case LS_TK_PGUP:  page(-1);  return true;
    case LS_TK_PGDN:  page(1);   return true;
    case LS_TK_BACKSPACE:
        if (s_flen > 0) { s_filter[--s_flen] = 0; refilter(); }
        else go_back();
        return true;
    default: return true;
    }
}

static bool in(tui_rect r, int col, int row)
{
    return r.w > 0 && col >= r.x && col < r.x + r.w &&
           row >= r.y && row < r.y + r.h;
}

bool ls_picker_touch(int col, int row)
{
    if (s_open && s_form) return s_form->touch(col, row);
    if (!s_open) return false;

    if (tray.panel && (tray.dragging || tray.settling)) return true;
    int cw=10, ch=17;
    ls_tui_geometry(NULL,NULL,&cw,&ch);
    if (cw<=0) cw=10;
    if (ch<=0) ch=17;
    int x=col*cw+cw/2,y=row*ch+ch/2,x0=x,y0=y;
    ls_tui_touch_tap_px(&x0,&y0,&x,&y);
    if (ls_drag_scroll_tap_is_lift(&s_drag)) return true;
    if (in(s_hit_back,col,row) &&
        (!tray.panel || (ls_tray_face_hit(s_hit_back,s_hit_back_split,x0,y0,cw,ch) &&
                         ls_tray_face_hit(s_hit_back,s_hit_back_split,x,y,cw,ch)))) {
        go_back();
        return true;
    }
    if (in(s_hit_prev, col, row))  { page(-1); return true; }
    if (in(s_hit_next, col, row))  { page(1);  return true; }
    if ((tray.panel && row<s_hit_close.y) || in(s_hit_close,col,row) ||
        (tray.panel && y>=(s_hit_close.y+tray.height)*ch-8)) {
        ls_picker_close();
        return true;
    }

    for (int i = 0; i < s_hit_rows; i++) {
        if (!in(s_hit_row[i],col,row)) continue;
        if (tray.panel) {
            const tui_rect r=s_hit_row[i];
            if (!ls_tray_face_hit(r,s_hit_split[i],x0,y0,cw,ch) ||
                !ls_tray_face_hit(r,s_hit_split[i],x,y,cw,ch)) continue;
        }
        /* A level's arrows step it and leave the list up. */
        const int dir = in(s_hit_dec[i], col, row) ? -1
                      : in(s_hit_inc[i], col, row) ? 1 : 0;
        if (dir) {
            s_cur = s_hit_row_at[i];
            step(s_cur, dir);
            return true;
        }
        /* One tap, not two.

           A tap that only moved a selection would need a second tap on a
           GO button somewhere else, and the row was already under the
           thumb. The cursor moves too, so a keyboard user's idea of where
           they are does not jump behind their back. */
        s_cur = s_hit_row_at[i];
        if (tray.panel) {
            int idx = s_order[s_cur];
            if (tray.groups && group_count(tray.group[idx]) > 1) {
                tray.inside = tray.group[idx];
                s_top = tray.page = 0;
                tray.follow = true;
                s_free = false;
                if (tray.selected>=0 && tray.selected<s_n && same_group(tray.selected,tray.inside))
                    ls_picker_select(tray.selected);
                s_hit_rows = 0;
                return true;
            }
            if (s_off[idx]) return true;
        }
        accept();
        return true;
    }

    return true;
}
