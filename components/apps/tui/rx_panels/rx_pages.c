/* See rx_pages.h. Moved from screens/main/scr_fm.c, which draws it through
   this file now; the RADIO head's pager panels draw the same one. */
#include "rx_pages.h"
#include "../ls_i18n.h"
#include "../ls_text.h"
#include "../ls_slide.h"
#include "../ls_braille.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include <stdio.h>
#include <string.h>

static void field(tui_surface *sf, tui_rect a, int row, const char *l,
                  const char *v, uint8_t la, uint8_t va)
{
    tui_put_str(sf, a, a.x + 2, a.y + row, l, la);
    tui_put_str(sf, a, a.x + 12, a.y + row, v, va);
}

/* HOLDING THE SELECTION ON ITS MESSAGE.

   The selection is an index into a newest-first list, so each page that
   arrives moves every message one place down and the index then names the
   next newer one: a page being read turned into another under the reader.
   While anything but the newest is selected, or a page is open, the message's
   own time and address are kept as well, and found again before the next
   draw, key or tap. Messages only move down the list, so the search starts
   where the selection was; an open message that has left the list shows
   an expired state until explicit navigation. */
void rx_pages_refind(rx_pages_t *v, const rx_pages_src_t *src)
{
    if (!v->held) return;
    v->missing = true;
    const int count = src->count();
    for (int i = v->sel; i < count; i++) {
        const fm_page_t *p = src->at(i);
        if (p && p->ts_us == v->sel_ts && p->address == v->sel_addr) {
            v->top += i - v->sel;
            v->sel = i;
            v->missing = false;
            return;
        }
    }
}

void rx_pages_remember(rx_pages_t *v, const rx_pages_src_t *src)
{
    if (v->open && v->missing) return;
    const fm_page_t *p = (v->sel > 0 || v->open) ? src->at(v->sel) : NULL;
    v->missing = false;
    v->held = p != NULL;
    if (p) { v->sel_ts = p->ts_us; v->sel_addr = p->address; }
}

void rx_pages_move(rx_pages_t *v, const rx_pages_src_t *src, int delta)
{
    if (delta) v->missing = false;
    const int count = src->count();
    v->sel += delta;
    if (v->sel >= count) v->sel = count - 1;
    if (v->sel < 0) v->sel = 0;
}

int rx_pages_controls(rx_pages_t *v, const rx_pages_src_t *src, tui_surface *sf, tui_rect area)
{
    memset(v->hit, 0, sizeof(v->hit));
    const int height = ls_tui_is_wide() ? 3 : 5;
    if (area.w < 24 || area.h < height + 4) return 0;
    rx_pages_move(v, src, 0);
    const int count = src->count();
    char center[32];
    snprintf(center, sizeof(center), "%s %d/%d", v->open ? "LIST" : "OPEN",
             count ? v->sel + 1 : 0, count);
    const char *labels[] = {"UP", center, "DOWN", v->full ? "SPLIT" : "FULL"};
    const bool enabled[] = {v->sel > 0, count > 0, v->sel + 1 < count, true};
    const int keys = v->can_full && !v->open ? 4 : 3;
    for (int i = 0; i < keys; ++i) {
        int x0 = area.x + area.w * i / keys;
        int x1 = area.x + area.w * (i + 1) / keys;
        tui_rect box = tui_rect_make(x0, area.y + area.h - height, x1 - x0, height);
        v->hit[i] = box;
        uint8_t attr = enabled[i] ? TUI_ATTR(TUI_BLACK, TUI_CYAN)
                                  : TUI_ATTR(TUI_WHITE, TUI_BLACK);
        tui_box(sf, box, NULL, TUI_ATTR(enabled[i] ? TUI_CYAN : TUI_WHITE, TUI_BLACK));
        for (int y = box.y + 1; y < box.y + box.h - 1; ++y)
            for (int x = box.x + 1; x < box.x + box.w - 1; ++x)
                tui_put_char(sf, box, x, y, ' ', attr);
        tui_put_str(sf, box, box.x + (box.w - (int)strlen(labels[i])) / 2,
                    box.y + box.h / 2, labels[i], attr);
    }
    return height + 1;
}

/* One row per page in landscape, three in portrait: the same measurement the
   mesh node list and the mesh settings use, and for the same reason - one row
   of a 10x17 cell is 1.3 mm and not a target. */
int rx_pages_row_h(void) { return ls_tui_is_wide() ? 1 : 3; }

/* Which page a row belongs to. Draw and hit test both go through this so
   they cannot disagree about where a row is. */
int rx_pages_at_row(const rx_pages_t *v, tui_rect r, int row)
{
    const int i = (row - r.y - 1) / (v->row_h ? v->row_h : rx_pages_row_h());
    return i >= 0 ? v->top + i : -1;
}

static const char *type_word(char t)
{
    switch (t) {
    case 'A': return "ALPHANUMERIC";
    case 'N': return "NUMERIC";
    case 'T': return "TONE ONLY";
    default:  return "NOT SURE - see below";
    }
}

/* The page, whole.

   Wrapped at a word where there is one, because a message broken mid-word
   every forty characters is harder to read than the truncation it replaced.
   Everything the decoder recorded is on here: a page that looks wrong is
   either the wrong baud or the wrong classification, and those are the two
   fields that say which. */
void rx_pages_detail(rx_pages_t *v, const rx_pages_src_t *src, tui_surface *sf, tui_rect pane)
{
    const uint8_t lab   = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    const uint8_t val   = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t txt   = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim   = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const uint8_t warn  = TUI_ATTR(TUI_YELLOW, TUI_BLACK);

    v->back = tui_rect_make(0, -1, 0, 0);

    const fm_page_t *pg = v->missing ? NULL : src->at(v->sel);
    if (!pg) {
        ls_panel_box(sf, pane, "PAGE", TUI_CYAN);
        tui_put_str(sf, pane, pane.x + 2, pane.y + 2, ls_tr("that page is gone"), dim);
        v->back = tui_rect_make(pane.x + 1, pane.y + 4, pane.w - 2, 3);
        tui_box(sf, v->back, ls_tr("BACK"), lab);
        return;
    }

    /* Wrapped FIRST, so the box can be the size of what is in it.

       A box stretched over the whole pane with a line of text near the top
       is the fault recorded on the P25 spectrum notice: forty-five
       rows of empty rectangle whose bottom edge lands on the page buttons.
       A page is six fields and a couple of lines; it should look like it. */
#define DETAIL_LINES 8
    char wrap[DETAIL_LINES][96];
    int nlines = ls_wrap_text(pg->text, pane.w - 4, (char *)wrap, sizeof(wrap[0]), DETAIL_LINES);
    if (!nlines) snprintf(wrap[nlines++], sizeof(wrap[0]), "%s", "(no text)");

    const bool unsure = (pg->type == '?');
    const int bh = ls_tui_is_wide() ? 1 : 3;
    /* border, five fields, blank, the unsure line, the message, blank, the
       way back, border. */
    int want = 1 + 5 + 1 + (unsure ? 2 : 0) + nlines + 1 + bh + 1;
    if (want > pane.h) want = pane.h;

    tui_rect area = tui_rect_make(pane.x, pane.y, pane.w, want);
    ls_panel_box(sf, area, "PAGE", TUI_CYAN);

    int y = area.y + 1;
    char buf[64];

    snprintf(buf, sizeof(buf), "%lu", (unsigned long)pg->address);
    field(sf, area, y - area.y, ls_tr("RIC"), buf, lab, val);
    y++;

    field(sf, area, y - area.y, ls_tr("TYPE"), type_word(pg->type), lab,
          unsure ? warn : val);
    y++;

    snprintf(buf, sizeof(buf), "%u", (unsigned)pg->function);
    field(sf, area, y - area.y, ls_tr("FUNCTION"), buf, lab, val);
    y++;

    /* The baud is on the screen for the first time. The receiver
       runs three decoders at once and they all write this one list, so
       "which decoder produced this" was unanswerable from the panel - and
       it is the first question to ask about a page that reads as rubbish. */
    snprintf(buf, sizeof(buf), "%u", (unsigned)pg->baud);
    field(sf, area, y - area.y, ls_tr("BAUD"), pg->baud ? buf : "-", lab, val);
    y++;

    field(sf, area, y - area.y, ls_tr("PROTOCOL"),
          pg->protocol == FM_PAGE_PROTOCOL_FLEX ? "FLEX" : "POCSAG", lab, val);
    y += 2;

    if (unsure && y < area.y + area.h - 2) {
        tui_put_str(sf, area, area.x + 2, y,
                    ls_tr("not sure this is readable - see BAUD"), warn);
        y += 2;
    }

    for (int i = 0; i < nlines && y < area.y + area.h - 1 - bh; i++, y++)
        tui_put_str(sf, area, area.x + 2, y, wrap[i], txt);

    /* A way back that is a target, not a key. Portrait has no
       keyboard, so ESC is not available and a page you cannot leave is worse
       than no page. */
    if (area.h > bh + 4) {
        v->back = tui_rect_make(area.x + 2, area.y + area.h - 1 - bh, area.w - 4, bh);
        ls_fill_dither(sf, v->back, LS_DITHER_LIGHT, TUI_CYAN);
        ls_dither_label(sf, v->back, (bh - 1) / 2, "BACK TO THE LIST",
                        TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    }
#undef DETAIL_LINES
}

void rx_pages_list(rx_pages_t *v, const rx_pages_src_t *src, tui_surface *sf, tui_rect area,
                   const char *title, const char *empty)
{
    const uint8_t frame = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    const uint8_t sel   = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT));
    const uint8_t addr  = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t body  = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const uint8_t dim = LS_ATTR_DIM;

    tui_box(sf, area, title, frame);
    v->list = area;

    const int count = src->count();
    if (!count) {
        tui_put_str(sf, area, area.x + 2, area.y + 2, ls_tr("listening..."), dim);
        if (empty) tui_put_str(sf, area, area.x + 2, area.y + 3, empty, dim);
        return;
    }

    const int rh = rx_pages_row_h();
    /* The last interior row carries the hint, so it is not a list row. */
    const int rows = (area.h - 3) / rh;
    if (rows < 1) return;

    /* The window follows the selection instead of the selection
       running off the end of the window. Without this the list showed the
       newest `rows` pages and nothing else could ever be reached - which is
       the "scrolling messages as they get cut" half of the report. */
    if (v->sel < 0) v->sel = 0;
    if (v->sel > count - 1) v->sel = count - 1;
    if (rh > 1) {
        if (v->sel < v->top) v->top = v->sel;
        if (v->sel >= v->top + rows) v->top = v->sel - rows + 1;
        if (v->top > count - rows) v->top = count - rows;
        if (v->top < 0) v->top = 0;
    } else if (ls_slide_view(&v->drag, tui_rect_make(area.x, area.y + 1, area.w, rows), 1, &v->top, count, rows, &v->sel))
        rx_pages_remember(v, src);

    for (int r = 0; r < rows; r++) {
        const int i = v->top + r;
        const fm_page_t *pg = src->at(i);
        if (!pg) break;

        const int top = area.y + 1 + r * rh;
        const int y = top + (rh - 1) / 2;
        const bool on = (i == v->sel);

        if (on) {
            tui_fill(sf, tui_rect_make(area.x + 1, top, area.w - 2, rh), ' ', sel);
        } else if (rh > 1) {
            ls_fill_dither(sf, tui_rect_make(area.x + 1, top, area.w - 2, rh),
                           LS_DITHER_LIGHT, TUI_CYAN);
        }

        char line[160];
        snprintf(line, sizeof(line), "%-9lu %c %.*s", (unsigned long)pg->address,
                 pg->type ? pg->type : '?', area.w - 16, pg->text);
        tui_put_str(sf, area, area.x + 2, y, line, on ? sel : body);
        if (!on) {
            char id[12];
            snprintf(id, sizeof(id), "%-9lu", (unsigned long)pg->address);
            tui_put_str(sf, area, area.x + 2, y, id, addr);
        }
    }

    /* Where you are in the list, only when something is off screen. */
    if (count > rows) {
        char at[32];
        snprintf(at, sizeof(at), "%d-%d of %d", v->top + 1, v->top + rows, count);
        tui_put_str(sf, area, area.x + 2, area.y + area.h - 2, at, dim);
    }
}

/* ------------------------------------------------------ the square face --- */

#define SQ_ROW 3
static const char *sq_type(char t, uint8_t *hue)
{
    *hue = t == 'A' ? TUI_GREEN : t == 'N' ? TUI_CYAN : t == 'T' ? TUI_MAGENTA : TUI_RED;
    return t == 'A' ? "text" : t == 'N' ? "number" : t == 'T' ? "tone" : "unsure";
}
static void sq_ago(int64_t ts_us, char out[12])
{
    const long s = (long)((esp_timer_get_time() - ts_us) / 1000000);
    if (s < 60) snprintf(out, 12, "%lds", s < 0 ? 0L : s);
    else if (s < 3600) snprintf(out, 12, "%ld min", s / 60);
    else snprintf(out, 12, "%ld h", s / 3600 > 9999 ? 9999L : s / 3600);
}
static int sq_word(tui_surface *sf, tui_rect r, int x, int y, const char *t, uint8_t hue)
{
    tui_put_str(sf, r, x, y, t, TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
    return x + (int)strlen(t);
}

/* The decoder's codewords, newest at the right: full for an address, less for
   text, red for one that would not decode, nothing for an idle one. */
static void sq_tape(tui_surface *sf, tui_rect r, const rx_tape_t *t, const rx_pager_counts_t *pc)
{
    char b[24];
    tui_hline(sf, r, r.x, r.y, r.w, '=', TUI_ATTR(TUI_CYAN, TUI_BLACK));
    int x = sq_word(sf, r, r.x + 1, r.y, pc->sync ? " SYNC" : pc->chip ? " LISTENING" : " NO SYNC", pc->sync || pc->chip ? TUI_GREEN : TUI_RED);
    if (pc->baud) { snprintf(b, sizeof(b), " %d bd", pc->baud); x = sq_word(sf, r, x, r.y, b, TUI_WHITE); }
    tui_put_char(sf, r, x, r.y, ' ', LS_ATTR_DIM);
    const struct { uint32_t n; const char *w; uint8_t hue; } c[3] = {
        { pc->addr, "calls", TUI_YELLOW }, { pc->msg, "text", TUI_WHITE }, { pc->errs, "bad", TUI_RED } };
    x = r.x + r.w - 1;
    for (int i = 2; i >= 0 && pc->tape; i--) {
        const int w = snprintf(b, sizeof(b), " %lu %s ", (unsigned long)c[i].n, c[i].w);
        x -= w;
        (void)sq_word(sf, r, x, r.y, b, c[i].hue);
    }
    const int w = r.w - 2, cap = w * (r.h - 1);
    if (!pc->tape || !t) return;
    const int start = t->n > cap ? t->n - cap : 0;
    for (int i = start; i < t->n; i++) {
        static const uint8_t DOTS[4] = { 0, 4, 3, 4 }, HUE[4] = { 0, TUI_YELLOW, TUI_WHITE, TUI_RED };
        const int at = cap - (t->n - i), k = t->mark[i] & 3;
        if (!k) continue;
        ls_braille_put(sf, r, r.x + 1 + at % w, r.y + 1 + at / w,
                       (int16_t)(0x2800 | ls_braille_column(DOTS[k], 0) | ls_braille_column(DOTS[k], 1)),
                       TUI_ATTR(HUE[k] | TUI_BRIGHT, TUI_BLACK));
    }
}

/* One page, whole, and under it the others its address has had. */
static void sq_open(rx_pages_t *v, const rx_pages_src_t *src, tui_surface *sf, tui_rect r)
{
    static char pos[16];
    static EXT_RAM_BSS_ATTR char wrap[10][48];
    const int count = src->count();
    v->back = tui_rect_make(0, -1, 0, 0);
    v->sq_bar = tui_rect_make(r.x, r.y + r.h - LS_SQ_KEY_H, r.w, LS_SQ_KEY_H);
    snprintf(pos, sizeof(pos), "%d of %d", v->sel + 1, count);
    v->sq_key[0] = (ls_sq_key_t){ "NEWER", TUI_CYAN, false, 0, v->sel > 0 ? "<" : "newest" };
    v->sq_key[1] = (ls_sq_key_t){ "ALL PAGES", TUI_GREEN, false, 1, pos };
    v->sq_key[2] = (ls_sq_key_t){ "OLDER", TUI_CYAN, false, 2, v->sel + 1 < count ? ">" : "oldest" };
    ls_sq_keys_draw(sf, v->sq_bar, v->sq_key, 3);
    r.h -= LS_SQ_KEY_H;
    const fm_page_t *pg = v->missing ? NULL : src->at(v->sel);
    if (!pg) { tui_put_str(sf, r, r.x + 1, r.y + 1, ls_tr("that page is gone"), LS_ATTR_DIM); return; }
    char b[64], ago[12];
    uint8_t hue;
    const uint32_t from = pg->address;
    const char *type = sq_type(pg->type, &hue);
    tui_hline(sf, r, r.x, r.y, r.w, '=', TUI_ATTR(hue, TUI_BLACK));
    snprintf(b, sizeof(b), " %lu ", (unsigned long)from);
    (void)sq_word(sf, r, r.x + 1, r.y, b, TUI_YELLOW);
    sq_ago(pg->ts_us, ago);
    snprintf(b, sizeof(b), " %s ago ", ago);
    (void)sq_word(sf, r, r.x + r.w - 1 - (int)strlen(b), r.y, b, TUI_WHITE);
    int x = sq_word(sf, r, r.x + 1, r.y + 1, type, hue);
    snprintf(b, sizeof(b), "  %s", pg->protocol == FM_PAGE_PROTOCOL_FLEX ? "FLEX" : "POCSAG");
    x = sq_word(sf, r, x, r.y + 1, b, TUI_CYAN);
    if (pg->baud) { snprintf(b, sizeof(b), " %u", (unsigned)pg->baud); x = sq_word(sf, r, x, r.y + 1, b, TUI_CYAN); }
    snprintf(b, sizeof(b), "  function %u", (unsigned)pg->function);
    (void)sq_word(sf, r, x, r.y + 1, b, TUI_BLUE);
    const int lines = ls_wrap_text(pg->text[0] ? pg->text : "(no text)", r.w - 2 < 47 ? r.w - 2 : 47, (char *)wrap, sizeof(wrap[0]), 10);
    int y = r.y + 3;
    for (int i = 0; i < lines && y < r.y + r.h; i++, y++)
        tui_put_str(sf, r, r.x + 1, y, wrap[i], TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    int more = 0;
    for (int i = 0; i < count; i++) { const fm_page_t *p = src->at(i); if (i != v->sel && p && p->address == from) more++; }
    if (++y + 1 >= r.y + r.h) return;
    tui_hline(sf, r, r.x, y, r.w, '-', TUI_ATTR(TUI_YELLOW, TUI_BLACK));
    if (more) snprintf(b, sizeof(b), " %d more to %lu ", more, (unsigned long)from);
    else snprintf(b, sizeof(b), " nothing else to %lu ", (unsigned long)from);
    (void)sq_word(sf, r, r.x + 1, y++, b, TUI_YELLOW);
    for (int i = 0; i < count && y < r.y + r.h; i++) {
        const fm_page_t *p = src->at(i);
        if (i == v->sel || !p || p->address != from) continue;
        sq_ago(p->ts_us, ago);
        (void)sq_word(sf, r, r.x + 1, y, ago, TUI_CYAN);
        snprintf(b, sizeof(b), "%.*s", r.w - 11, p->text);
        tui_put_str(sf, r, r.x + 9, y++, b, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
    /* Room left: what the channel carried just before it. */
    if (y + 2 >= r.y + r.h || v->sel + 1 >= count) return;
    tui_hline(sf, r, r.x, y, r.w, '-', TUI_ATTR(TUI_BLUE, TUI_BLACK));
    (void)sq_word(sf, r, r.x + 1, y++, " before it ", TUI_BLUE);
    for (int i = v->sel + 1; i < count && y < r.y + r.h; i++) {
        const fm_page_t *p = src->at(i);
        if (!p) break;
        (void)sq_type(p->type, &hue);
        snprintf(b, sizeof(b), "%-9lu", (unsigned long)p->address);
        tui_put_str(sf, r, r.x + 1, y, b, TUI_ATTR(TUI_YELLOW, TUI_BLACK));
        snprintf(b, sizeof(b), "%.*s", r.w - 13, p->text);
        tui_put_str(sf, r, r.x + 11, y++, b, TUI_ATTR(hue, TUI_BLACK));
    }
}

void rx_pages_square(rx_pages_t *v, const rx_pages_src_t *src, const rx_tape_t *tape, const rx_pager_counts_t *pc,
                     tui_surface *sf, tui_rect r, const char *empty)
{
    memset(v->hit, 0, sizeof(v->hit));
    v->sq_bar = v->list = v->back = v->free = tui_rect_make(0, -1, 0, 0);
    if (v->open) { sq_open(v, src, sf, r); return; }
    const int count = src->count();
    if (pc && (r.h >= 18 || !count)) {
        const int th = pc->tape && tape ? 2 : 1;
        sq_tape(sf, tui_rect_make(r.x, r.y, r.w, th), tape, pc);
        r.y += th; r.h -= th;
    }
    if (!count && pc && pc->chip) {
        char heard[40];
        snprintf(heard, sizeof(heard), "%lu packets heard, no page yet", (unsigned long)pc->heard);
        tui_put_str(sf, r, r.x + 1, r.y, heard, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        v->free = tui_rect_make(r.x, r.y + 1, r.w, r.h - 1);
        return;
    }
    if (!count) { v->free = tui_rect_make(r.x, r.y + 1, r.w, r.h - 1); tui_put_str(sf, r, r.x + 1, r.y, ls_tr(empty ? empty : "no page yet"), TUI_ATTR(empty ? TUI_YELLOW | TUI_BRIGHT : TUI_WHITE, TUI_BLACK)); return; }

    /* Scrolled down, the row under the eye stays while newer pages land. */
    if (v->top > 0) for (int i = v->top; i < count; i++) {
        const fm_page_t *p = src->at(i);
        if (p && p->ts_us == v->top_ts && p->address == v->top_addr) { v->top = i; break; }
    }
    v->list = tui_rect_make(r.x, r.y + 1, r.w, r.h - 1);
    v->rows = v->list.h / SQ_ROW;
    ls_drag_scroll(&v->drag.drag, v->list, SQ_ROW, &v->top, count, v->rows);
    if (v->top > count - v->rows) v->top = count - v->rows;
    if (v->top < 0) v->top = 0;
    const int used = count < v->rows ? count * SQ_ROW : v->list.h;
    v->free = tui_rect_make(r.x, v->list.y + used, r.w, v->list.h - used);
    const fm_page_t *p = src->at(v->top);
    if (p) { v->top_ts = p->ts_us; v->top_addr = p->address; }

    char b[64], ago[12];
    static const char TYPE[4] = { 'A', 'N', 'T', '?' };
    int kinds[4] = { 0 };
    for (int i = 0; i < count; i++) if ((p = src->at(i))) kinds[p->type == 'A' ? 0 : p->type == 'N' ? 1 : p->type == 'T' ? 2 : 3]++;
    tui_hline(sf, r, r.x, r.y, r.w, '=', TUI_ATTR(TUI_YELLOW, TUI_BLACK));
    int x = r.x + r.w - 1;
    for (int k = 3; k >= 0; k--) {
        uint8_t hue;
        const char *t = sq_type(TYPE[k], &hue);
        if (!kinds[k]) continue;
        x -= snprintf(b, sizeof(b), " %d %s ", kinds[k], t);
        (void)sq_word(sf, r, x, r.y, b, hue);
    }
    snprintf(b, sizeof(b), " %d %s ", count, count == 1 ? "page" : "pages");
    if (r.x + 1 + (int)strlen(b) > x) snprintf(b, sizeof(b), " %d ", count);
    (void)sq_word(sf, r, r.x + 1, r.y, b, TUI_YELLOW);
    static EXT_RAM_BSS_ATTR char wrap[2][48];
    for (int k = 0; k < v->rows && (p = src->at(v->top + k)); k++) {
        const int y = v->list.y + k * SQ_ROW;
        uint8_t hue;
        const char *t = sq_type(p->type, &hue);
        snprintf(b, sizeof(b), "%-9lu", (unsigned long)p->address);
        x = sq_word(sf, r, r.x + 1, y, b, TUI_YELLOW);
        x = sq_word(sf, r, x + 1, y, t, hue);
        if (p->baud) { snprintf(b, sizeof(b), "%u", (unsigned)p->baud); tui_put_str(sf, r, r.x + 20, y, b, TUI_ATTR(TUI_CYAN, TUI_BLACK)); }
        sq_ago(p->ts_us, ago);
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(ago), y, ago, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        const int lines = ls_wrap_text(p->text, r.w - 4 < 47 ? r.w - 4 : 47, (char *)wrap, sizeof(wrap[0]), 2);
        for (int i = 0; i < lines; i++)
            tui_put_str(sf, r, r.x + 3, y + 1 + i, wrap[i], TUI_ATTR(p->type == '?' ? TUI_WHITE : TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        for (int i = 0; i < lines; i++) tui_put_char(sf, r, r.x + 1, y + 1 + i, '|', TUI_ATTR(hue, TUI_BLACK));
    }
}

bool rx_pages_swipe(rx_pages_t *v, const rx_pages_src_t *src, int dx)
{
    if (!v->open || !dx) return false;
    rx_pages_move(v, src, dx < 0 ? 1 : -1);
    return true;
}

static bool sq_touch(rx_pages_t *v, const rx_pages_src_t *src, int col, int row)
{
    if (v->open) {
        const int id = tui_rect_contains(v->sq_bar, col, row) ? ls_sq_keys_hit(v->sq_bar, v->sq_key, 3, col, row) : -1;
        if (id == 1) v->open = false;
        else if (id >= 0) rx_pages_move(v, src, id - 1);
        return true;
    }
    if (!tui_rect_contains(v->list, col, row)) return false;
    const int i = v->top + (row - v->list.y) / SQ_ROW;
    if (ls_slide_pick_tap_is_lift(&v->drag) || i >= v->top + v->rows || i >= src->count()) return true;
    v->sel = i;
    v->missing = false;
    v->open = true;
    return true;
}

/* The open page owns its keys while it is up: UP/DOWN walk to the next
   message without going back to the list first, which is what reading a
   run of pages actually looks like, and ESC goes back. */
bool rx_pages_key(rx_pages_t *v, const rx_pages_src_t *src, ls_tk_t k)
{
    if (v->open) {
        if (k == LS_TK_ESC) v->open = false;
        else if (k == LS_TK_UP || k == LS_TK_DOWN) rx_pages_move(v, src, k == LS_TK_UP ? -1 : 1);
        return true;
    }
    if (k == LS_TK_UP || k == LS_TK_DOWN) { rx_pages_move(v, src, k == LS_TK_UP ? -1 : 1); return true; }
    if (k == LS_TK_ENTER && src->count() > 0) { v->open = true; return true; }
    return false;
}

bool rx_pages_touch(rx_pages_t *v, const rx_pages_src_t *src, int col, int row)
{
    if (ls_tui_is_square()) return sq_touch(v, src, col, row);
    for (int i = 0; i < 4; ++i) {
        if (!tui_rect_contains(v->hit[i], col, row)) continue;
        if (i == 0) rx_pages_move(v, src, -1);
        else if (i == 2) rx_pages_move(v, src, 1);
        else if (i == 3) v->full = !v->full;
        else if (src->count() > 0) v->open = !v->open;
        return true;
    }

    /* The open page: its BACK target, and nothing else - a stray tap
       must not lose the message you opened. */
    if (v->open) {
        if (tui_rect_contains(v->back, col, row)) v->open = false;
        return true;
    }

    /* A page in the list: the first tap picks it and a second tap on
       the same one opens it. The rule the settings fields and the mesh node
       list already use - one tap must never fire an action, because a tap
       that both moves the cursor and does something is one you cannot take
       back. */
    if (v->list.h > 0 && row > v->list.y && row < v->list.y + v->list.h - 1 &&
        col >= v->list.x && col < v->list.x + v->list.w) {
        if (ls_slide_pick_tap_is_lift(&v->drag)) return true;
        const int i = rx_pages_at_row(v, v->list, row);
        if (i >= 0 && i < src->count()) {
            if (i == v->sel) v->open = true;
            else             v->sel = i;
        }
        return true;
    }
    return false;
}
