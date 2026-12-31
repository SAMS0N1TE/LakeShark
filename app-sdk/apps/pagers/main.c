/* SPDX-License-Identifier: GPL-3.0-only
 * PAGERS: who is paged around here, what it says, and how well it is heard.
 *   PAGES   a pager across the screen with the picked page on its glass
 *   WHO     a line through the sitting for every receiver that was called
 *   BAND    every channel of the plan with the level measured there
 *   SIGNAL  the bits as they arrive, and what the code had to put right */
#include "receiver.h"
#include "history.h"
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_tabs.h"
#include "lap_rxwhy.h"
#include "lap_scroll.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define DIM A(LAP_BLUE)
#define MAG A(LAP_MAGENTA | LAP_BRIGHT)
#define YEL A(LAP_YELLOW | LAP_BRIGHT)
#define GRN A(LAP_GREEN | LAP_BRIGHT)
#define CYN A(LAP_CYAN | LAP_BRIGHT)
#define RED A(LAP_RED | LAP_BRIGHT)
#define WHT A(LAP_WHITE | LAP_BRIGHT)
/* The glass: black on green. A letter the code put right stands on yellow, one
   that never came through is a red hole. */
#define GLASS LAP_ATTR(LAP_BLACK, LAP_GREEN)
#define GLASS_MENDED LAP_ATTR(LAP_BLACK, LAP_YELLOW)
#define GLASS_LOST LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_RED)
#define rx pager_rx

enum { PAGE_PAGES, PAGE_WHO, PAGE_BAND, PAGE_SIGNAL, PAGES, KEYS_MOST = 7, FRESH_MS = 4000 };
static const char *const PROTOCOLS[] = { "ALL", "POCSAG 512", "POCSAG 1200", "POCSAG 2400",
                                         "FLEX 1600/2", "FLEX 3200/2", "FLEX 3200/4", "FLEX 6400/4" };
static struct {
    int page;
    int sel, top;               /* PAGES: from the newest */
    uint32_t sel_ms;            /* what was picked: it stays picked while newer ones arrive */
    int who, who_top;           /* WHO: a receiver, -1 for the first in the list */
    bool most;                  /* the list by how often, otherwise the last one first */
    int only;                   /* PAGES: only this receiver's, -1 for all */
    int band;                   /* BAND: a channel, -1 follows the radio */
    int lane;
    bool table;                 /* BAND where there is no room for both: the table in place of the bars */
    int plan_top;
    bool wide, small;
    int cols;
    int tab_y, tab_h, ky, kh, nkeys;
    lap_btn_t keys[KEYS_MOST];
    char kt[KEYS_MOST][16];
    int ly, lh, lx, lw, lrow, lcw;   /* the list that a finger can hit */
    struct { int x, y, w, h, first, n; } strip[4];
    uint8_t item[96];           /* PAGES: which one is on a row of the list */
    int norder;
    uint16_t order[256];
    uint32_t together_at; int together_for, together, together_n; uint32_t every;
    int message_at, detail_at, band_at, signal_at;
    uint32_t message_ms;
    int detail_cap;
    bool reveal, band_place;
    lap_scroll_t list_drag, detail_drag;
} s;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* The moving part of a page has its own rows between the tabs and keys. */
static struct { int top, end, skip; } viewport;

static bool body_row(int *y)
{
    if (!viewport.end) return true;
    *y -= viewport.skip;
    return *y >= viewport.top && *y < viewport.end;
}

static void body_cell(int x, int y, int16_t ch, uint8_t attr)
{
    if (body_row(&y)) lap_put_cell(x, y, ch, attr);
}

static void body_str(int x, int y, const char *text, uint8_t attr)
{
    if (body_row(&y)) lap_put_str(x, y, text, attr);
}

static void body_line(int x, int y, int width, int16_t ch, uint8_t attr)
{
    if (body_row(&y)) lap_hline(x, y, width, ch, attr);
}

static void show_rows(int top, int end, int skip)
{
    viewport.top = top;
    viewport.end = end;
    viewport.skip = skip;
}

static bool follow(lap_scroll_t *drag, int *at, int max, int x, int w, int y, int h)
{
    *at = clampi(*at, 0, max);
    int cw = 0;
    lap_touch_t finger;
    lap_cell_px(&cw, NULL);
    if (lap_touch(&finger) && finger.down && (finger.x0 < x * cw || finger.x0 >= (x + w) * cw))
        return false;
    return lap_scroll_follow(drag, at, max, y, y + h);
}
static void mhz(char *out, size_t cap, uint32_t hz)
{
    snprintf(out, cap, "%lu.%04lu", (unsigned long)(hz / 1000000), (unsigned long)(hz % 1000000 / 100));
}
static void span(char *out, size_t cap, uint32_t ms)
{
    const unsigned long t = ms / 1000;
    if (t < 60) snprintf(out, cap, "%lu s", t);
    else if (t < 3600) snprintf(out, cap, "%lu min", (t + 30) / 60);
    else snprintf(out, cap, "%lu h %02lu", t / 3600, t / 60 % 60);
}
static int put(int x, int y, const char *t, uint8_t a) { body_str(x, y, t, a); return x + (int)strlen(t); }
static void rule(int x, int y, int w, const char *title, const char *right, uint8_t rattr)
{
    body_line(x, y, w, '=', A(LAP_UI_FRAME));
    char t[64];
    snprintf(t, sizeof(t), " %s ", title);
    body_str(x + 2, y, t, LAP_UI_TEXT);
    if (!right || !right[0]) return;
    const int at = x + w - 2 - (int)strlen(right);
    if (at < x + 5 + (int)strlen(title)) return;
    snprintf(t, sizeof(t), " %s ", right);
    body_str(at - 1, y, t, rattr);
}
/* Dots of a braille cell, columns left and right, rows from the top. */
static const uint8_t DOT[4][2] = { { 0x01, 0x08 }, { 0x02, 0x10 }, { 0x04, 0x20 }, { 0x40, 0x80 } };
static int up_dots(int n)               /* n rows from the bottom, both columns */
{
    int d = 0;
    for (int r = 0; r < n && r < 4; r++) d |= DOT[3 - r][0] | DOT[3 - r][1];
    return d;
}
static void column(int x, int y, int h, float frac, uint8_t attr)   /* one cell wide, from the bottom up */
{
    int dots = (int)(frac * (float)(h * 4) + 0.5f);
    for (int r = h - 1; r >= 0 && dots > 0; r--, dots -= 4) body_cell(x, y + r, LAP_BRAILLE(up_dots(dots)), attr);
}

/* ---- what is picked ---- */
static bool mine(const pager_record_t *r)
{
    if (s.only < 0) return true;
    const pager_cap_t *c = pager_cap_get(s.only);
    return c && c->address == r->page.address && c->protocol == r->page.protocol;
}
static const pager_record_t *nth(int n)
{
    const pager_record_t *r;
    for (int i = 0; (r = pager_history_get(i)); i++) if (mine(r) && n-- == 0) return r;
    return NULL;
}
static int page_count(void)
{
    int n = 0;
    const pager_record_t *r;
    for (int i = 0; (r = pager_history_get(i)); i++) n += mine(r);
    return n;
}
static void pick(int n)
{
    s.sel = clampi(n, 0, page_count() ? page_count() - 1 : 0);
    const pager_record_t *r = nth(s.sel);
    s.sel_ms = s.sel && r ? r->ms : 0;
    s.reveal = true;
}
static void keep_pick(void)             /* the newest stays the newest, an older one stays itself */
{
    if (!s.sel_ms) { s.sel = 0; return; }
    const pager_record_t *r;
    for (int i = 0; (r = nth(i)); i++) if (r->ms <= s.sel_ms) { s.sel = i; return; }
    s.sel = 0; s.sel_ms = 0;
}
static void sort_who(void)
{
    s.norder = 0;
    const pager_cap_t *c;
    for (int i = 0; i < 256 && (c = pager_cap_get(i)); i++) {
        int at = s.norder++;
        while (at > 0) {
            const pager_cap_t *o = pager_cap_get(s.order[at - 1]);
            if (s.most ? o->count > c->count || (o->count == c->count && o->last_ms >= c->last_ms) : o->last_ms >= c->last_ms) break;
            s.order[at] = s.order[at - 1];
            at--;
        }
        s.order[at] = (uint16_t)i;
    }
}
static int who_now(void) { return s.who >= 0 && pager_cap_get(s.who) ? s.who : s.norder ? s.order[0] : -1; }
static int who_row(void) { for (int i = 0; i < s.norder; i++) if (s.order[i] == who_now()) return i; return 0; }
static int band_now(void) { return s.band >= 0 && s.band < rx.count ? s.band : rx.index; }
static int lane_now(void) { return s.lane > 0 && s.lane < PAGER_LANES && rx.lane_hz[s.lane] ? s.lane : 0; }

/* ---- options ---- */
enum { OP_SOURCE, OP_PROTOCOL, OP_FREQ, OP_AUTOGAIN, OP_GAIN, OP_POLARITY, OP_REPLAY, OP_RATE };
static void set_hz(double v) { if (v >= 1 && v <= 4000) pager_rx_manual((uint32_t)(v * 1000000 + 0.5), rx.mode); }
static double opt_get(int id)
{
    switch (id) {
    case OP_SOURCE: return rx.source;
    case OP_PROTOCOL: return rx.mode;
    case OP_FREQ: return rx.hz / 1000000.0;
    case OP_AUTOGAIN: return rx.gain == LAP_GAIN_AUTO;
    case OP_GAIN: return rx.gain == LAP_GAIN_AUTO ? 0 : rx.gain / 10.0;
    case OP_POLARITY: return rx.polarity;
    case OP_RATE: return rx.rate / 1000.0;
    default: return 0;
    }
}
static void opt_set(int id, double v)
{
    switch (id) {
    case OP_SOURCE: pager_rx_set_source((int)v); break;
    case OP_PROTOCOL: pager_rx_manual(rx.hz, (int)v); break;
    case OP_FREQ: set_hz(v); break;
    case OP_AUTOGAIN: pager_rx_set_gain(v > 0.5 ? LAP_GAIN_AUTO : 200); break;
    case OP_GAIN: pager_rx_set_gain((int)(v * 10 + 0.5)); break;
    case OP_POLARITY: pager_rx_set_polarity((int)v); break;
    case OP_RATE: if (v >= 32 && v <= 20000) pager_rx_set_rate((unsigned)(v * 1000 + 0.5)); break;
    case OP_REPLAY: lap_options_close(); pager_rx_fixture(); break;
    }
}
static const char *const SOURCES[] = { "ANY", "I/Q RADIO", "LORA CHIP" };
static const char *const POLARITIES[] = { "BOTH", "NORMAL", "INVERTED" };
static const lap_opt_t ROWS[] = {
    { "RECEIVER", LAP_OPT_CYCLE, OP_SOURCE, SOURCES, 3, 0, 0, 0, NULL, NULL },
    { "FREQUENCY", LAP_OPT_NUMBER, OP_FREQ, NULL, 0, 1, 4000, 0, "MHz", NULL },
    { "HOLDING, DECODE", LAP_OPT_CYCLE, OP_PROTOCOL, PROTOCOLS, 8, 0, 0, 0, NULL, NULL },
    { "AUTOMATIC GAIN", LAP_OPT_TOGGLE, OP_AUTOGAIN, NULL, 0, 0, 0, 0, NULL, NULL },
    { "GAIN", LAP_OPT_LEVEL, OP_GAIN, NULL, 0, 0, 60, 2, "dB", NULL },
    { "SAMPLE RATE", LAP_OPT_NUMBER, OP_RATE, NULL, 0, 32, 20000, 0, "kS/s", NULL },
    { "LORA CHIP POLARITY", LAP_OPT_CYCLE, OP_POLARITY, POLARITIES, 3, 0, 0, 0, NULL, NULL },
    { "PLAY FIXTURE.LSR", LAP_OPT_ACTION, OP_REPLAY, NULL, 0, 0, 0, 0, NULL, NULL },
};
static const lap_opt_list_t OPTIONS = { "PAGERS", ROWS, sizeof(ROWS) / sizeof(ROWS[0]), opt_get, opt_set };

/* ---- keys ---- */
/* Sideways with the keyboard fitted the keys leave the glass. The call is new in 3.7.0 and would keep the app
   off 3.6.0, so it waits: take the slashes off this one line once 3.7.0 is out. */
//#define KEYS_LEAVE_THE_GLASS
static bool real_keys(void)
{
#ifdef KEYS_LEAVE_THE_GLASS
    return s.wide && lap_ui_real_keys();
#else
    return false;
#endif
}
static char *put_key(const char *label, const char *value, char k, bool on, bool dim)
{
    char *t = s.kt[s.nkeys];
    snprintf(t, 16, "%s", value ? value : "");
    s.keys[s.nkeys++] = (lap_btn_t){ label, value ? t : NULL, k, on, dim, false };
    return t;
}
static void pick_keys(void)
{
    char t[24];
    s.nkeys = 0;
    const int n = page_count();
    if (s.page == PAGE_PAGES) {
        if (!real_keys()) {
            put_key("<<", "NEWER", ',', false, s.sel == 0);
            put_key(">>", "OLDER", '.', false, s.sel + 1 >= n);
        }
        if (s.only >= 0 && !s.small) put_key("SHOW", "ALL", 'a', true, false);
    } else if (s.page == PAGE_WHO) {
        const pager_cap_t *c = pager_cap_get(who_now());
        if (c) snprintf(t, sizeof(t), "%llu", (unsigned long long)c->address); else snprintf(t, sizeof(t), "-");
        put_key("ITS PAGES", t, 'a', false, !c);
        put_key("ORDER", s.most ? "MOST" : "LAST", 'w', false, false);
    } else if (s.page == PAGE_BAND) {
        const int i = band_now();
        if (i >= 0) mhz(t, sizeof(t), pager_plan[i].hz); else snprintf(t, sizeof(t), "-");
        if (!real_keys() && (!s.small || s.table)) { put_key("<<", "PREV", ',', false, i < 0); put_key(">>", "NEXT", '.', false, i < 0); }
        if (!s.small || !s.table) put_key("HOLD ON", t, 'h', !rx.automatic && i == rx.index, i < 0);
        if (s.small || s.wide) put_key("SHOW", s.table ? "TABLE" : "BARS", 'b', s.table, false);
        if (!s.small) { mhz(t, sizeof(t), rx.hz); put_key("TUNE", t, 't', false, false); }
    } else {
        const int l = lane_now();
        mhz(t, sizeof(t), l ? rx.lane_hz[l] : rx.hz);
        put_key("CHANNEL", t, 'c', false, rx.lanes < 2);
    }
    put_key("SEARCH", rx.replay ? "REPLAY" : rx.automatic ? "AUTO" : "HOLD", 'm', rx.automatic, false);
    put_key("OPTIONS", NULL, 'o', false, false);
}
static void layout(void)
{
    const int W = lap_cols(), H = lap_rows();
    s.cols = W;                          /* a tap comes outside of draw, where the size is not known */
    s.wide = W >= 90;
    s.small = W < 60 && H < 34;
    pick_keys();
    s.kh = s.small ? 4 : lap_ui_keys_rows(s.nkeys);
    if (!s.wide && !s.small && s.nkeys > 4) s.kh = 6;     /* two slim rows, the table needs the room */
    s.ky = H - s.kh;
    s.tab_y = 2;
    s.tab_h = lap_ui_keys_rows(PAGES) ? 4 : 3;
}

/* ---- the head: where it listens and what it hears there ---- */
static void draw_head(void)
{
    const int W = lap_cols();
    char t[96], f[16];
    mhz(f, sizeof(f), rx.hz);
    int x = put(1, 0, "PAGERS  ", MAG);
    x = put(x, 0, f, WHT);
    x = put(x, 0, " MHz ", LAP_UI_DIM);
    if (rx.lanes > 1) { snprintf(t, sizeof(t), "+%d beside it", rx.lanes - 1); put(x + 1, 0, t, CYN); }
    if (rx.radio[0]) lap_ui_chip(W - (int)strlen(rx.radio) - 4, 0, rx.radio, true, LAP_MAGENTA);

    const lap_pager_signal_t *g = pager_rx_signal(0);
    const pager_channel_t *c = rx.index >= 0 ? &pager_plan[rx.index] : NULL;
    uint8_t a = LAP_UI_DIM;
    if (rx.error && !(rx.waiting && (rx.error == LAP_RX_ENODEV || rx.error == LAP_RX_EBUSY))) {
        if (rx.replay) snprintf(t, sizeof(t), "%s, SEARCH goes back to the air", rx.status);
        else snprintf(t, sizeof(t), "%s", rx.status);
        a = RED;
    }
    else if (rx.replay) { snprintf(t, sizeof(t), "%s%s", rx.status, rx.ended ? ", SEARCH goes back to the air" : ""); a = YEL; }
    else if (rx.waiting) { lap_rx_why(t, sizeof(t), LAP_RX_EBUSY, -1); a = YEL; }
    else if (rx.holding && rx.chip) { snprintf(t, sizeof(t), "POCSAG arriving on the LoRa chip%s", rx.inverted ? ", inverted" : ""); a = GRN; }
    else if (rx.holding) {
        a = GRN;
        if (g->locked) snprintf(t, sizeof(t), "%s %d arriving", g->protocol == LAP_PAGER_FLEX ? "FLEX" : "POCSAG", g->baud);
        else snprintf(t, sizeof(t), "pager signal");
        if (c && c->looks) snprintf(t + strlen(t), sizeof(t) - strlen(t), ", %d dB over the noise", (int)(c->over + 0.5f));
    } else if (c && c->looks && c->over >= 3) { snprintf(t, sizeof(t), "a carrier, %d dB over the noise, no pages in it now", (int)(c->over + 0.5f)); a = CYN; }
    else if (rx.chip) snprintf(t, sizeof(t), "%s", rx.status);
    else if (rx.automatic && rx.round > 1) {
        span(f, sizeof(f), rx.round_ms);
        snprintf(t, sizeof(t), "quiet here. Round %lu, %d channels in %s", (unsigned long)rx.round, rx.count, f);
    } else snprintf(t, sizeof(t), "%s", c && c->looks ? "quiet here, only noise" : rx.status);
    lap_put_str(1, 1, t, a);
    int used = 1 + (int)strlen(t);
    if (lap_rx_lost(f, sizeof(f), &rx.air)[0]) {
        const int at = used + (int)strlen(f) + 5 < W ? used + 1 : W - (int)strlen(f) - 4;
        lap_ui_chip(at, 1, f, true, LAP_RED | LAP_BRIGHT);
        used = at + (int)strlen(f) + 4;
    }
    const int w = W - used - 14;        /* the level of what comes in, where the line has room for it */
    if (rx.peak_db > -150 && w >= 6) {
        const int m = w > 24 ? 24 : w, x0 = W - m - 9;
        lap_ui_meter(x0, 1, m, clampi(rx.peak_db + 100, 0, 100) / 100.0f, rx.peak_db > -10 ? LAP_RED | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT);
        snprintf(t, sizeof(t), "%4d dB", rx.peak_db);
        lap_put_str(W - 8, 1, t, LAP_UI_DIM);
    }
}
static void draw_tabs(void)
{
    static const char *const NAME[PAGES] = { "PAGES", "WHO", "BAND", "SIGNAL" };
    char label[PAGES][16];
    lap_btn_t tab[PAGES] = {0};
    for (int i = 0; i < PAGES; i++) {
        char *t = label[i];
        const int k = s.small ? 0 : i == PAGE_PAGES ? page_count() : i == PAGE_WHO ? s.norder : 0;
        if (k) snprintf(t, sizeof(label[i]), "%s %d", NAME[i], k);
        else snprintf(t, sizeof(label[i]), "%s", NAME[i]);
        tab[i].label = t;
    }
    lap_ui_tabs(s.tab_y, s.tab_h, tab, PAGES, s.page, LAP_CYAN);
}

/* ---- PAGES ---- */
/* The words of a page, wrapped at spaces, each letter in its own colour for how
   it came through. Returns the rows it takes. */
static int words(int x, int y, int w, int rows, const lap_pager_page_t *p, uint8_t sure, uint8_t mended, uint8_t lost)
{
    if (w < 1) return 0;
    const int n = (int)strlen(p->text);
    int row = 0;
    for (int at = 0; at < n; row++) {
        const int line = (int)strcspn(p->text + at, "\r\n");
        int len = line < w ? line : w;
        if (len < line) for (int k = len; k > w / 2; k--) if (p->text[at + k] == ' ') { len = k; break; }
        int dst = y + row;
        const bool visible = row < rows && body_row(&dst);
        for (int k = 0; visible && k < len; k++) {
            const unsigned char ch = (unsigned char)p->text[at + k];
            if (ch == LAP_PAGER_LOST) lap_put_cell(x + k, dst, '_', lost);
            else lap_put_cell(x + k, dst, ch >= 32 && ch < 127 ? ch : ' ', lap_pager_mended(p, at + k) ? mended : sure);
        }
        at += len;
        while (at < n && p->text[at] == ' ') at++;
        if (p->text[at] == '\r') at++;
        if (p->text[at] == '\n') at++;
    }
    return row;
}
static void draw_pager(int x, int y, int w, int h, const pager_record_t *r, uint32_t now)
{
    const uint8_t body = A(LAP_WHITE);
    const bool fresh = r && lap_since(now, r->ms) < FRESH_MS;
    const int gx = x + 2, gw = w - 4, gh = h - 3;
    char t[96], f[16];
    lap_box(x, y, w, h, NULL, body);
    lap_put_str(x + 2, y, " PAGER ", body);
    lap_put_str(x + w - 7, y, fresh ? "[ * ]" : "[ . ]", fresh ? RED : body);
    lap_fill(gx, y + 1, gw, gh, ' ', GLASS);
    if (!r) {
        /* nothing yet: the glass shows the strongest channel there is */
        int best = -1;
        for (int i = 0; i < rx.count; i++) if (pager_plan[i].looks && pager_plan[i].over >= 3 && (best < 0 || pager_plan[i].over > pager_plan[best].over)) best = i;
        lap_put_str(gx + 1, y + 1, s.only >= 0 ? "NOTHING KEPT FOR THIS ONE" : "NO PAGE YET", GLASS);
        if (best >= 0 && gh > 2) {
            mhz(f, sizeof(f), pager_plan[best].hz);
            snprintf(t, sizeof(t), "%s MHz is on the air, %d dB", f, (int)(pager_plan[best].over + 0.5f));
            lap_put_str(gx + 1, y + 3, t, GLASS);
        }
        int seen = 0;
        for (int i = 0; i < rx.count; i++) seen += pager_plan[i].looks || pager_plan[i].visits;
        snprintf(t, sizeof(t), " %d of %d channels heard ", seen, rx.count);
        lap_put_str(x + 2, y + h - 2, t, LAP_UI_DIM);
        return;
    }
    const lap_pager_page_t *p = &r->page;
    const char *clock = strchr(r->time, 'T');
    snprintf(t, sizeof(t), "TO %llu", (unsigned long long)p->address);
    lap_put_str(gx + 1, y + 1, t, GLASS);
    snprintf(t, sizeof(t), "%s", clock ? clock + 1 : r->time);
    lap_put_str(gx + gw - 1 - (int)strlen(t), y + 1, t, GLASS);
    if (gw > 50) {
        mhz(f, sizeof(f), r->hz);
        snprintf(t, sizeof(t), "%s %u  %s MHz", p->protocol == LAP_PAGER_FLEX ? "FLEX" : "POCSAG", p->baud, f);
        lap_put_str(gx + gw / 2 - 10, y + 1, t, GLASS);
    }
    const int room = gh - 1;
    if (p->type == 'T') lap_put_str(gx + 1, y + 3, "A TONE, NO WORDS", GLASS);
    else {
        const int need = words(0, 0, gw - 2, 0, p, 0, 0, 0);
        if (s.message_ms != r->ms) {
            s.message_ms = r->ms;
            s.message_at = 0;
            s.detail_drag = (lap_scroll_t){0};
        }
        follow(&s.detail_drag, &s.message_at, need > room ? need - room : 0, x, w, y, h);
        const int top = y + 2 + (need < room);
        show_rows(top, y + gh + 1, s.message_at);
        words(gx + 1, top, gw - 2, need, p, GLASS, GLASS_MENDED, GLASS_LOST);
        show_rows(0, 0, 0);
    }
    /* under the glass: how it came through */
    int at = x + 2, mended = 0;
    for (int i = 0; p->text[i]; i++) mended += lap_pager_mended(p, i) && p->text[i] != LAP_PAGER_LOST;
    if (r->times > 1) { snprintf(t, sizeof(t), "sent %u times ", r->times); at = put(at, y + h - 2, t, YEL); }
    if (mended) { snprintf(t, sizeof(t), " %d mended ", mended); at = put(at, y + h - 2, t, GLASS_MENDED) + 1; }
    if (p->lost) { snprintf(t, sizeof(t), " %d lost ", p->lost); at = put(at, y + h - 2, t, GLASS_LOST) + 1; }
    if (!mended && !p->lost) at = put(at, y + h - 2, p->type == 'T' ? "came through " : "every letter came through ", GRN);
    if (r->filled) { snprintf(t, sizeof(t), " %u filled by a repeat", r->filled); if (at + (int)strlen(t) < x + w - 1) at = put(at, y + h - 2, t, CYN); }
    snprintf(t, sizeof(t), "%d%% clear", p->quality);
    if (p->quality && at + (int)strlen(t) + 2 < x + w - 1) lap_put_str(x + w - 2 - (int)strlen(t), y + h - 2, t, LAP_UI_DIM);
}
static int draw_page_list(int x, int y, int w, int h, uint32_t now)     /* the rows it took */
{
    s.lx = x; s.ly = y; s.lw = w; s.lh = h; s.lrow = 1;
    const int tw = w - 22;
    memset(s.item, 0xFF, sizeof(s.item));
    const int n = page_count();
    int last_top = n ? n - 1 : 0;
    for (int left = h, i = n - 1; i >= 0; i--) {
        const pager_record_t *r = nth(i);
        left -= clampi(words(0, 0, tw, 0, &r->page, 0, 0, 0), 1, 3);
        if (left < 0) break;
        last_top = i;
    }
    if (s.reveal) {
        if (s.sel < s.top) s.top = s.sel;
        for (int left = h, i = s.sel; i >= s.top && i < n; i--) {
            const pager_record_t *r = nth(i);
            left -= clampi(words(0, 0, tw, 0, &r->page, 0, 0, 0), 1, 3);
            if (left < 0) { s.top = i + 1 > s.sel ? s.sel : i + 1; break; }
        }
        s.reveal = false;
    }
    follow(&s.list_drag, &s.top, last_top, x, w, y, h);
    const pager_record_t *r;
    int row = 0;
    for (int i = s.top; row < h && (r = nth(i)); i++) {
        const bool on = i == s.sel;
        const lap_pager_page_t *p = &r->page;
        const int need = words(0, 0, tw, 0, p, 0, 0, 0), rows = clampi(need, 1, h - row < 3 ? h - row : 3);
        const uint8_t hue = p->protocol == LAP_PAGER_FLEX ? MAG : YEL;
        char t[32];
        for (int k = 0; k < rows && row + k < (int)sizeof(s.item); k++) s.item[row + k] = (uint8_t)i;
        lap_put_cell(x, y + row, on ? '>' : ' ', CYN);
        const char *clock = strchr(r->time, 'T');
        if (clock) snprintf(t, sizeof(t), "%.5s", clock + 1);
        else span(t, sizeof(t), lap_since(now, r->ms));
        lap_put_str(x + 1, y + row, t, on ? WHT : LAP_UI_DIM);
        snprintf(t, sizeof(t), "%10llu", (unsigned long long)p->address);
        lap_put_str(x + 7, y + row, t, hue);
        if (r->times > 1) { snprintf(t, sizeof(t), "x%u", r->times); lap_put_str(x + 18, y + row, t, CYN); }
        words(x + 22, y + row, tw, rows, p, on ? WHT : LAP_UI_TEXT, YEL, RED);
        if (need > rows) lap_put_cell(x + w - 1, y + row + rows - 1, '>', CYN);
        row += rows;
    }
    return row;
}
/* Pages since the first one: a column is as long as it must be to fit them all. */
static const uint16_t SLOT_S[] = { 2, 5, 15, 60, 300, 900, 3600 };
static int rate_slot(int w, uint32_t now)
{
    const pager_event_t *first = NULL, *e;
    for (int i = 0; (e = pager_event_get(i)); i++) first = e;
    const uint32_t secs = first ? lap_since(now, first->ms) / 1000 : 0;
    for (int k = 0; k < 6; k++) if (secs / SLOT_S[k] < (uint32_t)w) return SLOT_S[k];
    return 3600;
}
static void draw_rate(int x, int y, int w, int h, uint32_t now)
{
    static uint16_t n[256];
    const int cols = clampi(w - 4, 1, 256), slot = rate_slot(cols, now);
    memset(n, 0, sizeof(n));
    int most = 0, last = 0;
    const pager_event_t *e;
    /* counted from the start of the app, so that a bar does not change its slot */
    const int end = (int)(now / 1000) / slot;
    for (int i = 0; (e = pager_event_get(i)); i++) {
        const int c = end - (int)(e->ms / 1000) / slot;
        if (c >= cols) break;
        if (c < 0) continue;
        if (++n[c] > most) most = n[c];
        last = c;
    }
    if (!most) return;
    char b[12];
    snprintf(b, sizeof(b), "%d", most);
    lap_put_str(x, y, b, LAP_UI_DIM);
    for (int c = 0; c <= last; c++) {
        lap_put_cell(x + w - 1 - c, y + h - 1, LAP_BRAILLE(0xC0), DIM);
        if (n[c]) column(x + w - 1 - c, y, h, (float)n[c] / (float)most, YEL);
    }
}
static void rate_rule(int x, int y, int w, uint32_t now)
{
    char t[24];
    const int slot = rate_slot(clampi(w - 6, 1, 256), now);
    if (slot < 60) snprintf(t, sizeof(t), "%d s a column", slot); else if (slot < 3600) snprintf(t, sizeof(t), "%d min a column", slot / 60); else snprintf(t, sizeof(t), "1 h a column");
    rule(x, y, w, "HOW MANY, UP TO NOW", t, LAP_UI_DIM);
}
/* One band of the plan as a ruler: a mark for each channel, and where the radio is. */
static void glance_band(int x, int y, int w, uint32_t lo, uint32_t hi, const char *name, uint8_t hue)
{
    char t[16];
    lap_put_str(x, y, name, A(hue | LAP_BRIGHT));
    const int x0 = x + 9, n = w - 17;
    if (n < 8) return;
    lap_hline(x0, y, n, '-', DIM);
    for (int i = 0; i < rx.count; i++) {
        const pager_channel_t *c = &pager_plan[i];
        if (c->hz < lo || c->hz > hi) continue;
        const int at = x0 + (int)((uint64_t)(c->hz - lo) * (uint64_t)(n - 1) / (hi - lo));
        lap_put_cell(at, y, c->pages ? '#' : c->holds ? '+' : c->looks || c->visits ? ':' : '.', c->pages ? YEL : c->holds ? GRN : c->looks || c->visits ? A(hue) : DIM);
    }
    if (rx.hz >= lo && rx.hz <= hi) lap_put_cell(x0 + (int)((uint64_t)(rx.hz - lo) * (uint64_t)(n - 1) / (hi - lo)), y + 1, '^', rx.holding ? GRN : WHT);
    snprintf(t, sizeof(t), "%lu-%lu", (unsigned long)(lo / 1000000), (unsigned long)(hi / 1000000));
    lap_put_str(x + w - 7, y, t, DIM);
}
static void draw_glance(int x, int y, int w)                     /* 8 rows */
{
    char lens[32];
    if (lap_value_text("ui.cutout", lens, sizeof(lens))) {
        const int lx = (int)strtol(lens, NULL, 10);
        if (lx > x + 32 && lx < x + w) w = lx - x;
    }
    rule(x, y, w, "THE BANDS", rx.chip ? (rx.automatic ? "POCSAG 1200" : PROTOCOLS[rx.mode]) : rx.mode ? PROTOCOLS[rx.mode] : "POCSAG + FLEX", MAG);
    glance_band(x + 1, y + 1, w - 2, 152000000u, 159000000u, "VHF", LAP_CYAN);
    glance_band(x + 1, y + 3, w - 2, 450000000u, 470000000u, "ON SITE", LAP_YELLOW);
    glance_band(x + 1, y + 5, w - 2, 929000000u, 932000000u, "WIDE", LAP_MAGENTA);
    int at = put(x + 1, y + 7, ". plan  ", DIM);
    at = put(at, y + 7, ": heard  ", A(LAP_CYAN));
    at = put(at, y + 7, "+ pager signal  ", GRN);
    put(at, y + 7, "# paged", YEL);
}
/* Each page of the last 30 minutes at its minute, by its code. */
static void draw_half_hour(int x, int y, int w, uint32_t now)      /* 2 rows */
{
    enum { SPAN = 30 * 60 * 1000 };
    const pager_event_t *e;
    char t[16];
    int n = 0;
    lap_put_str(x + 1, y + 1, "30m", DIM);
    lap_put_str(x + w - 4, y + 1, "now", DIM);
    const int x0 = x + 5, cols = w - 10;
    for (int i = 0; i < cols; i++) lap_put_cell(x0 + i, y + 1, i % 10 ? '.' : '+', DIM);
    for (int i = 0; (e = pager_event_get(i)); i++) {
        const uint32_t age = lap_since(now, e->ms);
        if (age > SPAN) break;
        const pager_cap_t *c = pager_cap_get(e->cap);
        const bool flex = c && c->protocol == LAP_PAGER_FLEX;
        lap_put_cell(x0 + cols - 1 - (int)((uint64_t)age * (uint64_t)(cols - 1) / SPAN), y + 1, flex ? 'F' : 'P', age < FRESH_MS ? WHT : flex ? MAG : YEL);
        n++;
    }
    snprintf(t, sizeof(t), "%d", n);
    rule(x, y, w, "PAGES, LAST 30 MIN", t, YEL);
}
static void draw_lane(int cap, int x, int y, int w, int h, uint32_t now, uint8_t hue);
/* Who was paged, a row each, in the order of WHO. */
static void draw_who_short(int x, int y, int w, int h, uint32_t now)
{
    char t[24];
    snprintf(t, sizeof(t), "%d", s.norder);
    rule(x, y, w, s.most ? "WHO WAS PAGED, MOST FIRST" : "WHO WAS PAGED, LAST FIRST", t, LAP_UI_DIM);
    const int each = s.norder * 3 < h ? 3 : s.norder * 2 < h ? 2 : 1;
    for (int i = 0; (i + 1) * each < h && i < s.norder; i++) {
        const pager_cap_t *c = pager_cap_get(s.order[i]);
        const int yy = y + (i + 1) * each;                 /* the last row of its lane */
        const uint8_t hue = c->protocol == LAP_PAGER_FLEX ? MAG : YEL;
        snprintf(t, sizeof(t), "%10llu", (unsigned long long)c->address);
        lap_put_str(x + 1, yy, t, hue);
        snprintf(t, sizeof(t), "x%-4lu", (unsigned long)c->count);
        lap_put_str(x + 12, yy, t, CYN);
        draw_lane(s.order[i], x + 18, yy - (each > 2), w - 19, each > 2 ? 2 : 1, now, lap_since(now, c->last_ms) < FRESH_MS ? WHT : hue);
    }
}
/* The room a short list leaves: the bands, the last half hour, then who was paged. */
static void fill_room(int x, int y, int w, int y1, uint32_t now)
{
    if (y1 - y >= 9) { draw_glance(x, y + 1, w); y += 9; }
    if (y1 - y >= 3) { draw_half_hour(x, y + 1, w, now); y += 3; }
    if (y1 - y >= 4 && s.norder && s.only < 0) draw_who_short(x, y + 1, w, y1 - y - 1, now);
}
static void page_pages(int y0, int y1, uint32_t now)
{
    const int W = lap_cols() - 1, h = y1 - y0;
    const int n = page_count();
    char t[40];
    const pager_record_t *r = nth(s.sel);
    int need = r ? words(0, 0, (s.wide ? 58 : W) - 6, 0, &r->page, 0, 0, 0) : 2;
    if (s.only >= 0) { const pager_cap_t *c = pager_cap_get(s.only); snprintf(t, sizeof(t), "only %llu", (unsigned long long)(c ? c->address : 0)); }
    else snprintf(t, sizeof(t), "%d kept", n);
    if (s.wide) {
        const int pw = 58, lx = pw + 1;
        const int ph = clampi(need + 6, 9, h - 5);
        draw_pager(0, y0, pw, ph, r, now);
        if (h - ph >= 4) { rate_rule(0, y0 + ph, pw, now); draw_rate(1, y0 + ph + 1, pw - 2, h - ph - 1, now); }
        rule(lx, y0, W - lx, "NEWEST FIRST", t, s.only >= 0 ? YEL : LAP_UI_DIM);
        const int took = draw_page_list(lx, y0 + 1, W - lx, h - 1, now);
        fill_room(lx, y0 + 1 + took, W - lx, y1, now);
        return;
    }
    const int ph = clampi(need + 6, 8, s.small ? 10 : h / 2);
    draw_pager(0, y0, W, ph, r, now);
    const int rate = h - ph > 14 ? 5 : 0;
    rule(0, y0 + ph, W, "NEWEST FIRST", t, s.only >= 0 ? YEL : LAP_UI_DIM);
    const int took = draw_page_list(0, y0 + ph + 1, W, h - ph - 1 - rate, now);
    fill_room(0, y0 + ph + 1 + took, W, y1 - rate, now);
    if (rate) { rate_rule(0, y1 - rate, W, now); draw_rate(1, y1 - rate + 1, W - 2, rate - 1, now); }
}

/* ---- WHO ---- */
/* Its pages along the time since the first page of all. */
static void draw_lane(int cap, int x, int y, int w, int h, uint32_t now, uint8_t hue)
{
    static uint8_t on[256];
    memset(on, 0, sizeof(on));
    const pager_event_t *first = NULL, *e;
    for (int i = 0; (e = pager_event_get(i)); i++) first = e;
    if (!first) return;
    w = clampi(w, 1, 128);
    const uint32_t all = lap_since(now, first->ms) + 1;
    for (int i = 0; (e = pager_event_get(i)); i++) if (e->cap == cap) {
        const int c = (int)((uint64_t)(e->ms - first->ms) * (uint64_t)(2 * w) / all);
        if (on[clampi(c, 0, 2 * w - 1)] < 255) on[clampi(c, 0, 2 * w - 1)]++;
    }
    for (int k = 0; k < w; k++) for (int r = 0; r < h; r++) {
        int d = 0;
        for (int side = 0; side < 2; side++) if (on[2 * k + side]) for (int q = 0; q < 4; q++) d |= DOT[q][side];
        if (d) lap_put_cell(x + k, y + r, LAP_BRAILLE(d), hue);
        else if (r == h - 1) lap_put_cell(x + k, y + r, LAP_BRAILLE(0xC0), DIM);
    }
}
static void draw_receiver(int x, int y, int w, int h, uint32_t now)
{
    const int cap = who_now();
    const pager_cap_t *c = pager_cap_get(cap);
    if (!c || h < 3) return;
    if (s.detail_cap != cap) {
        s.detail_cap = cap;
        s.detail_at = 0;
        s.detail_drag = (lap_scroll_t){0};
    }
    int rows = 4;
    const pager_record_t *r;
    for (int i = 0; (r = pager_history_get(i)); i++) {
        if (r->page.address != c->address || r->page.protocol != c->protocol) continue;
        const int lines = words(0, 0, w - 7, 0, &r->page, 0, 0, 0);
        rows += lines > 0 ? lines : 1;
    }
    follow(&s.detail_drag, &s.detail_at, rows > h - 1 ? rows - h + 1 : 0, x, w, y, h);
    char t[96], a[24], f[16];
    snprintf(a, sizeof(a), "%llu", (unsigned long long)c->address);
    rule(x, y, w, "THIS ONE", a, YEL);
    show_rows(y + 1, y + h, s.detail_at);
    if (cap != s.together_for || lap_since(now, s.together_at) > 2000) {
        s.together = pager_cap_with(cap, &s.together_n);
        s.every = pager_cap_every(cap);
        s.together_for = cap;
        s.together_at = now;
    }
    int row = y + 1;
    span(a, sizeof(a), lap_since(now, c->first_ms));
    snprintf(t, sizeof(t), "paged %lu time%s in %s", (unsigned long)c->count, c->count == 1 ? "" : "s", a);
    int at = put(x + 1, row, t, LAP_UI_TEXT);
    if (s.every) { span(a, sizeof(a), s.every); snprintf(t, sizeof(t), ", usually %s apart", a); if (at + (int)strlen(t) < x + w) put(at, row, t, CYN); }
    row++;
    mhz(f, sizeof(f), c->hz);
    snprintf(t, sizeof(t), "%s %u on %s MHz", c->protocol == LAP_PAGER_FLEX ? "FLEX" : "POCSAG", c->baud, f);
    put(x + 1, row++, t, LAP_UI_DIM);
    {
        at = x + 1;
        if (c->words) { snprintf(t, sizeof(t), "words %lu  ", (unsigned long)c->words); at = put(at, row, t, GRN); }
        if (c->digits) { snprintf(t, sizeof(t), "numbers %lu  ", (unsigned long)c->digits); at = put(at, row, t, YEL); }
        if (c->tones) { snprintf(t, sizeof(t), "tone only %lu", (unsigned long)c->tones); put(at, row, t, MAG); }
        row++;
    }
    const pager_cap_t *o = pager_cap_get(s.together);
    {
        if (s.together >= 0 && o) {
            at = put(x + 1, row, "called along with ", LAP_UI_DIM);
            snprintf(t, sizeof(t), "%llu", (unsigned long long)o->address);
            at = put(at, row, t, YEL);
            snprintf(t, sizeof(t), ", %d of %lu times", s.together_n, (unsigned long)c->count);
            put(at, row, t, LAP_UI_TEXT);
        } else put(x + 1, row, c->count < 3 ? "too few to tell who is called along" : "nobody is regularly called along", LAP_UI_DIM);
        row++;
    }
    /* its last pages, newest first */
    for (int i = 0; row < y + h + s.detail_at && (r = pager_history_get(i)); i++) {
        if (r->page.address != c->address || r->page.protocol != c->protocol) continue;
        const char *clock = strchr(r->time, 'T');
        snprintf(t, sizeof(t), "%.5s ", clock ? clock + 1 : r->time);
        put(x + 1, row, t, CYN);
        row += clampi(words(x + 7, row, w - 7, LAP_PAGER_TEXT, &r->page, LAP_UI_TEXT, YEL, RED), 1, LAP_PAGER_TEXT);
    }
    show_rows(0, 0, 0);
}
static void page_who(int y0, int y1, uint32_t now)
{
    const int W = lap_cols() - 1, h = y1 - y0;
    if (!s.norder) {
        rule(0, y0, W, "NOBODY WAS PAGED YET", "", 0);
        draw_pager(0, y0 + 1, s.wide ? 58 : W, 8, NULL, now);
        return;
    }
    const int detail = s.wide ? 0 : s.small ? 5 : clampi(h / 3, 6, 16), lw = s.wide ? 70 : W;
    int lh = h - 1 - detail;
    char t[40];
    const pager_event_t *first = NULL, *e;
    for (int i = 0; (e = pager_event_get(i)); i++) first = e;
    span(t, sizeof(t), first ? lap_since(now, first->ms) : 0);
    rule(0, y0, lw, s.most ? "MOST OFTEN FIRST" : "LAST CALLED FIRST", t, LAP_UI_DIM);
    s.lrow = lh >= s.norder * 2 ? 2 : 1;
    if (!s.wide && lh > s.norder * s.lrow) lh = s.norder * s.lrow;
    s.lx = 0; s.ly = y0 + 1; s.lw = lw; s.lh = lh;
    const int seen = lh / s.lrow, sel = who_row();
    if (s.reveal) {
        if (sel < s.who_top) s.who_top = sel;
        if (sel >= s.who_top + seen) s.who_top = sel - seen + 1;
        s.reveal = false;
    }
    follow(&s.list_drag, &s.who_top, s.norder > seen ? s.norder - seen : 0, 0, lw, s.ly, lh);
    for (int i = 0; i < seen && s.who_top + i < s.norder; i++) {
        const int cap = s.order[s.who_top + i], y = s.ly + i * s.lrow;
        const pager_cap_t *c = pager_cap_get(cap);
        const bool on = s.who_top + i == sel;
        const uint8_t hue = c->protocol == LAP_PAGER_FLEX ? MAG : YEL;
        lap_put_cell(0, y, on ? '>' : ' ', CYN);
        snprintf(t, sizeof(t), "%10llu", (unsigned long long)c->address);
        lap_put_str(1, y, t, on ? WHT : hue);
        snprintf(t, sizeof(t), "x%-4lu", (unsigned long)c->count);
        lap_put_str(12, y, t, CYN);
        draw_lane(cap, 18, y, lw - 19, s.lrow, now, lap_since(now, c->last_ms) < FRESH_MS ? WHT : hue);
    }
    if (s.wide) draw_receiver(lw + 1, y0, W - lw - 1, h, now);
    else draw_receiver(0, s.ly + lh, W, y1 - s.ly - lh, now);
}

/* ---- BAND ---- */
static const struct { uint32_t lo, hi; const char *name; } BANDS[4] = {
    { 150000000u, 160000000u, "152-159 VHF" }, { 450000000u, 470000000u, "457-468 ON SITE" },
    { 929000000u, 930000000u, "929 WIDE AREA" }, { 931000000u, 932000000u, "931 WIDE AREA" },
};
static int by_hz[4][64], nby[4];
static void sort_plan(void)
{
    for (int b = 0; b < 4; b++) {
        nby[b] = 0;
        for (int i = 0; i < rx.count && nby[b] < 64; i++) {
            if (pager_plan[i].hz < BANDS[b].lo || pager_plan[i].hz >= BANDS[b].hi) continue;
            int at = nby[b]++;
            while (at > 0 && pager_plan[by_hz[b][at - 1]].hz > pager_plan[i].hz) { by_hz[b][at] = by_hz[b][at - 1]; at--; }
            by_hz[b][at] = i;
        }
    }
}
static uint8_t channel_hue(const pager_channel_t *c)
{
    return c->pages ? YEL : c->holds ? GRN : c->over >= 3 ? CYN : DIM;
}
static void draw_strip(int b, int x, int y, int w, int h)
{
    const int n = nby[b];
    if (n < 1 || h < 4) return;
    const int cw = clampi((w - 4) / n, 1, 6), wide = cw * n, bar = h - 2, x0 = x + 4;
    char t[40], f[16];
    int on = 0, heard = 0;
    for (int i = 0; i < n; i++) { const pager_channel_t *c = &pager_plan[by_hz[b][i]]; on += c->looks && c->over >= 3; heard += c->looks || c->visits; }
    if (heard && w < 48) snprintf(t, sizeof(t), "%d on air, %d/%d heard", on, heard, n);
    else if (heard) snprintf(t, sizeof(t), "%d on the air, %d of %d heard", on, heard, n); else snprintf(t, sizeof(t), "not heard yet");
    rule(x, y, w, BANDS[b].name, t, on ? CYN : LAP_UI_DIM);
    body_str(x, y + 1, "40", LAP_UI_DIM);
    body_str(x, y + bar, "dB", LAP_UI_DIM);
    int top = y - viewport.skip, end = top + h;
    if (viewport.end) {
        top = top > viewport.top ? top : viewport.top;
        end = end < viewport.end ? end : viewport.end;
    }
    s.strip[b].x = x0; s.strip[b].y = top; s.strip[b].w = wide; s.strip[b].h = end - top; s.strip[b].first = b;
    s.strip[b].n = end > top ? cw : 0;
    const int sel = band_now();
    for (int i = 0; i < n; i++) {
        const int id = by_hz[b][i], cx = x0 + i * cw, fill = cw > 2 ? cw - 1 : cw;
        const pager_channel_t *c = &pager_plan[id];
        const uint8_t hue = channel_hue(c);
        if (id == sel) for (int r = 1; r <= bar; r++) body_cell(cx + fill / 2, y + r, ':', DIM);
        for (int k = 0; k < fill; k++) {
            body_cell(cx + k, y + bar, c->looks || c->visits ? LAP_BRAILLE(0xC0) : '.', c->looks || c->visits ? A(LAP_CYAN) : DIM);
            if (c->looks) column(cx + k, y + 1, bar, clampi((int)(c->over * 10), 0, 400) / 400.0f, hue);
        }
        if (c->pages) body_cell(cx + fill / 2, y + bar + 1, c->flex ? 'F' : 'P', YEL);
        if (id == rx.index) body_cell(cx + fill / 2, y + bar + 1, '^', WHT);
        for (int l = 1; l < PAGER_LANES; l++) if (rx.lane_hz[l] == c->hz) body_cell(cx + fill / 2, y + bar + 1, '+', WHT);
        if (id == sel && id != rx.index) body_cell(cx + fill / 2, y + bar + 1, '^', YEL);
    }
    mhz(f, sizeof(f), pager_plan[by_hz[b][0]].hz);
    if (w - 4 - wide > 9) body_str(x0 + wide + 1, y + 1, f, LAP_UI_DIM);
    mhz(f, sizeof(f), pager_plan[by_hz[b][n - 1]].hz);
    if (w - 4 - wide > 9) body_str(x0 + wide + 1, y + bar, f, LAP_UI_DIM);
}
/* Every channel of the plan: how often the radio stopped there, stayed for a pager signal, and read a page. */
static void draw_table(int x, int y, int w, int h, uint32_t now)
{
    int flat[4 * 64], n = 0, at = 0;
    const int sel = band_now();
    for (int b = 0; b < 4; b++) for (int i = 0; i < nby[b]; i++) { if (by_hz[b][i] == sel) at = n; flat[n++] = by_hz[b][i]; }
    char t[48], f[16];
    snprintf(t, sizeof(t), "%d of %d", at + 1, n);
    rule(x, y, w, "CHANNELS", t, LAP_UI_DIM);
    lap_put_str(x + 1, y + 1, "MHz        VISITS  HOLDS  PAGES   dB", A(LAP_MAGENTA | LAP_BRIGHT));
    const int cols = w >= 100 ? 2 : 1, rows = h - 2, seen = rows * cols, cw = w / cols;
    if (rows < 1) return;
    if (cols > 1) lap_put_str(x + cw + 1, y + 1, "MHz        VISITS  HOLDS  PAGES   dB", A(LAP_MAGENTA | LAP_BRIGHT));
    if (at < s.plan_top) s.plan_top = at;
    if (at >= s.plan_top + seen) s.plan_top = at - seen + 1;
    s.plan_top = clampi(s.plan_top, 0, n > seen ? n - seen : 0);
    s.lx = x; s.ly = y + 2; s.lw = w; s.lh = rows; s.lrow = 1; s.lcw = cw;
    const int x_left = x;
    w = cw;
    for (int i = 0; i < seen && s.plan_top + i < n; i++) {
        const int id = flat[s.plan_top + i], yy = s.ly + i % rows;
        x = x_left + i / rows * cw;
        const pager_channel_t *c = &pager_plan[id];
        const uint8_t hue = id == rx.index ? GRN : c->pages ? YEL : c->holds ? A(LAP_GREEN) : c->over >= 3 ? CYN : LAP_UI_DIM;
        lap_put_cell(x, yy, id == sel ? '>' : ' ', CYN);
        mhz(f, sizeof(f), c->hz);
        snprintf(t, sizeof(t), "%-9s %7lu %6lu %6lu", f, (unsigned long)c->visits, (unsigned long)c->holds, (unsigned long)c->pages);
        lap_put_str(x + 1, yy, t, id == sel ? WHT : hue);
        if (c->looks) { snprintf(t, sizeof(t), "%4d", (int)(c->over + 0.5f)); lap_put_str(x + 33, yy, t, hue); }
        /* the visits as a ladder, a rung for each doubling */
        int rungs = 0;
        for (uint32_t k = c->visits; k && rungs < 8; k /= 2) rungs++;
        if (w >= 46) for (int k = 0; k < 8; k++) lap_put_cell(x + 38 + k, yy, k < rungs ? '=' : '.', k < rungs ? (c->pages ? YEL : CYN) : DIM);
        if (w >= 56 && c->looks) { span(f, sizeof(f), lap_since(now, c->looked)); lap_put_str(x + w - 1 - (int)strlen(f), yy, f, LAP_UI_DIM); }
    }
}
static void draw_channel(int x, int y, int w, uint32_t now)
{
    const int i = band_now();
    char t[96], f[16];
    if (i < 0) {
        mhz(f, sizeof(f), rx.hz);
        snprintf(t, sizeof(t), "%s MHz is not on the plan", f);
        lap_put_str(x, y, t, LAP_UI_DIM);
        return;
    }
    const pager_channel_t *c = &pager_plan[i];
    mhz(f, sizeof(f), c->hz);
    int at = put(x, y, f, WHT);
    at = put(at, y, " MHz  ", LAP_UI_DIM);
    if (!c->looks) snprintf(t, sizeof(t), c->visits ? "visited, level not measured" : "not heard yet");
    else snprintf(t, sizeof(t), c->over >= 3 ? "%d dB over the noise" : "noise", (int)(c->over + 0.5f));
    at = put(at, y, t, channel_hue(c));
    if (c->looks && c->top > c->over + 3) { snprintf(t, sizeof(t), ", was %d", (int)(c->top + 0.5f)); put(at, y, t, LAP_UI_DIM); }
    at = x;
    if (c->looks) { span(f, sizeof(f), lap_since(now, c->looked)); snprintf(t, sizeof(t), "measured %s ago  ", f); at = put(at, y + 1, t, LAP_UI_DIM); }
    if (c->pages) { snprintf(t, sizeof(t), "%lu page%s, %s%s%s", (unsigned long)c->pages, c->pages == 1 ? "" : "s", c->pocsag ? "POCSAG" : "", c->pocsag && c->flex ? " and " : "", c->flex ? "FLEX" : ""); if (at + (int)strlen(t) <= x + w) put(at, y + 1, t, YEL); }
    else if (c->holds) put(at, y + 1, "pager signal, no page read", GRN);
}
static void page_band(int y0, int y1, uint32_t now)
{
    const int W = lap_cols() - 1, h = y1 - y0 - 2;
    memset(s.strip, 0, sizeof(s.strip));
    if (s.wide) {
        if (s.table) draw_table(0, y0, W, h, now);
        else for (int b = 0; b < 4; b++) draw_strip(b, b & 1 ? W / 2 + 1 : 0, y0 + (b / 2) * (h / 2), W / 2 - 1, h / 2);
    } else if (s.small && s.table) draw_table(0, y0, W, h, now);
    else if (s.small) {
        const int each = h / 2 > 4 ? h / 2 : 4;
        if (s.band_place) {
            const int i = band_now();
            s.band_at = i >= 0 && pager_plan[i].hz > 900000000u ? each * 2 : 0;
            s.band_place = false;
        }
        follow(&s.list_drag, &s.band_at, each * 4 - h, 0, W, y0, h);
        show_rows(y0, y0 + h, s.band_at);
        for (int b = 0; b < 4; b++) draw_strip(b, 0, y0 + b * each, W, each);
        show_rows(0, 0, 0);
    } else {
        const int bars = h * 9 / 16;
        for (int b = 0; b < 4; b++) draw_strip(b, 0, y0 + b * bars / 4, W, bars / 4);
        draw_table(0, y0 + bars + 1, W, h - bars - 2, now);
    }
    draw_channel(1, y1 - 2, W - 2, now);
}

/* ---- SIGNAL ---- */
static void draw_symbols(int x, int y, int w, int h, const lap_pager_signal_t *g, int hist)
{
    const int cols = clampi(w - hist - 1, 1, 128);
    static uint8_t cell[128][32];
    static int bin[128];
    memset(cell, 0, sizeof(cell));
    memset(bin, 0, sizeof(bin));
    h = clampi(h, 1, 32);
    const int n = g->symbols < LAP_PAGER_SYMBOLS ? (int)g->symbols : LAP_PAGER_SYMBOLS;
    for (int i = 0; i < n; i++) {
        const int v = g->symbol[(g->symbols - 1 - (uint32_t)i) % LAP_PAGER_SYMBOLS];
        const int r = clampi((127 - v) * h * 4 / 255, 0, h * 4 - 1);
        bin[r]++;
        const int c = 2 * cols - 1 - i;
        if (c >= 0) cell[c / 2][r / 4] |= DOT[r % 4][c & 1];
    }
    int most = 1;
    for (int r = 0; r < h * 4; r++) if (bin[r] > most) most = bin[r];
    for (int r = 0; r < h; r++) {
        /* two levels: clear near the edges, doubtful in the middle; four: every quarter has its own */
        const float at = fabsf(1 - 2 * ((float)r + 0.5f) / (float)h);
        const uint8_t hue = g->levels == 4 ? (at > 0.62f ? GRN : CYN) : at > 0.55f ? GRN : at > 0.25f ? YEL : RED;
        for (int c = 0; c < cols; c++) body_cell(x + c, y + r, cell[c][r] ? LAP_BRAILLE(cell[c][r]) : r == h / 2 && c % 4 == 0 ? '.' : ' ', cell[c][r] ? hue : DIM);
        body_cell(x + cols, y + r, '|', DIM);
        for (int c = 0; c < hist; c++) {
            int d = 0;
            for (int q = 0; q < 4; q++) for (int side = 0; side < 2; side++) if (bin[r * 4 + q] * hist * 2 > (c * 2 + side) * most && bin[r * 4 + q]) d |= DOT[q][side];
            if (d) body_cell(x + cols + 1 + c, y + r, LAP_BRAILLE(d), hue);
        }
    }
}
/* -3..3 kHz, where the sender is beside the tuned frequency. */
static void draw_offset(int x, int y, int w, const lap_pager_signal_t *g)
{
    char t[32];
    const int bw = w - 1;
    body_line(x, y, bw, '-', DIM);
    for (int k = -2; k <= 2; k++) body_cell(x + (k + 3) * (bw - 1) / 6, y, '+', DIM);
    body_cell(x + (bw - 1) / 2, y, '|', WHT);
    const int at = x + (int)((clampi((int)g->offset_hz, -3000, 3000) + 3000) * (long)(bw - 1) / 6000);
    body_cell(at, y, LAP_BLOCK, g->carrier ? YEL : DIM);
    snprintf(t, sizeof(t), "%+d Hz", (int)g->offset_hz);
    body_str(clampi(at - (int)strlen(t) / 2, x, x + bw - (int)strlen(t)), y + 1, t, g->carrier ? YEL : LAP_UI_DIM);
}
static void draw_words(int x, int y, int w, const lap_pager_signal_t *g)
{
    const uint32_t clean = g->words - g->repaired - g->lost;
    char t[64];
    int at = x;
    if (!g->words) { body_line(x, y, w, '-', DIM); put(x, y + 1, "no word of the code yet", LAP_UI_DIM); return; }
    const int a = (int)((uint64_t)clean * (uint64_t)w / g->words), b = (int)((uint64_t)(clean + g->repaired) * (uint64_t)w / g->words);
    for (int c = 0; c < w; c++) body_cell(x + c, y, LAP_BLOCK, c < a ? GRN : c < b ? YEL : RED);
    snprintf(t, sizeof(t), "clean %lu", (unsigned long)clean); at = put(at, y + 1, t, GRN) + 2;
    snprintf(t, sizeof(t), "mended %lu", (unsigned long)g->repaired); at = put(at, y + 1, t, YEL) + 2;
    snprintf(t, sizeof(t), "lost %lu", (unsigned long)g->lost); put(at, y + 1, t, RED);
}
static void page_signal(int y0, int y1)
{
    const int W = lap_cols() - 1, h = y1 - y0, l = lane_now();
    const lap_pager_signal_t *g = pager_rx_signal(l);
    char t[64], f[16];
    if (rx.chip) {
        rule(0, y0, W, "FROM THE LORA CHIP", rx.radio, LAP_UI_DIM);
        put(1, y0 + 2, "The chip reports its bit decisions.", LAP_UI_TEXT);
        put(1, y0 + 3, "I/Q radios can show the signal levels.", LAP_UI_DIM);
        return;
    }
    mhz(f, sizeof(f), l ? rx.lane_hz[l] : rx.hz);
    if (g->baud) snprintf(t, sizeof(t), "%s %d, %d tones", g->protocol == LAP_PAGER_FLEX ? "FLEX" : "POCSAG", g->baud, g->levels);
    else snprintf(t, sizeof(t), g->carrier ? "two tones, no pager code yet" : "no signal with two tones");
    const int side = s.wide ? 44 : 0, pw = W - side, low = s.wide ? 0 : 10;
    const int scope = s.small ? h - 8 : h - 2 - low;
    if (s.small) {
        const int extra = scope + low + 2 - h;
        follow(&s.list_drag, &s.signal_at, extra, 0, W, y0, h);
        show_rows(y0, y1, s.signal_at);
        y1 += extra;
    }
    rule(0, y0, pw, "BITS AS THEY ARRIVE", t, g->baud ? GRN : LAP_UI_DIM);
    int most = scope;
    if (!s.wide && !s.small && rx.lanes > 1) {              /* room for the other channels under it */
        const int each = most / rx.lanes;
        int y = y0 + 1 + most - each * (rx.lanes - 1);
        most -= each * (rx.lanes - 1);
        for (int i = 0; i < PAGER_LANES; i++) {
            if (i == l || (i && !rx.lane_hz[i])) continue;
            const lap_pager_signal_t *o = pager_rx_signal(i);
            char a[40], b[16];
            mhz(b, sizeof(b), i ? rx.lane_hz[i] : rx.hz);
            if (o->baud) snprintf(a, sizeof(a), "%s %d, %d tones", o->protocol == LAP_PAGER_FLEX ? "FLEX" : "POCSAG", o->baud, o->levels);
            else snprintf(a, sizeof(a), "nothing decoded yet");
            rule(0, y, pw, b, a, o->baud ? GRN : LAP_UI_DIM);
            draw_symbols(1, y + 1, pw - 2, each - 1, o, 9);
            y += each;
        }
    }
    draw_symbols(1, y0 + 1, pw - 2, most, g, s.wide ? 14 : 9);
    const int at = put(1, y1 - low - 1, "older", DIM);
    body_line(at + 1, y1 - low - 1, pw - at - (s.wide ? 34 : 29), '-', DIM);
    body_str(pw - (s.wide ? 32 : 27), y1 - low - 1, "now", DIM);
    if (g->symbols) { snprintf(t, sizeof(t), "%d%% clear", (int)(g->quality * 100)); body_str(pw - 2 - (int)strlen(t), y1 - low - 1, t, g->quality > 0.8f ? GRN : g->quality > 0.6f ? YEL : RED); }
    const int x = s.wide ? pw + 1 : 0, w = s.wide ? side - 1 : W;
    int y = s.wide ? y0 : y1 - low;
    rule(x, y, w, "WORDS OF THE CODE", f, WHT);
    draw_words(x + 1, y + 1, w - 2, g);
    y += 3;
    y++;
    snprintf(t, sizeof(t), "%d Hz each way", (int)g->deviation_hz);
    rule(x, y, w, "SENDER BESIDE THE CHANNEL", g->deviation_hz > 0 ? t : "", LAP_UI_DIM);
    draw_offset(x + 1, y + 1, w - 2, g);
    y += 4;
    if (y < y1) {
        snprintf(t, sizeof(t), "%lu bits put right", (unsigned long)g->bits_fixed);
        int k = put(x + 1, y, t, YEL);
        const int i = l ? pager_plan_find(rx.lane_hz[l]) : rx.index;
        if (i >= 0 && pager_plan[i].looks) { snprintf(t, sizeof(t), ", %d dB over the noise", (int)(pager_plan[i].over + 0.5f)); if (k + (int)strlen(t) < x + w) k = put(k, y, t, CYN); }
        if (rx.gaps) { snprintf(t, sizeof(t), "%d breaks in the stream", rx.gaps); if (y + 1 < y1) put(x + 1, y + 1, t, RED); }
    }
    show_rows(0, 0, 0);
}

/* ---- the app ---- */
static bool key(lap_key_t k, char ch);
static void show_page(int page)
{
    if (page == s.page) return;
    s.page = page;
    s.list_drag = (lap_scroll_t){0};
    s.detail_drag = (lap_scroll_t){0};
}

static void draw(void)
{
    pager_rx_tick();
    pager_log_pump();
    const uint32_t now = lap_millis();
    lap_clear(LAP_UI_DIM);
    sort_who();
    keep_pick();
    layout();
    if (s.small) {
        const int way = lap_swipe();
        if (way == LAP_SWIPE_LEFT) key(LAP_KEY_RIGHT, 0);
        else if (way == LAP_SWIPE_RIGHT) key(LAP_KEY_LEFT, 0);
    }
    draw_head();
    draw_tabs();
    s.lh = 0;
    const int y0 = s.tab_y + s.tab_h, y1 = s.ky - 1;
    if (s.page == PAGE_PAGES) page_pages(y0, y1, now);
    else if (s.page == PAGE_WHO) page_who(y0, y1, now);
    else if (s.page == PAGE_BAND) page_band(y0, y1, now);
    else page_signal(y0, y1);
    char t[96];
    pager_log_status(t, sizeof(t));
    lap_put_str(1, y1, t, t[0] == 'S' ? RED : LAP_UI_DIM);
    lap_ui_keys(0, s.ky, lap_cols(), s.kh, s.keys, s.nkeys, -1);
}

static void step_band(int d)            /* the next channel up or down the band */
{
    const int now = band_now();
    int flat[256], n = 0, at = 0;
    for (int b = 0; b < 4; b++) for (int i = 0; i < nby[b]; i++) { if (by_hz[b][i] == now) at = n; flat[n++] = by_hz[b][i]; }
    if (n) {
        s.band = flat[(at + d + n) % n];
        s.band_place = true;
    }
}
static bool key(lap_key_t k, char ch)
{
    const bool c = k == LAP_KEY_CHAR;
    if (c && ch >= 'A' && ch <= 'Z') ch = (char)(ch + 'a' - 'A');
    if (k == LAP_KEY_TAB || (c && (ch == 'p' || ch == 'v'))) { show_page((s.page + 1) % PAGES); return true; }
    const bool less = k == LAP_KEY_UP || (c && ch == ','), more = k == LAP_KEY_DOWN || (c && ch == '.');
    const bool left = k == LAP_KEY_LEFT, right = k == LAP_KEY_RIGHT;
    if (s.page == PAGE_BAND) {
        if (left || right || less || more) { step_band(left || less ? -1 : 1); return true; }
        if ((k == LAP_KEY_ENTER || (c && ch == 'h')) && band_now() >= 0) { pager_rx_manual(pager_plan[band_now()].hz, rx.mode); return true; }
        if (c && ch == 'b') { s.table = !s.table; return true; }
        if (c && ch == 't') { lap_numpad_open("TUNE", "MHz", rx.hz / 1000000.0, set_hz); return true; }
    } else if (left || right) { show_page((s.page + (left ? PAGES - 1 : 1)) % PAGES); return true; }
    if (s.page == PAGE_PAGES) {
        if (less || more || (c && ch == 'n')) { pick(s.sel + (less ? -1 : 1)); return true; }
        if (s.only >= 0 && (k == LAP_KEY_BACK || (c && ch == 'a'))) { s.only = -1; s.sel_ms = 0; s.top = 0; return true; }
    } else if (s.page == PAGE_WHO) {
        if (less || more) { if (s.norder) s.who = s.order[clampi(who_row() + (less ? -1 : 1), 0, s.norder - 1)]; s.reveal = true; return true; }
        if ((k == LAP_KEY_ENTER || (c && ch == 'a')) && who_now() >= 0) { s.only = who_now(); s.sel_ms = 0; s.top = 0; show_page(PAGE_PAGES); return true; }
        if (c && ch == 'w') { s.most = !s.most; s.reveal = true; return true; }
    } else if (s.page == PAGE_SIGNAL && c && ch == 'c') {
        for (int i = 1; i <= PAGER_LANES; i++) { const int l = (lane_now() + i) % PAGER_LANES; if (!l || rx.lane_hz[l]) { s.lane = l; break; } }
        return true;
    }
    if (!c) return false;
    switch (ch) {
    case 'm': if (rx.automatic) pager_rx_manual(rx.hz, rx.mode); else pager_rx_auto(); s.band = -1; return true;
    case 'o': lap_options_open(&OPTIONS); return true;
    case 'r': pager_rx_fixture(); return true;
    default: return false;
    }
}
static bool touch(int col, int row)
{
    if (s.list_drag.dragging || s.detail_drag.dragging) return true;
    const int b = lap_ui_key_hit(col, row);
    if (b >= 0) return key(LAP_KEY_CHAR, s.keys[b].key);
    if (row >= s.ky) return true;
    if (row >= s.tab_y && row < s.tab_y + s.tab_h) {
        const int i = lap_ui_tab_hit(col, s.cols, PAGES);
        if (i >= 0) show_page(i);
        return true;
    }
    if (s.lh && row >= s.ly && row < s.ly + s.lh && col >= s.lx && col < s.lx + s.lw) {
        const int i = (row - s.ly) / s.lrow;
        if (s.page == PAGE_PAGES) { if (i < (int)sizeof(s.item) && s.item[i] != 0xFF) pick(s.item[i]); }
        else if (s.page == PAGE_WHO && s.who_top + i < s.norder) s.who = s.order[s.who_top + i];
        else if (s.page == PAGE_BAND) {
            int at = s.plan_top + i + (s.lcw > 0 && col >= s.lx + s.lcw ? s.lh : 0);
            for (int b = 0; b < 4; b++) { if (at < nby[b]) { s.band = by_hz[b][at]; break; } at -= nby[b]; }
        }
        return true;
    }
    if (s.page == PAGE_BAND) for (int k = 0; k < 4; k++) {
        if (!s.strip[k].n || row < s.strip[k].y || row >= s.strip[k].y + s.strip[k].h || col < s.strip[k].x || col >= s.strip[k].x + s.strip[k].w) continue;
        /* one cell a channel is narrower than a finger: the strongest under it */
        const int cw = s.strip[k].n, at = (col - s.strip[k].x) / cw, near = cw > 1 ? 0 : 1;
        int best = clampi(at, 0, nby[k] - 1);
        for (int i = at - near; i <= at + near; i++) if (i >= 0 && i < nby[k] && pager_plan[by_hz[k][i]].over > pager_plan[by_hz[k][best]].over + 3) best = i;
        s.band = by_hz[k][best];
        return true;
    }
    return false;
}

static void enter(void)
{
    memset(&s, 0, sizeof(s));
    s.who = s.only = s.band = s.together_for = -1;
    s.detail_cap = -1;
    s.band_place = true;
    pager_history_init();
    pager_rx_enter();
    sort_plan();
}
static void leave(void) { pager_rx_leave(); pager_log_pump(); }

LAP_APP(.id = "pagers", .name = "PAGERS", .sub = "who is paged, and what it says", .version = "2.1.1",
        .author = "LakeShark", .icon = LAP_ICON_TOWER, .color = LAP_CYAN, .flags = LAP_CAP_RADIO_RX,
        .enter = enter, .draw = draw, .leave = leave, .key = key, .touch = touch);
