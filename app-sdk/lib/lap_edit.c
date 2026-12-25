/* See lap_edit.h. The keyboard has the layout of the board's own dock
   (components/apps/tui/ls_keydock.c). */
#include "lap_edit.h"
#include <string.h>

enum { LOWER, UPPER, SYM, MORE, LAYERS };
static const char ROW0[LAYERS][11] = { "qwertyuiop", "QWERTYUIOP", "1234567890", "[]{}<>\\^|`" };
static const char ROW1[LAYERS][11] = { "asdfghjkl.", "ASDFGHJKL?", "@#$%&*()-_", "0123456789" };
static const char ROW2[LAYERS][9]  = { "zxcvbnm,",   "ZXCVBNM!",   "+=/:;'\"~",   ".,!?:;\"'" };
/* 0-9 the first row, 10-19 the second, then the third and the last. */
enum { S_SHIFT = 20, S_DEL = 29, S_LAYER, S_LEFT, S_RIGHT, S_SPACE, S_UP, S_DOWN, S_ENTER, SLOTS };
enum { COLS = 10, KEY_MIN = 3, KEY_MAX = 6, TEXT_MIN = 6 };

static bool reading(const lap_edit_t *e) { return (e->flags & LAP_EDIT_READ) != 0; }

void lap_edit_init(lap_edit_t *e, char *text, int cap, const char *initial)
{
    const unsigned flags = e->flags;
    memset(e, 0, sizeof(*e));
    e->flags = flags;
    e->keyboard = true;
    if (initial == text && text && cap > 0) {          /* what is already there */
        e->buf.text = text;
        e->buf.cap = cap;
        e->buf.want_col = -1;
        text[cap - 1] = 0;
        e->buf.len = (int)strlen(text);
    } else ls_textbuf_init(&e->buf, text, cap, initial);
    e->buf.cursor = e->buf.len;
    e->layer = e->buf.len ? LOWER : UPPER;
    e->once = e->layer == UPPER;
}

/* ---- the text ---- */

static int wrap_w(const lap_edit_t *e) { return e->w > 2 ? e->w - 1 : e->w; }   /* the last column is the bar's */

void lap_edit_draw(lap_edit_t *e, int x, int y, int w, int h, uint8_t attr)
{
    e->x = (int16_t)x; e->y = (int16_t)y; e->w = (int16_t)w; e->h = (int16_t)h;
    if (w < 4 || h < 1 || !e->buf.text) { e->w = e->h = 0; return; }
    const ls_textbuf_t *b = &e->buf;
    const int tw = wrap_w(e), total = ls_textbuf_rows(b, tw);
    if (!e->free_scroll) ls_textbuf_keep_visible(&e->buf, tw, h);
    if (e->buf.scroll > total - h) e->buf.scroll = total - h;
    if (e->buf.scroll < 0) e->buf.scroll = 0;
    lap_fill(x, y, w, h, ' ', attr);
    int start = ls_textbuf_row_start(b, tw, b->scroll);
    for (int r = 0; r < h && start <= b->len; r++) {
        int end;
        const int next = ls_textbuf_line(b->text, b->len, start, tw - 1, &end);
        for (int i = start; i < end; i++) lap_put_cell(x + i - start, y + r, b->text[i], attr);
        if (next == start || (next >= b->len && end >= b->len)) break;
        start = next;
    }
    if (!reading(e)) {
        int row, col;
        ls_textbuf_locate(b, tw, &row, &col);
        if (row >= b->scroll && row < b->scroll + h) {
            const char under = b->cursor < b->len && b->text[b->cursor] != '\n' ? b->text[b->cursor] : ' ';
            lap_put_cell(x + col, y + row - b->scroll, under, LAP_ATTR(LAP_BLACK, LAP_GREEN | LAP_BRIGHT));
        }
    }
    if (total > h) {
        int size = h * h / total, at;
        if (size < 1) size = 1;
        at = (h - size) * b->scroll / (total - h);
        lap_vline(x + w - 1, y, h, ':', (uint8_t)((attr & 0xf0) | LAP_BLACK | LAP_BRIGHT));
        lap_vline(x + w - 1, y + at, size, '#', (uint8_t)((attr & 0xf0) | LAP_CYAN));
    }
}

bool lap_edit_type(lap_edit_t *e, const char *s)
{
    if (reading(e) || ((e->flags & LAP_EDIT_ONE_LINE) && strchr(s, '\n'))) return false;
    e->free_scroll = false;
    const bool ok = ls_textbuf_insert(&e->buf, s);
    e->full = !ok;
    return ok;
}

static bool apply(lap_edit_t *e, lap_key_t k, char ch)
{
    static const struct { uint8_t key, how; } MOVE[] = {
        { LAP_KEY_LEFT, LS_TB_LEFT }, { LAP_KEY_RIGHT, LS_TB_RIGHT }, { LAP_KEY_UP, LS_TB_UP }, { LAP_KEY_DOWN, LS_TB_DOWN },
        { LAP_KEY_HOME, LS_TB_HOME }, { LAP_KEY_END, LS_TB_END }, { LAP_KEY_PGUP, LS_TB_PAGE_UP }, { LAP_KEY_PGDN, LS_TB_PAGE_DOWN },
    };
    const int w = e->w > 0 ? wrap_w(e) : 40, h = e->h > 0 ? e->h : 10;
    if (k == LAP_KEY_WHEEL_UP || k == LAP_KEY_WHEEL_DOWN || (reading(e) && (k == LAP_KEY_UP || k == LAP_KEY_DOWN))) {
        const int to = e->buf.scroll + (k == LAP_KEY_WHEEL_UP ? -3 : k == LAP_KEY_WHEEL_DOWN ? 3 : k == LAP_KEY_UP ? -1 : 1);
        const int last = ls_textbuf_rows(&e->buf, w) - h;
        e->buf.scroll = to > last ? (last > 0 ? last : 0) : to < 0 ? 0 : to;
        e->free_scroll = true;
        return true;
    }
    if (reading(e)) return false;
    char one[2] = { ch, 0 };
    switch (k) {
    case LAP_KEY_CHAR: if (ch < 0x20 || ch >= 0x7f) return false; (void)lap_edit_type(e, one); return true;
    case LAP_KEY_ENTER: if (e->flags & LAP_EDIT_ONE_LINE) return false; (void)lap_edit_type(e, "\n"); return true;
    case LAP_KEY_BACKSPACE: (void)ls_textbuf_backspace(&e->buf); e->full = e->free_scroll = false; return true;
    case LAP_KEY_DELETE: (void)ls_textbuf_delete(&e->buf); e->full = e->free_scroll = false; return true;
    default: break;
    }
    for (unsigned i = 0; i < sizeof(MOVE) / sizeof(MOVE[0]); i++)
        if (MOVE[i].key == k) {
            ls_textbuf_move(&e->buf, (ls_textbuf_move_t)MOVE[i].how, w, h);
            e->free_scroll = false;
            return true;
        }
    return false;
}

bool lap_edit_key(lap_edit_t *e, lap_key_t k, char ch)
{
    const bool used = apply(e, k, ch);
    if (used && k == LAP_KEY_CHAR) e->typed = true;
    return used;
}

/* ---- the keyboard ---- */

int lap_edit_keyboard_rows(const lap_edit_t *e, int w, int h)
{
    if (!e->keyboard || e->typed || reading(e) || w < COLS * 3) return 0;
    int k = h * 45 / 100 / 4;                           /* up to about 45 % of the space */
    if (k < KEY_MIN) k = KEY_MIN;
    if (k > KEY_MAX) k = KEY_MAX;
    while (k >= KEY_MIN && h - k * 4 < TEXT_MIN) k--;
    return k < KEY_MIN ? 0 : k * 4;
}

/* Columns u0 to u1 of ten, spread so the last key ends flush. */
static void span(const lap_edit_t *e, int slot, int *x, int *w, int *row)
{
    static const uint8_t LAST[][2] = { {0, 1}, {1, 2}, {2, 3}, {3, 7}, {7, 8}, {8, 9}, {9, 10} };
    int u0, u1;
    if (slot >= S_LAYER) { u0 = LAST[slot - S_LAYER][0]; u1 = LAST[slot - S_LAYER][1]; *row = 3; }
    else { u0 = slot % COLS; u1 = u0 + 1; *row = slot / COLS; }
    *x = e->kx + u0 * e->kw / COLS;
    *w = e->kx + u1 * e->kw / COLS - *x;
}

void lap_edit_keyboard(lap_edit_t *e, int x, int y, int w, int rows)
{
    e->krow = (int16_t)(rows / 4);
    e->kx = (int16_t)x; e->ky = (int16_t)y; e->kw = (int16_t)w;
    if (e->krow < KEY_MIN || w < COLS * 3) { e->krow = 0; return; }
    lap_fill(x, y, w, rows, ' ', LAP_ATTR(LAP_WHITE, LAP_BLACK));
    for (int s = 0; s < SLOTS; s++) {
        int kx, kw, r;
        span(e, s, &kx, &kw, &r);
        const char *word = NULL;
        char one[2] = { s < 10 ? ROW0[e->layer][s] : s < 20 ? ROW1[e->layer][s - 10] : s > S_SHIFT && s < S_DEL ? ROW2[e->layer][s - 21] : 0, 0 };
        uint8_t hue = LAP_CYAN;
        bool lit = false;
        switch (s) {
        case S_SHIFT: word = e->layer == MORE ? "2/2" : e->layer == SYM ? "1/2" : e->layer == LOWER ? "shf" : e->once ? "Shf" : "CAP";
                      hue = LAP_YELLOW; lit = e->layer == UPPER; break;
        case S_DEL:   word = "DEL"; hue = LAP_RED; break;
        case S_LAYER: word = e->layer >= SYM ? "ABC" : "123"; hue = LAP_YELLOW; lit = e->layer >= SYM; break;
        case S_LEFT:  word = "<"; hue = LAP_BLUE; break;
        case S_RIGHT: word = ">"; hue = LAP_BLUE; break;
        case S_UP:    word = "^"; hue = LAP_BLUE; break;
        case S_DOWN:  word = "v"; hue = LAP_BLUE; break;
        case S_SPACE: word = "SPACE"; break;
        case S_ENTER: word = "RET"; hue = LAP_GREEN; break;
        default: word = one; break;
        }
        const bool hit = e->flash_frames && e->flash == s;
        const int ky = y + r * e->krow, kh = e->krow - 1, len = (int)strlen(word), at = kx + (kw - 1 - len) / 2;
        lap_fill(kx, ky, kw - 1, kh, hit ? LAP_SHADE_75 : lit ? LAP_SHADE_50 : LAP_SHADE_25,
                 LAP_ATTR(hit ? LAP_GREEN | LAP_BRIGHT : hue, LAP_BLACK));
        /* the letter on black, a cell of ground either side where there is room */
        lap_hline(at - 1 < kx ? kx : at - 1, ky + (kh - 1) / 2, at - 1 < kx || at + len > kx + kw - 2 ? len : len + 2, ' ', LAP_ATTR(LAP_WHITE, LAP_BLACK));
        lap_put_str(at, ky + (kh - 1) / 2, word, LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLACK));
    }
    if (e->flash_frames) e->flash_frames--;
}

static bool keyboard_tap(lap_edit_t *e, int col, int row)
{
    if (!e->krow || row < e->ky || row >= e->ky + e->krow * 4 || col < e->kx || col >= e->kx + e->kw) return false;
    int s = 0;
    for (; s < SLOTS; s++) {
        int kx, kw, r;
        span(e, s, &kx, &kw, &r);
        if (r == (row - e->ky) / e->krow && col >= kx && col < kx + kw) break;
    }
    if (s >= SLOTS) return true;
    e->flash = (uint8_t)s;
    e->flash_frames = 3;
    char ch = 0;
    if (s < 10) ch = ROW0[e->layer][s];
    else if (s < 20) ch = ROW1[e->layer][s - 10];
    else if (s > S_SHIFT && s < S_DEL) ch = ROW2[e->layer][s - 21];
    if (ch) {
        (void)apply(e, LAP_KEY_CHAR, ch);
        if (e->layer == UPPER && e->once) e->layer = LOWER;      /* one capital, as phones do */
        return true;
    }
    switch (s) {
    case S_SHIFT:
        if (e->layer == SYM) e->layer = MORE;
        else if (e->layer == MORE) e->layer = SYM;
        else if (e->layer == LOWER) { e->layer = UPPER; e->once = true; }
        else if (e->once) e->once = false;                       /* a second tap: capitals stay */
        else e->layer = LOWER;
        break;
    case S_LAYER: e->layer = e->layer >= SYM ? LOWER : SYM; break;
    case S_DEL:   (void)apply(e, LAP_KEY_BACKSPACE, 0); break;
    case S_LEFT:  (void)apply(e, LAP_KEY_LEFT, 0); break;
    case S_RIGHT: (void)apply(e, LAP_KEY_RIGHT, 0); break;
    case S_UP:    (void)apply(e, LAP_KEY_UP, 0); break;
    case S_DOWN:  (void)apply(e, LAP_KEY_DOWN, 0); break;
    case S_SPACE: (void)apply(e, LAP_KEY_CHAR, ' '); break;
    default:      return apply(e, LAP_KEY_ENTER, 0);             /* one line: the app's */
    }
    return true;
}

bool lap_edit_touch(lap_edit_t *e, int col, int row)
{
    if (keyboard_tap(e, col, row)) return true;
    if (e->h < 1 || col < e->x || col >= e->x + e->w || row < e->y || row >= e->y + e->h) return false;
    const int tw = wrap_w(e), total = ls_textbuf_rows(&e->buf, tw);
    if (col == e->x + e->w - 1 && total > e->h) {                /* the bar: go there */
        e->buf.scroll = e->h > 1 ? (total - e->h) * (row - e->y) / (e->h - 1) : 0;
        e->free_scroll = true;
        return true;
    }
    if (reading(e)) return false;
    e->buf.cursor = ls_textbuf_index_at(&e->buf, tw, e->buf.scroll + row - e->y, col - e->x);
    e->buf.want_col = -1;
    e->typed = false;
    e->keyboard = true;
    return true;
}
