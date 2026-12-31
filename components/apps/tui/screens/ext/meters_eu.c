/* See meters_eu.h. */

#include "meters_eu.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../ls_drag_scroll.h"
#include "scr_sq_kit.h"
#include "esp_attr.h"

#define INK(c)  ls_ink_hue(TUI_ATTR((c), TUI_BLACK))
#define VALUE   INK(TUI_WHITE | TUI_BRIGHT)
#define NOTE    LS_ATTR_DIM
#define GHOST   LS_ATTR_FAINT

static EXT_RAM_BSS_ATTR lsw_store_t s_view;
static exp_wmbus_live_t s_live;
static uint32_t s_seq = UINT32_MAX, s_good;
static int s_top, s_fit = 1;
static ls_drag_scroll_t s_drag;

/* The channel's level: eight readings a second for 30 s. */
#define TRACE    240
#define TRACE_US 30000000
#define GAP_US   500000
static EXT_RAM_BSS_ATTR struct { int64_t us; int16_t db; } s_trace[TRACE];
static int s_head, s_traced;

const exp_wmbus_live_t *meu_live(void) { return &s_live; }

void meu_forget(void)
{
    s_top = s_traced = 0;
    s_seq = UINT32_MAX;
}

bool meu_refresh(int64_t now_us)
{
    (void)now_us;
    const int64_t before = s_live.noise_us;
    exp_wmbus_live(&s_live);
    if (s_live.noise != LSW_NO_RSSI && s_live.noise_us != before) {
        s_head = (s_head + 1) % TRACE;
        s_trace[s_head].us = s_live.noise_us;
        s_trace[s_head].db = s_live.noise;
        if (s_traced < TRACE) s_traced++;
    }
    lap_meter_address_t first = { { 0 } };
    const bool scrolled = s_top > 0 && s_top < s_view.count;
    if (scrolled) first = s_view.m[s_top].address;
    if (exp_wmbus_snapshot(&s_view, &s_seq) && scrolled) {
        /* A meter heard goes to the top; the rows being read stay put. */
        for (int i = 0; i < s_view.count; i++)
            if (!memcmp(&s_view.m[i].address, &first, sizeof(first))) { if (i > s_top) s_top = i; break; }
    }
    const bool heard = s_live.good > s_good;
    s_good = s_live.good;
    return heard;
}

const char *meu_state(void)
{
    if (!s_live.open) return "OPENING RADIO";
    if (s_live.too_long) return "FRAME TOO LONG";
    return s_live.bytes ? "LISTENING" : "FINDING FRAME SIZE";
}

static void clamp(void)
{
    if (s_top > s_view.count - s_fit) s_top = s_view.count - s_fit;
    if (s_top < 0) s_top = 0;
}

void meu_scroll(int by)
{
    s_top += by == MEU_PAGE ? s_fit : by == -MEU_PAGE ? -s_fit : by;
    clamp();
}

bool meu_tap_is_drag(void) { return ls_drag_scroll_tap_is_lift(&s_drag); }

void meu_title(char *out, size_t n, int rows)
{
    s_fit = rows - 2 > 1 ? rows - 2 : 1;            /* the column names and their rule */
    clamp();
    if (s_view.count > s_fit) snprintf(out, n, "METERS %d-%d/%d", s_top + 1, s_top + s_fit, s_view.count);
    else snprintf(out, n, "%d METER%s", s_view.count, s_view.count == 1 ? "" : "S");
}

static void put(tui_surface *sf, tui_rect clip, int x, int y, const char *s, uint8_t at)
{
    tui_put_str(sf, clip, x, y, s, at);
}

static void level(char out[12], int16_t db)
{
    if (db == LSW_NO_RSSI) snprintf(out, 12, "---");
    else snprintf(out, 12, "%.1f", db / 10.0);
}

/* ---------------------------------------------------------------- idle -- */

/* The level over the last 30 s, now at the right. */
static void chart(tui_surface *sf, tui_rect r, int64_t now_us)
{
    if (r.h < 5 || r.w < 20 || !s_traced) return;
    int lo = INT16_MAX, hi = INT16_MIN, n = 0;
    for (; n < s_traced; n++) {
        const int i = (s_head + TRACE - n) % TRACE;
        if (now_us - s_trace[i].us > TRACE_US) break;
        if (s_trace[i].db < lo) lo = s_trace[i].db;
        if (s_trace[i].db > hi) hi = s_trace[i].db;
    }
    if (!n) return;
    /* Outwards to 5 dB, and at least 20 dB from bottom to top. */
    lo = (int)floorf((float)(lo - 10) / 50) * 5;
    hi = (int)ceilf((float)(hi + 10) / 50) * 5;
    while (hi - lo < 20) { hi += 5; lo -= 5; }
    char t[24];
    put(sf, r, r.x, r.y, "dBm", NOTE);
    put(sf, r, r.x + 5, r.y, "30 s ago", NOTE);
    put(sf, r, r.x + r.w - 3, r.y, "NOW", NOTE);
    const tui_rect g = tui_rect_make(r.x + 5, r.y + 1, r.w - 5, r.h - 1);
    snprintf(t, sizeof(t), "%4d", hi);
    put(sf, r, r.x, g.y, t, VALUE);
    snprintf(t, sizeof(t), "%4d", lo);
    put(sf, r, r.x, g.y + g.h - 1, t, VALUE);
    for (int db = lo + 5; db < hi; db += 5) {
        const int y = g.y + (hi - db) * (g.h * 4 - 1) / (hi - lo) / 4;
        for (int x = g.x; x < g.x + g.w; x += 4) tui_put_char(sf, g, x, y, '.', GHOST);
        if (y == g.y || y == g.y + g.h - 1 || g.h * 5 < 2 * (hi - lo)) continue;
        snprintf(t, sizeof(t), "%4d", db);
        put(sf, r, r.x, y, t, NOTE);
    }
    int y1 = 0;
    int64_t us1 = 0;
    for (int k = 0; k < n; k++) {
        const int i = (s_head + TRACE - k) % TRACE;
        const int64_t ago = now_us - s_trace[i].us;
        const int dx = g.w * 2 - 1 - (int)((ago < 0 ? 0 : ago) * (g.w * 2 - 1) / TRACE_US);
        const int y = (int)lroundf(((float)hi - s_trace[i].db / 10.0f) * (float)(g.h * 4 - 1) / (float)(hi - lo));
        sq_stem(sf, g, dx, k && us1 - s_trace[i].us <= GAP_US ? y1 : y, y, INK(TUI_CYAN | TUI_BRIGHT));
        y1 = y;
        us1 = s_trace[i].us;
    }
}

static void idle(tui_surface *sf, tui_rect in, bool on, const char *why, int64_t now_us)
{
    char t[64], db[12];
    int y = in.y;
    put(sf, in, in.x + 1, y++, "NO METERS HEARD", VALUE);
    const unsigned long s = s_live.listened_s;
    snprintf(t, sizeof(t), "LISTENED %02lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
    put(sf, in, in.x + 1, y++, t, NOTE);
    if (!on) {
        put(sf, in, in.x + 1, y, why, INK(TUI_YELLOW | TUI_BRIGHT));
        return;
    }
    level(db, s_live.noise);
    snprintf(t, sizeof(t), "NOISE %s dBm", db);
    put(sf, in, in.x + 1, y++, s_live.noise == LSW_NO_RSSI ? "NOISE UNAVAILABLE" : t, INK(TUI_CYAN | TUI_BRIGHT));
    put(sf, in, in.x + 1, y++, "None after some minutes? Try each MODE", NOTE);
    chart(sf, tui_rect_make(in.x + 1, y + 1, in.w - 2, in.y + in.h - y - 1), now_us);
}

/* ---------------------------------------------------------------- list -- */

static const char *type_short(uint8_t type)
{
    switch (type) {
    case 0x02: return "Elec";
    case 0x04: return "Heat>";
    case 0x06: return "Warm";
    case 0x08: return "Alloc";
    case 0x09: return "Air";
    case 0x0a: return "Cool>";
    case 0x0b: return "Cool<";
    case 0x0c: return "Heat<";
    case 0x0d: return "Ht/Cl";
    case 0x16: return "Cold";
    default: return type >= 1 && type <= 7 ? lap_meter_type(type) : "?";
    }
}

static void count_short(char *out, size_t n, uint32_t v)
{
    if (v < 10000) snprintf(out, n, "%lu", (unsigned long)v);
    else if (v < 1000000) snprintf(out, n, "%luk", (unsigned long)(v / 1000));
    else snprintf(out, n, "%luM", (unsigned long)(v / 1000000));
}

/* The last readings, oldest first, on the row's own scale of 10 dB or more. */
static void history(tui_surface *sf, tui_rect g, const lsw_meter_t *m)
{
    if (g.w < 4 || !m->samples) return;
    int lo = m->hist[0], hi = lo;
    for (int i = 1; i < m->samples; i++) { if (m->hist[i] < lo) lo = m->hist[i]; if (m->hist[i] > hi) hi = m->hist[i]; }
    if (hi - lo < 100) { lo = (lo + hi) / 2 - 50; hi = lo + 100; }
    if (g.w > 24) g.w = 24;
    const int dots = g.w * 2, last = m->samples - 1;
    for (int x = last ? 0 : dots - 1, y1 = -1; x < dots; x++) {
        const int at = x * last, i = at / (dots - 1), part = at % (dots - 1);
        const int v = m->hist[i] + (i < last ? (m->hist[i + 1] - m->hist[i]) * part / (dots - 1) : 0);
        const int y = ((hi - v) * 3 + (hi - lo) / 2) / (hi - lo);
        sq_stem(sf, g, x, y1 < 0 ? y : y1, y, INK(TUI_CYAN | TUI_BRIGHT));
        y1 = y;
    }
}

static void list(tui_surface *sf, tui_rect in, int64_t now_us)
{
    enum { MFR, ID, TYPE, SEC, AGE, CNT, DBM, HIST, COLS };
    static const uint8_t WIDE[HIST] = { 5, 5, 16, 11, 8, 9, 8 }, SLIM[HIST] = { 4, 4, 6, 10, 5, 5, 7 },
                         TIGHT[HIST] = { 4, 4, 6, 5, 4, 0, 6 };
    static const char *const NAMES[COLS] = { "MFR", "ID", "TYPE", "SECURITY", "AGE", "CNT", "dBm", "HIST" };
    const bool wide = in.w >= 70, tight = in.w < 42;
    const uint8_t *w = wide ? WIDE : tight ? TIGHT : SLIM;
    int col[COLS] = { in.x + 1 };
    for (int i = 0; i < HIST; i++) col[i + 1] = col[i] + w[i];
    const int graph = in.x + in.w - 1 - col[HIST];
    for (int i = 0; i < COLS; i++)
        if (i == HIST ? graph >= 4 : w[i]) put(sf, in, col[i], in.y, i == SEC && tight ? "SEC" : i == CNT && wide ? "FRAMES" : NAMES[i], NOTE);
    tui_hline(sf, in, in.x, in.y + 1, in.w, '-', GHOST);

    const tui_rect rows = tui_rect_make(in.x, in.y + 2, in.w, in.h - 2);
    ls_drag_scroll(&s_drag, rows, 1, &s_top, s_view.count, s_fit);
    clamp();
    const int64_t now_s = now_us / 1000000 + 1;             /* the receiver's clock */
    for (int k = 0; k < rows.h && s_top + k < s_view.count; k++) {
        const lsw_meter_t *m = &s_view.m[s_top + k];
        const int y = rows.y + k, id = lap_meter_address_suffix(&m->address);
        char t[16];
        put(sf, in, col[MFR], y, m->meta.maker, INK(TUI_CYAN | TUI_BRIGHT));
        snprintf(t, sizeof(t), id < 0 ? "---" : "%03d", id);
        put(sf, in, col[ID], y, t, NOTE);
        put(sf, in, col[TYPE], y, wide ? lap_meter_type(m->meta.type) : type_short(m->meta.type), VALUE);
        const bool enc = m->meta.security == LAP_METER_ENCRYPTED, clear = m->meta.security == LAP_METER_CLEAR;
        put(sf, in, col[SEC], y, enc ? tight ? "ENC" : "ENCRYPTED" : clear ? "OPEN" : tight ? "?" : "UNKNOWN",
            enc ? INK(TUI_YELLOW | TUI_BRIGHT) : clear ? INK(TUI_GREEN | TUI_BRIGHT) : NOTE);
        const long long s = now_s > m->last_s ? (long long)(now_s - m->last_s) : 0;
        if (s < 60) snprintf(t, sizeof(t), "%llds", s);
        else if (s < 3600) snprintf(t, sizeof(t), "%lldm", s / 60);
        else if (s < 86400) snprintf(t, sizeof(t), "%lldh", s / 3600);
        else snprintf(t, sizeof(t), "%lldd", s / 86400);
        put(sf, in, col[AGE], y, t, NOTE);
        count_short(t, sizeof(t), m->frames);
        if (w[CNT]) put(sf, in, col[CNT], y, t, VALUE);
        level(t, m->rssi);
        put(sf, in, col[DBM], y, t, VALUE);
        history(sf, tui_rect_make(col[HIST], y, graph, 1), m);
    }
}

void meu_draw(tui_surface *sf, tui_rect in, bool on, const char *why, int64_t now_us)
{
    if (in.w < 20 || in.h < 4) return;
    if (s_view.count) list(sf, in, now_us);
    else idle(sf, in, on, why, now_us);
}
