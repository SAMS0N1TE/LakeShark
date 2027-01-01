#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_radio_panel.h"
#include "../../ls_field.h"
#include "../../ls_motion.h"
#include "../../ls_keyboard.h"
#include "../../ls_picker.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_radio_select.h"
#include "../../ls_app.h"
#include "ls_mesh.h"
#include "../../ls_map.h"
#include "esp_attr.h"
#include "core/ls_time.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"
#include "../../ls_dots.h"
#include "../../ls_dist.h"
#include "../../ls_text.h"
#include "../../ls_geo.h"
#include "../../ls_calls.h"
#include "../../ls_motion.h"
#include "esp_timer.h"
#include "scr_journal_desk.h"
#include "../../ls_slide.h"
#include "../../../../../app-sdk/lib/ls_textbuf.h"
#include "scr_sq_kit.h"
#include "ls_gauge.h"
#include "ls_gps.h"
#include "ls_pins.h"
#include "../../ls_value.h"

static int button_focus=-1, button_slot;
EXT_RAM_BSS_ATTR static ls_field_state_t s;
EXT_RAM_BSS_ATTR static ls_journal_entry_t s_entry;
static char s_title[48], s_feedback[80];
static uint32_t s_edit_id;
static int s_selected, s_scroll;
static bool s_detail, s_sensors, s_rec_source, s_in_notes;
bool notes_map_under(tui_surface *sf, tui_rect box, double lat, double lon);     /* scr_notes.c */
static bool s_sq_month;         /* square: the month has the page, not the list */
void ls_scr_journal_rec_view(void) { s_rec_source=true; s_sensors=true; }
static tui_rect s_list;
static bool s_touch_nav;
static ls_fresh_t newest;
static int s_scroll_max;
/* The first entry on screen: the page that holds the selection, unless a
   finger dragged the list, until a key or a tap moves the selection. */
static int s_first;
static bool s_free;
static ls_slide_pick_t s_drag;
static ls_drag_scroll_t s_text_drag;

static void feedback(bool ok) { snprintf(s_feedback, sizeof(s_feedback), "%s", ok ? "Queued; SD result appears below" : "Request not accepted; try again after pending save"); }
static void save_text(const char *text) { feedback(ls_field_note(s_edit_id, s_title, text)); }
static void title_done(const char *title)
{
    if (!title[0]) return;
    snprintf(s_title, sizeof(s_title), "%s", title);
    ls_keyboard_open("NOTE", "", LS_JOURNAL_TEXT - 1, save_text);
}
/* The radio behind what an entry attaches. The LoRa chip is two sources:
   the mesh's traffic while MeshCore runs, Labs' tuning otherwise. GPS is
   the entry with no radio: position and motion only. */
static ls_rsel_radio_t radio_of(ls_field_source_t f)
{
    switch (f) {
    case LS_FIELD_MESH: case LS_FIELD_LORA: return LS_RSEL_LORA;
    case LS_FIELD_RTL:    return LS_RSEL_SDR_RTL;
    case LS_FIELD_HACKRF: return LS_RSEL_SDR_HACKRF;
    case LS_FIELD_CC1101: return LS_RSEL_CC1101;
    case LS_FIELD_NRF24:  return LS_RSEL_NRF24;
    case LS_FIELD_NFC:    return LS_RSEL_NFC;
    case LS_FIELD_WIFI:   return LS_RSEL_WIFI;
    case LS_FIELD_BLE:    return LS_RSEL_BLE;
    default:              return LS_RSEL_GPS;
    }
}
static ls_field_source_t field_of(ls_rsel_radio_t r)
{
    switch (r) {
    case LS_RSEL_LORA: { ls_mesh_stats_t st; ls_mesh_get_stats(&st);
                         return st.running ? LS_FIELD_MESH : LS_FIELD_LORA; }
    case LS_RSEL_SDR_RTL:    return LS_FIELD_RTL;
    case LS_RSEL_SDR_HACKRF: return LS_FIELD_HACKRF;
    case LS_RSEL_CC1101:     return LS_FIELD_CC1101;
    case LS_RSEL_NRF24:      return LS_FIELD_NRF24;
    case LS_RSEL_NFC:        return LS_FIELD_NFC;
    case LS_RSEL_WIFI:       return LS_FIELD_WIFI;
    case LS_RSEL_BLE:        return LS_FIELD_BLE;
    default:                 return LS_FIELD_NONE;
    }
}
/* What is attached now is the field worker's, so it is the button's too. */
static ls_rsel_radio_t attached(void) { return radio_of(s.sample.source); }
static void source_done(ls_rsel_radio_t r)
{
    const bool ok = ls_field_source(field_of(r));
    if (!ok) ls_rsel_set(LS_RSEL_JOURNAL, attached());
    feedback(ok);
}
static void pick_source(void)
{
    if(s_rec_source) { LS_SNPUTS(t_scr_journal_rec_s_radio_above, s_feedback, sizeof(s_feedback), "REC's RADIO above changes the radio"); return; }
    ls_rsel_open(LS_RSEL_JOURNAL, source_done);
}
static void action(int i)
{
    s_feedback[0] = 0;
    if (i == 0) { s_edit_id = 0; ls_keyboard_open("NOTE TITLE", "", 47, title_done); }
    else if (i == 1) pick_source();
    else if (i == 2) feedback(ls_field_record(!s.recording));
    else if (i == 3) { s_sensors = !s_sensors; }
    else if (i == 4 && ls_field_entry(s_selected, &s_entry)) {
        s_edit_id = s_entry.id; snprintf(s_title, sizeof(s_title), "%s", s_entry.title);
        ls_keyboard_open("EDIT NOTE", s_entry.text, LS_JOURNAL_TEXT - 1, save_text);
    } else if (i == 5 && ls_field_entry(s_selected, &s_entry) && s_entry.sample.gps_valid) {
        ls_map_center(s_entry.sample.lat, s_entry.sample.lon);
        ls_app_open_id("map");
    }
}
/* ---- the kept notes as a journal: days, places, and the line between them ---- */

/* Every entry in short, newest first, copied out once a second: an entry is a
   kilobyte, and the calendar and the plot want all of them every frame. */
typedef struct {
    uint32_t id;
    int32_t  day;                 /* days since 1970 where the board is; 0 no clock */
    int16_t  minute;
    double   lat, lon;
    float    rssi, heading;
    uint32_t freq;
    uint8_t  src;
    bool     gps, sig, head, saved, heard;
    char     title[48], snip[240];
} brief_t;
EXT_RAM_BSS_ATTR static brief_t s_row[LS_JOURNAL_CAP];
static int s_rows, s_top;                      /* s_top: the list's first line */
static int64_t s_rows_us;
static ls_drag_scroll_t s_kdrag;
static bool s_kfollow;
static tui_rect s_cal, s_plot, s_klist;
static int s_cal_first, s_cal_lead;            /* day number of the 1st, blanks before it */
EXT_RAM_BSS_ATTR static struct { int16_t x, y; } s_dot[LS_JOURNAL_CAP];

static int32_t day_of(int y, int m, int d)     /* days since 1970, proleptic */
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static void day_split(int32_t z, int *y, int *m, int *d)
{
    z += 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097;
    const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp + (mp < 10 ? 3 : -9);
    *y = yoe + era * 400 + (*m <= 2);
}
static const char MON[12][4] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
static const char WDAY[7][4] = { "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN" };
static int wday_of(int32_t day) { return (int)(((day + 3) % 7 + 7) % 7); }      /* 0 Monday */

static void local_of(const char *utc, int32_t *day, int16_t *minute)
{
    int y, mo, d, h, mi;
    *day = 0; *minute = 0;
    if (sscanf(utc, "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi) != 5) return;
    struct tm tm;
    if (ls_tz_local((time_t)day_of(y, mo, d) * 86400 + h * 3600 + mi * 60, &tm)) {
        y = tm.tm_year + 1900; mo = tm.tm_mon + 1; d = tm.tm_mday; h = tm.tm_hour; mi = tm.tm_min;
    }
    *day = day_of(y, mo, d);
    *minute = (int16_t)(h * 60 + mi);
}

static void rows_refresh(void)
{
    const int64_t now = esp_timer_get_time();
    if (s_rows == s.journal_count && s_rows_us && now - s_rows_us < 1000000) return;
    s_rows_us = now;
    s_rows = 0;
    for (int i = 0; i < s.journal_count && i < LS_JOURNAL_CAP && ls_field_entry(i, &s_entry); i++) {
        brief_t *r = &s_row[s_rows++];
        const ls_field_sample_t *p = &s_entry.sample;
        memset(r, 0, sizeof(*r));
        r->id = s_entry.id; r->saved = s_entry.saved; r->src = (uint8_t)p->source;
        r->gps = p->gps_valid; r->lat = p->lat; r->lon = p->lon;
        r->sig = p->signal_valid || (p->radio_valid && p->rssi < 0); r->rssi = p->rssi; r->freq = p->radio_valid ? p->frequency : 0;
        r->heard = p->radio_valid || p->signal_valid;
        r->head = p->imu_valid && p->imu.mag_valid && isfinite(p->heading); r->heading = p->heading;
        local_of(p->utc, &r->day, &r->minute);
        snprintf(r->title, sizeof(r->title), "%s", s_entry.title);
        int n = 0;
        for (const char *c = s_entry.text; *c && n < (int)sizeof(r->snip) - 1; c++) r->snip[n++] = *c == '\n' ? ' ' : *c;
    }
}

/* Text, and the column after it. */
static int put(tui_surface *sf, tui_rect clip, int x, int y, const char *t, uint8_t at)
{
    tui_put_str(sf, clip, x, y, t, at);
    return x + (int)strlen(t);
}

static uint8_t src_hue(int src)
{
    switch (src) {
    case LS_FIELD_MESH:   return TUI_MAGENTA;
    case LS_FIELD_LORA:   return TUI_GREEN;
    case LS_FIELD_RTL: case LS_FIELD_HACKRF: return TUI_BLUE;
    case LS_FIELD_CC1101: case LS_FIELD_NRF24: case LS_FIELD_NFC: return TUI_RED;
    case LS_FIELD_WIFI: case LS_FIELD_BLE: return TUI_CYAN;
    default:              return TUI_YELLOW;
    }
}
static uint8_t inkhi(uint8_t hue) { return ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)); }
static uint8_t ink(uint8_t hue) { return ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)); }
static const uint8_t WHITE_HI = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);

/* The rows month_draw fills for that month: title, weekdays, weeks, edge. */
static int month_rows(void)
{
    int y, m, d;
    int32_t at = s_selected < s_rows ? s_row[s_selected].day : 0;
    if (!at) return 0;
    day_split(at, &y, &m, &d);
    const int32_t first = day_of(y, m, 1), next = m == 12 ? day_of(y + 1, 1, 1) : day_of(y, m + 1, 1);
    return 3 + ((wday_of(first) + 7 - (ls_units_imperial() ? 6 : 0)) % 7 + next - first + 6) / 7;
}

/* The month of the entry chosen: a lit day has entries, brighter with more. */
static void month_draw(tui_surface *sf, tui_rect a)
{
    int y, m, d, today = 0;
    int32_t at = s_selected < s_rows ? s_row[s_selected].day : 0;
    int16_t mi;
    int32_t nowd;
    local_of(s.sample.utc, &nowd, &mi);
    if (!at) at = nowd;
    s_cal.w = 0;
    ls_panel_box(sf, a, NULL, TUI_CYAN);
    if (!at) { tui_put_str(sf, a, a.x + 2, a.y + 2, "NO CLOCK YET", LS_ATTR_DIM); return; }
    day_split(at, &y, &m, &d);
    s_cal_first = day_of(y, m, 1);
    const int first = ls_units_imperial() ? 6 : 0;      /* the week starts on Sunday where the board counts in miles */
    s_cal_lead = (wday_of(s_cal_first) + 7 - first) % 7;
    const int len = (m == 12 ? day_of(y + 1, 1, 1) : day_of(y, m + 1, 1)) - s_cal_first;
    today = nowd - s_cal_first;
    char t[24];
    snprintf(t, sizeof(t), " %s %d ", MON[m - 1], y);
    tui_put_str(sf, a, a.x + 1, a.y, t, ls_ink(LS_INK_CAPTION, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT)));
    s_cal = tui_rect_make(a.x + 1, a.y + 1, 21, a.h - 2);
    for (int i = 0; i < 7; i++) tui_put_char(sf, a, s_cal.x + i * 3 + 1, s_cal.y, WDAY[(i + first) % 7][0], ink((i + first) % 7 > 4 ? TUI_MAGENTA : TUI_CYAN));
    for (int i = 0; i < len; i++) {
        const int c = (s_cal_lead + i) % 7, r = (s_cal_lead + i) / 7, x = s_cal.x + c * 3, yy = s_cal.y + 1 + r;
        if (yy >= a.y + a.h - 1) break;
        int n = 0;
        for (int k = 0; k < s_rows; k++) n += s_row[k].day == s_cal_first + i;
        const bool sel = s_cal_first + i == at && n;
        const uint8_t face = sel ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)
                           : n > 2 ? TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT) : n ? TUI_ATTR(TUI_BLACK, TUI_GREEN)
                           : i == today ? WHITE_HI : LS_ATTR_FAINT;
        if (n) tui_fill(sf, tui_rect_make(x, yy, 3, 1), ' ', face);
        snprintf(t, sizeof(t), "%2d", i + 1);
        tui_put_str(sf, a, x, yy, t, face);
        if (i == today) tui_put_char(sf, a, x + 2, yy, '<', n ? face : inkhi(TUI_YELLOW));
    }
}

/* Where the entries were made, north up, joined in the order they were made. */
#define PLOT_CELLS (120 * 40)
EXT_RAM_BSS_ATTR static ls_dot_cell_t s_cells[PLOT_CELLS];
static void places_draw(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, NULL, TUI_BLUE);
    tui_put_str(sf, a, a.x + 1, a.y, " PLACES ", ls_ink(LS_INK_CAPTION, TUI_ATTR(TUI_BLACK, TUI_BLUE | TUI_BRIGHT)));
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    s_plot = in;
    double la0 = 90, la1 = -90, lo0 = 180, lo1 = -180;
    int n = 0;
    for (int i = 0; i <= s_rows; i++) {
        const bool me = i == s_rows;
        if (me ? !s.sample.gps_valid : !s_row[i].gps) continue;
        const double la = me ? s.sample.lat : s_row[i].lat, lo = me ? s.sample.lon : s_row[i].lon;
        if (la < la0) la0 = la;
        if (la > la1) la1 = la;
        if (lo < lo0) lo0 = lo;
        if (lo > lo1) lo1 = lo;
        n++;
    }
    for (int i = 0; i < LS_JOURNAL_CAP; i++) s_dot[i].x = -1;
    if (!n) {
        tui_put_str(sf, in, in.x + 1, in.y + in.h / 2, "no entry has a position", LS_ATTR_DIM);
        return;
    }
    const int w = in.w * 2, h = in.h * 4;
    const double cla = (la0 + la1) / 2, clo = (lo0 + lo1) / 2, kx = 111320.0 * cos(cla * M_PI / 180), ky = 110574.0;
    double mpd = (lo1 - lo0) * kx / (w - 12 > 8 ? w - 12 : 8), mv = (la1 - la0) * ky / (h - 12 > 8 ? h - 12 : 8);
    if (mv > mpd) mpd = mv;
    if (mpd < 0.5) mpd = 0.5;                      /* a fix wanders; do not draw its jitter as a walk */
    ls_dots_t d = ls_dots_on(s_cells, PLOT_CELLS, in.w, in.h);
    /* rings out from the middle at the scale bar's length */
    char t[24];
    const double bar = ls_dist_round(mpd * w / 3, t, sizeof(t));
    for (int k = 1; k <= 3; k++) ls_dots_ring(&d, w / 2, h / 2, (int)(bar * k / mpd), 3, LS_ATTR_FAINT);
    int px = -1, py = -1;
    for (int i = s_rows - 1; i >= 0; i--) {
        if (!s_row[i].gps) continue;
        const int x = w / 2 + (int)lround((s_row[i].lon - clo) * kx / mpd), y = h / 2 - (int)lround((s_row[i].lat - cla) * ky / mpd);
        if (px >= 0) ls_dots_line(&d, px, py, x, y, s_row[i].day == s_row[i + 1 < s_rows ? i + 1 : i].day ? 1 : 3, ink(TUI_BLUE));
        px = x; py = y;
        s_dot[i].x = (int16_t)(in.x + x / 2); s_dot[i].y = (int16_t)(in.y + y / 4);
    }
    ls_dots_draw(sf, in, in.x, in.y, &d);
    for (int i = s_rows - 1; i >= 0; i--)
        if (s_dot[i].x >= 0 && i != s_selected) tui_put_char(sf, in, s_dot[i].x, s_dot[i].y, 'o', inkhi(src_hue(s_row[i].src)));
    if (s.sample.gps_valid) {
        const int x = in.x + (w / 2 + (int)lround((s.sample.lon - clo) * kx / mpd)) / 2, y = in.y + (h / 2 - (int)lround((s.sample.lat - cla) * ky / mpd)) / 4;
        tui_put_str(sf, in, x - 1, y, "[+]", inkhi(TUI_GREEN));
    }
    if (s_selected < s_rows && s_dot[s_selected].x >= 0) {
        tui_put_char(sf, in, s_dot[s_selected].x, s_dot[s_selected].y, '@', TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    }
    tui_put_str(sf, in, in.x + in.w - 2, in.y, "N", inkhi(TUI_RED));
    tui_put_str(sf, in, in.x + in.w - 2, in.y + 1, "|", ink(TUI_RED));
    const int bw = (int)(bar / mpd / 2);
    if (bw >= 3 && bw < in.w - 10) {
        for (int i = 0; i <= bw; i++) tui_put_char(sf, in, in.x + 1 + i, in.y + in.h - 1, i == 0 || i == bw ? '|' : '-', WHITE_HI);
        tui_put_str(sf, in, in.x + bw + 3, in.y + in.h - 1, t, LS_ATTR_DIM);
    }
}

/* How far entry i is from here, "1.2 mi NE", or "" without both fixes. */
static void from_here(char *out, size_t n, double lat, double lon, bool gps)
{
    out[0] = 0;
    if (!gps || !s.sample.gps_valid) return;
    double b, m;
    ls_geo_bearing_range(s.sample.lat, s.sample.lon, lat, lon, &b, &m);
    if (m < 15) { snprintf(out, n, "here"); return; }
    ls_dist_text(out, n, m);
    const size_t at = strlen(out);
    snprintf(out + at, n - at, " %s", ls_geo_compass(b));
}
static float level_of(float rssi) { const float v = (rssi + 120) / 80; return v < 0 ? 0 : v > 1 ? 1 : v; }

/* The list: a rule for each day, then its entries down a line in time. An
   entry is its title, its radio and its words: one line of those, more while
   the list is short. */
#define ENTRY_LEAST 3
#define ENTRY_MOST  6
static int s_lines = ENTRY_LEAST;
static int line_of(int entry)
{
    int n = 0;
    for (int i = 0; i <= entry && i < s_rows; i++) {
        if (!i || s_row[i].day != s_row[i - 1].day) n++;
        if (i < entry) n += s_lines;
    }
    return n;
}
static void clock_put(char *out, size_t n, int minute) { ls_tz_clock_text(out, n, minute / 60, minute % 60, ls_tz_24h()); }

static void days_draw(tui_surface *sf, tui_rect a)
{
    s_klist = a;
    if (!s_rows) {
        const int y = a.y + a.h / 2 - 3;
        static const char *const BOOK[] = { "   ______ ______", " _/      Y      \\_", "// ~~ ~~ | ~~ ~  \\\\", "// ~ ~ ~ | ~~~ ~ \\\\", "//_______|_______\\\\", "`--------'--------'" };
        for (int i = 0; i < 6; i++) tui_put_str(sf, a, a.x + (a.w - 22) / 2, y + i, BOOK[i], ink(TUI_CYAN));
        tui_put_str(sf, a, a.x + (a.w - 17) / 2, y + 7, "NO OBSERVATIONS", WHITE_HI);
        return;
    }
    s_lines = (a.h - line_of(0)) / s_rows;
    if (s_lines > ENTRY_MOST) s_lines = ENTRY_MOST;
    while (s_lines > ENTRY_LEAST && line_of(s_rows - 1) + s_lines > a.h) s_lines--;
    if (s_lines < ENTRY_LEAST) s_lines = ENTRY_LEAST;
    const int total = line_of(s_rows - 1) + s_lines;
    (void)ls_drag_scroll(&s_kdrag, a, 1, &s_top, total, a.h);
    if (s_kfollow) {
        const int at = line_of(s_selected), head = at && (!s_selected || s_row[s_selected].day != s_row[s_selected - 1].day);
        if (at - head < s_top) s_top = at - head;
        if (at + s_lines > s_top + a.h) s_top = at + s_lines - a.h;
        s_kfollow = false;
    }
    if (s_top > total - a.h) s_top = total - a.h;
    if (s_top < 0) s_top = 0;
    char t[96];
    int line = 0;
    for (int i = 0; i < s_rows; i++) {
        const brief_t *r = &s_row[i];
        const uint8_t hue = src_hue(r->src);
        if (!i || r->day != s_row[i - 1].day) {
            const int y = a.y + line++ - s_top;
            if (y >= a.y && y < a.y + a.h) {
                int n = 0;
                for (int k = i; k < s_rows && s_row[k].day == r->day; k++) n++;
                if (r->day) {
                    int yy, m, d;
                    day_split(r->day, &yy, &m, &d);
                    snprintf(t, sizeof(t), " %s %d %s ", WDAY[wday_of(r->day)], d, MON[m - 1]);
                } else snprintf(t, sizeof(t), " NO CLOCK ");
                tui_hline(sf, a, a.x, y, a.w, '-', ink(TUI_CYAN));
                tui_put_str(sf, a, a.x + 1, y, t, ls_ink(LS_INK_CAPTION, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT)));
                snprintf(t, sizeof(t), " %d ", n);
                tui_put_str(sf, a, a.x + a.w - 5, y, t, inkhi(TUI_CYAN));
            }
        }
        const int y = a.y + line - s_top;
        line += s_lines;
        if (y + s_lines <= a.y || y >= a.y + a.h) continue;
        const bool sel = i == s_selected;
        const uint8_t bg = sel ? TUI_BLUE : TUI_BLACK;
        const tui_rect box = tui_rect_intersect(a, tui_rect_make(a.x + 8, y, a.w - 8, s_lines));
        if (sel) tui_fill(sf, box, ' ', TUI_ATTR(TUI_WHITE, bg));
        /* the line in time, the clock left of it */
        if (r->day) { clock_put(t, sizeof(t), r->minute); tui_put_str(sf, a, a.x + 6 - (int)strlen(t), y, t, sel ? WHITE_HI : LS_ATTR_DIM); }
        tui_put_char(sf, a, a.x + 7, y, r->saved ? 'O' : 'o', inkhi(hue));
        for (int k = 1; k < s_lines; k++) tui_put_char(sf, a, a.x + 7, y + k, '|', ink(hue));
        const uint8_t fresh = i == 0 ? ls_fresh(&newest, r->id * 2u + r->saved, 650) : 0;
        from_here(t, sizeof(t), r->lat, r->lon, r->gps);
        const int fw = (int)strlen(t);
        tui_put_str(sf, tui_rect_intersect(a, tui_rect_make(box.x, y, a.w - 10 - fw, 1)), a.x + 9, y, r->title,
                    sel ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg) : ls_fresh_attr(fresh, TUI_GREEN | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, a, a.x + a.w - 1 - fw, y, t, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, bg));
        /* what the radio was on, and how loud */
        const char *src = ls_field_source_name((ls_field_source_t)r->src);
        int x = a.x + 9;
        x = put(sf, a, x, y + 1, !r->heard ? "note" : src && src[0] ? src : "-", TUI_ATTR(hue | TUI_BRIGHT, bg)) + 1;
        if (r->freq) { snprintf(t, sizeof(t), "%.3f MHz", r->freq / 1e6); x = put(sf, a, x, y + 1, t, TUI_ATTR(TUI_WHITE, bg)) + 1; }
        if (r->sig) {
            snprintf(t, sizeof(t), "%.0f dBm", r->rssi);
            const int tw = (int)strlen(t), mw = a.x + a.w - 2 - tw - x - 1;
            if (mw >= 8 && y + 1 >= a.y && y + 1 < a.y + a.h) ls_meter_ascii(sf, a, x + (mw > 16 ? mw - 16 : 0), y + 1, mw > 16 ? 16 : mw, level_of(r->rssi), hue | TUI_BRIGHT);
            if (mw >= 0) tui_put_str(sf, a, a.x + a.w - 1 - tw, y + 1, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg));
        }
        EXT_RAM_BSS_ATTR static char text[ENTRY_MOST - 2][120];
        const int words = ls_wrap_text(r->snip, a.w - 11 < 119 ? a.w - 11 : 119, text[0], sizeof(text[0]), s_lines - 2);
        for (int k = 0; k < words; k++)
            tui_put_str(sf, tui_rect_intersect(a, tui_rect_make(box.x, y + 2 + k, a.w - 9, 1)), a.x + 9, y + 2 + k, text[k], sel ? TUI_ATTR(TUI_WHITE, bg) : LS_ATTR_DIM);
    }
}

/* What an entry took with it, or would now: the radio, the place, which way
   the board pointed and how it was held. */
/* The radio this source stands for is on the board and answers. */
static bool fitted(ls_field_source_t f) { return !ls_rsel_absent(radio_of(f)); }
/* What any board has, for the rows a missing part leaves free. */
static bool battery(char *t, size_t n, uint8_t *hue, int *pct)
{
    ls_gauge_t g;
    if (!ls_gauge_get(&g) || !g.present || !g.millivolts) return false;
    *pct = g.percent > 100 ? 100 : g.percent;
    *hue = *pct <= 15 ? TUI_RED : *pct <= 35 ? TUI_YELLOW : TUI_GREEN;
    snprintf(t, n, "%d%%%s", *pct, g.full ? " full" : g.charging ? " charging" : "");
    return true;
}
static const char *network(void)
{
    ls_val_t v;
    return ls_value_read("wifi.link", &v, NULL) && v.kind == LS_VAL_TEXT && v.s && v.s[0] ? v.s : NULL;
}
static int board_rows(tui_surface *sf, tui_rect a, int y, bool now)
{
    char t[44];
    uint8_t hue;
    int pct;
    if (now && y < a.y + a.h && battery(t, sizeof(t), &hue, &pct)) {
        tui_put_str(sf, a, a.x, y, "BATTERY", ink(hue));
        ls_meter_ascii(sf, a, a.x + 9, y, a.w - 10 - (int)strlen(t), pct / 100.0f, hue | TUI_BRIGHT);
        tui_put_str(sf, a, a.x + a.w - (int)strlen(t), y++, t, WHITE_HI);
    }
    const char *net = now ? network() : NULL;
    if (net && y < a.y + a.h) {
        tui_put_str(sf, a, a.x, y, "WI-FI", ink(TUI_BLUE));
        tui_put_str(sf, a, a.x + 9, y++, net, WHITE_HI);
    }
    return y;
}

static int attached_draw(tui_surface *sf, tui_rect a, const ls_field_sample_t *p)
{
    char t[64], u[40];
    const int lx = a.x, vx = a.x + 9, w = a.x + a.w - vx;
    int y = a.y;
    if (w < 16) return 0;
    #define ROW(name, hue) if (y >= a.y + a.h) return y - a.y; tui_put_str(sf, a, lx, y, name, ink(hue))
    const uint8_t hue = src_hue(p->source);
    const bool now = p == &s.sample;
    int x;
    /* a part this board does not have gets no row */
    if (p->radio_valid || (now && fitted(p->source))) {
        ROW("RADIO", hue);
        x = put(sf, a, vx, y, ls_field_source_name(p->source), inkhi(hue)) + 1;
        if (p->radio_valid && p->frequency) snprintf(t, sizeof(t), "%.4f MHz", p->frequency / 1e6);
        else snprintf(t, sizeof(t), "%s", p->radio_valid ? "heard" : "nothing heard");
        tui_put_str(sf, a, x, y++, t, WHITE_HI);
    }
    if (p->signal_valid || (p->radio_valid && p->rssi < 0)) {
        ROW("SIGNAL", hue);
        snprintf(t, sizeof(t), "%.0f dBm", p->rssi);
        ls_meter_ascii(sf, a, vx, y, w - (int)strlen(t) - 1, level_of(p->rssi), hue | TUI_BRIGHT);
        tui_put_str(sf, a, a.x + a.w - (int)strlen(t), y++, t, WHITE_HI);
    }
    if (p->gps_valid) {
        ROW("PLACE", TUI_GREEN);
        snprintf(t, sizeof(t), "%.5f %.5f", p->lat, p->lon);
        x = put(sf, a, vx, y, t, WHITE_HI);
        if (p != &s.sample) from_here(u, sizeof(u), p->lat, p->lon, true);
        else snprintf(u, sizeof(u), ls_units_imperial() ? "%.0f ft up" : "%.0f m up", ls_units_imperial() ? p->alt_m * 3.28084 : p->alt_m);
        if (x + (int)strlen(u) + 1 <= a.x + a.w) tui_put_str(sf, a, a.x + a.w - (int)strlen(u), y, u, inkhi(TUI_GREEN));
        y++;
    } else if (now && ls_rsel_heard(LS_RSEL_GPS)) {
        ROW("PLACE", TUI_GREEN);
        tui_put_str(sf, a, vx, y++, "no fix", LS_ATTR_DIM);
    }
    if (!p->imu_valid) return board_rows(sf, a, y, now) - a.y;
    if (p->imu.mag_valid && isfinite(p->heading)) {        /* a strip of the compass, the way it pointed in the middle */
        ROW("FACING", TUI_YELLOW);
        const int tape = w - 5, mid = tape / 2;
        static const char *const PT[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
        for (int i = 0; i < tape; i++) tui_put_char(sf, a, vx + i, y, '.', LS_ATTR_FAINT);
        for (int k = 0; k < 8; k++) {
            const float d = remainderf(k * 45 - p->heading, 360);
            const int c = mid + (int)lroundf(d * tape / 240);
            if (c >= 0 && c + 1 < tape) tui_put_str(sf, a, vx + c, y, PT[k], ink(k ? TUI_YELLOW : TUI_RED));
        }
        tui_put_char(sf, a, vx + mid, y, '^', TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
        snprintf(t, sizeof(t), "%3.0f", fmodf(p->heading + 360, 360));
        tui_put_str(sf, a, a.x + a.w - 3, y++, t, inkhi(TUI_YELLOW));
    }
    const float g = sqrtf(p->imu.ax * p->imu.ax + p->imu.ay * p->imu.ay + p->imu.az * p->imu.az);
    if (g > 0.2f) {
        ROW("TILT", TUI_CYAN);
        const float tilt = acosf(fminf(fabsf(p->imu.az) / g, 1)) * 57.29578f;
        snprintf(t, sizeof(t), "%.0f deg", tilt);
        ls_meter_ascii(sf, a, vx, y, w - 8, tilt / 90, TUI_CYAN | TUI_BRIGHT);
        tui_put_str(sf, a, a.x + a.w - (int)strlen(t), y++, t, WHITE_HI);
    }
    if (p->imu.mag_valid) {
        const float b = sqrtf(p->imu.mx * p->imu.mx + p->imu.my * p->imu.my + p->imu.mz * p->imu.mz);
        ROW("FIELD", TUI_MAGENTA);
        snprintf(t, sizeof(t), "%.0f uT", b);
        ls_meter_ascii(sf, a, vx, y, w - 8, b / 100, (b < 22 || b > 67 ? TUI_RED : TUI_MAGENTA) | TUI_BRIGHT);   /* the Earth's own is 22 to 67 */
        tui_put_str(sf, a, a.x + a.w - (int)strlen(t), y++, t, WHITE_HI);
    }
    #undef ROW
    return (p->imu.mag_valid && fitted(p->source) ? y : board_rows(sf, a, y, now)) - a.y;
}

static void text_rows(tui_surface *sf, tui_rect a, const char *text);

/* One entry open: its words, and everything that was taken with it. */
static void entry_draw(tui_surface *sf, tui_rect a)
{
    char t[64], c[12] = "";
    ls_panel_box(sf, a, NULL, TUI_CYAN);
    const tui_rect in = tui_rect_make(a.x + 2, a.y + 1, a.w - 4, a.h - 2);
    const brief_t *r = &s_row[s_selected];
    if (r->day) {
        int y, m, d;
        day_split(r->day, &y, &m, &d);
        clock_put(c, sizeof(c), r->minute);
        snprintf(t, sizeof(t), " %s %d %s %d  %s ", WDAY[wday_of(r->day)], d, MON[m - 1], y, c);
    } else snprintf(t, sizeof(t), " NO CLOCK ");
    tui_put_str(sf, a, a.x + 1, a.y, t, ls_ink(LS_INK_CAPTION, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT)));
    snprintf(t, sizeof(t), " %d of %d %s ", s_selected + 1, s_rows, r->saved ? "on the card" : "in memory");
    tui_put_str(sf, a, a.x + a.w - (int)strlen(t) - 1, a.y, t, r->saved ? inkhi(TUI_GREEN) : inkhi(TUI_YELLOW));
    int y = in.y;
    tui_put_str(sf, in, in.x, y, s_entry.title, inkhi(TUI_YELLOW));
    y += 2;
    y += attached_draw(sf, tui_rect_make(in.x, y, in.w, in.h - 2), &s_entry.sample);
    tui_hline(sf, in, in.x, y, in.w, '-', ink(TUI_CYAN));
    y++;
    text_rows(sf, tui_rect_make(in.x, y, in.w, in.y + in.h - y), s_entry.text);
}

/* The recorder and what the next entry would take, two lines over the keys. */
static void now_draw(tui_surface *sf, tui_rect a)
{
    char t[96];
    int x = a.x + 1;
    if (s.sample.gps_valid || ls_rsel_heard(LS_RSEL_GPS)) x = ls_radio_chip(sf, a, x, a.y, s.sample.gps_valid ? "GPS FIX" : "NO FIX", s.sample.gps_valid, TUI_GREEN) + 1;
    const char *src = ls_field_source_name(s.sample.source);
    if (src && src[0] && (s.sample.radio_valid || fitted(s.sample.source))) x = ls_radio_chip(sf, a, x, a.y, src, s.sample.radio_valid, src_hue(s.sample.source)) + 1;
    if (s.sample.imu_valid) x = ls_radio_chip(sf, a, x, a.y, "MOTION", true, TUI_YELLOW) + 1;
    if (s.record_errors) snprintf(t, sizeof(t), "WRITE FAILED %lu", (unsigned long)s.record_errors);
    else if (s.recording) snprintf(t, sizeof(t), "REC %lu rows", (unsigned long)s.record_rows);
    else t[0] = 0;
    if (t[0]) (void)ls_radio_chip(sf, a, x, a.y, t, true, s.record_errors ? TUI_RED : TUI_GREEN);
    tui_put_str(sf, a, a.x + 1, a.y + 1, s_feedback[0] ? s_feedback : s.storage, LS_ATTR_DIM);
}

/* How the entries were spread over the day, one '#' an entry while they fit. */
static void hours_draw(tui_surface *sf, tui_rect hr)
{
    ls_panel_box(sf, hr, NULL, TUI_MAGENTA);
    tui_put_str(sf, hr, hr.x + 1, hr.y, " BY HOUR ", ls_ink(LS_INK_CAPTION, TUI_ATTR(TUI_BLACK, TUI_MAGENTA | TUI_BRIGHT)));
    const int bh = hr.h - 3, w = hr.w - 2;
    if (hr.h >= 14) {
        /* a tall box is the day itself, midnight at the top: a bar an hour,
           a piece of it an entry in its radio's colour, the chosen one lit */
        const int lines = hr.h - 2 >= 24 ? 24 : 12, per = 24 / lines, y0 = hr.y + 1 + (hr.h - 2 - lines) / 2;
        const int x0 = hr.x + 7, room = w - 6 - 3;
        int n[24] = {0}, at[24] = {0}, top = 1;
        for (int i = 0; i < s_rows; i++) if (s_row[i].day) { const int k = s_row[i].minute / 60 % 24 / per; if (++n[k] > top) top = n[k]; }
        const int piece = room / top > 5 ? 5 : room / top;      /* 0: more entries than cells, the bars share them out */
        for (int k = 0; k < lines; k++) {
            char t[8];
            const int h = k * per;
            if (ls_tz_24h()) snprintf(t, sizeof(t), "%4d", h % 24);
            else snprintf(t, sizeof(t), "%3d%c", h % 12 ? h % 12 : 12, h < 12 ? 'a' : 'p');
            tui_put_str(sf, hr, hr.x + 1, y0 + k, t, n[k] ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_FAINT);
            tui_put_char(sf, hr, x0 - 1, y0 + k, h % 6 ? '|' : '+', h < 6 || h >= 20 ? TUI_ATTR(TUI_BLUE, TUI_BLACK) : ls_ink_hue(TUI_ATTR(TUI_YELLOW, TUI_BLACK)));
            if (!n[k]) continue;
            snprintf(t, sizeof(t), "%d", n[k]);
            tui_put_str(sf, hr, x0 + (piece ? n[k] * piece : (n[k] * room + top - 1) / top) + 1, y0 + k, t, LS_ATTR_DIM);
        }
        for (int i = 0; i < s_rows; i++) if (s_row[i].day) {
            const int k = s_row[i].minute / 60 % 24 / per;
            const int from = piece ? at[k] * piece : at[k] * room / top, to = piece ? from + piece : (at[k] + 1) * room / top;
            at[k]++;
            for (int c = from; c < to || c == from; c++)
                tui_put_char(sf, hr, x0 + c, y0 + k, i == s_selected ? '#' : c == to - 1 && piece > 1 ? '|' : '=',
                             i == s_selected ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : inkhi(src_hue(s_row[i].src)));
        }
        return;
    }
    int hour[24] = {0}, top = 1;
    for (int i = 0; i < s_rows; i++) if (s_row[i].day) { const int k = s_row[i].minute / 60 % 24; if (++hour[k] > top) top = hour[k]; }
    for (int c = 0; c < w && bh > 0; c++) {
        int n = 0;                                 /* a narrow box folds hours together, a wide one repeats them */
        for (int k = c * 24 / w; k == c * 24 / w || k < (c + 1) * 24 / w; k++) n += hour[k];
        const int up = top > bh ? (n * bh + top - 1) / top : n * (bh / (top < 1 ? 1 : top) ? bh / top : 1);
        for (int i = 0; i < up && i < bh; i++) tui_put_char(sf, hr, hr.x + 1 + c, hr.y + bh - i, '#', inkhi(TUI_MAGENTA));
        if (!up) tui_put_char(sf, hr, hr.x + 1 + c, hr.y + bh, '.', LS_ATTR_FAINT);
    }
    static const char *const AP[] = { "12a", "6a", "12p", "6p" }, *const H24[] = { "0", "6", "12", "18" };
    for (int i = 0; i < 4; i++) tui_put_str(sf, hr, hr.x + 1 + w * i / 4, hr.y + hr.h - 2, ls_tz_24h() ? H24[i] : AP[i], LS_ATTR_DIM);
}

static bool journal_page(void) { return s_in_notes && !ls_tui_compact(); }

static void journal_draw(tui_surface *sf, tui_rect a)
{
    rows_refresh();
    if (s_selected >= s_rows) s_selected = s_rows ? s_rows - 1 : 0;
    if (s_detail && !s_rows) s_detail = false;
    const ls_btn_t keys[] = {
        { "NEW", NULL, 'n', false, false }, { "EDIT", NULL, 'e', false, !s_rows },
        { "MAP", NULL, 'g', false, !s_rows || !s_row[s_selected].gps }, { s.recording ? "STOP" : "RECORD", NULL, 'c', s.recording, false },
    };
    static const uint8_t HUE[] = { TUI_GREEN, TUI_YELLOW, TUI_BLUE, TUI_RED };
    const int kh = ls_btn_raised_height(a, 4);
    ls_btn_bar_raised_hued(sf, tui_rect_make(a.x, a.y + a.h - kh, a.w, kh), keys, 4, button_focus, HUE);
    a.h -= kh;
    now_draw(sf, tui_rect_make(a.x, a.y + a.h - 2, a.w, 2));
    a.h -= 2;
    const bool wide = a.w >= 90;
    tui_rect main = a;
    if (a.h >= 16) {
        /* the month and the places: beside the days when it is wide, over them when not */
        const int mh = 9;
        tui_rect cal = tui_rect_make(a.x, a.y, 23, mh), plot;
        if (wide) {
            const int w = a.w * 2 / 5;
            plot = tui_rect_make(a.x, a.y + mh, w, a.h - mh);
            if (plot.h < 10) { cal.h = a.h; plot = tui_rect_make(a.x + 23, a.y, w + 10 - 23, a.h); main = tui_rect_make(a.x + w + 11, a.y, a.w - w - 11, a.h); }
            else {
                hours_draw(sf, tui_rect_make(a.x + 23, a.y, w - 23, mh));
                main = tui_rect_make(a.x + w + 1, a.y, a.w - w - 1, a.h);
            }
        } else {
            /* a short list gives its room to the places */
            s_lines = ENTRY_LEAST;
            const int need = s_detail || !s_rows ? 24 : line_of(s_rows - 1) + s_lines + 1;
            const int tall = a.h - need < 16 ? 16 : a.h - need > 28 ? 28 : a.h - need;
            plot = tui_rect_make(a.x + 23, a.y, a.w - 23, a.h >= 40 ? tall : mh);
            if (a.h >= 40) cal.h = mh;
            main = tui_rect_make(a.x, a.y + plot.h, a.w, a.h - plot.h);
            if (plot.h > cal.h) hours_draw(sf, tui_rect_make(a.x, a.y + cal.h, 23, plot.h - cal.h));
        }
        month_draw(sf, cal);
        places_draw(sf, plot);
    } else s_cal.w = s_plot.w = 0;
    s_klist.w = 0;
    if (s_detail && ls_field_entry(s_selected, &s_entry)) entry_draw(sf, main);
    else days_draw(sf, main);
}

/* A day of the month: its newest entry. */
static void month_tap(int col, int row)
{
    const int32_t day = s_cal_first + (row - s_cal.y - 1) * 7 + (col - s_cal.x) / 3 - s_cal_lead;
    for (int i = 0; i < s_rows; i++) if (s_row[i].day == day) { s_selected = i; s_detail = false; s_kfollow = true; break; }
}

/* A tap on the page: a day, a place, or an entry; the chosen entry opens. */
static bool journal_touch(int col, int row)
{
    const int b = ls_btn_hit(col, row);
    if (b >= 0) { static const uint8_t DO[] = { 0, 4, 5, 2 }; action(DO[b & 3]); return true; }
    if (s_cal.w && tui_rect_contains(s_cal, col, row) && row > s_cal.y) {
        month_tap(col, row);
        return true;
    }
    if (s_plot.w && tui_rect_contains(s_plot, col, row)) {
        int best = -1, bd = 40;
        for (int i = 0; i < s_rows; i++) {
            if (s_dot[i].x < 0) continue;
            const int dx = s_dot[i].x - col, dy = (s_dot[i].y - row) * 2, d = dx * dx + dy * dy;
            if (d < bd) { bd = d; best = i; }
        }
        if (best >= 0) { s_selected = best; s_kfollow = true; s_scroll = 0; }
        return true;
    }
    if (s_detail) { if (!ls_drag_scroll_tap_is_lift(&s_text_drag)) s_detail = false; return true; }
    if (!s_klist.w || !tui_rect_contains(s_klist, col, row) || ls_drag_scroll_tap_is_lift(&s_kdrag)) return true;
    const int line = row - s_klist.y + s_top;
    for (int i = 0; i < s_rows; i++) {
        const int at = line_of(i);
        if (line < at || line >= at + s_lines) continue;
        if (i == s_selected) { s_detail = true; s_scroll = 0; }
        s_selected = i;
        break;
    }
    return true;
}

static void text_rows(tui_surface *sf, tui_rect a, const char *text)
{
    const int width = a.w;
    if (width < 1) return;
    int row = 0;
    for (const char *p = text; *p;) {              /* a row ends at a newline, else at the last space that fits */
        int n = 0, cut = 0;
        while (p[n] && p[n] != '\n' && n < width) { if (p[n] == ' ') cut = n; n++; }
        if (n == width && p[n] && p[n] != '\n' && p[n] != ' ' && cut) n = cut;
        for (int i = 0; i < n && row >= s_scroll && row < s_scroll + a.h; i++) tui_put_char(sf, a, a.x + i, a.y + row - s_scroll, p[i], TUI_DEFAULT_ATTR);
        p += n;
        if (*p == '\n' || *p == ' ') p++;
        row++;
    }
    s_scroll_max = row > a.h ? row - a.h : 0;
    if (s_scroll > s_scroll_max) s_scroll = s_scroll_max;
    ls_drag_scroll(&s_text_drag, a, 1, &s_scroll, row, a.h);
}
#if LS_TUI_HAS_COMPACT
/* In a desk window JOURNAL is laid out as a desktop program
   (scr_journal_desk.c), except while the live attachments are up or the
   handheld layout was asked for. */
static bool desk_layout(void) { return ls_tui_compact() && !ls_journal_desk_classic() && !s_sensors; }
int  ls_scr_journal_selected(void) { return s_selected; }
void ls_scr_journal_select(int index) { s_selected = index; }
void ls_scr_journal_action(int i) { action(i); }
const char *ls_scr_journal_feedback(void) { return s_feedback; }
const char *ls_scr_journal_radio(void)
{
    const ls_btn_t b = ls_rsel_button(LS_RSEL_JOURNAL);
    return b.value ? b.value : "";
}
#endif

/* ------------------------------------------------------ a square face -- */

/* What was kept, then what the board hears and feels right now, which is what
   the next one will carry. */
static tui_rect s_key[2];
static char s_key_do[2];
static void sq_foot(tui_surface *sf, tui_rect a, int i, int count, char what, const char *label, const char *value, uint8_t hue, bool on)
{
    s_key_do[i] = what;
    s_key[i] = sq_footer_key(sf, a, i, count, label, value, hue, on);
}
static int sq_fact(tui_surface *sf, tui_rect r, int y, const char *name, const char *value, uint8_t hue)
{
    tui_put_str(sf, r, r.x + 1, y, name, LS_ATTR_DIM);
    tui_put_str(sf, r, r.x + 10, y, value, hue ? SQ_BRIGHT(hue) : LS_ATTR_DIM);
    return y + 1;
}
/* What a sample holds, a row each. A part this board does not have, or that
   did not answer, has no row: a zero would read as a measurement. The rows
   left over in RIGHT NOW go to what every board has. */
#define FACTS 6
typedef struct { const char *name; char value[44]; uint8_t hue; int8_t bar; } fact_t;
static int facts_of(const ls_field_sample_t *p, fact_t *f)
{
    const bool now = p == &s.sample;
    int n = 0;
    #define FACT(what, ink, ...) do { if (n < FACTS) { f[n] = (fact_t){ .name = what, .hue = ink, .bar = -1 }; snprintf(f[n].value, sizeof(f[n].value), __VA_ARGS__); n++; } } while (0)
    const char *src = ls_field_source_name(p->source);
    if (p->radio_valid && p->frequency) FACT("radio", TUI_MAGENTA, "%.12s  %.3f MHz", src, p->frequency / 1e6);
    else if (p->radio_valid) FACT("radio", TUI_MAGENTA, "%.12s", src);
    else if (now && fitted(p->source)) FACT("radio", 0, "%.12s  nothing heard", src);
    if (p->signal_valid) FACT("signal", TUI_MAGENTA, "%.0f dBm", p->rssi);
    if (p->gps_valid) FACT("place", TUI_GREEN, "%.5f, %.5f", p->lat, p->lon);
    else if (now && ls_rsel_heard(LS_RSEL_GPS)) FACT("place", 0, "no GPS fix");
    if (p->imu_valid) {
        if (p->imu.mag_valid && isfinite(p->heading)) FACT("heading", TUI_YELLOW, "%.0f %s magnetic", p->heading, ls_geo_compass(p->heading));
        FACT("motion", TUI_CYAN, "%.2f g", sqrtf(p->imu.ax * p->imu.ax + p->imu.ay * p->imu.ay + p->imu.az * p->imu.az));
        if (p->imu.mag_valid) FACT("field", TUI_CYAN, "%.0f uT", sqrtf(p->imu.mx * p->imu.mx + p->imu.my * p->imu.my + p->imu.mz * p->imu.mz));
    }
    if (!now) return n;
    char t[44];
    uint8_t hue;
    int pct;
    if (n < FACTS && battery(t, sizeof(t), &hue, &pct)) {
        FACT("battery", hue, "%s", t);
        f[n - 1].bar = (int8_t)pct;
    }
    const char *net = network();
    if (net) FACT("wi-fi", TUI_BLUE, "%.32s", net);
    #undef FACT
    return n;
}
static void sq_attached(tui_surface *sf, tui_rect r, const fact_t *f, int n)
{
    for (int i = 0; i < n && i < r.h; i++) {
        (void)sq_fact(sf, r, r.y + i, f[i].name, f[i].value, f[i].hue);
        const int w = (int)strlen(f[i].value);
        if (f[i].bar >= 0) ls_meter_ascii(sf, r, r.x + 11 + w, r.y + i, r.w - 13 - w, f[i].bar / 100.0f, f[i].hue | TUI_BRIGHT);
    }
}
static void sq_when(const ls_field_sample_t *p, char *out, size_t cap)
{
    const time_t at = strlen(p->utc) >= 19 ? sq_utc(p->utc) : 0;
    if (at) sq_date(out, cap, at, true);
    else ls_time_render_stamp_at(out, cap, 0, p->time_us);
}
static void sq_text(tui_surface *sf, tui_rect r, const char *text)
{
    const int len = (int)strlen(text), w = r.w - 2;
    int lines = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) ls_drag_scroll(&s_text_drag, r, 1, &s_scroll, lines, r.h);
        s_scroll_max = lines > r.h ? lines - r.h : 0;
        if (pass && s_scroll > s_scroll_max) s_scroll = s_scroll_max;
        for (int at = 0, y = 0; at < len; y++) {
            int stop, next = ls_textbuf_line(text, len, at, w, &stop);
            for (int i = at; pass && y >= s_scroll && i < stop; i++) tui_put_char(sf, r, r.x + i - at, r.y + y - s_scroll, text[i], SQ_BRIGHT(TUI_WHITE));
            if (!pass) lines++;
            if (next <= at) break;
            at = next;
        }
    }
    sq_place(sf, r, s_scroll, lines, r.h, TUI_CYAN);
}
/* What the entry was kept with, beside the same now. A row for each thing the
   entry holds; a part that has gone quiet since says so. */
typedef struct { const char *name; uint8_t hue; char then[20], now[20]; } since_t;
#define SINCE 7
static int since_of(const ls_field_sample_t *p, since_t *c)
{
    const ls_field_sample_t *q = &s.sample;
    int n = 0;
    #define ROW(what, ink) (c[n] = (since_t){ .name = what, .hue = ink }, n++)
    #define THEN(...) snprintf(c[n - 1].then, sizeof(c[0].then), __VA_ARGS__)
    #define NOW(...)  snprintf(c[n - 1].now, sizeof(c[0].now), __VA_ARGS__)
    int32_t d0, d1;
    int16_t m0, m1;
    local_of(p->utc, &d0, &m0);
    local_of(q->utc, &d1, &m1);
    if (d0) {
        char t[LS_TIME_STAMP_MAX];
        sq_when(p, t, sizeof(t));
        ROW("kept", TUI_WHITE); THEN("%.19s", t);
        const long mins = d1 ? (long)(d1 - d0) * 1440 + m1 - m0 : -1;
        if (mins >= 2880) NOW("%ld days ago", mins / 1440);
        else if (mins >= 120) NOW("%ld hours ago", mins / 60);
        else if (mins >= 1) NOW("%ld min ago", mins);
        else if (!mins) NOW("just now");
        else NOW("no clock yet");
    }
    if (p->radio_valid) {
        const bool same = q->radio_valid && q->source == p->source;
        ROW("radio", TUI_MAGENTA);
        if (p->frequency) THEN("%.6s %.3f", ls_field_source_name(p->source), p->frequency / 1e6);
        else THEN("%.12s", ls_field_source_name(p->source));
        if (same && q->frequency) NOW("%.3f MHz", q->frequency / 1e6);
        else NOW("%s", same ? "on" : !fitted(p->source) ? "not fitted" : q->source != p->source ? "not looking" : "nothing heard");
    }
    if (p->signal_valid) {
        ROW("signal", TUI_MAGENTA); THEN("%.0f dBm", p->rssi);
        if (q->signal_valid && q->source == p->source) NOW("%.0f dBm", q->rssi);
    }
    if (p->gps_valid) {
        ROW("place", TUI_GREEN); THEN("%.4f %.4f", p->lat, p->lon);
        char t[32];
        from_here(t, sizeof(t), p->lat, p->lon, true);
        if (t[0]) NOW("%.19s", t);
        else NOW("%s", ls_rsel_heard(LS_RSEL_GPS) ? "no GPS fix" : "no GPS");
    }
    const bool mag = p->imu_valid && p->imu.mag_valid, mag_now = q->imu_valid && q->imu.mag_valid;
    if (mag && isfinite(p->heading)) {
        ROW("heading", TUI_YELLOW); THEN("%.0f %s", p->heading, ls_geo_compass(p->heading));
        if (mag_now && isfinite(q->heading)) NOW("%.0f %s", q->heading, ls_geo_compass(q->heading));
    }
    if (p->imu_valid) {
        ROW("motion", TUI_CYAN); THEN("%.2f g", sqrtf(p->imu.ax * p->imu.ax + p->imu.ay * p->imu.ay + p->imu.az * p->imu.az));
        if (q->imu_valid) NOW("%.2f g", sqrtf(q->imu.ax * q->imu.ax + q->imu.ay * q->imu.ay + q->imu.az * q->imu.az));
    }
    if (mag) {
        ROW("field", TUI_CYAN); THEN("%.0f uT", sqrtf(p->imu.mx * p->imu.mx + p->imu.my * p->imu.my + p->imu.mz * p->imu.mz));
        if (mag_now) NOW("%.0f uT", sqrtf(q->imu.mx * q->imu.mx + q->imu.my * q->imu.my + q->imu.mz * q->imu.mz));
    }
    #undef ROW
    #undef THEN
    #undef NOW
    return n;
}
static void sq_since(tui_surface *sf, tui_rect r, const since_t *c, int n)
{
    sq_rule(sf, r, r.y, "WHEN KEPT", NULL, TUI_YELLOW);
    tui_put_str(sf, r, r.x + 28, r.y, " NOW ", SQ_BRIGHT(TUI_MAGENTA));
    for (int i = 0; i < n; i++) {
        const int y = r.y + 1 + i;
        tui_put_str(sf, r, r.x + 1, y, c[i].name, LS_ATTR_DIM);
        tui_put_str(sf, r, r.x + 10, y, c[i].then, SQ_INK(c[i].hue));
        tui_put_str(sf, r, r.x + 29, y, c[i].now[0] ? c[i].now : "--", c[i].now[0] ? SQ_BRIGHT(c[i].hue) : LS_ATTR_DIM);
    }
}

static void draw_square(tui_surface *sf, tui_rect a)
{
    char t[96], when[LS_TIME_STAMP_MAX];
    const tui_rect in = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h);
    int end = a.y + a.h - 4;
    memset(s_key, 0, sizeof(s_key));
    s_cal.w = 0;
    if (s_selected >= s.journal_count) s_selected = s.journal_count ? s.journal_count - 1 : 0;
    const bool have = ls_field_entry(s_selected, &s_entry);
    const ls_btn_t deck[] = {ls_rsel_button(LS_RSEL_JOURNAL), {"EDIT", NULL, 'e', false, !have}, {"MAP", "ENTRY", 'g', false, !have || !s_entry.sample.gps_valid}};
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, 0), deck, 3, -1);
    if (s_detail && have) {
        const bool place = s_entry.sample.gps_valid;
        ls_map_preview_leave();
        snprintf(t, sizeof(t), "%d letters", (int)strlen(s_entry.text));
        sq_foot(sf, a, 0, place ? 2 : 1, 'e', "EDIT", t, TUI_CYAN, false);
        if (place) sq_foot(sf, a, 1, 2, 'g', "MAP", "where it was", TUI_GREEN, false);
        tui_put_str(sf, in, in.x + 1, a.y, s_entry.title, SQ_BRIGHT(TUI_CYAN));
        sq_when(&s_entry.sample, when, sizeof(when));
        tui_put_str(sf, in, in.x + 1, a.y + 1, when, LS_ATTR_DIM);
        fact_t fact[FACTS];
        const int kept = facts_of(&s_entry.sample, fact), facts = end - (kept ? kept : 1);
        sq_text(sf, tui_rect_make(in.x + 1, a.y + 3, in.w - 2, facts - a.y - 5), s_entry.text);
        sq_rule(sf, in, facts - 1, "KEPT WITH IT", s_entry.saved ? "on the card" : "not saved yet", TUI_MAGENTA);
        sq_attached(sf, tui_rect_make(in.x, facts, in.w, kept), fact, kept);
        return;
    }
    s_detail = false;
    sq_foot(sf, a, 0, 2, 'n', "KEEP THIS", "title and a note", TUI_GREEN, false);
    if (s.record_errors) snprintf(t, sizeof(t), "write failed");
    else if (s.recording) snprintf(t, sizeof(t), "%lu rows", (unsigned long)s.record_rows);
    else snprintf(t, sizeof(t), "off");
    sq_foot(sf, a, 1, 2, 'c', s.recording ? "STOP" : "RECORD", t, s.record_errors ? TUI_RED : s.recording ? TUI_YELLOW : TUI_CYAN, s.recording);
    if (have && s.journal_count > 1) {      /* one alone has nothing to slide to, and the page needs the rows */
        tui_rect l = tui_rect_make(a.x, a.y, a.w, end - a.y);
        ls_open_key(sf, &l, "OPEN", TUI_CYAN);
        end = l.y + l.h;
    }
    fact_t fact[FACTS];
    int known = facts_of(&s.sample, fact);
    /* A short list leaves room for the entry chosen: what it was kept with
       beside the same now, and RIGHT NOW keeps what the entry has none of. */
    since_t since[SINCE];
    int ns = have ? since_of(&s_entry.sample, since) : 0;
    if (ns) {
        uint32_t stays = 0;
        int k = 0;
        for (int i = 0; i < known; i++) {
            bool in_it = false;
            for (int j = 0; j < ns; j++) in_it |= !strcmp(fact[i].name, since[j].name);
            if (!in_it) { stays |= 1u << i; k++; }
        }
        if (2 * (int)s.journal_count + (k ? k + 1 : 0) + ns + 1 > end - a.y) ns = 0;
        else {
            known = k;
            for (int i = k = 0; k < known; i++) if (stays & (1u << i)) fact[k++] = fact[i];
        }
    }
    const int now_at = known ? end - known - 1 : end, live = ns ? now_at - ns - 1 : now_at;
    if (ns) sq_since(sf, tui_rect_make(in.x, live, in.w, ns + 1), since, ns);
    if (known) sq_rule(sf, in, now_at, "RIGHT NOW", NULL, TUI_MAGENTA);
    sq_attached(sf, tui_rect_make(in.x, now_at + 1, in.w, known), fact, known);
    int rows = (live - a.y) / 2;
    if (rows > s.journal_count) rows = s.journal_count ? s.journal_count : 1;
    /* where they were kept, in what a short list leaves */
    const tui_rect map = tui_rect_make(in.x, a.y + rows * 2 + 1, in.w, live - a.y - rows * 2 - 1);
    double la = s.sample.lat, lo = s.sample.lon;
    bool place = s.sample.gps_valid;
    if (!place && have && s_entry.sample.gps_valid) { place = true; la = s_entry.sample.lat; lo = s_entry.sample.lon; }
    rows_refresh();
    const bool under = place && map.h >= 5 && notes_map_under(sf, map, la, lo);
    if (under) {
        int x, y;
        for (int i = 0; ls_field_entry(i, &s_entry); i++)
            if (s_entry.sample.gps_valid && ls_map_preview_point(s_entry.sample.lat, s_entry.sample.lon, map, &x, &y))
                tui_put_char(sf, map, x, y, 'o', SQ_BRIGHT(TUI_YELLOW));
        if (s.sample.gps_valid && ls_map_preview_point(la, lo, map, &x, &y)) tui_put_char(sf, map, x, y, '@', SQ_BRIGHT(TUI_CYAN));
    } else {
        /* no map of it: the month, and beside it the places or, with none, the
           hours things are kept at */
        const int need = month_rows(), h = map.h > 11 ? 11 : map.h;
        const bool month = need && need <= h;
        const tui_rect side = month ? tui_rect_make(map.x + 23, map.y, map.w - 23, h) : tui_rect_make(map.x, map.y, map.w, h);
        if (!place || map.h < 5) ls_map_preview_leave();
        if (month) month_draw(sf, tui_rect_make(map.x, map.y, 23, h));
        if (place && h >= 5) places_draw(sf, side);
        else if (s_rows && h >= 6) hours_draw(sf, side);
    }
    s_list = tui_rect_make(in.x, a.y, in.w, rows * 2);
    if (ls_slide_list(&s_drag, s_list, 2, &s_first, s.journal_count, rows, &s_selected)) s_free = true;
    if (!s_free && s_selected < s_first) s_first = s_selected;
    if (!s_free && s_selected >= s_first + rows) s_first = s_selected - rows + 1;
    if (s_first > s.journal_count - rows) s_first = s.journal_count - rows;
    if (s_first < 0) s_first = 0;
    if (!s.journal_count) tui_put_str(sf, in, in.x + (in.w - 16) / 2, a.y, "nothing kept yet", SQ_INK(TUI_WHITE));
    for (int i = 0; i < rows && ls_field_entry(s_first + i, &s_entry); i++) {
        const int y = s_list.y + i * 2;
        const bool on = s_first + i == s_selected;
        snprintf(t, sizeof(t), "%.*s", ls_fit_words(s_entry.title, in.w - 4), s_entry.title);
        tui_put_str(sf, in, in.x + 2, y, t, SQ_BRIGHT(on ? TUI_CYAN : TUI_WHITE));
        sq_when(&s_entry.sample, when, sizeof(when));
        tui_put_str(sf, in, in.x + 2, y + 1, when, LS_ATTR_DIM);
        int x = in.x + 20;
        if (s_entry.sample.radio_valid) { const char *n = ls_field_source_name(s_entry.sample.source); tui_put_str(sf, in, x, y + 1, n, SQ_INK(TUI_MAGENTA)); x += (int)strlen(n) + 1; }
        if (s_entry.sample.gps_valid) { tui_put_str(sf, in, x, y + 1, "GPS", SQ_INK(TUI_GREEN)); x += 4; }
        if (s_entry.sample.imu_valid) { tui_put_str(sf, in, x, y + 1, "MOTION", SQ_INK(TUI_CYAN)); x += 7; }
        if (!s_entry.saved) tui_put_str(sf, in, x, y + 1, "not saved", SQ_INK(TUI_YELLOW));
        if (on) for (int j = 0; j < 2; j++) tui_put_char(sf, in, in.x, y + j, '|', SQ_BRIGHT(TUI_CYAN));
    }
    sq_place(sf, s_list, s_first, s.journal_count, rows, TUI_CYAN);
}
static bool sq_touch(int col, int row)
{
    static const char DO[] = "nrcveg", DECK[] = "reg";
    const int b = ls_btn_hit(col, row);
    char what = b >= 0 && b < 3 ? DECK[b] : 0;
    for (int i = 0; i < 2 && !what; i++) if (tui_rect_contains(s_key[i], col, row)) what = s_key_do[i];
    if (what) { action((int)(strchr(DO, what) - DO)); return true; }
    if (ls_open_key_hit(col, row)) { s_free = false; s_detail = true; s_scroll = 0; return true; }
    if (!s_detail && s_cal.w && tui_rect_contains(s_cal, col, row) && row > s_cal.y) { month_tap(col, row); s_free = false; return true; }
    if (s_detail || !tui_rect_contains(s_list, col, row) || ls_slide_pick_tap_is_lift(&s_drag)) return true;
    const int i = s_first + (row - s_list.y) / 2;
    if (i < s.journal_count) { s_selected = i; s_free = false; s_detail = true; s_scroll = 0; }
    return true;
}
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!dx) return false;
    if (!s_detail) {            /* the list, then the month it belongs to */
        if ((dx < 0) == s_sq_month) return false;
        s_sq_month = !s_sq_month;
        if (s_sq_month) ls_map_preview_leave();
        return true;
    }
    const int to = s_selected + (dx < 0 ? 1 : -1);
    if (to >= 0 && to < s.journal_count) { s_selected = to; s_scroll = 0; }
    return true;
}

static void draw(tui_surface *sf, tui_rect a)
{
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) {
        ls_field_snapshot(&s);
        s_detail = false;
        button_focus = -1;
        ls_journal_desk_draw(sf, a, &s);
        return;
    }
#endif
    if (a.h < 14 || a.w < 24) {
        ls_panel_box(sf, a, NULL, TUI_CYAN);
        tui_put_str(sf, a, a.x + 1, a.y + 1, "Enlarge the pane", LS_ATTR_DIM);
        return;
    }
    ls_field_snapshot(&s);
    if (ls_tui_is_square()) { if (s_sq_month && !s_detail) journal_draw(sf, a); else draw_square(sf, a); return; }
    if (journal_page() && !s_sensors) { journal_draw(sf, a); return; }
    s_touch_nav=a.w<90 && a.h>35;
    if(s_touch_nav){
        ls_btn_t nav[]={{"UP",s_detail?"SCROLL":"ENTRY",0,false,s_sensors || (s_detail?s_scroll==0:s_selected==0)},{"DOWN",s_detail?"SCROLL":"ENTRY",0,false,s_sensors || (s_detail?s_scroll>=s_scroll_max:s_selected+1>=s.journal_count)},{"BACK","LIST",0,false,!s_detail && !s_sensors}};
        ls_btn_bar_raised_slot(sf,tui_rect_make(a.x,a.y+a.h-5,a.w,5),nav,3,-1,LS_BTN_SLOT_WATERFALL);
        a.h-=5;
    }
    if (s_selected >= s.journal_count) s_selected = s.journal_count ? s.journal_count - 1 : 0;
    ls_btn_t buttons[] = {{"NEW", "NOTE", 'n', false, false}, ls_rsel_button(LS_RSEL_JOURNAL),
        {"RECORD", s.recording ? "ON" : "OFF", 'c', s.recording, false}, {"SENSORS", s_detail ? "ENTRY" : "LIVE", 'v', s_sensors, false},
        {"EDIT", NULL, 'e', false, !s.journal_count}, {"MAP", "ENTRY", 'g', false, !s.journal_count}};
    const int bar_h = s_in_notes ? 0 : ls_btn_raised_height(a, 6);
    if (!s_in_notes)
        ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, bar_h), buttons, 6, button_focus);
    tui_rect panel = tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h - 3);
    ls_panel_box(sf, panel, s_sensors ? (s_detail ? "ENTRY ATTACHMENTS" : "LIVE ATTACHMENTS") : s_in_notes ? "KEPT" : "JOURNAL", s.recording ? TUI_GREEN : TUI_CYAN);
    ls_motion_busy(sf,panel,s.recording);
    if (!s_sensors && !s_detail) {
        /* A rail of chips over the list: what is recording, what is
           attached, and how many entries there are - the state at a glance
           rather than three dim lines at the foot. */
        char chip[24];
        const tui_rect inner = tui_rect_make(panel.x + 1, panel.y, panel.w - 2, panel.h);   /* inside the frame */
        int cx = panel.x + 2;
        const int cy = panel.y + 1;
        cx = ls_radio_chip(sf, inner, cx, cy, s.record_errors ? "WRITE FAILED" : s.recording ? "RECORDING" : "IDLE",
                           s.recording || s.record_errors, s.record_errors ? TUI_RED : TUI_GREEN) + 1;
        snprintf(chip, sizeof(chip), "%d %s", s.journal_count, s.journal_count == 1 ? "ENTRY" : "ENTRIES");
        cx = ls_radio_chip(sf, inner, cx, cy, chip, s.journal_count > 0, TUI_CYAN) + 1;
        if (s.sample.gps_valid || ls_rsel_heard(LS_RSEL_GPS)) cx = ls_radio_chip(sf, inner, cx, cy, "GPS", s.sample.gps_valid, TUI_YELLOW) + 1;
        if (s.sample.imu_valid) cx = ls_radio_chip(sf, inner, cx, cy, "IMU", true, TUI_YELLOW) + 1;
        const char *src = ls_field_source_name(s.sample.source);
        if (src && src[0] && (s.sample.radio_valid || fitted(s.sample.source))) cx = ls_radio_chip(sf, inner, cx, cy, src, true, TUI_MAGENTA) + 1;
        (void)cx;
    }
    if (s_sensors) {
        const tui_rect in = tui_rect_make(panel.x + 2, panel.y + 2, panel.w - 4, panel.h - 3);
        if(!s_detail) attached_draw(sf,in,&s.sample);
        else if(ls_field_entry(s_selected,&s_entry)) attached_draw(sf,in,&s_entry.sample);
    }
    else if (s_detail && ls_field_entry(s_selected, &s_entry)) {
        tui_put_str(sf, panel, panel.x + 2, panel.y + 1, s_entry.title, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        char stamp[LS_TIME_STAMP_MAX];
        if(s_entry.sample.utc[0]) snprintf(stamp,sizeof(stamp),"%s",s_entry.sample.utc);
        else ls_time_render_stamp_at(stamp,sizeof(stamp),0,s_entry.sample.time_us);
        tui_put_str(sf,panel,panel.x+2,panel.y+2,stamp,LS_ATTR_DIM);
        text_rows(sf, tui_rect_make(panel.x + 2, panel.y + 3, panel.w - 4, panel.h - 5), s_entry.text);
    } else {
        s_list = tui_rect_make(panel.x + 2, panel.y + 2, panel.w - 4, panel.h - 3);
        if (panel.h > 38) s_list.h = panel.h - 23;
        int rows = s_list.h / 3; if (rows < 1) rows = 1;
        /* A last page that is not full stays where it is under a drag. */
        const int page_first = s_selected / rows * rows;
        const int span = s.journal_count > page_first + rows ? s.journal_count : page_first + rows;
        if (ls_drag_scroll(&s_drag.drag, s_list, 3, &s_first, span, rows)) s_free = true;
        if (!s_free && (s_selected < s_first || s_selected >= s_first + rows)) s_first = page_first;
        if (s_first > span - rows) s_first = span - rows;
        if (s_first < 0) s_first = 0;
        const int first = s_first;
        if (!s.journal_count) {
            tui_put_str(sf, panel, panel.x + 2, panel.y + 3, LS_TEXT(t_scr_journal_a_notebook_for_the, "A notebook for the field."), LS_ATTR_DIM);
            tui_put_str(sf, panel, panel.x + 2, panel.y + 5, LS_TEXT(t_scr_journal_write_a_note_mark, "Write a note, mark a place,"), LS_ATTR_DIM);
            tui_put_str(sf, panel, panel.x + 2, panel.y + 6, LS_TEXT(t_scr_journal_or_record_a_walk, "or record a walk with sensors."), LS_ATTR_DIM);
            tui_put_str(sf, panel, panel.x + 2, panel.y + 8, LS_TEXT(t_scr_journal_radio_attachments_are_optional, "Radio attachments are optional."), LS_ATTR_DIM);
        }
        for (int i = 0; i < rows && ls_field_entry(first + i, &s_entry); i++) {
            int y = s_list.y + i * 3;
            bool selected = first + i == s_selected;
            if (selected) ls_fill_dither(sf, tui_rect_make(s_list.x, y, s_list.w, 2), LS_DITHER_LIGHT, TUI_CYAN);
            uint8_t fresh=first+i==0?ls_fresh(&newest,s_entry.id*2u+s_entry.saved,650):0;
            tui_put_str(sf, panel, s_list.x + 1, y, s_entry.title, ls_fresh_attr(fresh,TUI_GREEN|TUI_BRIGHT,TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
            char sub[90]; snprintf(sub, sizeof(sub), "%s  %s%s%s", s_entry.saved ? "SD" : "RAM", s_entry.sample.radio_valid ? ls_field_source_name(s_entry.sample.source) : "note",
                s_entry.sample.gps_valid ? " + GPS" : "", s_entry.sample.imu_valid ? " + IMU" : "");
            tui_put_str(sf, panel, s_list.x + 1, y + 1, sub, LS_ATTR_DIM);
            if(s_entry.sample.utc[0]) snprintf(sub,sizeof(sub),"%s",s_entry.sample.utc);
            else ls_time_render_stamp_at(sub,sizeof(sub),0,s_entry.sample.time_us);
            tui_put_str(sf,panel,s_list.x+1,y+2,sub,LS_ATTR_DIM);
        }
        if (panel.h > 38) {
            tui_rect live = tui_rect_make(panel.x + 1, panel.y + panel.h - 20, panel.w - 2, 19);
            ls_panel_box(sf, live, "LIVE ATTACHMENTS", TUI_CYAN);
            attached_draw(sf, tui_rect_make(live.x + 2, live.y + 2, live.w - 4, live.h - 3), &s.sample);
        }
    }
    char stamp[LS_TIME_STAMP_MAX];
    if(!s.record_rows) snprintf(stamp,sizeof(stamp),"--");
    else if(s.record_saved_utc[0]) snprintf(stamp,sizeof(stamp),"%s",s.record_saved_utc);
    else ls_time_render_stamp_at(stamp,sizeof(stamp),0,s.record_saved_us);
    char status[100];LS_SNPRINTF(t_scr_journal_csv_s_lu_rows, status,sizeof(status),"CSV %s | %lu rows / %lu errors",
        s.record_errors?"WRITE FAILED":s.recording?(s.record_saved_us?"SAVING":"WAIT WRITE"):"STOPPED",
        (unsigned long)s.record_rows,(unsigned long)s.record_errors);
    ls_safe_line(sf, a, a.y + a.h - 3, status, LS_ATTR_DIM);
    snprintf(status,sizeof(status),"LAST SAVED %s",stamp);
    ls_safe_line(sf,a,a.y+a.h-2,status,LS_ATTR_DIM);
    ls_safe_line(sf, a, a.y + a.h - 1, s_feedback[0] ? s_feedback : ls_tui_keyboard_mode()?"ENTER read  ARROWS browse  BS back":s.storage, LS_ATTR_DIM);
}
static void enter(void) { button_focus=-1; s_rows_us=0; s_sq_month=false; s_kfollow=true;button_slot=0; ls_field_start(); ls_field_watch(true); s_detail = false; s_sensors = s_rec_source; s_scroll = 0;
                          ls_field_snapshot(&s); ls_rsel_track(LS_RSEL_JOURNAL, attached);
#if LS_TUI_HAS_COMPACT
                          ls_journal_desk_enter();
#endif
                          }
void ls_notes_kept_enter(void)
{
    enter();
    s_in_notes = true;
}

static void leave(void)
{
    s_rec_source = s_in_notes = false;
    ls_field_watch(false);
}
static bool key(ls_tk_t k, char ch)
{
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) { if (ls_journal_desk_key(k, ch)) return true; }
    else if (ls_tui_compact()) {
        if (ls_journal_desk_classic_key(k, ch)) return true;
        /* Esc is the way back on the desk, as Backspace is on the handheld. */
        if (k == LS_TK_ESC && (s_detail || s_sensors)) { s_detail = s_sensors = false; return true; }
    }
#endif
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (!s_in_notes && (k == LS_TK_LEFT || k == LS_TK_RIGHT || k == LS_TK_TAB))
        return ls_btn_navigate(k, &button_slot, &button_focus, false);
    if(k==LS_TK_ENTER && button_focus>=0){if(ls_btn_enabled(0,button_focus))action(button_focus);return true;}
    if(k==LS_TK_UP || k==LS_TK_DOWN || k==LS_TK_BACKSPACE)button_focus=-1;
    if((k==LS_TK_UP || k==LS_TK_DOWN) && !s_detail)s_free=false;
    if (k == LS_TK_BACKSPACE) {
        if (!s_detail && !s_sensors && s_in_notes) return false;
        s_detail = s_sensors = false;
        return true;
    }
    s_kfollow = true;
    if (k == LS_TK_UP) { if (s_detail) { if (s_scroll) s_scroll--; } else if (s_selected) s_selected--; return true; }
    if (k == LS_TK_DOWN) { if (s_detail) { if (s_scroll < s_scroll_max) s_scroll++; } else if (s_selected + 1 < s.journal_count) s_selected++; return true; }
    if (k == LS_TK_ENTER) { s_detail = true; s_sensors = false; s_scroll = 0; return true; }
    if (k != LS_TK_CHAR) return false;
    static const char shortcuts[] = "nrcveg";
    const char *p = ch ? strchr(shortcuts, ch) : NULL;
    if (!p) return false;
    action((int)(p - shortcuts));
    return true;
}
static bool touch(int col, int row)
{
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) return ls_journal_desk_touch(col, row);
#endif
    if (ls_tui_is_square()) return s_sq_month && !s_detail ? journal_touch(col, row) : sq_touch(col, row);
    if (journal_page() && !s_sensors) return journal_touch(col, row);
    if(s_touch_nav){int i=ls_btn_hit_slot(col,row,LS_BTN_SLOT_WATERFALL);if(i>=0)return key(i==0?LS_TK_UP:i==1?LS_TK_DOWN:LS_TK_BACKSPACE,0);}
    if (!s_in_notes) {
        const int button = ls_btn_hit(col, row);
        if (button >= 0) { action(button); return true; }
    }
    if (s_detail) { if(s_touch_nav || ls_drag_scroll_tap_is_lift(&s_text_drag))return true; if(s_sensors)s_sensors=false;else s_detail=false; return true; }
    if (s_sensors || col < s_list.x || col >= s_list.x + s_list.w || row < s_list.y || row >= s_list.y + s_list.h) return true;
    if (ls_slide_pick_tap_is_lift(&s_drag)) return true;   /* the end of a drag, not a choice */
    s_free = false;
    int index = s_first + (row - s_list.y) / 3;
    if (index < s.journal_count) { if (index == s_selected) { s_detail = true; s_scroll = 0; } s_selected = index; }
    return true;
}
#ifdef ESP_PLATFORM
static void return_kept(void) { ls_app_open_id("journal"); }
#endif

static void kept_option(int i)
{
    if (i < 6) { action(i); return; }
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact()) { ls_journal_desk_export(); return; }
#endif
    const char *path = "/sdcard/journal/notes.md";
#ifdef ESP_PLATFORM
    extern bool ls_scr_files_show_path(const char *, void (*)(void));
    if (ls_scr_files_show_path(path, return_kept)) return;
#endif
    snprintf(s_feedback, sizeof(s_feedback), "Markdown export: %s", path);
}

void ls_notes_kept_options(void)
{
    ls_picker_open("KEPT ACTIONS", kept_option);
    ls_picker_add("NEW OBSERVATION", "Title and note");
    ls_picker_add("RADIO", "Attach live readings");
    ls_picker_add("RECORD", s.recording ? "ON" : "OFF");
    ls_picker_add("SENSORS", s_sensors ? "ON" : "OFF");
    ls_picker_add("EDIT", "Selected observation");
    ls_picker_add("MAP", "Selected position");
    ls_picker_add("EXPORT", "Kept observations");
    for (int i = 0; i < 7; i++)
        ls_picker_kind(i, i == 1 ? LS_PICK_OPEN : i == 2 || i == 3 ? LS_PICK_SWITCH : LS_PICK_DO,
                       i == 2 ? s.recording : i == 3 && s_sensors);
}

const ls_tui_screen_t ls_scr_journal = {.name="JOURNAL", .hint="N new  R radio  C record  V sensors", .enter=enter, .leave=leave, .draw=draw, .key=key, .touch=touch, .swipe=swipe};
