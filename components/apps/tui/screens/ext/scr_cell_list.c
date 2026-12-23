#include "scr_cell_list.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_radio_panel.h"
#include "../../ls_theme.h"
#include "../../ls_braille.h"
#include "cell_core.h"
#include "ls_gps.h"
#include "ls_tz.h"
#include "ls_textpack.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BLACK_ON(h) TUI_ATTR(TUI_BLACK, h)
#define LIT(h) TUI_ATTR((h) | TUI_BRIGHT, TUI_BLACK)

static EXT_RAM_BSS_ATTR cell_entry_t s_row[CELL_BOOK_MAX];
static unsigned s_n;
static cell_counts_t s_count;
static uint32_t s_revision;
static int64_t s_loaded_us;
static int s_show, s_order;
static int s_sel, s_first, s_per = 3, s_visible;
static uint16_t s_sel_id;               /* the entry picked */
static EXT_RAM_BSS_ATTR cell_entry_t s_open;    /* the page; s_open.hz 0: the list */
#define LEVELS 256
static EXT_RAM_BSS_ATTR cell_sample_t s_level[LEVELS];  /* the open cell's, oldest first */
static unsigned s_levels;
static tui_rect s_list;
static ls_drag_scroll_t s_drag;
static bool s_free;

void cell_list_enter(void) { s_open.hz = 0; s_loaded_us = 0; s_free = false; }
const cell_entry_t *cell_list_open(void) { return s_open.hz ? &s_open : NULL; }
void cell_list_back(void) { s_open.hz = 0; }
int cell_list_order(void) { return s_order; }
void cell_list_set_order(int order) { s_order = order; s_loaded_us = 0; }

static void load(void)
{
    const int64_t now = esp_timer_get_time();
    const uint32_t rev = cell_store_revision();
    if (s_loaded_us && rev == s_revision && now - s_loaded_us < 5000000) return;
    s_loaded_us = now ? now : 1;
    s_revision = rev;
    s_n = cell_store_list(s_order, s_show, s_row, CELL_BOOK_MAX);
    const uint32_t up = cell_store_uptime();
    s_count = cell_store_counts(up > 120 ? up - 120 : 1);
    /* The picked cell keeps the cursor when the order changes under it. */
    for (unsigned i = 0; i < s_n; i++)
        if (s_row[i].id == s_sel_id) { s_sel = (int)i; break; }
    if (s_open.hz) {
        /* By its own number; by channel and PCI once it was folded into another. */
        int at = -1;
        for (unsigned i = 0; i < s_n; i++) {
            if (s_row[i].id == s_open.id) { at = (int)i; break; }
            if (at < 0 && s_row[i].hz == s_open.hz && s_row[i].pci == s_open.pci) at = (int)i;
        }
        if (at >= 0) s_open = s_row[at];
        s_levels = cell_store_levels(s_open.id, s_level, LEVELS);
    }
}
static void pick(int i)
{
    if (i < 0) i = 0;
    if (i >= (int)s_n) i = (int)s_n - 1;
    s_sel = i < 0 ? 0 : i;
    if (i >= 0) s_sel_id = s_row[i].id;
}

static uint8_t hue_of(const cell_entry_t *e)
{
    const char *who = e->named ? cell_operator(&e->plmn[0]) : "";
    if (!strncmp(who, "AT&T", 4)) return TUI_CYAN;
    if (!strncmp(who, "Verizon", 7)) return TUI_RED;
    if (!strncmp(who, "T-Mobile", 8)) return TUI_MAGENTA;
    return e->named ? TUI_GREEN : TUI_WHITE;
}
static const char *width_text(int n_rb)
{
    switch (n_rb) {
    case 6: return "1.4 MHz"; case 15: return "3 MHz"; case 25: return "5 MHz";
    case 50: return "10 MHz"; case 75: return "15 MHz"; case 100: return "20 MHz";
    }
    return "";
}
static void band_text(uint32_t hz, char *out, size_t n)
{
    unsigned b;
    if (cell_bands_at(hz, -1, &b, 1)) snprintf(out, n, "B%u", cell_bands[b].band);
    else snprintf(out, n, "--");
}
static void span_text(uint32_t s, char *out, size_t n)
{
    if (s < 60) snprintf(out, n, "%lus", (unsigned long)s);
    else if (s < 3600) snprintf(out, n, "%lum", (unsigned long)s / 60);
    else if (s < 86400) snprintf(out, n, "%luh", (unsigned long)s / 3600);
    else snprintf(out, n, "%lud", (unsigned long)s / 86400);
}
static void age_text(const cell_entry_t *e, char *out, size_t n)
{
    const uint32_t up = cell_store_uptime();
    const time_t t = time(NULL);
    char s[12];
    if (e->heard && up >= e->heard) {
        if (up - e->heard < 10) { snprintf(out, n, "now"); return; }
        span_text(up - e->heard, s, sizeof(s));
    } else if (e->last && t > (time_t)e->last) span_text((uint32_t)(t - (time_t)e->last), s, sizeof(s));
    else { snprintf(out, n, "saved"); return; }
    snprintf(out, n, "%s ago", s);
}
static uint8_t level_hue(int level10)
{
    return level10 >= -950 ? TUI_GREEN | TUI_BRIGHT : level10 >= -1120 ? TUI_YELLOW | TUI_BRIGHT : TUI_RED | TUI_BRIGHT;
}
/* -130 to -70 dBm. */
static float level_part(int level10) { return (level10 + 1300) / 600.f; }

static void tower(tui_surface *sf, tui_rect c, int x, int y, unsigned lit)
{
    const uint8_t off = LS_ATTR_FAINT, leg = LIT(TUI_CYAN), mast = LIT(TUI_WHITE);
    const uint8_t outer = lit >= 3 ? LIT(TUI_MAGENTA) : off, mid = lit >= 2 ? LIT(TUI_YELLOW) : off, core = lit ? LIT(TUI_YELLOW) : off;
    tui_put_str(sf, c, x, y, "((", outer);
    tui_put_char(sf, c, x + 2, y, '(', mid); tui_put_char(sf, c, x + 3, y, 'o', core); tui_put_char(sf, c, x + 4, y, ')', mid);
    tui_put_str(sf, c, x + 5, y, "))", outer);
    tui_put_char(sf, c, x + 3, y + 1, '|', mast);
    tui_put_char(sf, c, x + 2, y + 2, '/', leg); tui_put_char(sf, c, x + 3, y + 2, '|', mast); tui_put_char(sf, c, x + 4, y + 2, '\\', leg);
    tui_put_str(sf, c, x + 1, y + 3, "/_|_\\", LIT(TUI_GREEN));
}
/* The search: where it is, on what, and what this channel gave. Returns the
   row under the box. */
static int head(tui_surface *sf, tui_rect a, const cell_now_t *now, bool tall)
{
    const uint8_t white = TUI_ATTR(TUI_WHITE, TUI_BLACK), yellow = ls_ink(LS_INK_WARN, LIT(TUI_YELLOW));
    const bool note = now->note && now->note[0];
    const int h = (tall ? 12 : 6) + (note ? 1 : 0) + (now->names ? 0 : 1);
    const tui_rect box = tui_rect_make(a.x, a.y, a.w, h);
    char t[96];
    ls_panel_box(sf, box, "CELL WATCH", TUI_MAGENTA);
    tower(sf, box, box.x + box.w - 9, box.y + 1, now->busy ? now->here : s_count.now);
    int y = box.y + 1, x = box.x + 2;
    x = ls_radio_chip(sf, box, x, y, now->radio, now->busy, TUI_CYAN) + 1;
    x = ls_radio_chip(sf, box, x, y, now->fix ? "GPS FIX" : "NO FIX", now->fix, TUI_GREEN) + 1;
    if (now->gain_db) {
        snprintf(t, sizeof(t), "GAIN %d dB", now->gain_db);
        x = ls_radio_chip(sf, box, x, y, t, now->busy, TUI_YELLOW) + 1;
    }
    y++;
    char where[40] = "";
    if (now->hz) cell_band_label(now->hz, -1, where, sizeof(where));
    if (tall) {
        const tui_rect digits = tui_rect_make(box.x + 1, box.y, box.w - 12, box.h);
        if (now->hz) ls_radio_frequency_draw(sf, digits, y - box.y + 1, now->hz, ls_ink_hue(LIT(TUI_MAGENTA)));
        else ls_radio_digits_draw(sf, digits, y - box.y + 1, "0.0000", LS_ATTR_FAINT);
        tui_put_str(sf, box, box.x + box.w - 9, y + 4, "MHz", now->hz ? LIT(TUI_WHITE) : LS_ATTR_FAINT);
        y += 6;
        tui_put_str(sf, box, box.x + 2, y, where, yellow);
    } else {
        if (now->hz) snprintf(t, sizeof(t), "%.3f MHz", now->hz / 1e6); else snprintf(t, sizeof(t), "---.--- MHz");
        tui_put_str(sf, box, box.x + 2, y, t, ls_ink_hue(LIT(TUI_MAGENTA)));
        tui_put_str(sf, box, box.x + 4 + (int)strlen(t), y, where, yellow);
    }
    y++;
    if (now->busy && now->here) LS_SNPRINTF(t_cell_list_phase_here, t, sizeof(t), "%s / %u here, %u named", now->phase, now->here, now->named);
    else snprintf(t, sizeof(t), "%s", now->phase);
    tui_put_str(sf, box, box.x + 2, y++, t, now->busy ? LIT(TUI_GREEN) : white);
    if (now->stops) snprintf(t, sizeof(t), "%u of %u", now->at, now->stops); else t[0] = 0;
    if (now->round) snprintf(t + strlen(t), sizeof(t) - strlen(t), " / round %u", now->round + 1);
    int mw = box.w - 6 - (int)strlen(t);
    if (mw > 40) mw = 40;
    ls_meter_ascii(sf, box, box.x + 2, y, mw, now->stops ? (float)now->at / now->stops : 0.f, TUI_GREEN | TUI_BRIGHT);
    tui_put_str(sf, box, box.x + 3 + mw, y++, t, white);
    if (!now->names) {
        LS_SNPRINTF(t_cell_list_reach, t, sizeof(t), "%s: sector, width, level. Names: HIGH RATE", now->radio);
        tui_put_str(sf, box, box.x + 2, y++, t, yellow);
    }
    if (note) tui_put_str(sf, box, box.x + 2, y++, now->note, now->bad ? ls_ink(LS_INK_BAD, LIT(TUI_RED)) : white);
    return box.y + box.h;
}
/* How many cells each band gave, strongest colour for the operator most seen. */
static void bands_plate(tui_surface *sf, tui_rect r)
{
    struct { unsigned band, n, named; } b[12];
    unsigned nb = 0, most = 1;
    for (unsigned i = 0; i < s_n; i++) {
        unsigned row, k = 0;
        if (!cell_bands_at(s_row[i].hz, -1, &row, 1)) continue;
        for (; k < nb; k++) if (b[k].band == cell_bands[row].band) break;
        if (k == nb) { if (nb == 12) continue; b[nb].band = cell_bands[row].band; b[nb].n = b[nb].named = 0; nb++; }
        b[k].n++; b[k].named += s_row[i].named;
        if (b[k].n > most) most = b[k].n;
    }
    ls_panel_box(sf, r, "CELLS BY BAND", TUI_CYAN);
    if (!nb) tui_put_str(sf, r, r.x + 2, r.y + 2, "nothing heard yet", LS_ATTR_FAINT);
    static const uint8_t HUE[] = { TUI_CYAN, TUI_MAGENTA, TUI_GREEN, TUI_YELLOW, TUI_BLUE, TUI_RED };
    for (unsigned k = 0; k < nb && (int)k < r.h - 2; k++) {
        char t[32];
        const int y = r.y + 1 + (int)k;
        snprintf(t, sizeof(t), "B%-3u", b[k].band);
        tui_put_str(sf, r, r.x + 2, y, t, LIT(TUI_WHITE));
        ls_meter_ascii(sf, r, r.x + 7, y, r.w - 26, (float)b[k].n / most, HUE[k % 6] | TUI_BRIGHT);
        LS_SNPRINTF(t_cell_list_band_counts, t, sizeof(t), "%3u  %u named", b[k].n, b[k].named);
        tui_put_str(sf, r, r.x + r.w - 17, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
}
static void tabs(tui_surface *sf, tui_rect r)
{
    char n[3][12];
    snprintf(n[0], sizeof(n[0]), "%u", s_count.total);
    snprintf(n[1], sizeof(n[1]), "%u", s_count.named);
    snprintf(n[2], sizeof(n[2]), "%u", s_count.why);
    const ls_btn_t b[3] = {
        { "ALL", n[0], '1', s_show == CELL_SHOW_ALL, false, false },
        { "NAMED", n[1], '2', s_show == CELL_SHOW_NAMED, false, false },
        { "CHECK", n[2], '3', s_show == CELL_SHOW_WHY, false, s_count.why != 0 },
    };
    ls_btn_bar_rows_slot(sf, r, b, 3, -1, LS_BTN_SLOT_QUICK, 1);
}
static void detail_line(const cell_entry_t *e, char *t, size_t n)
{
    char nets[40] = "";
    if (e->named) {
        for (int i = 0; i < e->plmns && i < 2; i++) {
            char one[12];
            cell_plmn_text(&e->plmn[i], one, sizeof(one));
            snprintf(nets + strlen(nets), sizeof(nets) - strlen(nets), "%s%s", i ? " " : "", one);
        }
        LS_SNPRINTF(t_cell_list_row_named, t, n, "%s  area %u  cell %lu", nets, e->tac, (unsigned long)e->eci);
    } else {
        const char *w = width_text(e->n_rb);
        if (w[0]) LS_SNPRINTF(t_cell_list_row_sector, t, n, "%s  %u antenna%s  heard %ux", w, e->ports, e->ports == 1 ? "" : "s", e->looks);
        else LS_SNPRINTF(t_cell_list_row_sync, t, n, "sync only  heard %ux", e->looks);
    }
}
static void rows(tui_surface *sf, tui_rect r)
{
    const uint8_t white = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    s_list = r;
    s_per = r.h >= 24 ? 3 : 2;
    s_visible = r.h / s_per;
    if (!s_n) {
        ls_fill_dither(sf, r, LS_DITHER_LIGHT, TUI_MAGENTA);
        ls_dither_label(sf, r, r.h / 2, s_show == CELL_SHOW_WHY ? "Nothing changed" : s_show == CELL_SHOW_NAMED ? "No names read yet" : "No cells yet", LIT(TUI_WHITE));
        return;
    }
    if (ls_drag_scroll(&s_drag, r, s_per, &s_first, (int)s_n, s_visible)) s_free = true;
    if (s_sel >= (int)s_n) s_sel = (int)s_n - 1;
    if (!s_free) {
        if (s_sel < s_first) s_first = s_sel;
        if (s_sel >= s_first + s_visible) s_first = s_sel - s_visible + 1;
    }
    const int last = (int)s_n > s_visible ? (int)s_n - s_visible : 0;
    if (s_first > last) s_first = last;
    if (s_first < 0) s_first = 0;
    for (int k = 0; k < s_visible && s_first + k < (int)s_n; k++) {
        const cell_entry_t *e = &s_row[s_first + k];
        const int y = r.y + k * s_per, right = r.x + r.w - 2;
        const bool sel = s_first + k == s_sel;
        const uint8_t bg = sel ? TUI_BLUE : TUI_BLACK, hue = hue_of(e);
        char t[100], name[32];
        if (sel) tui_fill(sf, tui_rect_make(r.x, y, r.w - 1, 2), ' ', TUI_ATTR(TUI_WHITE, TUI_BLUE));
        cell_entry_name(e, name, sizeof(name));
        snprintf(t, sizeof(t), " %.14s ", name);
        tui_put_str(sf, r, r.x + 1, y, t, ls_ink(LS_INK_SELECT, BLACK_ON(hue)));
        int x = r.x + 2 + (int)strlen(t);
        if (e->why) { tui_put_str(sf, r, x, y, " CHECK ", BLACK_ON(TUI_YELLOW | TUI_BRIGHT)); x += 8; }
        char b[8];
        band_text(e->hz, b, sizeof(b));
        /* Right to left: level, its meter, the channel. */
        if (e->level10 != CELL_LEVEL_NONE) snprintf(t, sizeof(t), "%4d", (int)lroundf(e->level10 / 10.f)); else snprintf(t, sizeof(t), "  --");
        tui_put_str(sf, r, right - 4, y, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg));
        const int mw = r.w >= 60 ? 14 : 10;
        if (right - 5 - mw > x) ls_meter_ascii(sf, r, right - 5 - mw, y, mw, level_part(e->level10), level_hue(e->level10));
        snprintf(t, sizeof(t), "%s %.1f", b, e->hz / 1e6);
        const int cx = right - 6 - mw - (int)strlen(t);
        if (cx > x) tui_put_str(sf, r, cx, y, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, bg));
        else { snprintf(t, sizeof(t), "%.1f", e->hz / 1e6); if (right - 6 - mw - (int)strlen(t) >= x) tui_put_str(sf, r, right - 6 - mw - (int)strlen(t), y, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, bg)); }
        char ago[16];
        age_text(e, ago, sizeof(ago));
        const int ax = right - (int)strlen(ago);
        tui_put_str(sf, r, ax, y + 1, ago, sel ? TUI_ATTR(TUI_WHITE, bg) : LS_ATTR_FAINT);
        if (e->why) cell_why_text(e, e->why & (unsigned)-e->why, t, sizeof(t)); else detail_line(e, t, sizeof(t));
        const int room = ax - r.x - 4;
        if (room > 0 && room < (int)sizeof(t)) t[room] = 0;
        tui_put_str(sf, r, r.x + 2, y + 1, t, e->why ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, bg) : sel ? TUI_ATTR(TUI_WHITE, bg) : white);
        if (s_per == 3) tui_hline(sf, r, r.x + 1, y + 2, r.w - 3, '-', LS_ATTR_FAINT);
    }
    if ((int)s_n > s_visible && r.h > 2) {
        int th = r.h * s_visible / (int)s_n;
        if (th < 2) th = 2;
        const int ty = last ? (r.h - th) * s_first / last : 0;
        for (int i = 0; i < r.h; i++) tui_put_char(sf, r, r.x + r.w - 1, r.y + i, i >= ty && i < ty + th ? '#' : '|', i >= ty && i < ty + th ? LIT(TUI_CYAN) : LS_ATTR_FAINT);
    }
}
static void when_text(uint32_t unix_s, char *out, size_t n)
{
    time_t t = (time_t)unix_s;
    struct tm tm;
    if (!unix_s || !ls_tz_local(t, &tm)) { snprintf(out, n, "no clock"); return; }
    strftime(out, n, "%b %d %H:%M", &tm);
}
/* Miles and a compass point from here, "" without a fix. */
static void from_here(const cell_entry_t *e, char *out, size_t n)
{
    static EXT_RAM_BSS_ATTR ls_gps_state_t g;
    static const char *const P[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    out[0] = 0;
    ls_gps_get(&g);
    if (!cell_gps_valid(g.fix, g.last_fix_us, esp_timer_get_time(), g.lat_deg, g.lon_deg, g.hdop)) return;
    const double north = (e->lat6 / 1e6 - g.lat_deg) * 111320., east = (e->lon6 / 1e6 - g.lon_deg) * 111320. * cos(g.lat_deg * M_PI / 180.);
    const double m = sqrt(north * north + east * east);
    char d[16];
    if (m < 15) { snprintf(out, n, "  here"); return; }
    if (!ls_units_imperial()) snprintf(d, sizeof(d), m < 1000 ? "%.0f m" : "%.1f km", m < 1000 ? m : m / 1000.);
    else snprintf(d, sizeof(d), m < 300 ? "%.0f ft" : "%.1f mi", m < 300 ? m * 3.28084 : m / 1609.344);
    const int p = ((int)lround(atan2(east, north) * 4 / M_PI) + 8) & 7;
    snprintf(out, n, "  %s %s", d, P[p]);
}
static int kv(tui_surface *sf, tui_rect r, int y, const char *label, const char *value, uint8_t attr)
{
    if (y >= r.y + r.h - 1) return y;
    tui_put_str(sf, r, r.x + 2, y, label, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    tui_put_str(sf, r, r.x + 11, y, value, attr);
    return y + 1;
}
static bool same_site(const cell_entry_t *e, const cell_entry_t *o) { return e->named && o->named && o->eci >> 8 == e->eci >> 8; }
static bool is_near(const cell_entry_t *e, const cell_entry_t *o)
{
    return (o->hz != e->hz || o->pci != e->pci) && (o->hz == e->hz || same_site(e, o));
}
static unsigned nearby_count(const cell_entry_t *e)
{
    unsigned n = 0;
    for (unsigned i = 0; i < s_n; i++) n += is_near(e, &s_row[i]);
    return n;
}
/* The other cells heard on the same channel or from the same mast, as bars. */
static void nearby(tui_surface *sf, tui_rect r, const cell_entry_t *e)
{
    char t[64];
    ls_panel_box(sf, r, "SAME CHANNEL OR SITE", TUI_MAGENTA);
    int y = r.y + 1;
    for (unsigned i = 0; i < s_n && y < r.y + r.h - 1; i++) {
        const cell_entry_t *o = &s_row[i];
        if (!is_near(e, o)) continue;
        cell_entry_name(o, t, sizeof(t));
        t[12] = 0;
        tui_put_str(sf, r, r.x + 2, y, t, LIT(hue_of(o)));
        if (same_site(e, o)) LS_SNPRINTF(t_cell_list_same_site, t, sizeof(t), "PCI %-3u %.1f site", o->pci, o->hz / 1e6);
        else snprintf(t, sizeof(t), "PCI %-3u %.1f", o->pci, o->hz / 1e6);
        tui_put_str(sf, r, r.x + 15, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        const int mw = r.w - 42 > 40 ? 40 : r.w - 42;
        ls_meter_ascii(sf, r, r.x + r.w - 7 - mw, y, mw, level_part(o->level10), level_hue(o->level10));
        if (o->level10 != CELL_LEVEL_NONE) snprintf(t, sizeof(t), "%4d", (int)lroundf(o->level10 / 10.f)); else snprintf(t, sizeof(t), "  --");
        tui_put_str(sf, r, r.x + r.w - 6, y++, t, LIT(TUI_WHITE));
    }
}
/* The level of every capture since the start as braille columns, newest at the
   right, its best as a line across; under it when those captures were. */
static void levels(tui_surface *sf, tui_rect r, const cell_entry_t *e)
{
    const uint8_t plain = TUI_ATTR(TUI_WHITE, TUI_BLACK), yellow = ls_ink(LS_INK_WARN, LIT(TUI_YELLOW));
    char t[48];
    ls_panel_box(sf, r, "LEVEL OF EACH CAPTURE", TUI_GREEN);
    const tui_rect p = tui_rect_make(r.x + 7, r.y + 1, r.w - 9, r.h - 4);
    if (!s_levels || p.h < 3 || p.w < 8) {
        const tui_rect in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
        ls_fill_dither(sf, in, LS_DITHER_LIGHT, TUI_GREEN);
        ls_dither_label(sf, in, in.h / 2, LS_TEXT(t_cell_list_levels_saved, "Heard before the last restart"), LIT(TUI_WHITE));
        return;
    }
    const unsigned dots = (unsigned)p.w * 2, n = s_levels < dots ? s_levels : dots;
    const cell_sample_t *s = s_level + s_levels - n;
    const unsigned wide = n * 12 < dots ? n * 12 : dots;
    int lo = e->best10 != CELL_LEVEL_NONE ? e->best10 : s[0].level10, hi = lo;
    for (unsigned i = 0; i < n; i++) { if (s[i].level10 < lo) lo = s[i].level10; if (s[i].level10 > hi) hi = s[i].level10; }
    /* Whole tens of dB, one below the weakest so it still has a column. */
    lo = (int)floorf(lo / 100.f) * 100 - 100; hi = (int)ceilf((hi + 10) / 100.f) * 100;
    const int rise = p.h * 4;
#define AT(v) (((v) - lo) * rise / (hi - lo))
    for (int v = lo; v <= hi; v += 100) {
        int row = p.h - 1 - AT(v) / 4;
        if (row < 0) row = 0;
        if (p.h * 100 / (hi - lo) < 2 && (v - lo) / 100 % 2) continue;
        snprintf(t, sizeof(t), "%4d", v / 10);
        tui_put_str(sf, r, r.x + 2, p.y + row, t, plain);
        for (int x = 0; x < p.w; x += 2) tui_put_char(sf, p, p.x + x, p.y + row, '.', LS_ATTR_FAINT);
    }
    const int best = e->best10 != CELL_LEVEL_NONE ? p.h - 1 - (AT(e->best10) > 0 ? AT(e->best10) - 1 : 0) / 4 : -1;
    if (best >= 0) tui_hline(sf, p, p.x, p.y + best, p.w, '-', yellow);
    for (int cx = 0; cx < p.w; cx++)
        for (int row = 0; row < p.h; row++) {
            uint8_t bits = 0;
            for (int half = 0; half < 2; half++) {
                const int from_right = (int)dots - 1 - (cx * 2 + half);
                const unsigned k = (unsigned)from_right * n / wide;
                if (k >= n || (wide > n * 2 && ((unsigned)from_right + 1) * n / wide != k)) continue;
                const int up = AT(s[n - 1 - k].level10) - (p.h - 1 - row) * 4;
                if (up > 0) bits |= ls_braille_column(up > 4 ? 4 : (unsigned)up, half);
            }
            if (bits) ls_braille_put(sf, p, p.x + cx, p.y + row, (int16_t)(0x2800 + bits), level_hue(lo + (hi - lo) * (p.h - 1 - row) / p.h + 50));
        }
    if (best >= 0) {
        snprintf(t, sizeof(t), " BEST %d ", (int)lroundf(e->best10 / 10.f));
        tui_put_str(sf, p, p.x + 1, p.y + best, t, BLACK_ON(TUI_YELLOW | TUI_BRIGHT));
    }
#undef AT
    /* When: every capture that heard it as a tick on a line up to now. */
    const uint32_t up = cell_store_uptime(), first = s[0].uptime_s < up ? s[0].uptime_s : up;
    const uint32_t span = up - first > 60 ? up - first : 60;
    const int y = p.y + p.h;
    tui_put_str(sf, r, r.x + 2, y, "WHEN", TUI_ATTR(TUI_CYAN, TUI_BLACK));
    for (int x = 0; x < p.w; x++) tui_put_char(sf, r, p.x + x, y, '.', LS_ATTR_FAINT);
    for (unsigned i = 0; i < n; i++) {
        const uint32_t ago = s[i].uptime_s < up ? up - s[i].uptime_s : 0;
        const int x = p.w - 1 - (int)((uint64_t)(ago < span ? ago : span) * (unsigned)(p.w - 1) / span);
        tui_put_char(sf, r, p.x + x, y, '|', LIT(TUI_CYAN));
    }
    char a[12];
    span_text(span, a, sizeof(a));
    snprintf(t, sizeof(t), "%s ago", a);
    tui_put_str(sf, r, p.x, y + 1, t, plain);
    LS_SNPRINTF(t_cell_list_captures, t, sizeof(t), "%u capture%s", s_levels, s_levels == 1 ? "" : "s");
    tui_put_str(sf, r, p.x + (p.w - (int)strlen(t)) / 2, y + 1, t, LIT(TUI_WHITE));
    tui_put_str(sf, r, p.x + p.w - 3, y + 1, "now", plain);
}
/* One cell: what it says of itself, how it is heard, and what changed. */
static void page(tui_surface *sf, tui_rect r, bool graph)
{
    const cell_entry_t *e = &s_open;
    const uint8_t white = LIT(TUI_WHITE), plain = TUI_ATTR(TUI_WHITE, TUI_BLACK), yellow = ls_ink(LS_INK_WARN, LIT(TUI_YELLOW));
    char t[100], name[32], where[40];
    unsigned whys = 0;
    for (unsigned k = 0; k < CELL_WHYS; k++) whys += e->why >> k & 1;
    const int wh = whys ? (int)whys + 4 : 0;
    const int bh = e->named ? 16 : 14;
    const tui_rect box = tui_rect_make(r.x, r.y, r.w, r.h - wh > bh ? bh : r.h - wh);
    cell_entry_name(e, name, sizeof(name));
    ls_panel_box(sf, box, name, hue_of(e));
    int y = box.y + 1;
    const int mw = box.w - 24 > 30 ? 30 : box.w - 24;
    if (e->level10 != CELL_LEVEL_NONE) {
        tui_put_str(sf, box, box.x + 2, y, "LEVEL", TUI_ATTR(TUI_CYAN, TUI_BLACK));
        ls_meter_ascii(sf, box, box.x + 11, y, mw, level_part(e->level10), level_hue(e->level10));
        snprintf(t, sizeof(t), "%d dBm", (int)lroundf(e->level10 / 10.f));
        tui_put_str(sf, box, box.x + 12 + mw, y++, t, white);
        tui_put_str(sf, box, box.x + 2, y, "BEST", TUI_ATTR(TUI_CYAN, TUI_BLACK));
        ls_meter_ascii(sf, box, box.x + 11, y, mw, level_part(e->best10), level_hue(e->best10));
        snprintf(t, sizeof(t), "%d dBm", (int)lroundf(e->best10 / 10.f));
        tui_put_str(sf, box, box.x + 12 + mw, y++, t, plain);
        y = kv(sf, box, y, "", LS_TEXT(t_cell_list_uncalibrated, "receiver gain taken off, not calibrated"), LS_ATTR_FAINT);
    }
    cell_band_label(e->hz, cell_band_row(e->band, e->hz), where, sizeof(where));
    snprintf(t, sizeof(t), "%.3f MHz  %s", e->hz / 1e6, where);
    y = kv(sf, box, y, "CHANNEL", t, white);
    if (e->named) {
        t[0] = 0;
        for (int i = 0; i < e->plmns; i++) { char one[12]; cell_plmn_text(&e->plmn[i], one, sizeof(one)); snprintf(t + strlen(t), sizeof(t) - strlen(t), "%s%s", i ? " " : "", one); }
        y = kv(sf, box, y, "NETWORK", t, white);
        snprintf(t, sizeof(t), "%u%s", e->tac, e->barred ? "  closed to phones" : "");
        y = kv(sf, box, y, "AREA", t, white);
        LS_SNPRINTF(t_cell_list_eci, t, sizeof(t), "%lu  site %lu sector %lu", (unsigned long)e->eci, (unsigned long)e->eci >> 8, (unsigned long)e->eci & 255);
        y = kv(sf, box, y, "CELL", t, white);
    } else {
        y = kv(sf, box, y, "NETWORK", e->sources & CELL_BY_HACKRF ? LS_TEXT(t_cell_list_not_read, "not read yet: too weak so far") : LS_TEXT(t_cell_list_needs_high, "needs HIGH RATE with a HackRF"), yellow);
    }
    snprintf(t, sizeof(t), "PCI %u%s%s%s", e->pci, e->n_rb ? "  " : "", width_text(e->n_rb), e->tdd ? "  TDD" : "");
    if (e->ports) snprintf(t + strlen(t), sizeof(t) - strlen(t), "  %u antenna%s", e->ports, e->ports == 1 ? "" : "s");
    y = kv(sf, box, y, "SECTOR", t, plain);
    char a[24], b[24];
    age_text(e, a, sizeof(a));
    b[0] = 0;
    static const char *const BY[] = { "RTL-SDR", "HackRF", "LR2021" };
    for (unsigned i = 0; i < 3; i++)
        if (e->sources & (1u << i)) snprintf(b + strlen(b), sizeof(b) - strlen(b), "%s%s", b[0] ? ", " : "", BY[i]);
    LS_SNPRINTF(t_cell_list_heard, t, sizeof(t), "%ux, last %s, by %s", e->looks, a, b);
    y = kv(sf, box, y, "HEARD", t, plain);
    when_text(e->first, a, sizeof(a)); when_text(e->last, b, sizeof(b));
    snprintf(t, sizeof(t), "%s", a); y = kv(sf, box, y, "FIRST", t, plain);
    snprintf(t, sizeof(t), "%s", b); y = kv(sf, box, y, "LAST", t, plain);
    if (e->fix) {
        from_here(e, a, sizeof(a));
        snprintf(t, sizeof(t), "%.5f, %.5f%s", e->lat6 / 1e6, e->lon6 / 1e6, a);
        y = kv(sf, box, y, "BEST AT", t, LIT(TUI_GREEN));
    } else y = kv(sf, box, y, "BEST AT", "no GPS fix when heard", LS_ATTR_FAINT);
    /* The level graph takes what the neighbours leave. */
    const int left = r.h - box.h - wh, top = box.y + box.h + wh, near = (int)nearby_count(e);
    int nh = near ? near + 2 : 0;
    if (nh > left / (graph ? 2 : 1)) nh = left / (graph ? 2 : 1);
    if (nh < 3) nh = 0;
    if (graph && left - nh >= 7) levels(sf, tui_rect_make(r.x, top, r.w, left - nh), e);
    if (nh) nearby(sf, tui_rect_make(r.x, r.y + r.h - nh, r.w, nh), e);
    if (whys) {
        const tui_rect w = tui_rect_make(r.x, box.y + box.h, r.w, wh);
        ls_panel_box(sf, w, "WORTH A LOOK", TUI_YELLOW);
        int wy = w.y + 1;
        for (unsigned k = 0; k < CELL_WHYS; k++) {
            if (!(e->why >> k & 1)) continue;
            cell_why_text(e, 1u << k, t, sizeof(t));
            tui_put_char(sf, w, w.x + 2, wy, '*', yellow);
            tui_put_str(sf, w, w.x + 4, wy++, t, white);
        }
        tui_put_str(sf, w, w.x + 2, wy++, LS_TEXT(t_cell_list_calm_1, "These are measurements. Networks change"), plain);
        tui_put_str(sf, w, w.x + 2, wy, LS_TEXT(t_cell_list_calm_2, "them in normal work too."), plain);
    }
}
#if LS_TUI_HAS_COMPACT
/* A desk window: every cell a row, where the carriers sit under the table and
   the picked cell's page beside both. One pick is shared by all three, so
   there is no page to open and none to come back from. */
enum { DC_NAME, DC_BAND, DC_MHZ, DC_PCI, DC_LEVEL, DC_DBM, DC_WIDTH, DC_AREA, DC_CELL, DC_LOOKS, DC_LAST, DC_N };
static const ls_dui_col_t DCOL[DC_N] = {
    { "NAME", 14, 10, LS_DUI_FLEX, 0 }, { "BAND", 4, 0, 0, 5 }, { "MHz", 7, 0, LS_DUI_RIGHT, 0 },
    { "PCI", 3, 0, LS_DUI_RIGHT, 4 }, { "LEVEL", 12, 0, 0, 6 }, { "dBm", 4, 0, LS_DUI_RIGHT, 0 },
    { "WIDTH", 7, 0, LS_DUI_RIGHT, 7 }, { "AREA", 5, 0, LS_DUI_RIGHT, 8 }, { "CELL", 9, 0, LS_DUI_RIGHT, 9 },
    { "TIMES", 5, 0, LS_DUI_RIGHT, 10 }, { "HEARD", 7, 0, LS_DUI_RIGHT, 3 },
};
static bool s_desk;
static EXT_RAM_BSS_ATTR ls_dui_table_t s_t;
static EXT_RAM_BSS_ATTR struct { int16_t x, i; } s_air[64];    /* the bars last drawn, for a click */
static int s_airs;
static tui_rect s_air_r;

/* The picked cell is the open one: its page and its levels. */
static void desk_pick(int i)
{
    if (s_n) {
        pick(i);
        const cell_entry_t *e = &s_row[s_sel];
        if (s_open.hz && s_open.id == e->id) { s_open = *e; return; }
        s_open = *e;
        s_levels = cell_store_levels(e->id, s_level, LEVELS);
    } else s_open.hz = 0;
}
static void desk_table(tui_surface *sf, tui_rect r)
{
    static const int8_t SORT[] = { DC_LAST, DC_DBM, DC_MHZ };
    const uint8_t plain = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const tui_rect in = ls_dui_well(sf, r, NULL);
    ls_dui_table_layout(&s_t, in, DCOL, DC_N, ~0u);
    ls_dui_table_head(sf, &s_t, DCOL, DC_N, s_order >= 0 && s_order < 3 ? SORT[s_order] : -1, s_order != CELL_ORDER_CHANNEL, TUI_MAGENTA);
    if (!s_n) {
        ls_dui_empty(sf, s_t.body, s_show == CELL_SHOW_WHY ? "Nothing changed." : s_show == CELL_SHOW_NAMED ? "No names read yet." : "No cells heard yet.", NULL);
        return;
    }
    if (s_free) ls_dui_table_clamp(&s_t, (int)s_n); else ls_dui_table_follow(&s_t, s_sel, (int)s_n);
    for (int k = 0; k < s_t.rows && s_t.first + k < (int)s_n; k++) {
        const cell_entry_t *e = &s_row[s_t.first + k];
        const bool on = s_t.first + k == s_sel;
        char v[32];
        ls_dui_table_row(sf, &s_t, k, on, true);
        cell_entry_name(e, v + 1, sizeof(v) - 1);
        v[0] = e->why ? '!' : ' ';
        ls_dui_table_cell(sf, &s_t, DCOL, DC_NAME, k, v, e->why ? ls_ink(LS_INK_WARN, LIT(TUI_YELLOW)) : ls_ink_hue(TUI_ATTR(hue_of(e), TUI_BLACK)));
        band_text(e->hz, v, sizeof(v));
        ls_dui_table_cell(sf, &s_t, DCOL, DC_BAND, k, v, plain);
        snprintf(v, sizeof(v), "%.1f", e->hz / 1e6);
        ls_dui_table_cell(sf, &s_t, DCOL, DC_MHZ, k, v, ls_ink_hue(LIT(TUI_CYAN)));
        snprintf(v, sizeof(v), "%u", e->pci);
        ls_dui_table_cell(sf, &s_t, DCOL, DC_PCI, k, v, plain);
        if (e->level10 != CELL_LEVEL_NONE) {
            int n = (int)(level_part(e->level10) * 10 + .5f);
            n = n < 0 ? 0 : n > 10 ? 10 : n;
            snprintf(v, sizeof(v), "[%.*s%.*s]", n, "==========", 10 - n, "----------");
            ls_dui_table_cell(sf, &s_t, DCOL, DC_LEVEL, k, v, ls_ink_hue(TUI_ATTR(level_hue(e->level10), TUI_BLACK)));
            snprintf(v, sizeof(v), "%d", (int)lroundf(e->level10 / 10.f));
            ls_dui_table_cell(sf, &s_t, DCOL, DC_DBM, k, v, plain);
        }
        ls_dui_table_cell(sf, &s_t, DCOL, DC_WIDTH, k, e->n_rb ? width_text(e->n_rb) : "-", plain);
        if (e->named) {
            snprintf(v, sizeof(v), "%u", e->tac);
            ls_dui_table_cell(sf, &s_t, DCOL, DC_AREA, k, v, plain);
            snprintf(v, sizeof(v), "%lu", (unsigned long)e->eci);
            ls_dui_table_cell(sf, &s_t, DCOL, DC_CELL, k, v, plain);
        }
        snprintf(v, sizeof(v), "%u", e->looks);
        ls_dui_table_cell(sf, &s_t, DCOL, DC_LOOKS, k, v, plain);
        age_text(e, v, sizeof(v));
        ls_dui_table_cell(sf, &s_t, DCOL, DC_LAST, k, v, LS_ATTR_DIM);
    }
    ls_dui_table_strip(sf, &s_t, (int)s_n, TUI_MAGENTA);
}
/* The bands that gave a cell, side by side, each to its own scale: a bar for
   every cell where its carrier is, as high as its level, the carrier's width
   drawn on the line. The search's place walks it while it runs. */
static void desk_air(tui_surface *sf, tui_rect r, const cell_now_t *now)
{
    unsigned b[10], nb = 0;
    s_airs = 0;
    s_air_r = r;
    const tui_rect in = ls_dui_glass(sf, r);
    ls_dui_art_begin(sf, in, true);
    for (unsigned i = 0; i < s_n; i++) {
        unsigned row, k = 0;
        if (!cell_bands_at(s_row[i].hz, -1, &row, 1)) continue;
        while (k < nb && b[k] != row) k++;
        if (k < nb || nb == sizeof(b) / sizeof(b[0])) continue;
        for (k = nb++; k && cell_bands[b[k - 1]].low > cell_bands[row].low; k--) b[k] = b[k - 1];
        b[k] = row;
    }
    if (!nb) tui_put_str(sf, in, in.x + 2, in.y + in.h / 2, "no carriers placed yet", LS_ATTR_FAINT);
    const int base = in.y + in.h - 3, high = base - in.y - 1;
    for (unsigned k = 0; k < nb && high > 1; k++) {
        const int x0 = in.x + (int)k * in.w / (int)nb, w = in.x + (int)(k + 1) * in.w / (int)nb - x0 - 1;
        const double lo = cell_bands[b[k]].low, span = cell_bands[b[k]].high - lo;
        char t[24];
#define AT(hz) (x0 + 1 + (int)(((hz) - lo) / span * (w - 3)))
        for (int x = 0; x < w; x++) tui_put_char(sf, in, x0 + x, base, '-', LS_ATTR_FAINT);
        snprintf(t, sizeof(t), "B%u", cell_bands[b[k]].band);
        tui_put_str(sf, in, x0 + 1, base + 1, t, LIT(TUI_WHITE));
        snprintf(t, sizeof(t), "%.0f", lo / 1e6);
        tui_put_str(sf, in, x0 + 1, base + 2, t, LS_ATTR_DIM);
        if (w >= 12) { snprintf(t, sizeof(t), "%.0f", (lo + span) / 1e6); tui_put_str(sf, in, x0 + w - 1 - (int)strlen(t), base + 2, t, LS_ATTR_DIM); }
        for (unsigned i = 0; i < s_n; i++) {
            const cell_entry_t *e = &s_row[i];
            unsigned row;
            if (!cell_bands_at(e->hz, -1, &row, 1) || row != b[k]) continue;
            if (e->n_rb) for (int x = AT(e->hz - e->n_rb * 90e3); x <= AT(e->hz + e->n_rb * 90e3); x++)
                if (x > x0 && x < x0 + w) tui_put_char(sf, in, x, base, '=', TUI_ATTR(hue_of(e), TUI_BLACK));
        }
        for (int pass = 0; pass < 2; pass++)                /* the picked one last, over its neighbours */
            for (unsigned i = 0; i < s_n; i++) {
                const cell_entry_t *e = &s_row[i];
                const bool on = (int)i == s_sel;
                unsigned row, same = 0;
                if (on != (pass == 1) || e->level10 == CELL_LEVEL_NONE || !cell_bands_at(e->hz, -1, &row, 1) || row != b[k]) continue;
                for (unsigned j = 0; j < i; j++) same += s_row[j].hz == e->hz;
                /* several cells share a carrier: beside each other, left and right in turn */
                const int x = AT(e->hz) + (same & 1 ? 1 : -1) * (int)((same + 1) / 2) * 2;
                int h = 1 + (int)(level_part(e->level10) * (high - 1));
                h = h < 1 ? 1 : h > high ? high : h;
                if (x <= x0 || x >= x0 + w) continue;
                const uint8_t at = on ? LIT(TUI_YELLOW) : LIT(hue_of(e));
                for (int y = 1; y < h; y++) tui_put_char(sf, in, x, base - y, on ? '#' : '|', at);
                tui_put_char(sf, in, x, base - h, on ? '@' : '.', at);
                if (on) {
                    cell_entry_name(e, t, sizeof(t));
                    int tx = x - (int)strlen(t) / 2;
                    if (tx < in.x) tx = in.x;
                    if (tx > in.x + in.w - (int)strlen(t)) tx = in.x + in.w - (int)strlen(t);
                    tui_put_str(sf, in, tx, base - h - 1 < in.y ? in.y : base - h - 1, t, at);
                }
                if (s_airs < (int)(sizeof(s_air) / sizeof(s_air[0]))) { s_air[s_airs].x = (int16_t)x; s_air[s_airs++].i = (int16_t)i; }
            }
        if (now->hz >= lo && now->hz <= lo + span) tui_put_char(sf, in, AT(now->hz), base + 1, '^', LIT(TUI_GREEN));
#undef AT
    }
    ls_dui_art_end();
}
/* What the receiver is on and how far the search is; idle, the picked cell. */
static void desk_head(tui_surface *sf, tui_rect r, const cell_now_t *now)
{
    const bool live = now->hz != 0;
    const uint32_t hz = live ? now->hz : s_open.hz;
    char t[96], where[40] = "";
    if (hz) snprintf(t, sizeof(t), "%.3f", hz / 1e6); else snprintf(t, sizeof(t), "---.---");
    ls_dui_vfd(sf, tui_rect_make(r.x, r.y, 30, 5), t, live ? LS_DUI_VFD_GREEN : LS_DUI_VFD_AMBER);
    if (hz) cell_band_label(hz, live ? -1 : cell_band_row(s_open.band, hz), where, sizeof(where));
    const tui_rect in = tui_rect_make(r.x + 32, r.y, r.w - 32, r.h);
    int y = r.y;
    snprintf(t, sizeof(t), "%s  %s", live ? "RECEIVING" : hz ? "PICKED" : "IDLE", where);
    tui_put_str(sf, in, in.x, y++, t, live ? ls_ink(LS_INK_GOOD, LIT(TUI_GREEN)) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
    if (now->busy && now->here) snprintf(t, sizeof(t), "%s / %u here", now->phase, now->here);
    else snprintf(t, sizeof(t), "%s", now->phase);
    tui_put_str(sf, in, in.x, y++, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    if (now->stops) {
        snprintf(t, sizeof(t), "%u of %u", now->at, now->stops);
        const int mw = in.w - 12 > 44 ? 44 : in.w - 12;
        ls_dui_progress(sf, in, in.x, y, mw, (int)(1000u * now->at / now->stops), NULL);
        tui_put_str(sf, in, in.x + mw + 1, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
    y++;
    if (now->note && now->note[0]) tui_put_str(sf, in, in.x, y, now->note, now->bad ? ls_ink(LS_INK_BAD, LIT(TUI_RED)) : ls_ink(LS_INK_WARN, LIT(TUI_YELLOW)));
}
void cell_list_desk(tui_surface *sf, tui_rect a, const cell_now_t *now)
{
    s_desk = true;
    load();
    desk_pick(s_sel);
    const bool side = a.w >= 100;
    const int lw = side ? a.w * 58 / 100 : a.w;
    const tui_rect l = tui_rect_make(a.x + 1, a.y, lw - 2, a.h);
    desk_head(sf, tui_rect_make(l.x, l.y, l.w, 5), now);
    const int air = l.h >= 30 ? 11 : l.h >= 24 ? 8 : 0;
    desk_table(sf, tui_rect_make(l.x, l.y + 5, l.w, l.h - 5 - air));
    if (air) desk_air(sf, tui_rect_make(l.x, l.y + l.h - air, l.w, air), now); else s_airs = 0;
    if (!side) return;
    const tui_rect p = tui_rect_make(a.x + lw, a.y, a.w - lw - 1, a.h);
    if (s_open.hz) page(sf, p, true);
    else bands_plate(sf, p);
}
bool cell_list_desk_key(ls_tk_t k, char ch)
{
    const int step = k == LS_TK_UP ? -1 : k == LS_TK_DOWN ? 1 : k == LS_TK_PGUP ? -s_t.rows : k == LS_TK_PGDN ? s_t.rows :
                     k == LS_TK_HOME ? -(int)s_n : k == LS_TK_END ? (int)s_n : 0;
    if (step) { s_free = false; desk_pick(s_sel + step); return true; }
    if (k == LS_TK_CHAR && ch >= '1' && ch <= '3') { s_show = ch - '1'; s_loaded_us = 0; s_free = false; return true; }
    return false;
}
bool cell_list_desk_touch(int col, int row)
{
    int what = 0;
    switch (ls_dui_table_hit(&s_t, DC_N, col, row, &what)) {
    case LS_DUI_T_HEAD:
        if (what == DC_LAST) cell_list_set_order(CELL_ORDER_NEWEST);
        else if (what == DC_LEVEL || what == DC_DBM) cell_list_set_order(CELL_ORDER_LEVEL);
        else if (what == DC_BAND || what == DC_MHZ) cell_list_set_order(CELL_ORDER_CHANNEL);
        return true;
    case LS_DUI_T_STRIP: s_free = true; s_t.first += what * (s_t.rows > 1 ? s_t.rows - 1 : 1); ls_dui_table_clamp(&s_t, (int)s_n); return true;
    case LS_DUI_T_ROW: if (what < (int)s_n) { s_free = false; desk_pick(what); } return true;
    }
    if (s_airs && tui_rect_contains(s_air_r, col, row)) {
        int best = -1, off = 4;
        for (int i = 0; i < s_airs; i++) { const int d = abs(s_air[i].x - col); if (d < off || (d == off && s_air[i].i == s_sel)) { off = d; best = s_air[i].i; } }
        if (best >= 0) { s_free = false; desk_pick(best); }
        return true;
    }
    return false;
}
int cell_list_showing(void) { return s_show; }
#endif
void cell_list_draw(tui_surface *sf, tui_rect a, const cell_now_t *now)
{
#if LS_TUI_HAS_COMPACT
    if (s_desk) { s_desk = false; s_open.hz = 0; }      /* back from a desk window: the list, not its page */
#endif
    load();
    const bool wide = a.w >= 90;
    if (wide) {
        const tui_rect l = tui_rect_make(a.x, a.y, a.w / 2 - 1, a.h), r = tui_rect_make(a.x + a.w / 2 + 1, a.y, a.w - a.w / 2 - 1, a.h);
        const int y = head(sf, l, now, a.h >= 20);
        const tui_rect under = tui_rect_make(l.x, y, l.w, l.y + l.h - y);
        if (s_open.hz) {
            if (under.h >= 7) levels(sf, under, &s_open);
            page(sf, r, false);
            return;
        }
        if (under.h >= 4) bands_plate(sf, under);
        tabs(sf, tui_rect_make(r.x, r.y, r.w, 3));
        rows(sf, tui_rect_make(r.x, r.y + 3, r.w, r.h - 3));
        return;
    }
    const int y = head(sf, a, now, a.h >= 36);
    const tui_rect r = tui_rect_make(a.x, y, a.w, a.y + a.h - y);
    if (s_open.hz) { page(sf, r, true); return; }
    tabs(sf, tui_rect_make(r.x, r.y, r.w, 3));
    rows(sf, tui_rect_make(r.x, r.y + 3, r.w, r.h - 3));
}
void cell_list_line(char *out, size_t n)
{
    load();
    int at = snprintf(out, n, "CELLS %u  NAMED %u  CHECK %u", s_count.total, s_count.named, s_count.why);
    const cell_entry_t *top = NULL, *last = NULL;
    for (unsigned i = 0; i < s_n; i++) {
        const cell_entry_t *e = &s_row[i];
        if (e->heard && e->level10 != CELL_LEVEL_NONE && (!top || e->level10 > top->level10)) top = e;
        if (e->heard && (!last || e->heard > last->heard)) last = e;
    }
    char name[24], ago[16];
    if (top) {
        cell_entry_name(top, name, sizeof(name));
        at += snprintf(out + at, n - (size_t)at, "  STRONGEST %s %d dBm", name, (int)lroundf(top->level10 / 10.f));
    }
    if (last && (size_t)at < n) {
        cell_entry_name(last, name, sizeof(name));
        age_text(last, ago, sizeof(ago));
        snprintf(out + at, n - (size_t)at, "  LAST %s %s", name, ago);
    }
}
static void show(int which) { s_show = which; s_loaded_us = 0; s_first = 0; s_free = false; }
static void open_picked(void) { if (s_sel >= 0 && s_sel < (int)s_n) { pick(s_sel); s_open = s_row[s_sel]; s_loaded_us = 0; } }
bool cell_list_key(ls_tk_t k, char ch)
{
    if (s_open.hz) {
        if (k == LS_TK_ESC || k == LS_TK_BACKSPACE) { cell_list_back(); return true; }
        if ((k == LS_TK_UP || k == LS_TK_DOWN) && s_n) { pick(s_sel + (k == LS_TK_DOWN ? 1 : -1)); open_picked(); return true; }
        return false;
    }
    if (k == LS_TK_UP || k == LS_TK_DOWN) { s_free = false; if (s_n) pick(s_sel + (k == LS_TK_DOWN ? 1 : -1)); return true; }
    if (k == LS_TK_PGUP || k == LS_TK_PGDN) { s_free = false; if (s_n) pick(s_sel + (k == LS_TK_PGDN ? s_visible : -s_visible)); return true; }
    if (k == LS_TK_ENTER && s_n) { open_picked(); return true; }
    if (k == LS_TK_CHAR && ch >= '1' && ch <= '3') { show(ch - '1'); return true; }
    if (k == LS_TK_CHAR && (ch == 'f' || ch == 'F')) { show((s_show + 1) % 3); return true; }
    return false;
}
bool cell_list_touch(int col, int row)
{
    if (s_open.hz) return false;
    const int t = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
    if (t >= 0 && t < 3) { show(t); return true; }
    if (!tui_rect_contains(s_list, col, row)) return false;
    if (ls_drag_scroll_tap_is_lift(&s_drag)) return true;
    const int i = s_first + (row - s_list.y) / s_per;
    if (i < (int)s_n) { pick(i); open_picked(); }
    return true;
}
