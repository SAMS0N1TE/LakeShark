/* SPDX-License-Identifier: GPL-3.0-only */
/* POCSAG on the OLED.
 *
 *   BOARD  a departures board of the last three pages: capcode, kind
 *          (A alpha, N numeric, T tone only, ? unsure) and function on split flaps,
 *          length and age beside them. A new page flips in at the top and
 *          the rows below flip to the ones before it, left to right.
 *   FEED   the pages, newest first, as numbers; OK opens one.
 *   STATS  codewords a second over the last minute, the busiest capcodes,
 *          the decoder's counts.
 *   CONFIG frequency, rate, polarity, and TEXT: message text is shown only
 *          when this is on (off by default, as on the P4).
 *
 * LEFT / RIGHT switch BOARD, FEED and STATS; OK starts the receiver when it
 * is stopped; MENU opens CONFIG. */
#include "napp.h"
#include "napp_flap.h"
#include "pg_view.h"

int pg_cmd(int argc, char **argv);   /* pocsag.c: the console's `app do` */
volatile bool pg_animating;

enum { V_BOARD, V_FEED, V_STATS, V_N };
static int view = V_BOARD, page_detail = -1, f_cur, f_top, c_cur, c_top;
static bool in_cfg;

/* the pending settings, CONFIG's rows; applied on leaving */
static uint32_t c_hz;
static uint16_t c_baud;
static bool c_inv, c_text, c_dirty;

static void run(const char *line)
{
    char b[64], *v[8];
    int n = 0;
    snprintf(b, sizeof(b), "%s", line);
    for(char *p = b; *p && n < 8;) {
        while(*p == ' ') *p++ = 0;
        if(!*p) break;
        v[n++] = p;
        while(*p && *p != ' ') p++;
    }
    pg_cmd(n, v);
}

static void mhz_str(char *b, size_t n, uint32_t hz)
{
    snprintf(b, n, "%lu.%04lu", (unsigned long)(hz / 1000000), (unsigned long)(hz % 1000000 / 100));
    /* 152.6000 -> 152.600 */
    size_t l = strlen(b);
    if(l > 4 && b[l - 1] == '0') b[l - 1] = 0;
}

/* A alpha, N numeric, T tone only, ? the decoder could not tell */
static char kind_char(const pg_page_t *p)
{
    const char k = p->kind;
    return k == 'A' || k == 'N' || k == 'T' ? k : '?';
}

/* ------------------------------------------------------------ BOARD */
#define ROWS 3
#define CAPW 7
typedef struct { flap_t cap[CAPW], kind, func; } brow_t;
static brow_t R[ROWS];
static uint32_t shown_pages = 0xFFFFFFFFu;
static const int RY[ROWS] = {11, 25, 39};

static void board_init(void)
{
    for(int r = 0; r < ROWS; r++) {
        for(int i = 0; i < CAPW; i++) R[r].cap[i] = (flap_t){SMALL, (int16_t)(1 + i * 8), (int16_t)RY[r], ' ', ' ', 0};
        R[r].kind = (flap_t){SMALL, 62, (int16_t)RY[r], ' ', ' ', 0};
        R[r].func = (flap_t){SMALL, 71, (int16_t)RY[r], ' ', ' ', 0};
    }
}

/* the k-th newest page, or NULL */
static const pg_page_t *nth(int k)
{
    if(k >= PV.count) return NULL;
    return &PV.recent[(PV.head + PG_RECENT - 1 - k) % PG_RECENT];
}

static void board_set(uint32_t now)
{
    unsigned lag = 0;
    for(int r = 0; r < ROWS; r++) {
        const pg_page_t *p = nth(r);
        char cap[CAPW + 1] = "       ", k = ' ', f = ' ';
        if(p) {
            snprintf(cap, sizeof(cap), "%7lu", (unsigned long)(p->capcode % 10000000u));
            k = kind_char(p);
            f = (char)('0' + (p->func & 3));
        }
        for(int i = 0; i < CAPW; i++) if(R[r].cap[i].cur != cap[i]) { flap_set(&R[r].cap[i], cap[i], now, lag); lag += 22; }
        if(R[r].kind.cur != k) { flap_set(&R[r].kind, k, now, lag); lag += 22; }
        if(R[r].func.cur != f) { flap_set(&R[r].func, f, now, lag); lag += 22; }
        lag += 40;
    }
}

static void draw_board(uint32_t now)
{
    clear();
    char m[16], b[40], tag[16];
    mhz_str(m, sizeof(m), PV.hz);
    header("PAGERS", PV.state == PG_IDLE ? "STOPPED" : m);
    if(PV.pages != shown_pages) { board_set(now); shown_pages = PV.pages; }
    bool moving = false;
    for(int r = 0; r < ROWS; r++) {
        for(int i = 0; i < CAPW; i++) moving |= flap_draw(&R[r].cap[i], now);
        moving |= flap_draw(&R[r].kind, now);
        moving |= flap_draw(&R[r].func, now);
        const pg_page_t *p = nth(r);
        if(p) {
            char a[8];
            age_str(a, sizeof(a), now - p->napp_ms);
            snprintf(b, sizeof(b), "%luB", (unsigned long)p->len);
            small(81, RY[r] + 3, b, true);
            small(127 - small_w(a), RY[r] + 3, a, true);
        }
    }
    if(!PV.count) {
        fill(0, 10, 127, 52, false);
        small(4, 18, PV.state == PG_IDLE ? "OK STARTS THE RECEIVER" : "LISTENING", true);
        snprintf(b, sizeof(b), "%s MHZ  %u %s", m, PV.baud, PV.inv ? "INVERTED" : "NORMAL");
        small(4, 28, b, true);
        if(PV.state != PG_IDLE) small(4, 38, PV.syncs ? "SYNC HEARD, NO PAGE YET" : "NO SYNC YET", true);
    }
    /* the state: a lit bar while the decoder holds a sync */
    snprintf(b, sizeof(b), "%s %u%c", PV.state == PG_SYNCED ? "SYNC" : PV.state == PG_LISTENING ? "RX" : "OFF", PV.baud, PV.inv ? 'I' : 'N');
    if(PV.rssi_now != PG_NO_RSSI) { const int l = (int)strlen(b); snprintf(b + l, sizeof(b) - l, "  %d DBM", PV.rssi_now / 10); }
    snprintf(tag, sizeof(tag), "%lu", (unsigned long)PV.pages);
    strip(b, tag);
    pg_animating = moving;
    if(moving) napp_next_frame(25);
    else napp_next_frame(1000);   /* the ages */
}

/* ------------------------------------------------------------ FEED */
static void page_line(char *b, size_t n, const pg_page_t *p, uint32_t now)
{
    char t[12];
    if(p->utc) snprintf(t, sizeof(t), "%02u:%02u:%02u", p->h, p->m, p->s);
    else age_str(t, sizeof(t), now - p->napp_ms);
    const char k = kind_char(p);
    snprintf(b, n, "%-8s %7lu %c%u %3luB", t, (unsigned long)p->capcode, k, p->func & 3, (unsigned long)p->len);
}

static void draw_feed(uint32_t now)
{
    clear();
    char m[16], b[48];
    mhz_str(m, sizeof(m), PV.hz);
    header("FEED", m);
    const int n = PV.count;
    if(!n) { empty_note(PV.state == PG_IDLE ? "STOPPED" : "LISTENING", "NO PAGE YET"); return; }
    if(f_cur >= n) f_cur = n - 1;
    if(f_cur < f_top) f_top = f_cur;
    if(f_cur > f_top + 5) f_top = f_cur - 5;
    for(int r = 0; r < 6 && f_top + r < n; r++) {
        const pg_page_t *p = nth(f_top + r);
        const int y = 11 + r * 8;
        const bool sel = f_top + r == f_cur;
        if(sel) fill(0, y - 1, 127, y + 6, true);
        page_line(b, sizeof(b), p, now);
        small(1, y, b, !sel);
    }
    snprintf(b, sizeof(b), "%d OF %d", f_cur + 1, n);
    strip(b, "OK OPENS");
}

static void draw_detail(uint32_t now)
{
    clear();
    if(page_detail >= PV.count) { page_detail = -1; return; }
    const pg_page_t *p = nth(page_detail);
    char b[48], a[8];
    snprintf(b, sizeof(b), "%lu", (unsigned long)p->capcode);
    header("PAGE", b);
    const char kc = kind_char(p);
    const char *kind = kc == 'A' ? "ALPHA" : kc == 'N' ? "NUMERIC" : kc == 'T' ? "TONE ONLY" : "ALPHA OR NUMERIC?";
    snprintf(b, sizeof(b), "%s  FUNCTION %u  %luB", kind, p->func & 3, (unsigned long)p->len);
    small(0, 11, b, true);
    age_str(a, sizeof(a), now - p->napp_ms);
    if(p->utc) snprintf(b, sizeof(b), "%02u:%02u:%02u UTC  %s AGO", p->h, p->m, p->s, a);
    else snprintf(b, sizeof(b), "%s AGO", a);
    small(0, 18, b, true);
    snprintf(b, sizeof(b), "%d DBM  %lu BIT FIXES", p->rssi == PG_NO_RSSI ? 0 : p->rssi / 10, (unsigned long)p->fixes);
    small(0, 25, b, true);
    hline(0, 127, 32, true);
    if(p->text[0]) {
        /* the text: two lines of 21 */
        char line[22];
        const size_t L = strlen(p->text);
        for(int r = 0; r < 2 && (size_t)(r * 21) < L; r++) {
            snprintf(line, sizeof(line), "%.21s", p->text + r * 21);
            text(0, 35 + r * 9, line, false);
        }
    } else small(0, 38, PV.text ? "NO TEXT IN THIS PAGE" : "TEXT IS OFF (CONFIG)", true);
    strip("BACK: THE FEED", NULL);
}

/* ------------------------------------------------------------ STATS */
static void draw_stats(uint32_t now)
{
    (void)now;
    clear();
    char b[48];
    header("STATS", PV.state == PG_SYNCED ? "SYNC" : PV.state == PG_LISTENING ? "RX" : "OFF");
    /* codewords a second, the last 64 s, right is now: solid bars */
    unsigned mx = 16;
    for(int i = 0; i < PG_HISTORY; i++) if(PV.activity[i] > mx) mx = PV.activity[i];
    const int x0 = 0, y1 = 33, hgt = 21;
    for(int i = 0; i < PG_HISTORY; i++) {
        const unsigned v = PV.activity[(PV.activity_head + PG_HISTORY - i) % PG_HISTORY];
        if(!v) continue;
        int h = (int)(v * hgt / mx);
        if(h < 2) h = 2;
        const int x = x0 + (PG_HISTORY - 1 - i);
        vline(x, y1 - h, y1, true);
    }
    hline(x0, x0 + PG_HISTORY - 1, y1 + 1, true);
    small(0, 36, "CODEWORDS / S", true);
    /* the busiest capcodes */
    small(68, 11, "TOP CAPCODES", true);
    for(int i = 0; i < 4 && i < PV.top_count; i++) {
        snprintf(b, sizeof(b), "%7lu %3lu", (unsigned long)PV.top[i].capcode, (unsigned long)PV.top[i].count);
        small(68, 18 + i * 6, b, true);
    }
    if(!PV.top_count) small(68, 18, "NONE YET", true);
    snprintf(b, sizeof(b), "SYNC %lu  BATCH %lu  CW %lu", (unsigned long)PV.syncs, (unsigned long)PV.batches, (unsigned long)PV.codewords);
    small(0, 44, b, true);
    snprintf(b, sizeof(b), "FIXED %lu  BAD %lu", (unsigned long)PV.fixed, (unsigned long)PV.bad);
    char tag[16];
    snprintf(tag, sizeof(tag), "%lu PG", (unsigned long)PV.pages);
    strip(b, tag);
    napp_next_frame(1000);
}

/* ------------------------------------------------------------ CONFIG */
static int cfg_rows(crow_t *r)
{
    int n = 0;
    r[n] = (crow_t){"MHZ", "", "LEFT / RIGHT 12.5 KHZ", RK_VAL, 0, c_hz != PV.hz};
    mhz_str(r[n].val, sizeof(r[n].val), c_hz); n++;
    r[n] = (crow_t){"RATE", "", "512, 1200 OR 2400 BAUD", RK_VAL, 1, c_baud != PV.baud};
    snprintf(r[n].val, sizeof(r[n].val), "%u", c_baud); n++;
    r[n] = (crow_t){"POLARITY", "", "152.600 HERE: INVERTED", RK_VAL, 2, c_inv != PV.inv};
    snprintf(r[n].val, sizeof(r[n].val), "%s", c_inv ? "INVERTED" : "NORMAL"); n++;
    r[n] = (crow_t){"TEXT", "", "MESSAGE TEXT: OPT-IN", RK_VAL, 3, c_text != PV.text};
    snprintf(r[n].val, sizeof(r[n].val), "%s", c_text ? "SHOWN" : "OFF"); n++;
    return n;
}
static void cfg_open(void) { pg_lock(); c_hz = PV.hz; c_baud = PV.baud; c_inv = PV.inv; c_text = PV.text; pg_unlock(); c_dirty = false; in_cfg = true; }
static void cfg_change(int id, int d)
{
    if(id == 0) c_hz = (uint32_t)((int64_t)c_hz + d * 12500);
    else if(id == 1) c_baud = c_baud == 512 ? (d > 0 ? 1200 : 2400) : c_baud == 1200 ? (d > 0 ? 2400 : 512) : (d > 0 ? 512 : 1200);
    else if(id == 2) c_inv = !c_inv;
    else c_text = !c_text;
    c_dirty = true;
}
static void cfg_apply(void)
{
    if(!c_dirty) return;
    char b[64], m[16];
    if(c_text != PV.text) { snprintf(b, sizeof(b), "text %s", c_text ? "on" : "off"); run(b); }
    if(c_hz != PV.hz || c_baud != PV.baud || c_inv != PV.inv) {
        snprintf(m, sizeof(m), "%lu.%06lu", (unsigned long)(c_hz / 1000000), (unsigned long)(c_hz % 1000000));
        snprintf(b, sizeof(b), "start %s %u %c", m, c_baud, c_inv ? 'I' : 'N');
        run(b);
    }
    c_dirty = false;
}

/* ------------------------------------------------------------ the app's UI */
void pgui_open(void) { board_init(); shown_pages = 0xFFFFFFFFu; }
void pgui_close(void) { }

void pgui_draw(uint32_t now)
{
    if(in_cfg) {
        crow_t r[4];
        const int n = cfg_rows(r);
        cfg_draw("PAGERS", r, n, &c_cur, &c_top);
        return;
    }
    pg_animating = false;
    pg_lock();
    if(page_detail >= 0) draw_detail(now);
    else if(view == V_FEED) draw_feed(now);
    else if(view == V_STATS) draw_stats(now);
    else draw_board(now);
    pg_unlock();
}

bool pgui_key(int k, uint32_t now)
{
    (void)now;
    if(in_cfg) {
        crow_t r[4];
        const int n = cfg_rows(r);
        if(k == UI_UP) { c_cur = (c_cur + n - 1) % n; return true; }
        if(k == UI_DOWN || k == UI_NEXT) { c_cur = (c_cur + 1) % n; return true; }
        if(k == UI_LEFT || k == UI_RIGHT) { cfg_change(r[c_cur].id, k == UI_LEFT ? -1 : 1); return true; }
        if(k == UI_BACK || k == UI_CFG || k == UI_OK) { in_cfg = false; cfg_apply(); return true; }
        return false;
    }
    if(page_detail >= 0) {
        if(k == UI_BACK || k == UI_LEFT || k == UI_OK) { page_detail = -1; return true; }
        if(k == UI_UP && page_detail > 0) { page_detail--; return true; }
        if(k == UI_DOWN) { pg_lock(); if(page_detail + 1 < PV.count) page_detail++; pg_unlock(); return true; }
        return true;
    }
    if(k == UI_CFG) { cfg_open(); return true; }
    if(k == UI_RIGHT) { view = (view + 1) % V_N; return true; }
    if(k == UI_LEFT && view != V_BOARD) { view--; return true; }
    if(view == V_FEED) {
        if(k == UI_UP) { if(f_cur) f_cur--; return true; }
        if(k == UI_DOWN) { f_cur++; return true; }
        if(k == UI_OK) { pg_lock(); if(PV.count) page_detail = f_cur; pg_unlock(); return true; }
    }
    if(k == UI_OK) { run(napp_radio_running() ? "stop" : "start"); return true; }
    return false;
}
