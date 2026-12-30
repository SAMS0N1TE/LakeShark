#include "tui_core.h"

#include <stdio.h>
#include <string.h>

#include "tui_cyr.h"

tui_stroke_hook_fn tui_stroke_hook;

/* --- geometry --- */

tui_rect tui_rect_make(int x, int y, int w, int h) {
    tui_rect r = {x, y, w, h};
    return r;
}

bool tui_rect_empty(tui_rect r) {
    return r.w <= 0 || r.h <= 0;
}

tui_rect tui_rect_intersect(tui_rect a, tui_rect b) {
    int x1 = a.x > b.x ? a.x : b.x;
    int y1 = a.y > b.y ? a.y : b.y;
    int ax2 = a.x + a.w, bx2 = b.x + b.w;
    int ay2 = a.y + a.h, by2 = b.y + b.h;
    int x2 = ax2 < bx2 ? ax2 : bx2;
    int y2 = ay2 < by2 ? ay2 : by2;
    tui_rect r = {x1, y1, x2 - x1, y2 - y1};
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

bool tui_rect_contains(tui_rect r, int x, int y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

/* --- surface --- */

void tui_surface_setup(tui_surface *s, tui_cell *back, tui_cell *front,
                       int w, int h) {
    s->w = w;
    s->h = h;
    s->back = back;
    s->front = front;
    s->cursor_x = 0;
    s->cursor_y = 0;
    s->cursor_visible = false;
    s->shown_cursor_visible = -1;
    s->shown_attr = -1;
    /* ch=0 never appears in a drawn frame, so the first present diffs 100% */
    memset(front, 0, (size_t)w * (size_t)h * sizeof(tui_cell));
    memset(back, 0, (size_t)w * (size_t)h * sizeof(tui_cell));
}

tui_rect tui_surface_rect(const tui_surface *s) {
    return tui_rect_make(0, 0, s->w, s->h);
}

void tui_frame_begin(tui_surface *s) {
    tui_stroke_hook_fn hook=__atomic_load_n(&tui_stroke_hook,__ATOMIC_ACQUIRE);
    if (hook) hook(0, s, tui_surface_rect(s), 0, 0, 0, 0, 0, 0, 0);
    tui_cell blank = {' ', TUI_DEFAULT_ATTR};
    int n = s->w * s->h;
    for (int i = 0; i < n; i++)
        s->back[i] = blank;
}

/* --- primitives --- */

static tui_rect clip_to_surface(const tui_surface *s, tui_rect clip) {
    return tui_rect_intersect(clip, tui_rect_make(0, 0, s->w, s->h));
}

void tui_put_char(tui_surface *s, tui_rect clip, int x, int y, char ch,
                  uint8_t attr) {
    /* The clip, the surface and the point, tested without building the
       intersection: this is called for every cell of every line and fill. */
    if (x < clip.x || y < clip.y || x >= clip.x + clip.w || y >= clip.y + clip.h ||
        x < 0 || y < 0 || x >= s->w || y >= s->h)
        return;
    tui_cell *cell = &s->back[y * s->w + x];
    cell->ch = ch;
    cell->attr = attr; cell->face = 0;
}

/* Base letters for U+00C0..U+017F (Latin-1 letters and Latin Extended-A),
   which covers Polish and most European alphabets in one cell each. */
static const char FOLD_C0_17F[] =
    "AAAAAAACEEEEIIII" "DNOOOOOxOUUUUYTs"   /* U+00C0 */
    "aaaaaaaceeeeiiii" "dnooooo/ouuuuyty"   /* U+00E0 */
    "AaAaAaCcCcCcCcDd" "DdEeEeEeEeEeGgGg"   /* U+0100 */
    "GgGgHhHhIiIiIiIi" "IiIiJjKkkLlLlLlL"   /* U+0120 */
    "lLlNnNnNnnNnOoOo" "OoOoRrRrRrSsSsSs"   /* U+0140 */
    "SsTtTtTtUuUuUuUu" "UuUuWwYyYZzZzZzs";  /* U+0160 */

char tui_fold_codepoint(uint32_t cp) {
    if (cp < 0x80)
        return (char)cp;
    if (cp >= 0xC0 && cp <= 0x17F)
        return FOLD_C0_17F[cp - 0xC0];
    switch (cp) {
    case 0xA0:                       return ' ';  /* no-break space */
    case 0xB0:                       return 'o';  /* degree */
    case 0x2010: case 0x2011:
    case 0x2012: case 0x2013:
    case 0x2014: case 0x2212:        return '-';
    case 0x2018: case 0x2019:
    case 0x201A: case 0x2032:        return '\'';
    case 0x201C: case 0x201D:
    case 0x201E: case 0x2033:        return '"';
    case 0x2022: case 0x00B7:        return '*';
    case 0x2026:                     return '.';
    default:                         return '?';
    }
}

/* Cyrillic, the one script beyond Latin the cells can draw: the byte its
   cell holds (tui_cyr.h), or 0 for any other codepoint. The Ukrainian
   apostrophe is the ASCII one. */
static char cyr_cell(uint32_t cp) {
    if (cp == 0x2BC)
        return '\'';
    if (cp < TUI_CYR_MAP[0].cp ||
        cp > TUI_CYR_MAP[sizeof(TUI_CYR_MAP) / sizeof(TUI_CYR_MAP[0]) - 1].cp)
        return 0;
    int lo = 0, hi = (int)(sizeof(TUI_CYR_MAP) / sizeof(TUI_CYR_MAP[0])) - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (TUI_CYR_MAP[mid].cp == cp)
            return (char)TUI_CYR_MAP[mid].byte;
        if (TUI_CYR_MAP[mid].cp < cp)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return 0;
}

char tui_cell_codepoint_byte(uint32_t cp) {
    const char c = cyr_cell(cp);
    return c ? c : tui_fold_codepoint(cp);
}

int tui_cyr_slot(int ch) {
    /* A byte stored through a signed char reads back negative on hosts
       where char is signed. */
    if (ch < 0 && ch >= -128)
        ch &= 0xFF;
    if (ch < 0 || ch > 0xFF)
        return -1;
    return TUI_CYR_SLOT_OF[ch];
}

uint32_t tui_cyr_slot_codepoint(int slot) {
    return slot >= 0 && slot < TUI_CYR_SLOTS ? TUI_CYR_SLOT_CP[slot] : 0;
}

/* One UTF-8 character at *p decoded, or 0 with *p untouched when the bytes
   there are not a complete sequence. */
static uint32_t utf8_take(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    const unsigned char b = s[0];
    int n;
    uint32_t cp;
    if (b >= 0xC2 && b <= 0xDF)      { n = 1; cp = b & 0x1F; }
    else if (b >= 0xE0 && b <= 0xEF) { n = 2; cp = b & 0x0F; }
    else if (b >= 0xF0 && b <= 0xF4) { n = 3; cp = b & 0x07; }
    else return 0;
    for (int i = 1; i <= n; i++) {
        if ((s[i] & 0xC0) != 0x80)
            return 0;
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *p += n + 1;
    return cp;
}

size_t tui_utf8_to_cells(char *dst, size_t cap, const char *src) {
    size_t n = 0;
    if (!cap)
        return 0;
    while (*src && n + 1 < cap) {
        const uint32_t cp = utf8_take(&src);
        dst[n++] = cp ? tui_cell_codepoint_byte(cp) : *src++;
    }
    dst[n] = 0;
    return n;
}

char tui_utf8_fold(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    const unsigned char b = s[0];
    if (b < 0x80) {
        *p += 1;
        return (char)b;
    }
    int n;
    uint32_t cp;
    if (b >= 0xC2 && b <= 0xDF)      { n = 1; cp = b & 0x1F; }
    else if (b >= 0xE0 && b <= 0xEF) { n = 2; cp = b & 0x0F; }
    else if (b >= 0xF0 && b <= 0xF4) { n = 3; cp = b & 0x07; }
    else {
        /* A stray continuation byte, or not UTF-8 at all. */
        *p += 1;
        return '?';
    }
    for (int i = 1; i <= n; i++) {
        /* A NUL is not a continuation byte, so a cut-off sequence stops
           here instead of running past the end of the string. */
        if ((s[i] & 0xC0) != 0x80) {
            *p += i;
            return '?';
        }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *p += n + 1;
    return tui_fold_codepoint(cp);
}

void tui_utf8_fold_str(char *s) {
    const char *r = s;
    char *w = s;
    while (*r) {
        /* A letter cut off by a fixed-size buffer upstream (map labels are
           truncated by bytes) is dropped rather than shown as '?'. */
        const unsigned char b = (unsigned char)*r;
        const int need = (b >= 0xF0 && b <= 0xF4) ? 3
                       : (b >= 0xE0 && b <= 0xEF) ? 2
                       : (b >= 0xC2 && b <= 0xDF) ? 1 : 0;
        int k = 1;
        while (k <= need && ((unsigned char)r[k] & 0xC0) == 0x80)
            k++;
        if (k <= need && r[k] == 0)
            break;
        /* One byte out for at least one in, so the write never overtakes
           the read. */
        *w++ = tui_utf8_fold(&r);
    }
    *w = 0;
}

/* The cell tui_put_str draws at *p. A complete UTF-8 sequence folds to one
   cell; any other byte is drawn as it is, because the TUI's own glyphs
   (quadrants, shades, traces, sextants: see ls_tui.h) are the bytes
   0x80..0xFF. Never reads past a NUL. */
static char put_str_cell(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    const unsigned char b = s[0];
    if (b < 0x80) {
        ++*p;
        return (char)b;
    }
    int n = (b >= 0xC2 && b <= 0xDF) ? 1
          : (b >= 0xE0 && b <= 0xEF) ? 2
          : (b >= 0xF0 && b <= 0xF4) ? 3 : 0;
    for (int i = 1; i <= n; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            n = 0;
            break;
        }
    }
    if (!n) {
        *p += 1;
        return (char)b;
    }
    /* Cyrillic has cells of its own; everything else folds as before. */
    const char *q = *p;
    const char c = cyr_cell(utf8_take(&q));
    if (c) {
        *p = q;
        return c;
    }
    return tui_utf8_fold(p);
}

char tui_str_cell(const char **p) {
    return put_str_cell(p);
}

int tui_utf8_cells(const char *str, size_t n) {
    const char *end = str + n;
    int cells = 0;
    while (str < end && *str) {
        (void)put_str_cell(&str);
        cells++;
    }
    return cells;
}

void tui_put_str(tui_surface *s, tui_rect clip, int x, int y, const char *str,
                 uint8_t attr) {
    tui_rect c = clip_to_surface(s, clip);
    if (tui_rect_empty(c) || y < c.y || y >= c.y + c.h)
        return;
    const int end = c.x + c.w;
    while (x < c.x && *str) {
        (void)put_str_cell(&str);
        ++x;
    }
    if (x >= end || !*str) return;
    tui_cell *cell = s->back + y * s->w + x;
    const tui_cell *last = cell + (end - x);
    for (; cell < last && *str; cell++)
        *cell = (tui_cell){.ch = put_str_cell(&str), .attr = attr};
}

void tui_fill(tui_surface *s, tui_rect r, char ch, uint8_t attr) {
    tui_rect c = clip_to_surface(s, r);
    if (c.w <= 0) return;
    const tui_cell fill = {.ch = ch, .attr = attr};
    for (int y = c.y; y < c.y + c.h; y++) {
        tui_cell *row = &s->back[y * s->w + c.x];
        for (int x = 0; x < c.w; x++) row[x] = fill;
    }
}

void tui_hline(tui_surface *s, tui_rect clip, int x, int y, int len, char ch,
               uint8_t attr) {
    /* Clipped once, then written straight into the row. */
    const tui_rect c = clip_to_surface(s, clip);
    if (y < c.y || y >= c.y + c.h) return;
    int x0 = x < c.x ? c.x : x;
    int x1 = x + len < c.x + c.w ? x + len : c.x + c.w;
    if (x1 <= x0) return;
    tui_cell *row = &s->back[y * s->w];
    for (; x0 < x1; x0++) { row[x0].ch = ch; row[x0].attr = attr; row[x0].face = 0; }
}

void tui_vline(tui_surface *s, tui_rect clip, int x, int y, int len, char ch,
               uint8_t attr) {
    const tui_rect c = clip_to_surface(s, clip);
    if (x < c.x || x >= c.x + c.w) return;
    int y0 = y < c.y ? c.y : y;
    int y1 = y + len < c.y + c.h ? y + len : c.y + c.h;
    for (; y0 < y1; y0++) {
        tui_cell *cell = &s->back[y0 * s->w + x];
        cell->ch = ch; cell->attr = attr; cell->face = 0;
    }
}

void tui_box(tui_surface *s, tui_rect r, const char *title, uint8_t attr) {
    if (r.w < 2 || r.h < 2)
        return;
    tui_rect clip = tui_surface_rect(s);
    int x2 = r.x + r.w - 1, y2 = r.y + r.h - 1;
    tui_hline(s, clip, r.x + 1, r.y, r.w - 2, '-', attr);
    tui_hline(s, clip, r.x + 1, y2, r.w - 2, '-', attr);
    tui_vline(s, clip, r.x, r.y + 1, r.h - 2, '|', attr);
    tui_vline(s, clip, x2, r.y + 1, r.h - 2, '|', attr);
    tui_put_char(s, clip, r.x, r.y, '+', attr);
    tui_put_char(s, clip, x2, r.y, '+', attr);
    tui_put_char(s, clip, r.x, y2, '+', attr);
    tui_put_char(s, clip, x2, y2, '+', attr);
    if (title && title[0] && r.w >= 4) {
        /* " title " centered-ish on the top edge, clipped to the edge */
        tui_rect edge = tui_rect_make(r.x + 1, r.y, r.w - 2, 1);
        edge = tui_rect_intersect(edge, clip);
        int len = (int)strlen(title);
        tui_put_str(s, edge, r.x + 2, r.y, " ", attr);
        tui_put_str(s, edge, r.x + 3, r.y, title, attr);
        tui_put_str(s, edge, r.x + 3 + len, r.y, " ", attr);
    }
}

void tui_cursor_set(tui_surface *s, int x, int y, bool visible) {
    s->cursor_x = x;
    s->cursor_y = y;
    s->cursor_visible = visible;
}

/* --- diff renderer --- */

typedef struct {
    tui_out_fn out;
    void *ctx;
    size_t total;
} emit_state;

static void emit(emit_state *e, const char *bytes, size_t n) {
    e->out(e->ctx, bytes, n);
    e->total += n;
}

static void emit_str(emit_state *e, const char *s) {
    emit(e, s, strlen(s));
}

static void emit_move(emit_state *e, int x, int y) {
    char buf[24];
    int n = snprintf(buf, sizeof(buf), "\x1b[%d;%dH", y + 1, x + 1);
    emit(e, buf, (size_t)n);
}

static void emit_sgr(emit_state *e, uint8_t attr) {
    int fg = TUI_ATTR_FG(attr), bg = TUI_ATTR_BG(attr);
    int fgc = (fg & TUI_BRIGHT) ? 90 + (fg & 7) : 30 + fg;
    int bgc = (bg & TUI_BRIGHT) ? 100 + (bg & 7) : 40 + bg;
    /* Emit fg and bg as two single-parameter SGR sequences rather than one
     * combined "ESC[fg;bgm". The ESP32 breezy_term vterm firmware only honors
     * the first parameter of a multi-param SGR, so a combined code drops the
     * background (wrong colors). Every reference app that works on-device
     * (file-mgr, plasma, vi) emits single-parameter codes. */
    char buf[24];
    int n = snprintf(buf, sizeof(buf), "\x1b[%dm\x1b[%dm", fgc, bgc);
    emit(e, buf, (size_t)n);
}

size_t tui_surface_present(tui_surface *s, tui_out_fn out, void *ctx) {
    emit_state e = {out, ctx, 0};
    int cur_attr = s->shown_attr; /* SGR persists across frames */
    int cx = -2, cy = -2; /* terminal cursor position; -2 = unknown */

    for (int y = 0; y < s->h; y++) {
        for (int x = 0; x < s->w; x++) {
            /* Never write the bottom-right cell: on some terminals (e.g. the
             * ESP32 vterm in breezybox) filling the last column of the last
             * row triggers an auto-scroll. Leaving it untouched costs one
             * corner cell and avoids the scroll. */
            if (x == s->w - 1 && y == s->h - 1)
                continue;
            int i = y * s->w + x;
            tui_cell b = s->back[i];
            if (b.face & TUI_FACE) b.attr = TUI_ATTR_FG(b.attr);
            if (b.ch == s->front[i].ch && b.attr == s->front[i].attr)
                continue;
            if (x != cx || y != cy)
                emit_move(&e, x, y);
            if (b.attr != cur_attr) {
                emit_sgr(&e, b.attr);
                cur_attr = b.attr;
            }
            if(b.ch>=0x2800 && b.ch<=0x28ff) {
                char utf[3]={(char)(0xe0|(b.ch>>12)),(char)(0x80|((b.ch>>6)&63)),(char)(0x80|(b.ch&63))};
                emit(&e,utf,3);
            } else { char byte=(char)b.ch; emit(&e,&byte,1); }
            cx = x + 1;
            cy = y;
            s->front[i] = b;
        }
    }

    if (s->cursor_visible) {
        emit_move(&e, s->cursor_x, s->cursor_y);
        if (s->shown_cursor_visible != 1)
            emit_str(&e, "\x1b[?25h");
    } else if (s->shown_cursor_visible != 0) {
        emit_str(&e, "\x1b[?25l");
    }
    s->shown_cursor_visible = s->cursor_visible ? 1 : 0;
    s->shown_attr = cur_attr;

    return e.total;
}
