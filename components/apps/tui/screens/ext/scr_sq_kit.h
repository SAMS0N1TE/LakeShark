/* Square screens (ls_tui_is_square): the few marks their app pages share.
   A thumb key in lines, and dots in braille cells for the small graphs.
   Nothing here is called on any other screen, so it costs them nothing. */
#ifndef SCR_SQ_KIT_H
#define SCR_SQ_KIT_H

#include <stdio.h>
#include <string.h>
#include "../../ls_tui_ui.h"
#include "../../ls_i18n.h"
#include "../../ls_wireless.h"
#include "../../ls_geo.h"
#include "../../ls_slide.h"
#include "../../ls_square_list.h"
#include "../../../../lakeshark/core/ls_tz.h"
#include "esp_attr.h"

#define SQ_BRIGHT(c) TUI_ATTR((c) | TUI_BRIGHT, TUI_BLACK)
#define SQ_INK(c)    TUI_ATTR((c), TUI_BLACK)
/* Miles until metric is chosen here; any other screen keeps its own rule. */
#define sq_miles()   (ls_tui_is_square() ? ls_sq_miles() : ls_units_imperial())

/* A key: its word in the middle and its state (or NULL) under it, or set into
   the lower line when it is three rows. `on` doubles the lines. */
__attribute__((unused, cold)) static void sq_key(tui_surface *sf, tui_rect clip, tui_rect r, const char *label,
                                           const char *value, uint8_t hue, bool on)
{
    if (r.w < 4 || r.h < 3) return;
    tui_fill(sf, tui_rect_intersect(clip, r), ' ', SQ_INK(TUI_WHITE));
    ls_rframe(sf, clip, r, on ? '=' : '-', SQ_BRIGHT(hue));
    label = ls_tr(label);
    const int in = r.w - 2;
    char t[48];
    snprintf(t, sizeof(t), "%.*s", in < 47 ? in : 47, label);
    tui_put_str(sf, clip, r.x + (r.w - (int)strlen(t)) / 2, r.y + (r.h - (value && value[0] && r.h > 3 ? 2 : 1)) / 2, t, SQ_BRIGHT(TUI_WHITE));
    if (!value || !value[0]) return;
    if (r.h > 3) {
        snprintf(t, sizeof(t), "%.*s", in < 47 ? in : 47, value);
        tui_put_str(sf, clip, r.x + (r.w - (int)strlen(t)) / 2, r.y + r.h / 2, t, SQ_BRIGHT(hue));
        return;
    }
    snprintf(t, sizeof(t), " %.*s ", in - 2 < 45 ? in - 2 : 45, value);
    tui_put_str(sf, clip, r.x + (r.w - (int)strlen(t)) / 2, r.y + r.h - 1, t, SQ_BRIGHT(TUI_YELLOW));
}

/* One dot of a graph: two across and four down to a cell of `g`, added to the
   dots already in that cell. The last colour put in a cell is the cell's. */
__attribute__((unused, cold)) static void sq_dot(tui_surface *sf, tui_rect g, int dx, int dy, uint8_t at)
{
    static const uint8_t bit[4][2] = {{0x01, 0x08}, {0x02, 0x10}, {0x04, 0x20}, {0x40, 0x80}};
    if (dx < 0 || dy < 0 || dx >= g.w * 2 || dy >= g.h * 4) return;
    const int x = g.x + dx / 2, y = g.y + dy / 4;
    if (!tui_rect_contains(tui_surface_rect(sf), x, y)) return;
    tui_cell *c = &sf->back[y * sf->w + x];
    const int was = c->ch >= 0x2800 && c->ch <= 0x28FF ? c->ch & 0xFF : 0;
    *c = (tui_cell){(int16_t)(0x2800 | was | bit[dy & 3][dx & 1]), at};
}

/* Dots from one height to another in one column, either way up. */
__attribute__((unused, cold)) static void sq_stem(tui_surface *sf, tui_rect g, int dx, int y0, int y1, uint8_t at)
{
    if (y0 > y1) { const int t = y0; y0 = y1; y1 = t; }
    for (int y = y0; y <= y1; y++) sq_dot(sf, g, dx, y, at);
}

/* A rule across a page with a title and a right hand note set into it. */
__attribute__((unused, cold)) static void sq_rule(tui_surface *sf, tui_rect clip, int y, const char *title,
                                            const char *note, uint8_t hue)
{
    tui_hline(sf, clip, clip.x, y, clip.w, '-', SQ_INK(hue));
    char t[48];
    snprintf(t, sizeof(t), " %.44s ", ls_tr(title));
    tui_put_str(sf, clip, clip.x + 1, y, t, SQ_BRIGHT(hue));
    if (!note || !note[0]) return;
    snprintf(t, sizeof(t), " %.44s ", note);
    tui_put_str(sf, clip, clip.x + clip.w - 1 - (int)strlen(t), y, t, SQ_INK(TUI_WHITE));
}

/* How far down a long page is: a thin line in the last column. */
__attribute__((unused, cold)) static void sq_place(tui_surface *sf, tui_rect r, int first, int total, int rows, uint8_t hue)
{
    if (total <= rows || rows < 1 || r.h < 2) return;
    int h = r.h * rows / total, y;
    if (h < 1) h = 1;
    y = (r.h - h) * first / (total - rows);
    for (int i = 0; i < h; i++) tui_put_char(sf, r, r.x + r.w - 1, r.y + y + i, '|', SQ_INK(hue));
}

/* A line of a part and the pin it is on: the name and pin over what it is
   for, or the pin under the name where the card is narrow. */
__attribute__((unused, cold)) static void sq_pin_card(tui_surface *sf, tui_rect clip, tui_rect r, const char *name, const char *pin,
                                                const char *what, uint8_t hue, uint8_t pin_hue, bool on)
{
    ls_rframe(sf, clip, r, on ? '=' : '-', on ? SQ_BRIGHT(hue) : SQ_INK(hue));
    const int pw = (int)strlen(pin);
    if (r.w >= 18) {
        tui_put_str(sf, clip, r.x + 2, r.y + 1, name, SQ_BRIGHT(on ? TUI_WHITE : hue));
        tui_put_str(sf, clip, r.x + r.w - 2 - pw, r.y + 1, pin, SQ_BRIGHT(pin_hue));
        tui_put_str(sf, clip, r.x + 2, r.y + 2, what, SQ_INK(TUI_WHITE));
        return;
    }
    tui_put_str(sf, clip, r.x + (r.w - (int)strlen(name)) / 2, r.y + 1, name, SQ_BRIGHT(on ? TUI_WHITE : hue));
    tui_put_str(sf, clip, r.x + (r.w - pw) / 2, r.y + 2, pin, SQ_BRIGHT(pin_hue));
}

/* Pins to choose from, each a cell a thumb can hit with who has it under it.
   -1 is no pin; `hex` prints bus addresses. The cell size and the count
   across go to the taps. */
typedef struct { int16_t g; uint8_t hue; char mark[6]; } sq_pin_t;
typedef struct { tui_rect r; int cw, ch, cols, n; } sq_grid_t;
__attribute__((unused, cold)) static sq_grid_t sq_pins(tui_surface *sf, tui_rect r, const sq_pin_t *p, int n, int sel, uint8_t hue, bool hex)
{
    /* keys in lines while they fit, plain cells when there are too many */
    sq_grid_t g = { r, 0, 2, 4, n };
    while (g.cols < 7 && (n + g.cols - 1) / g.cols * 3 > r.h) g.cols++;
    if ((n + g.cols - 1) / g.cols * 3 > r.h)
        for (g.cols = 8; g.cols < 11 && (n + g.cols - 1) / g.cols * 2 > r.h; ) g.cols++;
    g.cw = r.w / g.cols;
    const int rows = (n + g.cols - 1) / g.cols;
    if (rows) g.ch = r.h / rows > 4 ? 4 : r.h / rows < 2 ? 2 : r.h / rows;
    const bool keys = g.cols < 8;
    for (int i = 0; i < n; i++) {
        const tui_rect c = tui_rect_make(r.x + i % g.cols * g.cw, r.y + i / g.cols * g.ch, g.cw, g.ch);
        const bool on = p[i].g == sel;
        char t[8];
        if (keys) {
            const tui_rect k = tui_rect_make(c.x, c.y, c.w - (g.cols < 7), c.h);
            ls_rframe(sf, r, k, on ? '=' : '-', on ? SQ_BRIGHT(hue) : SQ_INK(p[i].hue));
            if (p[i].g < 0) snprintf(t, sizeof(t), "none");
            else snprintf(t, sizeof(t), hex ? "0x%02X" : "%d", (unsigned)p[i].g & 0xFF);
            tui_put_str(sf, r, k.x + (k.w - (int)strlen(t)) / 2, k.y + 1, t, SQ_BRIGHT(on ? TUI_WHITE : p[i].hue));
            if (p[i].g >= 0) tui_put_str(sf, r, k.x + (k.w - (int)strlen(p[i].mark)) / 2, k.y + 2, p[i].mark, SQ_BRIGHT(p[i].hue));
            continue;
        }
        if (p[i].g < 0) snprintf(t, sizeof(t), on ? "[--]" : " -- ");
        else snprintf(t, sizeof(t), hex ? on ? "[%02X]" : " %02X " : on ? "[%2d]" : " %2d ", (unsigned)p[i].g & 0xFF);
        tui_put_str(sf, r, c.x, c.y, t, SQ_BRIGHT(on ? hue : p[i].hue));
        if (g.cw > 4 || on)                       /* closer than that the names would touch: the colour says it */
            tui_put_str(sf, r, c.x + (4 - (int)strlen(p[i].mark)) / 2, c.y + 1, p[i].mark, on ? SQ_BRIGHT(hue) : SQ_INK(p[i].hue));
    }
    return g;
}
__attribute__((unused, cold)) static int sq_pins_hit(const sq_grid_t *g, int x, int y)
{
    if (!g->cw || !tui_rect_contains(g->r, x, y)) return -1;
    const int c = (x - g->r.x) / g->cw, i = (y - g->r.y) / g->ch * g->cols + c;
    return c < g->cols && i < g->n ? i : -1;
}

/* The pages of an app as keys in lines, three rows for a thumb, the open one
   doubled; `note` sits at the right of them. */
__attribute__((unused, cold)) static void sq_tabs(tui_surface *sf, tui_rect a, const char *const *name, int n, int on,
                                            const char *note, tui_rect *hit)
{
    int sum = 0, nw = note && note[0] ? (int)strlen(note) + 2 : 0;
    for (int i = 0; i < n; i++) sum += (int)strlen(ls_tr(name[i])) + 2;
    int pad = (a.w - 2 - sum - nw) / (2 * n), x = a.x + (sum <= a.w - 2);
    pad = pad < 0 ? 0 : pad > 2 ? 2 : pad;
    for (int i = 0; i < n; i++) {
        const char *t = ls_tr(name[i]);
        const tui_rect r = hit[i] = tui_rect_make(x, a.y, (int)strlen(t) + 2 + 2 * pad, 3);
        ls_rframe(sf, a, r, i == on ? '=' : '-', i == on ? SQ_BRIGHT(TUI_GREEN) : SQ_INK(TUI_CYAN));
        tui_put_str(sf, a, x + 1 + pad, a.y + 1, t, i == on ? SQ_BRIGHT(TUI_WHITE) : SQ_INK(TUI_CYAN));
        x += r.w;
    }
    if (nw && x + nw <= a.x + a.w) tui_put_str(sf, a, a.x + a.w - nw + 1, a.y + 1, note, SQ_INK(TUI_WHITE));
}
__attribute__((unused, cold)) static int sq_tab_hit(const tui_rect *hit, int n, int x, int y)
{
    for (int i = 0; i < n; i++) if (tui_rect_contains(hit[i], x, y)) return i;
    return -1;
}

/* "2026-09-24T18:40:12Z", or a file's "2026-09-24T18-40-12Z", as a time;
   0 is something else. */
__attribute__((unused, cold)) static time_t sq_utc(const char *s)
{
    static const char F[] = "0000-00-00T00:00:00";
    int v[6] = {0}, k = 0;
    for (int i = 0; i < 19; i++) {
        if (i == 16 && (s[i] < '-' || s[i] > ':')) break;     /* no seconds on it */
        if (F[i] == '0') { if (s[i] < '0' || s[i] > '9') return 0; v[k] = v[k] * 10 + s[i] - '0'; }
        else { if (s[i] != F[i] && !(F[i] == ':' && s[i] == '-') && !(F[i] == 'T' && s[i] == ' ')) return 0; k++; }
    }
    const int y = v[0] - (v[1] < 3), era = y / 400, yo = y - era * 400;
    const int doe = yo * 365 + yo / 4 - yo / 100 + (153 * (v[1] + (v[1] > 2 ? -3 : 9)) + 2) / 5 + v[2] - 1;
    return ((time_t)era * 146097 + doe - 719468) * 86400 + v[3] * 3600 + v[4] * 60 + v[5];
}

/* How far and which way, in what a person here uses. */
__attribute__((unused, cold)) static void sq_far(char *out, size_t cap, double la, double lo, double la2, double lo2)
{
    double brg, m;
    ls_geo_bearing_range(la, lo, la2, lo2, &brg, &m);
    const char *w = ls_geo_compass(brg);
    if (m < 15) snprintf(out, cap, "here");
    else if (!sq_miles()) snprintf(out, cap, m < 1000 ? "%.0f m %s" : "%.1f km %s", m < 1000 ? m : m / 1000, w);
    else if (m < 305) snprintf(out, cap, "%.0f ft %s", m * 3.28084, w);
    else snprintf(out, cap, m < 160934 ? "%.1f mi %s" : "%.0f mi %s", m / LS_GEO_M_PER_MILE, w);
}

/* When, on the clock here: "7:33a" today, "Dec 21" before that and the year
   once it is another one. `full` keeps the time on any day: "Dec 21, 7:33a". */
__attribute__((unused, cold)) static void sq_date(char *out, size_t cap, time_t t, bool full)
{
    static const char MON[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    struct tm at, now;
    if (t < 946684800 || !ls_tz_local(t, &at)) { snprintf(out, cap, "no date"); return; }
    const bool known = ls_tz_local(time(NULL), &now);
    char c[12], day[20];
    ls_tz_clock_text(c, sizeof(c), at.tm_hour, at.tm_min, ls_tz_24h());
    if (known && now.tm_year == at.tm_year && now.tm_yday == at.tm_yday) { snprintf(out, cap, "%s", c); return; }
    snprintf(day, sizeof(day), "%.3s %d", MON + (at.tm_mon % 12) * 3, at.tm_mday);
    if (full) snprintf(out, cap, "%s, %s", day, c);
    else if (known && now.tm_year == at.tm_year) snprintf(out, cap, "%s", day);
    else snprintf(out, cap, "%s %d", day, 1900 + at.tm_year);
}

/* The Wi-Fi add-on this board takes is not on it. */
__attribute__((unused, cold)) static bool sq_no_wifi_module(void)
{
    EXT_RAM_BSS_ATTR static ls_wireless_snapshot_t w;
    ls_wireless_get(&w);
    return w.no_module;
}

/* The page of an app that is nothing without it: the empty slot, and what is
   known all the same, a name and a value a line. */
__attribute__((unused, cold)) static void sq_no_wifi_page(tui_surface *sf, tui_rect a, const char *const (*row)[2], int n)
{
    static const char *const ART[] = { ".-----------------.", "| : : : : : : : : |", "|                 |", "| NO WI-FI ADD-ON |", "|                 |", "| : : : : : : : : |", "'-----------------'" };
    int y = a.y + 2;
    for (int i = 0; i < 7; i++) tui_put_str(sf, a, a.x + (a.w - 19) / 2, y + i, ART[i], i == 3 ? SQ_BRIGHT(TUI_YELLOW) : SQ_INK(TUI_CYAN));
    y += 9;
    for (int i = 0; i < n; i++, y += 2) {
        tui_put_str(sf, a, a.x + 3, y, row[i][0], SQ_INK(TUI_CYAN));
        tui_put_str(sf, a, a.x + 14, y, row[i][1], SQ_BRIGHT(TUI_WHITE));
    }
}

/* The next whole span of time that holds `secs`, and its short name. */
__attribute__((unused, cold)) static uint32_t sq_span(uint32_t secs, const char **name)
{
    static const struct { uint32_t s; const char *n; } S[] = {
        {60, "1 min"}, {300, "5 min"}, {600, "10 min"}, {1800, "30 min"}, {3600, "1 hour"}, {10800, "3 hours"},
        {43200, "12 hours"}, {86400, "1 day"}, {604800, "1 week"}, {2592000, "30 days"}, {31536000, "1 year"},
    };
    unsigned i = 0;
    while (i + 1 < sizeof(S) / sizeof(S[0]) && S[i].s < secs) i++;
    if (name) *name = S[i].n;
    return S[i].s;
}

#endif
