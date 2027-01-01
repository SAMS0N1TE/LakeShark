/* ADS-B screen: the aircraft table.

   Selection already lives in the model - `adsb_select_next/_prev/
   _index` are in adsb_state.h, not in the LVGL app - so this screen holds no
   selection state of its own. That is worth preserving: the moment a view
   owns the selection, two views disagree about it. */
#include "../../ls_rf_panel.h"
#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "../../ls_i18n.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
static struct tm *gmtime_r(const time_t *t, struct tm *m) { return gmtime_s(m, t) ? NULL : m; }
#define localtime_r(t, m) (localtime_s((m), (t)) ? NULL : (m))
#endif

#include "esp_attr.h"
#include "esp_timer.h"

#include "../../ls_follow.h"
#include "../../ls_geo.h"
#include "../../ls_map.h"
#include "../../ls_map_motion.h"
#include "../../ls_quick.h"
#include "../../ls_key_face.h"
#include "../../ls_tui_ui.h"
#include "../../ls_tui.h"
#include "../../ls_square_tune.h"
#include "../../ls_fieldkit.h"
#include "../../ls_braille.h"
#include "../../ls_map_ink.h"
#include "../../ls_deskui.h"
#include "../../ls_radio_select.h"
#include "../../ls_options.h"
#include "../../ls_picker.h"
#include "../../ls_rffe_ui.h"
#include "../../ls_voice_opts.h"
#include "lakeshark_backend.h"
#include "ls_lora.h"
#include "apps/adsb/adsb_app.h"
#include "apps/adsb/adsb_state.h"
#include "apps/adsb/air_tape.h"
#include "apps/adsb/adsb_filter.h"
#include "apps/adsb/ls_air_id.h"
#include "radio/radio_endpoint.h"
#include "apps/adsb/uat_weather.h"
#include "core/perf.h"
#include "core/settings.h"
#include "ls_gps.h"
#include "ls_tz.h"
#include "ls_textpack.h"
#include "../../ls_drag_scroll.h"
#include "scr_adsb_desk.h"
#include "../../ls_input_ev.h"
#include "../../ls_tui_touch.h"

static bool s_radar_only;
static bool s_mini_pending;
static tui_rect s_tools;
static EXT_RAM_BSS_ATTR ls_rf_panel_t s_gain_tray;
static struct {
    tui_rect box;
    int split;
    char key;
} s_direct[8];
static int s_direct_count;
static int  s_top;      /* first visible row of the list                  */
/* A finger dragged on the rows moves the window by itself; the selection
   stays put until a key, a tap or a new sort moves it, and then the window
   follows the selection again. */
static ls_slide_pick_t s_drag;
static bool s_free;
static bool s_weather;
static int s_weather_slot;
static int s_weather_line;
static EXT_RAM_BSS_ATTR uat_weather_text_t s_weather_text;
static bool s_detail;   /* the list, or the selected aircraft's own page   */
static bool s_side;     /* the sky from the side, over the whole pane       */
static tui_rect s_side_rect;
enum { SORT_TABLE, SORT_NEAREST, SORT_LOWEST, SORT_N };
static int s_sort;

/* Where draw() last put the list, the radar and the contacts on the
   radar, so a tap is tested against what is on the glass - the contract every
   screen with a touch handler keeps; scr_map.c records its pan pad the same
   way. None of it is state about the aircraft: the selection still lives in
   the model (). The plot table is in PSRAM, like the map's node table,
   because only the TUI task's draw and touch paths ever reach it. */
static tui_rect s_list_rect  = { 0, -1, 0, 0 };
static tui_rect s_radar_rect = { 0, -1, 0, 0 };
typedef struct { int16_t x, y; uint32_t icao; } radar_plot_t;
EXT_RAM_BSS_ATTR static radar_plot_t s_plot[ADSB_MAX_TRACKED];
static int s_nplot;
static tui_rect s_nav[3];
/* The receiver waiting on a radio another app has: who, and a key to
   RADIOS, where that app's STOP is (scr_radios.c). */
bool ls_radios_holder(const char *endpoint_id, char *app, size_t n) __attribute__((weak));
void ls_radios_open(void) __attribute__((weak));
static tui_rect s_radios_key;
static tui_rect s_all_key;       /* SHOW ALL, when the filter left nobody */
static EXT_RAM_BSS_ATTR uint32_t s_row_icao[ADSB_MAX_TRACKED];
static int s_rows;

/* The width the wide row needs: 48 characters, two columns of margin and
   two of border. Below it the narrow set is the only one that fits. */
#define WIDE_COLS 52

/* The rows draw_list spends on something other than a contact: the
   box's top border, the column header and its bottom border, and the
   traffic row under it, and three to spare for the side view. Sixteen aircraft
   show upright without scrolling; the map keeps the rest of the glass. */
#define LIST_SHOWN 16
/* The details: up to 13 figures, the heights below them, the box. */
#define DETAIL_ROWS 24
#define LIST_CHROME_ROWS 7
/* Below this the radar is a frame and a scale legend with no room to plot. */
#define RADAR_MIN_ROWS   14

/* Plot the model's 32 altitude samples using eighth-cell bars. */
#define ALT_SENTINEL ADSB_ALT_UNKNOWN   /* adsb_state_init's "never written" mark */

/* A graph drawn for the handheld's black: on the desk its rows are kept
   black glass, so its inks are its own in every scheme. */
static void art_rows(tui_surface *sf, tui_rect r)
{
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) ls_dui_art_ground(sf, r);
#else
    (void)sf; (void)r;
#endif
}

static void draw_altitude_trend(tui_surface *sf, tui_rect r,
                                const adsb_aircraft_t *a)
{
    if (r.h < 1 || r.w < 8) return;

    int lo = 1000000, hi = -1000000;
    bool any = false;
    for (int i = 0; i < 32; i++) {
        if (a->alt_history[i] == ALT_SENTINEL) continue;
        any = true;
        if (a->alt_history[i] < lo) lo = a->alt_history[i];
        if (a->alt_history[i] > hi) hi = a->alt_history[i];
    }
    if (!any) {
        tui_put_str(sf, r, r.x, r.y, ls_tr("no altitude history yet"),
                    LS_ATTR_DIM);
        return;
    }

    if (hi - lo < 200) { const int mid = (hi + lo) / 2; lo = mid - 100; hi = mid + 100; }

    /* The scale, right of the bars where the 32 reports leave room: without
       it the chart said "climbing" but never from what to what. */
    int n = r.w < 32 ? r.w : 32;
    if (r.w - n < 10 && r.w >= 8 + 10) n = r.w - 10;   /* narrow: make the room */
    if (r.w - n >= 10 && r.h >= 2) {
        char t[16];
        const uint8_t at = TUI_ATTR(TUI_CYAN, TUI_BLACK);
        snprintf(t, sizeof(t), "%d ft", hi);
        tui_put_str(sf, r, r.x + n + 1, r.y, t, at);
        snprintf(t, sizeof(t), "%d ft", lo);
        tui_put_str(sf, r, r.x + n + 1, r.y + r.h - 1, t, at);
    }
    const int span = hi - lo;
    for (int x = 0; x < n; x++) {
        /* Oldest to newest, left to right. `head` is where the NEXT sample
           lands, which makes it the OLDEST one still in the ring - see
           adsb_state_push_altitude. */
        const int idx = (a->alt_history_head + (32 - n) + x) % 32;
        const int32_t v = a->alt_history[idx];
        if (v == ALT_SENTINEL) continue;

        const int eighths = ((int)(v - lo) * (r.h * 8)) / span;
        const int whole = eighths / 8, rem = eighths % 8;
        for (int y = 0; y < whole && y < r.h; y++)
            tui_put_char(sf, r, r.x + x, r.y + r.h - 1 - y, LS_TUI_TRACE(8),
                        TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        if (rem && whole < r.h)
            tui_put_char(sf, r, r.x + x, r.y + r.h - 1 - whole,
                        LS_TUI_TRACE(rem), TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    }
}

/* DO-260B emitter categories: type codes 4/3/2 select A/B/C.
   Category zero and reserved entries do not identify an aircraft type. */
static const char *emitter_word(int tc, int ca)
{
    static const char *const SET_A[8] = {
        NULL, "light", "small", "large", "high vortex", "heavy",
        "high performance", "rotorcraft" };
    static const char *const SET_B[8] = {
        NULL, "glider", "lighter than air", "parachutist", "ultralight",
        NULL, "unmanned", "space vehicle" };
    static const char *const SET_C[8] = {
        NULL, "emergency vehicle", "service vehicle", "obstacle",
        "obstacle", "obstacle", NULL, NULL };
    if (ca < 0 || ca > 7) return NULL;
    return tc == 4 ? SET_A[ca] : tc == 3 ? SET_B[ca]
         : tc == 2 ? SET_C[ca] : NULL;
}

#define EMERGENCY_HELD_US (60 * 1000000LL)

static int slot_of_aircraft(const adsb_aircraft_t *a)
{
    for (int s = 0; s < ADSB_MAX_TRACKED; s++)
        if (adsb_state_get(s) == a) return s;
    return -1;
}

/* The aircraft in this place of the table, when the filter lets it show. */
static const adsb_aircraft_t *shown(int slot, int64_t now)
{
    return adsb_filter_shows(slot, now) ? adsb_state_get(slot) : NULL;
}
static void show_all(void) { adsb_filter_clear(); s_top = 0; s_free = false; }

static const char *emergency_word(int slot, int64_t now)
{
    if (slot < 0) return NULL;
    const int squawk = adsb_state_squawk(slot);
    if (squawk == 7500) return "HIJACK";
    if (squawk == 7600) return "RADIO FAILURE";
    if (squawk == 7700) return "EMERGENCY";
    static const char *const STATE[] = { NULL, "EMERGENCY", "MEDICAL", "MINIMUM FUEL",
                                         "NO COMMS", "UNLAWFUL", "DOWNED" };
    int64_t ts = 0;
    const int st = adsb_state_emergency(slot, &ts);
    if (st > 0 && st < (int)(sizeof(STATE) / sizeof(STATE[0])) && now - ts <= EMERGENCY_HELD_US)
        return STATE[st];
    return NULL;
}

static void reading(char *out, size_t n, int value, const char *unit,
                    bool valid, int64_t ts, int64_t now)
{
    if (!valid) snprintf(out, n, "unknown");
    else snprintf(out, n, "%d %s%s", value, unit,
                  now - ts > ADSB_FIELD_STALE_US ? " stale" : "");
}

/* ENTER opens the selected aircraft's details. */
/* What is painted on it, and the airline's own number for the flight: from its
   text messages, or counted out of a US address. "" when neither. */
void ls_scr_adsb_tail(const adsb_aircraft_t *a, char *out, size_t n)
{
    char reg[9] = "";
    if (a->reg[0]) snprintf(reg, sizeof(reg), "%s", a->reg);
    else if (a->address_qualifier || !ls_air_reg_of(a->icao, reg, sizeof(reg))) reg[0] = 0;
    snprintf(out, n, "%s%s%s", reg, a->flight[0] ? " as " : "", a->flight);
}

/* How it is heard: its level on the receiver that hears it now, and how often. */
void ls_scr_adsb_signal(const adsb_aircraft_t *a, int64_t now, char *out, size_t n)
{
    const int b = a->source_seen_us[1] > a->source_seen_us[0];
    const int rate = adsb_state_rate10(a, now);
    char level[20] = "";
    if (a->level_kind[b]) snprintf(level, sizeof(level), "%d %s  ", (a->level10[b] - 5) / 10, a->level_kind[b] == 1 ? "dBm" : "dBFS");
    if (rate) snprintf(out, n, "%s%d.%d messages/s", level, rate / 10, rate % 10);
    else snprintf(out, n, "%s%d messages", level, a->msg_count);
}

/* How far its position can be trusted: what it says itself, and what we refused. */
void ls_scr_adsb_trust(const adsb_aircraft_t *a, char *out, size_t n)
{
    const int m = adsb_state_accuracy_m(a);
    char near[24] = "accuracy not sent", bad[24] = "";
    if (a->pos_refused) snprintf(bad, sizeof(bad), ", %u refused", (unsigned)a->pos_refused);
    if (m && ls_units_imperial()) {
        if (m < 800) snprintf(near, sizeof(near), "within %d ft", (int)(m * 3.28084 + 0.5));
        else snprintf(near, sizeof(near), "within %.1f mi", m / LS_GEO_M_PER_MILE);
    } else if (m) snprintf(near, sizeof(near), m < 1000 ? "within %d m" : "within %d km", m < 1000 ? m : (m + 500) / 1000);
    if (!a->pos_valid) snprintf(out, n, a->pos_refused ? "waiting for two that agree" : "none yet");
    else snprintf(out, n, "%s%s%s", near, a->pos_agreed ? "" : ", one report", bad);
}

static bool grounded(const adsb_aircraft_t *a, int64_t now) { return a->on_ground && now - a->ground_ts_us < 60000000; }

static void draw_detail(tui_surface *sf, tui_rect area,
                        const adsb_aircraft_t *a, int64_t now)
{
    const uint8_t frame = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    const uint8_t val   = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t good  = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    const uint8_t warn  = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const uint8_t dim = LS_ATTR_DIM;
    char buf[48];

    char title[16];
    snprintf(title, sizeof(title), "%06lX", (unsigned long)a->icao);
    tui_box(sf, area, title, frame);
    /* Source ages add one row; keep every field within the box. */
    if (area.w < 20 || area.h < 14) return;

    int row = 1;
    char tail[24];
    ls_scr_adsb_tail(a, tail, sizeof(tail));
    snprintf(buf, sizeof(buf), "%.8s%s%s", a->callsign[0] ? a->callsign : "unknown", tail[0] ? "  tail " : "", tail);
    ls_kv(sf, area, row++, "CALLSIGN", buf, val);
    /* How long ago each link last heard it, and only the links that did:
       a link that never heard it printed as "-1s", and the UAT address
       qualifier means nothing on a 1090-only aircraft. */
    {
        char m[24] = "", u[28] = "", x[24] = "", line[80];
        if (a->sources & 1)
            snprintf(m, sizeof(m), "1090 %ds ago", (int)((now - a->source_seen_us[0]) / 1000000));
        if (a->sources & 2)
            snprintf(u, sizeof(u), "UAT %ds ago q%u",
                     (int)((now - a->source_seen_us[1]) / 1000000), (unsigned)a->uat_qualifier);
        if (a->text_msgs) {
            const bool vdl = a->source_seen_us[ADSB_BY_VDL2] > a->source_seen_us[ADSB_BY_ACARS];
            snprintf(x, sizeof(x), "%s %dm ago", vdl ? "VDL2" : "ACARS",
                     (int)((now - a->source_seen_us[vdl ? ADSB_BY_VDL2 : ADSB_BY_ACARS]) / 60000000));
        }
        if (m[0] || u[0] || x[0])
            snprintf(line, sizeof(line), "%s%s%s%s%s", m, m[0] && u[0] ? "  " : "", u, x[0] && (m[0] || u[0]) ? "  " : "", x);
        else
            snprintf(line, sizeof(line), "%s", adsb_state_source_label(a, now));
        ls_kv(sf, area, row++, "SOURCE", line, val);
    }

    /* Right under the name, because "what is it" is the next
       question. Dim until an identification has said. */
    if (a->emitter_tc) {
        const char *word = emitter_word(a->emitter_tc, a->emitter_ca);
        snprintf(buf, sizeof(buf), "%c%d %s", 'A' + (4 - a->emitter_tc),
                 a->emitter_ca, word ? word : "not given");
    } else {
        snprintf(buf, sizeof(buf), "not sent yet");
    }
    ls_kv(sf, area, row++, "CATEGORY", buf, a->emitter_tc ? val : dim);

    /* The Mode A code, from identity replies; the three emergency codes
       say so in red. */
    const int slot = slot_of_aircraft(a);
    const int squawk = slot >= 0 ? adsb_state_squawk(slot) : 0;
    const char *alarm = emergency_word(slot, now);
    const bool emergency = alarm != NULL;
    if (squawk)
        snprintf(buf, sizeof(buf), "%04d%s%s", squawk, alarm ? "  " : "", alarm ? alarm : "");
    else if (alarm)
        snprintf(buf, sizeof(buf), "not heard yet  %s", alarm);
    else
        snprintf(buf, sizeof(buf), "not heard yet");
    ls_kv(sf, area, row++, "SQUAWK", buf,
          emergency ? ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)) : squawk ? val : dim);

    if (grounded(a, now)) snprintf(buf, sizeof(buf), "on the ground");
    else reading(buf, sizeof(buf), a->altitude, "ft", a->altitude_valid, a->altitude_ts_us, now);
    ls_kv(sf, area, row++, "ALTITUDE", buf, val);

    const uint8_t vs_at = a->vert_rate > 100 ? good
                        : a->vert_rate < -100 ? warn : val;
    reading(buf, sizeof(buf), a->vert_rate, "ft/min", a->vert_rate_valid, a->vert_rate_ts_us, now);
    ls_kv(sf, area, row++, "V/S", buf, vs_at);

    if (ls_tui_is_square() && !(a->airspeed_valid && (!a->velocity_valid || a->airspeed_ts_us > a->velocity_ts_us)))
        reading(buf, sizeof(buf), (int)(a->velocity * (ls_sq_miles() ? 1.15078 : 1.852) + 0.5), ls_sq_miles() ? "mph" : "km/h", a->velocity_valid, a->velocity_ts_us, now);
    else if (a->airspeed_valid && (!a->velocity_valid || a->airspeed_ts_us > a->velocity_ts_us))
        reading(buf, sizeof(buf), a->airspeed, a->airspeed_type ? "kt TAS" : "kt IAS",
                true, a->airspeed_ts_us, now);
    else reading(buf, sizeof(buf), a->velocity, "kt ground", a->velocity_valid, a->velocity_ts_us, now);
    ls_kv(sf, area, row++, "SPEED", buf, val);

    reading(buf, sizeof(buf), a->heading, "deg", a->heading_valid, a->heading_ts_us, now);
    ls_kv(sf, area, row++, a->heading_is_track ? "TRACK" : "HEADING", buf, val);

    if (a->pos_valid)
        snprintf(buf, sizeof(buf), "%.4f, %.4f %llds%s", (double)a->lat, (double)a->lon,
                 (long long)((now - a->pos_ts_us) / 1000000),
                 now - a->pos_ts_us > ADSB_FIELD_STALE_US ? " stale" : "");
    else
        snprintf(buf, sizeof(buf), "not reported yet");
    ls_kv(sf, area, row++, "POSITION", buf, a->pos_valid ? val : dim);
    ls_scr_adsb_trust(a, buf, sizeof(buf));
    ls_kv(sf, area, row++, "TRUST", buf, !a->pos_valid ? dim : a->pos_agreed ? good : warn);

    int age = (int)((now - a->last_seen_us) / 1000000);
    if (age < 0) age = 0;
    int tracked = (int)((now - a->first_seen_us) / 1000000);
    if (tracked < 0) tracked = 0;
    LS_SNPRINTF(t_scr_adsb_ds_ago_tracked_ds, buf, sizeof(buf), "%ds ago, tracked %ds", age, tracked);
    ls_kv(sf, area, row++, "LAST SEEN", buf, age > 15 ? warn : val);

    ls_scr_adsb_signal(a, now, buf, sizeof(buf));
    ls_kv(sf, area, row++, "SIGNAL", buf, adsb_state_rate10(a, now) ? good : dim);
    /* Receiver totals are separate from this aircraft's level and rate. */
    if (row < area.h - 1) {
        snprintf(buf, sizeof(buf), "%d ok, %d crc err", perf_get_crc_good(), perf_get_crc_err());
        ls_kv(sf, area, row++, "RX CRC", buf, perf_get_crc_err() ? warn : val);
    }

    if (row < area.h - 3) {
        art_rows(sf, tui_rect_make(area.x + 1, area.y + row, area.w - 2, area.h - 1 - row));   /* the chart and its title */
        tui_put_str(sf, area, area.x + 2, area.y + row, ls_tr("ALTITUDE, RECENT REPORTS"),
                    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        row += 1;
        const int trend_h = area.h - 1 - row;
        if (trend_h > 0)
            draw_altitude_trend(sf,
                tui_rect_make(area.x + 2, area.y + row, area.w - 4, trend_h),
                a);
    }
}

/* ------------------------------------------------------------- radar --- */

/* Bearing and range, recomputed fresh every frame. */

static void bearing_range_nm(double lat0, double lon0, double lat1, double lon1,
                             double *bearing_deg, double *range_nm)
{
    double m = 0;
    ls_geo_bearing_range(lat0, lon0, lat1, lon1, bearing_deg, &m);
    *range_nm = m / LS_GEO_M_PER_NM;
}

static bool radar_center(double *lat, double *lon, bool *live)
{
    if (adsb_state_replay()) return false;
    float hlat, hlon;
    if (settings_get_home(&hlat, &hlon) && fabs(hlat)<=85 && fabs(hlon)<=180) {
        *lat=hlat; *lon=hlon;
        if (live) *live=false;
        return true;
    }
    ls_gps_state_t g;
    ls_gps_get(&g);
    const int64_t now=esp_timer_get_time();
    if (g.fix && g.last_fix_us && now>=g.last_fix_us && now-g.last_fix_us<=10000000 &&
        isfinite(g.lat_deg) && isfinite(g.lon_deg) && fabs(g.lat_deg)<=85 && fabs(g.lon_deg)<=180) {
        *lat = g.lat_deg; *lon = g.lon_deg;
        if (live) *live = true;
        return true;
    }
    return false;
}

/* The log has no antenna coordinates. Anchor its maps at the first fix
   and leave receiver distances unknown, even on a local recording. */
static bool s_log_centered;
static bool log_place(double *lat, double *lon)
{
    static double la, lo;
    if (!adsb_state_replay()) { s_log_centered = false; return false; }
    if (!s_log_centered) {
        const adsb_aircraft_t *first = NULL;
        for (int i = 0; i < ADSB_MAX_TRACKED && !first; i++) {
            const adsb_aircraft_t *a = adsb_state_get(i);
            if (a && a->active && a->pos_valid) first = a;
        }
        if (!first) return false;
        la = first->lat; lo = first->lon; s_log_centered = true;
    }
    *lat = la; *lon = lo;
    return true;
}
/* Where the page's maps stand. */
static bool map_center(double *lat, double *lon, bool *live)
{
    if (log_place(lat, lon)) { *live = false; return true; }
    return radar_center(lat, lon, live);
}

/* The receiver feeding the decoder: the LoRa chip's Mode S session, the
   dongle the receiver holds, or - before either is running - the choice. */
#ifndef LS_ADSB_LOG_DIR
#define LS_ADSB_LOG_DIR "/sdcard/adsb"
#endif
#define FL_N 96
typedef struct {
    uint32_t icao;
    char callsign[9];
    uint8_t tc, ca;
    int64_t first_us, last_us;
    int alt_lo, alt_hi, msgs;
    float near_nm, near_brg;
    bool alt, placed;
} flight_t;
static EXT_RAM_BSS_ATTR flight_t s_fl[FL_N];
static int s_fl_n, s_fl_top;
static bool s_log;
static char s_fl_say[64];
static int64_t s_fl_said_us, s_fl_last_us;

static void fl_say(const char *s) { snprintf(s_fl_say, sizeof(s_fl_say), "%s", s); s_fl_said_us = esp_timer_get_time(); }

static void flights_sample(int64_t now)
{
    if (adsb_state_replay() || (now >= s_fl_last_us && now - s_fl_last_us < 500000)) return;
    s_fl_last_us = now;
    double hl = 0, ho = 0;
    const bool here = radar_center(&hl, &ho, NULL);
    for (int slot = 0; slot < ADSB_MAX_TRACKED; slot++) {
        const adsb_aircraft_t *a = adsb_state_get(slot);
        if (!a || !a->active || a->good_msg_count < 2) continue;
        flight_t *f = NULL;
        for (int i = 0; i < s_fl_n && !f; i++) if (s_fl[i].icao == a->icao) f = &s_fl[i];
        if (!f) {
            if (s_fl_n < FL_N) f = &s_fl[s_fl_n++];
            else {
                f = &s_fl[0];
                for (int i = 1; i < s_fl_n; i++) if (s_fl[i].last_us < f->last_us) f = &s_fl[i];
            }
            memset(f, 0, sizeof(*f));
            f->icao = a->icao;
            f->first_us = a->first_seen_us;
            f->near_nm = -1.0f;
        }
        if (a->last_seen_us > f->last_us) f->last_us = a->last_seen_us;
        if (a->callsign[0] && a->callsign[0] != ' ') memcpy(f->callsign, a->callsign, 8);
        if (a->emitter_tc) { f->tc = a->emitter_tc; f->ca = a->emitter_ca; }
        if (a->msg_count > f->msgs) f->msgs = a->msg_count;
        if (a->altitude_valid) {
            if (!f->alt || a->altitude < f->alt_lo) f->alt_lo = a->altitude;
            if (!f->alt || a->altitude > f->alt_hi) f->alt_hi = a->altitude;
            f->alt = true;
        }
        if (here && a->pos_valid) {
            double brg = 0, nm = 0;
            bearing_range_nm(hl, ho, a->lat, a->lon, &brg, &nm);
            if (f->near_nm < 0 || nm < f->near_nm) { f->near_nm = (float)nm; f->near_brg = (float)brg; }
            f->placed = true;
        }
    }
}

static void fl_when(char *out, size_t n, int64_t us, int64_t now)
{
    const time_t t = time(NULL);
    struct tm tm;
    if (t > 1600000000) {
        const time_t at = t - (time_t)((now - us) / 1000000);
        if (gmtime_r(&at, &tm)) { strftime(out, n, "%H:%M:%SZ", &tm); return; }
    }
    snprintf(out, n, "-%lds", (long)((now - us) / 1000000));
}

static void fl_order(int *order)
{
    for (int i = 0; i < s_fl_n; i++) order[i] = i;
    for (int i = 1; i < s_fl_n; i++) {
        const int v = order[i];
        int j = i;
        while (j > 0 && s_fl[order[j - 1]].last_us < s_fl[v].last_us) { order[j] = order[j - 1]; j--; }
        order[j] = v;
    }
}

static void flights_save(void)
{
    if (!s_fl_n) { fl_say("No flights to save yet"); return; }
#ifdef _WIN32
    _mkdir(LS_ADSB_LOG_DIR);
#else
    mkdir(LS_ADSB_LOG_DIR, 0775);
#endif
    const int64_t now = esp_timer_get_time();
    const time_t t = time(NULL);
    struct tm tm;
    char name[40], path[96];
    if (t > 1600000000 && gmtime_r(&t, &tm)) strftime(name, sizeof(name), "flights-%Y%m%d-%H%M%S.csv", &tm);
    else snprintf(name, sizeof(name), "flights-up%lld.csv", (long long)(now / 1000000));
    snprintf(path, sizeof(path), LS_ADSB_LOG_DIR "/%s", name);
    FILE *f = fopen(path, "w");
    if (!f) { fl_say(errno == ENOENT ? "SAVE needs the SD card" : "The card would not take the file"); return; }
    fputs("icao,callsign,first,last,seconds,alt_low_ft,alt_high_ft,closest_nm,bearing,messages,category\n", f);
    int order[FL_N];
    fl_order(order);
    for (int k = 0; k < s_fl_n; k++) {
        const flight_t *x = &s_fl[order[k]];
        char a[16], b[16], cat[8] = "";
        fl_when(a, sizeof(a), x->first_us, now);
        fl_when(b, sizeof(b), x->last_us, now);
        if (x->tc) snprintf(cat, sizeof(cat), "%c%d", 'A' + (4 - x->tc), x->ca);
        fprintf(f, "%06lX,%s,%s,%s,%lld,", (unsigned long)x->icao, x->callsign, a, b, (long long)((x->last_us - x->first_us) / 1000000));
        if (x->alt) fprintf(f, "%d,%d,", x->alt_lo, x->alt_hi);
        else fputs(",,", f);
        if (x->placed) fprintf(f, "%.1f,%.0f,", (double)x->near_nm, (double)x->near_brg);
        else fputs(",,", f);
        fprintf(f, "%d,%s\n", x->msgs, cat);
    }
    const bool ok = !ferror(f);
    if (fclose(f) || !ok) { fl_say("SD write failed"); return; }
    snprintf(s_fl_say, sizeof(s_fl_say), "%d flights to %s", s_fl_n, name);
    s_fl_said_us = esp_timer_get_time();
}

static void draw_flights(tui_surface *sf, tui_rect area, int64_t now)
{
    char t[96];
    snprintf(t, sizeof(t), "FLIGHT LOG %d", s_fl_n);
    ls_panel_box(sf, area, t, TUI_YELLOW);
    const tui_rect in = tui_rect_make(area.x + 1, area.y + 1, area.w - 2, area.h - 2);
    if (in.w < 20 || in.h < 3) return;
    if (!s_fl_n) {
        tui_put_str(sf, in, in.x + 1, in.y + 1, ls_tr("No flights yet."), TUI_ATTR(TUI_GREEN, TUI_BLACK));
        tui_put_str(sf, in, in.x + 1, in.y + 2, ls_tr("Every aircraft heard while ADS-B is open"), LS_ATTR_DIM);
        tui_put_str(sf, in, in.x + 1, in.y + 3, ls_tr("stays here after it leaves the list."), LS_ATTR_DIM);
        tui_put_str(sf, in, in.x + 3, in.y + 5, "        __|__", TUI_ATTR(TUI_CYAN, TUI_BLACK));
        tui_put_str(sf, in, in.x + 3, in.y + 6, " --------(_)--------", TUI_ATTR(TUI_CYAN, TUI_BLACK));
        tui_put_str(sf, in, in.x + 3, in.y + 7, "          ' '", TUI_ATTR(TUI_CYAN, TUI_BLACK));
        return;
    }
    const bool wide = in.w >= 50;
    tui_put_str(sf, in, in.x, in.y, wide ? " LAST      ICAO   CALL     FT LOW-HIGH  NEAR  SECS" :
                                         " LAST      CALL       FT HIGH  NEAR", LS_ATTR_FAINT);
    int order[FL_N];
    fl_order(order);
    const int rows = in.h - 2;
    if (s_fl_top > s_fl_n - rows) s_fl_top = s_fl_n - rows;
    if (s_fl_top < 0) s_fl_top = 0;
    int y = in.y + 1;
    for (int k = s_fl_top; k < s_fl_n && y < in.y + in.h - 1; k++, y++) {
        const flight_t *x = &s_fl[order[k]];
        bool live = false;
        for (int s = 0; s < ADSB_MAX_TRACKED && !live; s++) {
            const adsb_aircraft_t *a = adsb_state_get(s);
            live = a && a->active && a->icao == x->icao;
        }
        char when[16], call[10], alt[24], near[12];
        fl_when(when, sizeof(when), x->last_us, now);
        snprintf(call, sizeof(call), "%s", x->callsign[0] ? x->callsign : "-");
        if (!x->alt) snprintf(alt, sizeof(alt), "-");
        else if (wide) snprintf(alt, sizeof(alt), "%d-%d", x->alt_lo, x->alt_hi);
        else snprintf(alt, sizeof(alt), "%d", x->alt_hi);
        if (x->placed) snprintf(near, sizeof(near), "%.0fnm", (double)x->near_nm);
        else snprintf(near, sizeof(near), "-");
        if (wide)
            snprintf(t, sizeof(t), "%c%-9.9s %06lX %-8.8s %-11.11s %5s %5lld", live ? '*' : ' ', when, (unsigned long)x->icao,
                     call, alt, near, (long long)((x->last_us - x->first_us) / 1000000));
        else
            snprintf(t, sizeof(t), "%c%-9.9s %-9s %7s %5s", live ? '*' : ' ', when, call, alt, near);
        const uint8_t hue = !x->alt ? TUI_WHITE : x->alt_hi < 10000 ? TUI_GREEN : x->alt_hi < 25000 ? TUI_YELLOW : TUI_CYAN;
        tui_put_str(sf, in, in.x, y, t, TUI_ATTR(live ? (hue | TUI_BRIGHT) : hue, TUI_BLACK));
    }
    if (s_fl_say[0] && now - s_fl_said_us < 5000000)
        snprintf(t, sizeof(t), " %.60s ", s_fl_say);
    else
        snprintf(t, sizeof(t), "%s", " * live ");
    tui_put_str(sf, in, in.x + 1, in.y + in.h - 1, t, s_fl_say[0] && now - s_fl_said_us < 5000000 ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
}

static ls_rsel_radio_t adsb_in_use(void)
{
    if (adsb_active_source() == ADSB_SRC_DUAL) return LS_RSEL_ADSB_DUAL;
    if (adsb_active_source() == ADSB_SRC_LORA || adsb_active_source() == ADSB_SRC_LRDUAL) return LS_RSEL_LORA;
    return ls_rsel_sdr_held_by("adsb");
}

/* A different dongle than the one held: the receiver starts again on it.
   Between the chip and a dongle the receive task moves by itself. */
static void radio_chosen(ls_rsel_radio_t radio)
{
    adsb_uat_use_picker();
    const ls_rsel_radio_t held = ls_rsel_sdr_held_by("adsb");
    if ((radio == LS_RSEL_SDR_RTL || radio == LS_RSEL_SDR_HACKRF) &&
        held != LS_RSEL_NONE && held != radio) ls_rsel_restart_sdr();
}

/* ------------------------------------------------------------ follow --- */

/* Where the mini map looks. The view is this screen's, placed each frame by
   ls_follow_step from what the map is about to draw, like the plot table
   above. The mode is the ADS-B app's, a RAM copy loaded with the gain at
   registration and saved the same way, so nothing here reads NVS. */
static ls_follow_view_t s_follow;

static ls_follow_mode_t follow_mode(void)
{
    const int m = adsb_map_follow();
    return m >= 0 && m < LS_FOLLOW_MODES ? (ls_follow_mode_t)m : LS_FOLLOW_DEFAULT;
}

/* A new mode starts from its own fit, without the last one's ZOOM+ or -. */
static void follow_set(ls_follow_mode_t m)
{
    adsb_set_map_follow((int)m);
    ls_follow_clear(&s_follow);
}

/* ZOOM+ and ZOOM-. While FOLLOW picks the zoom they move it a step from the
   fit and it keeps following; otherwise they are the map's, as they were. */
static void zoom_by(int dz)
{
    if (ls_follow_picks_zoom(follow_mode()) && s_follow.picked) {
        if (ls_follow_nudge(&s_follow, dz)) ls_map_zoom_by(s_follow.zoom - ls_map_zoom());
        return;
    }
    ls_map_zoom_by(dz);
}

/* The aircraft the map's layer draws, where it draws them: a position under
   two minutes old, carried along the track as scr_map.c carries it. */
static int follow_points(ls_follow_pt_t *out, int64_t now)
{
    int n = 0;
    for (int s = 0; s < ADSB_MAX_TRACKED; s++) {
        const adsb_aircraft_t *a = shown(s, now);
        if (!a || !a->active || !a->pos_valid || a->pos_ts_us <= 0) continue;
        const int64_t age = now - a->pos_ts_us;
        if (age < 0 || age > LS_MAP_AIR_SHOW_US) continue;
        int ns = a->ns_velocity, ew = a->ew_velocity;
        if (!ns && !ew && a->velocity > 0) {
            ns = (int)lround(a->velocity * cos(a->heading * M_PI / 180.0));
            ew = (int)lround(a->velocity * sin(a->heading * M_PI / 180.0));
        }
        double lat, lon;
        ls_map_dead_reckon(a->lat, a->lon, ns, ew, a->pos_ts_us, now,
                           LS_MAP_AIR_RECKON_US, &lat, &lon);
        out[n++] = (ls_follow_pt_t){ adsb_state_key(a), lat, lon };
    }
    return n;
}

/* This frame's centre for the mini map, with its zoom set on the map. The
   receiver is where FOLLOW OFF stays and where every mode rests with nothing
   to follow. */
static void follow_place(tui_rect body, double rx_lat, double rx_lon,
                         double *lat, double *lon)
{
    const int64_t now = esp_timer_get_time();
    const ls_follow_mode_t mode = follow_mode();
    static EXT_RAM_BSS_ATTR ls_follow_pt_t air[ADSB_MAX_TRACKED];
    ls_follow_in_t in = {
        .mode = mode, .zoom = ls_map_zoom(), .busy = s_mini_pending,
        .have_rx = true, .rx_lat = rx_lat, .rx_lon = rx_lon,
        /* OFF follows nothing, so it carries nothing along its track. */
        .air = air, .n = mode == LS_FOLLOW_OFF ? 0 : follow_points(air, now),
        .selected = adsb_select_get_icao(), .now_us = now,
    };
    ls_map_preview_frame(body, &in.pw, &in.ph, &in.tile_px);
    ls_map_zoom_limits(&in.zoom_lo, &in.zoom_hi);
    ls_follow_step(&s_follow, &in);
    *lat = rx_lat;
    *lon = rx_lon;
    if (!s_follow.valid) return;
    if (s_follow.picked && s_follow.zoom != ls_map_zoom())
        ls_map_zoom_by(s_follow.zoom - ls_map_zoom());
    *lat = s_follow.lat;
    *lon = s_follow.lon;
}

static int mini_map(tui_surface *sf, tui_rect body, double *lat, double lon, const char **why)
{
    follow_place(body, *lat, lon, lat, &lon);
    int state = ls_map_preview_app(sf, body, *lat, lon, 0, 0, why);
    /* A source can be opening before it has a frame. Keep the requested
       centre steady until either renderer can publish a result. */
    if (!state && (ls_map_render_busy() || (*why && !strncmp(*why, "opening", 7)))) state = 1;
    s_mini_pending = state == 1;

    static EXT_RAM_BSS_ATTR ls_map_plot_t plots[ADSB_MAX_TRACKED];
    ls_map_preview_shows = adsb_filter_shows;
    const int n = ls_map_preview_air(sf, body, plots, ADSB_MAX_TRACKED);
    for (int i = 0; i < n && s_nplot < ADSB_MAX_TRACKED; i++)
        s_plot[s_nplot++] = (radar_plot_t){(int16_t)plots[i].x, (int16_t)plots[i].y, plots[i].icao};
    ls_map_preview_labels(sf, body);
    return state;
}

/* What FOLLOW has hold of, in a few words for the corner of the mini map. */
static void follow_label(char *out, size_t n, double rx_lat, double rx_lon)
{
    const ls_follow_mode_t m = follow_mode();
    char nudge[8] = "";
    if (s_follow.picked && s_follow.bias)
        snprintf(nudge, sizeof(nudge), " %+d", s_follow.bias);
    const adsb_aircraft_t *t = NULL;
    for (int s = 0; s < ADSB_MAX_TRACKED && s_follow.target; s++) {
        const adsb_aircraft_t *a = adsb_state_get(s);
        if (a && a->active && adsb_state_key(a) == s_follow.target) t = a;
    }
    char who[12] = "";
    if (t && t->callsign[0]) snprintf(who, sizeof(who), "%.8s", t->callsign);
    else if (t) snprintf(who, sizeof(who), "%06lX", (unsigned long)t->icao);
    for (int i = (int)strlen(who) - 1; i >= 0 && who[i] == ' '; i--) who[i] = 0;

    switch (m) {
    case LS_FOLLOW_ALL:
        snprintf(out, n, ls_tr("FIT ALL %d%s"), s_follow.count, nudge);
        break;
    case LS_FOLLOW_SELECTED:
        if (t) snprintf(out, n, ls_tr("SELECTED %s"), who);
        else snprintf(out, n, "%s", adsb_select_get_icao() ? "SELECTED: no position"
                                                           : "SELECTED: none");
        break;
    case LS_FOLLOW_NEAREST:
        if (t) {
            double b = 0, nm = 0;
            bearing_range_nm(rx_lat, rx_lon, t->lat, t->lon, &b, &nm);
            char far[16];
            if (ls_tui_is_square()) { ls_sq_range(far, sizeof(far), nm * 1.852); snprintf(out, n, "NEAREST %s %s%s", who, far, nudge); }
            else snprintf(out, n, "NEAREST %s %.1fnm%s", who, nm, nudge);
        } else {
            snprintf(out, n, "NEAREST: none");
        }
        break;
    default:
        snprintf(out, n, "FOLLOW OFF");
        break;
    }
}

/* The mini map's first row: the receiver on the left, FOLLOW on the right.
   The receiver gives way when the row is short, the label does not: it is
   the one that says why the map is where it is. */
static void follow_row(tui_surface *sf, tui_rect area, bool live, double rx_lat,
                       double rx_lon)
{
    const int inner = area.w - 4;
    if (inner < 4) return;
    const bool on = follow_mode() != LS_FOLLOW_OFF;
    char label[40], chip[44];
    follow_label(label, sizeof(label), rx_lat, rx_lon);
    if (on) snprintf(chip, sizeof(chip), " %.*s ", inner - 2, label);
    else    snprintf(chip, sizeof(chip), "%.*s", inner - 2, label);
    const int cw = (int)strlen(chip);
    const int cx = area.x + 2 + inner - cw;
    tui_put_str(sf, area, cx, area.y + 1, chip,
                on ? ls_ink(LS_INK_KEY_ON, TUI_ATTR(TUI_BLACK, TUI_CYAN)) : LS_ATTR_DIM);

    char text[40];
    double log_lat, log_lon;
    const char *whose = log_place(&log_lat, &log_lon) ? "LOG" : live ? "GPS" : ls_tr_ctx("place|HOME", "HOME");
    snprintf(text, sizeof(text), "%s %.4f, %.4f", whose, rx_lat, rx_lon);
    const int room = cx - 1 - (area.x + 2);
    if ((int)strlen(text) > room) snprintf(text, sizeof(text), "%s", whose);
    if ((int)strlen(text) <= room)
        tui_put_str(sf, area, area.x + 2, area.y + 1, text,
                    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
}

static void draw_radar(tui_surface *sf, tui_rect area)
{
    const uint8_t bright=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK);
    char title[40];
    snprintf(title,sizeof(title),ls_tr("MINI MAP / %s ADS-B"),adsb_state_replay()?"LOG":ls_rsel_name(ls_rsel_effective(LS_RSEL_ADSB)));
    tui_box(sf,area,title,bright);
    if(area.w<20 || area.h<10) return;
    art_rows(sf,tui_rect_make(area.x+1,area.y+1,area.w-2,area.h-2));   /* the map, its legend and scale: one picture */
    double lat,lon; bool live;
    if(!map_center(&lat,&lon,&live)) {
        if (adsb_state_replay()) {
            ls_panel_notice(sf, area, "AIR LOG", "No recorded position yet", NULL);
            return;
        }
        ls_panel_notice(sf,area,"SET HOME",LS_TEXT(t_scr_adsb_gps_coordinates_or_map, "GPS, coordinates or map"),"Saved for next time");
        return;
    }
    const tui_rect body=tui_rect_make(area.x+1,area.y+3,area.w-2,area.h-6);
    const char *why;
    double vlat = lat;
    const int state = mini_map(sf, body, &vlat, lon, &why);
    char text[80];
    follow_row(sf,area,live,lat,lon);
    tui_put_str(sf,area,area.x+2,area.y+2,ls_tr("^N  alt: yellow<5k green<20k cyan  trails"),LS_ATTR_DIM);
    /* Use the active map style's projection, including picture previews. */
    int frame_w, frame_tile;
    ls_map_preview_frame(body,&frame_w,NULL,&frame_tile);
    double width_nm=40075016.686*cos(vlat*M_PI/180.0)*frame_w/
        (ldexp(1.0,ls_map_zoom())*frame_tile*LS_GEO_M_PER_NM);
    snprintf(text,sizeof(text),ls_tr("%s z%d  %.1f NM across"),
             ls_tr(state == 2 ? "OFFLINE" : state == 1 ? "LOADING" : "NO MAP"), ls_map_zoom(), width_nm);
    tui_put_str(sf,area,area.x+2,area.y+area.h-3,text,LS_ATTR_DIM);
    if (!state && why) tui_put_str(sf, area, area.x+2, area.y+area.h-2, ls_tr(why), LS_ATTR_DIM);
}

/* The dashboard band: what the last two minutes looked like. */

#define TRAFFIC_N 128
static uint8_t s_traffic[TRAFFIC_N];
static int     s_traffic_head;
static int     s_traffic_len;
static int64_t s_traffic_next_us;

static void traffic_sample(int64_t now)
{
    if (s_traffic_next_us && now < s_traffic_next_us) return;
    s_traffic_next_us = now + 1000000;

    int n = adsb_state_active_count();
    if (n < 0) n = 0;
    if (n > 255) n = 255;
    s_traffic[s_traffic_head] = (uint8_t)n;
    s_traffic_head = (s_traffic_head + 1) % TRAFFIC_N;
    if (s_traffic_len < TRAFFIC_N) s_traffic_len++;
}

static void draw_dash(tui_surface *sf, tui_rect r, int64_t now)
{
    /* Not "TRAFFIC" - the list already has a strip by that name with
       the live count and the message rate on it, and two boxes with one title
       is a screen arguing with itself. This one is about TIME, and it says
       only what the other does not. */
    ls_panel_box(sf, r, "HISTORY", TUI_CYAN);
    if (r.h < 4 || r.w < 24) return;

    const uint8_t val = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim = LS_ATTR_DIM;

    int    live = 0, with_pos = 0;
    double far_nm = 0.0;
    double clat = 0, clon = 0;
    const bool have_centre = radar_center(&clat, &clon, NULL);

    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        const adsb_aircraft_t *a = adsb_state_get(i);
        if (!a || !a->active) continue;
        live++;
        if (!a->pos_valid || !have_centre) continue;
        with_pos++;
        double b = 0, nm = 0;
        bearing_range_nm(clat, clon, a->lat, a->lon, &b, &nm);
        if (nm > far_nm) far_nm = nm;
    }

    int peak = 0;
    for (int i = 0; i < s_traffic_len; i++) if (s_traffic[i] > peak) peak = s_traffic[i];

    char buf[96];
    if (have_centre)
        LS_SNPRINTF(t_scr_adsb_with_position_d_peak, buf, sizeof(buf),
                 "with position %d   peak %d   furthest %.0f nm",
                 with_pos, peak, far_nm);
    else
        /* No centre is not a range of zero. The radar says the same thing in
           its own panel; saying "0 nm" here would be a measurement nobody
           took. */
        LS_SNPRINTF(t_scr_adsb_with_position_d_peak_2, buf, sizeof(buf),
                 "with position %d   peak %d   no fix, so no range",
                 with_pos, peak);
    tui_put_str(sf, r, r.x + 2, r.y + 1, buf, live ? val : dim);

    const int gy = r.y + r.h - 2;
    const int gw = r.w - 4;
    if (gw < 8 || gy <= r.y + 1) return;

    art_rows(sf, tui_rect_make(r.x + 1, r.y + r.h - 3, r.w - 2, 2));
    if (!s_traffic_len) {
        tui_put_str(sf, r, r.x + 2, gy, ls_tr("nothing sampled yet"), dim);
        return;
    }

    int top = peak < 1 ? 1 : peak;
    for (int x = 0; x < gw; x++) {
        /* Oldest on the left, newest on the right, which is the direction
           every chart of time is read in. */
        const int back = gw - 1 - x;
        if (back >= s_traffic_len) continue;
        const int idx = (s_traffic_head - 1 - back + TRAFFIC_N * 2) % TRAFFIC_N;
        const int v = s_traffic[idx];
        if (!v) continue;
        int eighths = v * 8 / top;
        if (eighths < 1) eighths = 1;
        if (eighths > 8) eighths = 8;
        tui_put_char(sf, r, r.x + 2 + x, gy, LS_TUI_TRACE(eighths),
                     TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));       /* the graph's own ink */
    }

    snprintf(buf, sizeof(buf), "%d", top);
    tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(buf), r.y + r.h - 3, buf,
                dim);
    tui_put_str(sf, r, r.x + 2, r.y + r.h - 3,
                ls_tr(s_traffic_len >= gw ? "2 min" : "since opening"), dim);
}

typedef struct { float key; int8_t slot; bool alarm; } order_t;
EXT_RAM_BSS_ATTR static order_t s_order[ADSB_MAX_TRACKED];

static int list_order(int *slots, int64_t now)
{
    order_t *o = s_order;
    int n = 0;
    double rx_lat = 0, rx_lon = 0;
    const bool have_rx = s_sort == SORT_NEAREST && radar_center(&rx_lat, &rx_lon, NULL);
    for (int s = 0; s < ADSB_MAX_TRACKED; s++) {
        const adsb_aircraft_t *a = shown(s, now);
        if (!a || !a->active) continue;
        float key = 1e30f;
        if (s_sort == SORT_NEAREST && have_rx && a->pos_valid) {
            double brg = 0, nm = 0;
            bearing_range_nm(rx_lat, rx_lon, a->lat, a->lon, &brg, &nm);
            key = (float)nm;
        } else if (s_sort == SORT_LOWEST && a->altitude_valid) {
            key = (float)a->altitude;
        }
        o[n++] = (order_t){ key, (int8_t)s, s_sort != SORT_TABLE && emergency_word(s, now) != NULL };
    }
    for (int i = 1; i < n; i++) {
        const order_t v = o[i];
        int j = i - 1;
        while (j >= 0 && (o[j].alarm < v.alarm || (o[j].alarm == v.alarm && o[j].key > v.key))) {
            o[j + 1] = o[j];
            j--;
        }
        o[j + 1] = v;
    }
    for (int i = 0; i < n; i++) slots[i] = o[i].slot;
    return n;
}

/* The row under a held finger becomes the aircraft chosen. */
static void choose(const int *order, int at)
{
    if (at >= 0) adsb_select_set_icao(adsb_state_key(adsb_state_get(order[at])));
}

static void select_step_shown(int dir)
{
    s_free = false;
    if (s_sort == SORT_TABLE && !adsb_filter_on()) {
        if (dir > 0) adsb_select_next(); else adsb_select_prev();
        return;
    }
    int slots[ADSB_MAX_TRACKED];
    const int n = list_order(slots, esp_timer_get_time());
    if (n == 0) return;
    const uint32_t cur = adsb_select_get_icao();
    int at = -1;
    for (int i = 0; i < n; i++)
        if (adsb_state_key(adsb_state_get(slots[i])) == cur) at = i;
    const int next = at < 0 ? (dir > 0 ? 0 : n - 1) : (at + dir + n) % n;
    adsb_select_set_icao(adsb_state_key(adsb_state_get(slots[next])));
}

/* The sky from the side, looking north: west on the left, east on the right,
   the ground at the bottom with you standing on it, and each aircraft at the
   height it reports with the way it came. A climb is a line that rises, an
   approach one that comes down to the ground. */
EXT_RAM_BSS_ATTR static radar_plot_t s_side_plot[ADSB_MAX_TRACKED];
static int s_nside;
static void draw_side(tui_surface *sf, tui_rect r, int64_t now)
{
    s_side_rect = tui_rect_make(0, -1, 0, 0);
    s_nside = 0;
    if (r.w < 24 || r.h < 6) return;
    double lat0 = 0, lon0 = 0, lon_sum = 0, far = 0;
    const bool here = !log_place(&lat0, &lon0) && radar_center(&lat0, &lon0, NULL);
    int n = 0, no_place = 0, top = 0;
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        const adsb_aircraft_t *a = shown(i, now);
        if (!a || !a->active || !a->altitude_valid) continue;
        if (!a->pos_valid) { no_place++; continue; }
        if (!n) { if (!here) { lat0 = a->lat; lon0 = a->lon; } }
        lon_sum += remainder(a->lon - lon0, 360.0);
        if (a->altitude > top) top = a->altitude;
        n++;
    }
    if (!n) return;
    if (!here) lon0 += lon_sum / n;
    const double nm_lon = 60.0 * cos(lat0 * 0.017453292519943295);
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        const adsb_aircraft_t *a = shown(i, now);
        if (a && a->active && a->altitude_valid && a->pos_valid) far = fmax(far, fabs(remainder(a->lon - lon0, 360.0) * nm_lon));
    }
    static const int TOPS[] = { 2000, 5000, 10000, 20000, 30000, 45000, 65000 };
    int ceil_ft = 65000;
    for (unsigned i = 0; i < sizeof(TOPS) / sizeof(TOPS[0]); i++) if (top <= TOPS[i]) { ceil_ft = TOPS[i]; break; }
    static const double FARS[] = { 1, 2, 5, 10, 20, 40, 60, 100, 150, 200, 300 };
    double reach = 300;
    for (unsigned i = 0; i < sizeof(FARS) / sizeof(FARS[0]); i++) if (far <= FARS[i]) { reach = FARS[i]; break; }

    tui_hline(sf, r, r.x, r.y, r.w, '-', FK_A(TUI_CYAN));
    fk_put(sf, r, r.x + 1, r.y, FK_B(TUI_CYAN), " %s ", r.w >= (no_place ? 58 : 44) ? "FROM THE SIDE, LOOKING NORTH" : "LOOKING NORTH");
    if (no_place && r.w >= 44) { char t[32]; snprintf(t, sizeof(t), " %d sent no place ", no_place); fk_right(sf, r, r.x + r.w - 1, r.y, LS_ATTR_DIM, t); }
    const tui_rect in = tui_rect_make(r.x + 5, r.y + 1, r.w - 6, r.h - 3);
    const int W = in.w * 2, H = in.h * 4;
    #define SX(lon) (int)lround(W / 2.0 + remainder((lon) - lon0, 360.0) * nm_lon * (W / 2.0 - 3) / reach)
    #define SY(ft) (int)lround((H - 2) - (double)((ft) < 0 ? 0 : (ft)) * (H - 5) / ceil_ft)
    for (int k = 1; k <= (in.h >= 8 ? 4 : 2); k++) {
        const int ft = ceil_ft * k / (in.h >= 8 ? 4 : 2), y = in.y + SY(ft) / 4;
        fk_put(sf, r, r.x, y, FK_A(TUI_BLUE), ceil_ft >= 10000 ? "%3dk" : "%4d", ceil_ft >= 10000 ? ft / 1000 : ft);
        for (int x = 0; x < in.w; x += 4) tui_put_char(sf, in, in.x + x, y, '.', LS_ATTR_FAINT);
    }
    const uint32_t chosen = adsb_select_get_icao();
    if (ls_ink_begin_braille(in)) {
        ls_ink_set_tint(0);
        EXT_RAM_BSS_ATTR static adsb_trail_pt_t trail[ADSB_TRAIL_N];
        for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
            const adsb_aircraft_t *a = shown(i, now);
            if (!a || !a->active || !a->altitude_valid || !a->pos_valid) continue;
            const bool on = adsb_state_key(a) == chosen, alarm = emergency_word(i, now) != NULL;
            const uint8_t c = alarm ? TUI_RED : a->altitude < 5000 ? TUI_YELLOW : a->altitude < 20000 ? TUI_GREEN : TUI_CYAN;
            const int x = SX(a->lon), y = SY(a->altitude), m = adsb_state_trail(i, trail, ADSB_TRAIL_N);
            int px = 0, py = 0; bool have = false;
            for (int k = 0; k < m; k++) {
                if (trail[k].altitude == ADSB_ALT_UNKNOWN) { have = false; continue; }
                const int qx = SX(trail[k].lon), qy = SY(trail[k].altitude);
                if (have) ls_ink_line(px, py, qx, qy, FK_A(c), 2, 0);
                px = qx; py = qy; have = true;
            }
            if (have) ls_ink_line(px, py, x, y, FK_A(c), 2, 0);
            /* The nose where it is going: across by its heading, up or down
               by its rate of climb. */
            const uint8_t at = FK_B(on ? TUI_WHITE : c);
            const double go = a->heading_valid ? sin(a->heading * 0.017453292519943295) : 0;
            const int vr = a->vert_rate_valid ? a->vert_rate : 0, up = vr > 200 ? 1 : vr < -200 ? -1 : 0;
            const int nx = (int)lround(go * 5), ny = -up * 2, fin = go >= 0 ? -1 : 1;
            for (int d = 0; d < 2; d++) ls_ink_line(x - nx, y - ny + d, x + nx, y + ny + d, at, 5, 0);
            ls_ink_line(x - nx, y - ny, x - nx + fin, y - ny - 3, at, 5, 0);
            if (alarm) ls_ink_ellipse(x, y, 9, 8, FK_B(TUI_RED), 4, -2);
            if (s_nside < ADSB_MAX_TRACKED) s_side_plot[s_nside++] = (radar_plot_t){ (int16_t)(in.x + x / 2), (int16_t)(in.y + y / 4), adsb_state_key(a) };
        }
        ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    }
    /* The one picked and one in trouble are always named, the rest where there is room. */
    fk_label_begin();
    for (int i = 0; i < s_nside; i++) fk_label_keep(s_side_plot[i].x - 2, s_side_plot[i].y, 5, 1);
    for (int pass = 0; pass < 3; pass++) for (int i = 0, k = 0; i < ADSB_MAX_TRACKED && k < s_nside; i++) {
        const adsb_aircraft_t *a = shown(i, now);
        if (!a || !a->active || !a->altitude_valid || !a->pos_valid) continue;
        const radar_plot_t *q = &s_side_plot[k++];
        const bool on = q->icao == chosen, alarm = emergency_word(i, now) != NULL;
        if (pass != (on ? 0 : alarm ? 1 : 2)) continue;
        char t[20];
        const int vr = a->vert_rate_valid ? a->vert_rate : 0;
        if (a->callsign[0]) snprintf(t, sizeof(t), "%.8s%s", a->callsign, vr > 200 ? " ^" : vr < -200 ? " v" : "");
        else snprintf(t, sizeof(t), "%06lX", (unsigned long)a->icao);
        fk_label(sf, in, q->x, q->y, 4, on ? TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT) : alarm ? FK_B(TUI_RED) : FK_A(TUI_WHITE), t, pass < 2);
    }
    /* The ground, with the distances along it. */
    const int gy = in.y + in.h;
    tui_hline(sf, r, in.x, gy, in.w, '=', FK_A(TUI_YELLOW));
    fk_put(sf, r, in.x + in.w / 2 - 1, gy, FK_B(here ? TUI_WHITE : TUI_YELLOW), here ? "/|\\" : " + ");
    char t[24];
    snprintf(t, sizeof(t), "%g nm", reach);
    fk_put(sf, r, in.x, gy + 1, FK_A(TUI_BLUE), "W %s", t);
    snprintf(t, sizeof(t), "%g nm E", reach);
    fk_right(sf, r, in.x + in.w, gy + 1, FK_A(TUI_BLUE), t);
    fk_put(sf, r, in.x + in.w / 2 - (here ? 1 : 6), gy + 1, here ? FK_B(TUI_WHITE) : FK_A(TUI_YELLOW), "%s", here ? "YOU" : "middle of them");
    #undef SX
    #undef SY
    s_side_rect = r;
}

static void action_key(tui_surface *sf, tui_rect box, const char *text, uint8_t hue)
{
    if (!ls_tui_is_square() && !ls_tui_compact()) {
        ls_key_face(sf, box, ls_tr(text), NULL, hue | TUI_BRIGHT, false, "tray");
        return;
    }
    const tui_rect face = tui_rect_make(box.x + 1, box.y + 1, box.w - 2, box.h - 2);
    ls_panel_box(sf, box, NULL, hue);
    ls_fill_dither(sf, face, LS_DITHER_LIGHT, hue);
    ls_dither_label(sf, face, (face.h - 1) / 2, ls_tr(text), TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
}

static void draw_list(tui_surface *sf, tui_rect area, int64_t now)
{
    const uint8_t frame  = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    const uint8_t head   = ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_CYAN));
    const uint8_t sel    = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT));
    const uint8_t body   = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const uint8_t stale = LS_ATTR_DIM;
    char buf[128];

    /* The list and the footer tile the pane exactly, and both are clamped
       into it. Without the clamp a pane shorter than the footer put the
       footer above the pane's own top - area.h - 3 goes negative - and
       tui_box drew its border on a row belonging to whatever was above.
       The renderer only pushes changed cells, so that border stayed there. */
    int foot_h = area.h < 4 ? 0 : 1;
    int list_hh = area.h - foot_h;
    if (list_hh < 0) list_hh = 0;

    int list_h = list_hh - 2;
    tui_rect list = tui_rect_make(area.x, area.y, area.w, list_hh);
    tui_box(sf, list, ls_tr("AIRCRAFT (* stale)"), frame);

    /* Two column sets, because one of them does not fit portrait. */

    const bool narrow = list.w < WIDE_COLS;

    tui_fill(sf, tui_rect_make(list.x + 1, list.y + 1, list.w - 2, 1), ' ', head);
    tui_put_str(sf, list, list.x + 2, list.y + 1,
                ls_tr(narrow ? "ICAO   CALLSIGN S    ALT  AGE"
                       : "ICAO   CALLSIGN S    ALT  SPD DIR  AGE  MSGS"),
                head);
    if (!narrow) tui_put_str(sf, list, list.x + 49, list.y + 1, "dB", head);

    int order[ADSB_MAX_TRACKED];
    const int ordered = list_order(order, now);
    const uint32_t sel_key = adsb_select_get_icao();
    int sel_index = -1;
    for (int i = 0; i < ordered; i++)
        if (adsb_state_key(adsb_state_get(order[i])) == sel_key) sel_index = i;
    int active = adsb_state_active_count();

    /* Keep the selection on screen without letting the list jump around: only
       scroll when the selection has actually left the window. */
    const int nvis = list_h - 1;
    if (nvis > 0 && ordered &&
        ls_slide_list(&s_drag, tui_rect_make(list.x + 1, list.y + 2, list.w - 2, nvis), 1,
                      &s_top, ordered, nvis, &sel_index)) { s_free = true; choose(order, sel_index); }
    if (!s_free) {
        if (sel_index < s_top) s_top = sel_index;
        if (sel_index >= s_top + nvis) s_top = sel_index - nvis + 1;
    }
    if (s_top > ordered - nvis) s_top = ordered - nvis;
    if (s_top < 0) s_top = 0;

    const char *banner = NULL;
    const adsb_aircraft_t *banner_ac = NULL;
    for (int i = 0; i < ordered && !banner; i++) {
        banner = emergency_word(order[i], now);
        if (banner) banner_ac = adsb_state_get(order[i]);
    }
    if (banner && list.w >= 30) {
        char who[10], alarm[40];
        if (banner_ac->callsign[0]) snprintf(who, sizeof(who), "%.8s", banner_ac->callsign);
        else snprintf(who, sizeof(who), "%06lX", (unsigned long)banner_ac->icao);
        snprintf(alarm, sizeof(alarm), " ! %s %s ", who, banner);
        const int title_end = list.x + 3 + (int)strlen(ls_tr("AIRCRAFT (* stale)")) + 1;
        const tui_rect edge = tui_rect_make(list.x + 1, list.y, list.w - 2, 1);
        tui_put_str(sf, edge, title_end + 1, list.y, alarm, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED));
    }

    int row = 0;
    for (int k = 0; k < ordered && row < nvis; k++) {
        const int slot = order[k];
        const adsb_aircraft_t *a = adsb_state_get(slot);
        /* k, not a count of rows drawn: sel_index and s_top are positions
           in order[], and adsb_age (its own task) can drop one after it. */
        if (!a || !a->active || k < s_top) continue;

        int age = (int)((now - a->last_seen_us) / 1000000);
        if (age < 0) age = 0;
        char call[10];
        snprintf(call, sizeof(call), "%.8s", a->callsign[0] ? a->callsign : "-");
        char alt[12], speed[12], hdg[12];
        if (grounded(a, now)) strcpy(alt, "GROUND");
        else if (a->altitude_valid) snprintf(alt, sizeof(alt), "%d%s", a->altitude,
            now - a->altitude_ts_us > ADSB_FIELD_STALE_US ? "*" : "");
        else strcpy(alt, "?");
        if (a->velocity_valid) snprintf(speed, sizeof(speed), "%d%s", a->velocity,
            now - a->velocity_ts_us > ADSB_FIELD_STALE_US ? "*" : "");
        else strcpy(speed, "?");
        if (a->heading_valid) snprintf(hdg, sizeof(hdg), "%d%s", a->heading,
            now - a->heading_ts_us > ADSB_FIELD_STALE_US ? "*" : "");
        else strcpy(hdg, "?");
        if (narrow)
            LS_SNPRINTF(t_scr_adsb_06lx_8s_1s_6s, buf, sizeof(buf), "%06lX %-8s %.1s %6s %4d",
                     (unsigned long)a->icao, call, adsb_state_source_label(a, now), alt, age);
        else
            LS_SNPRINTF(t_scr_adsb_06lx_8s_1s_6s_2, buf, sizeof(buf), "%06lX %-8s %.1s %6s %4s %3s %4d %5lu",
                     (unsigned long)a->icao, call, adsb_state_source_label(a, now), alt, speed,
                     hdg, age, (unsigned long)a->msg_count);
        const bool alarm = emergency_word(slot, now) != NULL;
        uint8_t at = (k == sel_index) ? (alarm ? TUI_ATTR(TUI_BLACK, TUI_RED | TUI_BRIGHT) : sel)
                   : alarm                   ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED)
                   : a->pos_valid            ? body : stale;
        tui_put_str(sf, list, list.x + 2, list.y + 2 + row, buf, at);
        if (!narrow) {
            const int b = a->source_seen_us[ADSB_BY_UAT] > a->source_seen_us[ADSB_BY_1090];
            if (a->level_kind[b]) snprintf(buf, sizeof(buf), " %4d", (a->level10[b] - 5) / 10);
            else snprintf(buf, sizeof(buf), "    -");
            tui_put_str(sf, list, list.x + 46, list.y + 2 + row, buf, at);
        }
        if (s_rows < ADSB_MAX_TRACKED) s_row_icao[s_rows++] = adsb_state_key(a);
        row++;
    }
    if (ordered > nvis && nvis > 0) {
        snprintf(buf, sizeof(buf), " %d-%d of %d ", s_top + 1, s_top + row, ordered);
        tui_put_str(sf, list, list.x + list.w - 2 - (int)strlen(buf), list.y + list.h - 1, buf, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    }
    /* What the aircraft leave of the list is their picture from the side. */
    const int used = 2 + row, left = list.h - 1 - used;
    if (ordered && row == ordered && left >= 7) draw_side(sf, tui_rect_make(list.x + 1, list.y + used + (left > 9), list.w - 2, left - (left > 9)), now);
    int how_y = list.y + 5;
    const int hidden = adsb_filter_hidden(now);
    if (active && !ordered && list.h >= 8) {
        snprintf(buf, sizeof(buf), ls_tr("The filter hides all %d aircraft."), active);
        tui_put_str(sf, list, list.x + 2, list.y + 3, buf, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        const int key_h = ls_tui_compact() ? 3 : ls_tray_grid(list.w, list.h).key;
        s_all_key = tui_rect_make(list.x + 2, list.y + 4, list.w - 4 < 24 ? list.w - 4 : 24, key_h);
        action_key(sf, s_all_key, "SHOW ALL", TUI_YELLOW);
    }
    if (!active) {
        /* No dongle: say so plainly, with the tap onto the LoRa chip where
           it hears Mode S (the LR2021), instead of the receiver's word. */
        if (!ls_rsel_sdr_missing_draw(sf, list, list.x + 2, list.y + 3, list.w - 4, 2,
                                      LS_RSEL_ADSB, NULL)) {
            const char *st = adsb_receiver_status();
            /* "radio busy: retrying" named nobody and offered nothing: it
               retried forever while another app kept the dongle. */
            const bool held = (strstr(st, "busy") && strncmp(st, "decoder", 7)) ||
                              strstr(st, "requested elsewhere");
            char who[24] = "";
            if (held && ls_radios_holder) {
                static const char *const ids[2] = { LS_RADIO_ENDPOINT_RTL_USB, LS_RADIO_ENDPOINT_HACKRF_USB };
                for (int i = 0; i < 2 && !who[0]; i++)
                    if (!ls_radios_holder(ids[i], who, sizeof(who))) who[0] = 0;
            }
            if (who[0]) snprintf(buf, sizeof(buf), "%.20s has the radio: waiting", who);
            else snprintf(buf, sizeof(buf), "%s", st);
            tui_put_str(sf, list, list.x + 2, list.y + 3, buf,
                        held ? ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)) : stale);
            if (held && ls_radios_open && list.h >= 16 && list.w >= 34) {
                char t[40];
                if (who[0]) snprintf(t, sizeof(t), " RADIOS: STOP %.12s  x ", who);
                else snprintf(t, sizeof(t), " RADIOS: who has it  x ");
                const tui_rect b = tui_rect_make(list.x + 2, list.y + 5, (int)strlen(t) + 2, 3);
                tui_box(sf, b, NULL, TUI_ATTR(TUI_YELLOW, TUI_BLACK));
                tui_put_str(sf, b, b.x + 1, b.y + 1, t, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
                s_radios_key = b;
                how_y = list.y + 9;
            }
        }
        /* An empty list, with room: what will fill it and how to help. */
        static const char *const HOW[] = {
            "Aircraft show here as heard on 1090 MHz;",
            "the map plots the ones that send a position.",
            "",
            "Hear further: a vertical antenna 6.9 cm long,",
            "as high and as clear of walls as it can go.",
        };
        /* The same, for a list the width of a square face. */
        static const char *const HOW_NARROW[] = {
            "Aircraft show here as heard on 1090 MHz;",
            "the map plots those that send a place.",
            "",
            "Hear further: a 6.9 cm vertical antenna,",
            "high up and clear of walls.",
        };
        const char *const *how = list.w < 50 ? HOW_NARROW : HOW;
        for (int i = 0; i < (int)(sizeof(HOW) / sizeof(HOW[0])) && how_y + i < list.y + list.h - 1; i++)
            tui_put_str(sf, list, list.x + 2, how_y + i, ls_tr(how[i]), TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }

    /* Under the list, one row: how many are heard, and the last minute of
       messages a second against its own peak. */
    if (!foot_h) return;
    const tui_rect foot = tui_rect_make(area.x, area.y + list_hh, area.w, foot_h);
    art_rows(sf, foot);
    const uint16_t *hist = perf_history_good();
    char right[32];
    const int bad = perf_get_crc_err();
    if (bad && foot.w >= 50) snprintf(right, sizeof(right), "%d msg/s  %d bad", perf_get_msgs_per_sec(), bad);
    else snprintf(right, sizeof(right), "%d msg/s", perf_get_msgs_per_sec());
    fk_right(sf, foot, foot.x + foot.w - 1, foot.y, FK_B(TUI_GREEN), right);
    const unsigned away = adsb_state_turned_away();
    char more[24] = "";
    if (away) snprintf(more, sizeof(more), "+%u no room ", away);
    const int foot_more = (int)strlen(more);
    if (away) fk_right(sf, foot, foot.x + foot.w - 2 - (int)strlen(right), foot.y, FK_B(TUI_RED), more);
    int x0 = foot.x + 1 + fk_put(sf, foot, foot.x + 1, foot.y, FK_B(TUI_YELLOW), ls_tr("%d heard"), active) + 2;
    if (hidden) x0 += fk_put(sf, foot, x0, foot.y, FK_B(TUI_MAGENTA), ls_tr("%d hidden"), hidden) + 2;
    const int w = foot.x + foot.w - 3 - (int)strlen(right) - foot_more - x0;
    uint16_t peak = 1;
    for (int i = 0; hist && i < 60; i++) if (hist[i] > peak) peak = hist[i];
    for (int x = 0; hist && x < w; x++) {
        unsigned bits = 0;
        for (int half = 0; half < 2; half++) {
            const uint16_t v = hist[(x * 2 + half) * 59 / (w * 2 - 1)];
            if (v) bits |= ls_braille_column(1u + (unsigned)v * 3u / peak, half);
        }
        ls_braille_put(sf, foot, x0 + x, foot.y, (int16_t)(0x2800 | (bits ? bits : ls_braille_dot(0, 0))), bits ? FK_B(TUI_GREEN) : LS_ATTR_FAINT);
    }
}

/* ------------------------------------------------------------- OPTIONS -- */

/* An SDR has a gain. The LR2021 has a gain step, saved like the SDR's gain
   because it is the same setting on another scale, and the Mode S session's
   live tuning - boost, filter and detection threshold - which lasts as long
   as the session does: the next start is the part's defaults again. */

static double o_gain(const ls_opt_t *o) { (void)o; return lakeshark_adsb_gain_tenths() / 10.0; }
static void o_set_gain(const ls_opt_t *o, double db) { (void)o; lakeshark_adsb_set_gain((int)(db * 10.0 + 0.5)); }
/* The HackRF has no AGC: 0 is the driver's fixed 48 dB. */
static void o_show_hackrf_gain(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const int t = lakeshark_adsb_gain_tenths();
    if (t <= 0) snprintf(out, n, "48 dB");
    else snprintf(out, n, "%d dB", (t + 5) / 10);
}
static void o_show_gain(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const int t = lakeshark_adsb_gain_tenths();
    if (t <= 0) snprintf(out, n, "AUTO");
    else snprintf(out, n, "%d.%d dB", t / 10, t % 10);
}

/* The step, from the same setting the receive task turns into one. */
static double o_step(const ls_opt_t *o)
{
    (void)o;
    const int t = lakeshark_adsb_gain_tenths();
    return t <= 0 ? 0 : adsb_lr_gain_step(t);
}
static void o_set_step(const ls_opt_t *o, double v)
{
    (void)o;
    const int step = (int)(v + 0.5);
    /* The lowest setting that comes back as this step. */
    lakeshark_adsb_set_gain(step <= 0 ? 0 : step * 496 / LS_LORA_MODES_GAIN_MAX);
}
static void o_show_step(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const int t = lakeshark_adsb_gain_tenths();
    if (t <= 0) snprintf(out, n, "AUTO (step %d)", LS_LORA_MODES_GAIN_MAX);
    else snprintf(out, n, "step %d", adsb_lr_gain_step(t));
}

/* The session's tuning, asked at most four times a second: the list reads
   it every frame, and the question waits on the socket the pump is using. */
static ls_lora_modes_tuning_t s_tuning;
static bool s_tuning_ok;
static int64_t s_tuning_us;
static const ls_lora_modes_tuning_t *tuning(void)
{
    const int64_t now = esp_timer_get_time();
    if (!s_tuning_us || now - s_tuning_us >= 250000 || now < s_tuning_us) {
        s_tuning_ok = ls_lora_modes_active() && ls_lora_modes_tuning(&s_tuning) == ESP_OK;
        s_tuning_us = now;
    }
    return s_tuning_ok ? &s_tuning : NULL;
}
static void tuned(void) { s_tuning_us = 0; }

static const char *o_live(const ls_opt_t *o)
{
    (void)o;
    return tuning() ? NULL : "Live: needs ADS-B running";
}

/* A level, so < and > step it and 7 does not turn into 0. */
static double o_boost(const ls_opt_t *o) { (void)o; const ls_lora_modes_tuning_t *t = tuning(); return t ? t->boost : 0; }
static void o_set_boost(const ls_opt_t *o, double v) { (void)o; ls_lora_modes_set_boost((int)(v + 0.5)); tuned(); }

static double o_bw(const ls_opt_t *o) { (void)o; const ls_lora_modes_tuning_t *t = tuning(); return t ? t->rx_bw_hz / 1000.0 : 0; }
static void o_set_bw(const ls_opt_t *o, double khz) { (void)o; ls_lora_modes_set_bw((uint32_t)(khz * 1000.0 + 0.5), NULL); tuned(); }
static void o_show_bw(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const ls_lora_modes_tuning_t *t = tuning();
    snprintf(out, n, "%.1f kHz", t ? t->rx_bw_hz / 1000.0 : 0.0);
}

static const char *const DETECT[] = { "AUTO", "FIXED" };
static int o_detect(const ls_opt_t *o) { (void)o; const ls_lora_modes_tuning_t *t = tuning(); return t && t->thresh_override; }
static void o_set_detect(const ls_opt_t *o, int fixed)
{
    (void)o;
    if (!fixed) { ls_lora_modes_set_threshold(0, true); tuned(); return; }
    /* Fixed at what the part is using now, so the change is only who
       decides; LEVEL then moves it. */
    int raw = 64;
    if (ls_lora_modes_read_threshold(&raw) != ESP_OK) raw = 64;
    ls_lora_modes_set_threshold(raw - 64, false);
    tuned();
}
static double o_level(const ls_opt_t *o) { (void)o; const ls_lora_modes_tuning_t *t = tuning(); return t ? t->thresh_level : 0; }
static void o_set_level(const ls_opt_t *o, double v) { (void)o; ls_lora_modes_set_threshold((int)(v < 0 ? v - 0.5 : v + 0.5), false); tuned(); }
static void o_show_level(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const ls_lora_modes_tuning_t *t = tuning();
    snprintf(out, n, "%d dB", t ? t->thresh_level : 0);
}
static const char *o_level_why(const ls_opt_t *o)
{
    const char *why = o_live(o);
    if (why) return why;
    return s_tuning.thresh_override ? NULL : "Set DETECTION to FIXED";
}

static const ls_opt_t OPT_ADSB[] = {
    { .label = "GAIN", .kind = LS_OPT_NUMBER, .radios = (LS_OPT_RADIO(LS_RSEL_SDR_RTL) | LS_OPT_RADIO(LS_RSEL_ADSB_DUAL)), .num = o_gain,
      .set_num = o_set_gain, .lo = 0, .hi = 49.6, .unit = "dB, 0 is automatic", .show = o_show_gain },
    { .label = "GAIN", .kind = LS_OPT_LEVEL, .radios = LS_OPT_RADIO(LS_RSEL_SDR_HACKRF), .num = o_gain,
      .set_num = o_set_gain, .lo = 0, .hi = 113, .step = 2,
      .unit = "dB, LNA + VGA, amp above 102; 0 is 48", .show = o_show_hackrf_gain },
    LS_RFFE_MENUS,
    { .label = "GAIN STEP", .kind = LS_OPT_NUMBER, .radios = (LS_OPT_LORA | LS_OPT_RADIO(LS_RSEL_ADSB_DUAL)), .num = o_step, .set_num = o_set_step,
      .lo = 0, .hi = LS_LORA_MODES_GAIN_MAX, .unit = "1 to 13, 0 is automatic (13)", .show = o_show_step },
    { .label = "BOOST", .kind = LS_OPT_LEVEL, .radios = (LS_OPT_LORA | LS_OPT_RADIO(LS_RSEL_ADSB_DUAL)), .num = o_boost, .set_num = o_set_boost,
      .lo = 0, .hi = 7, .step = 1, .unit = "receive boost, 0 to 7", .why_not = o_live },
    { .label = "RX BANDWIDTH", .kind = LS_OPT_NUMBER, .radios = (LS_OPT_LORA | LS_OPT_RADIO(LS_RSEL_ADSB_DUAL)), .num = o_bw, .set_num = o_set_bw,
      .lo = 500, .hi = 3100, .unit = "kHz, nearest of 513 to 3077", .show = o_show_bw, .why_not = o_live },
    { .label = "DETECTION", .kind = LS_OPT_CYCLE, .radios = (LS_OPT_LORA | LS_OPT_RADIO(LS_RSEL_ADSB_DUAL)), .names = DETECT, .n = 2,
      .get = o_detect, .set = o_set_detect, .why_not = o_live },
    { .label = "DETECT LEVEL", .kind = LS_OPT_NUMBER, .radios = (LS_OPT_LORA | LS_OPT_RADIO(LS_RSEL_ADSB_DUAL)), .num = o_level, .set_num = o_set_level,
      .lo = -64, .hi = 63, .unit = "dB, -64 to 63", .show = o_show_level, .why_not = o_level_why },
};
static const ls_opt_ctx_t CTX_RX = { .name = "RECEIVER", .job = LS_RSEL_ADSB, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_ADSB) };

/* DISPLAY: what V, F and +/- do on the screen. */
static const char *const VIEW[] = { "LIST + MAP", "MAP ONLY", "FROM THE SIDE" };
static int o_view(const ls_opt_t *o) { (void)o; return s_side ? 2 : s_radar_only; }
static void o_set_view(const ls_opt_t *o, int v) { (void)o; s_radar_only = v == 1; s_side = v == 2; s_detail = false; }
static int o_follow(const ls_opt_t *o) { (void)o; return (int)follow_mode(); }
static void o_set_follow(const ls_opt_t *o, int v) { (void)o; follow_set((ls_follow_mode_t)v); }
/* The same step as ZOOM+ and ZOOM-, so under a picked zoom it is a step
   from the fit and FOLLOW keeps going. */
static double o_zoom(const ls_opt_t *o) { (void)o; return ls_map_zoom(); }
static void o_set_zoom(const ls_opt_t *o, double v) { (void)o; zoom_by((int)(v + 0.5) - ls_map_zoom()); }
static void o_show_zoom(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    if (!s_follow.picked || !ls_follow_picks_zoom(follow_mode())) snprintf(out, n, "%d", ls_map_zoom());
    else if (s_follow.bias) snprintf(out, n, "%d FIT%+d", ls_map_zoom(), s_follow.bias);
    else snprintf(out, n, "%d FIT", ls_map_zoom());
}
static const char *const SORT[] = { "TABLE", "NEAREST", "LOWEST" };
static int o_sort(const ls_opt_t *o) { (void)o; return s_sort; }
static void o_set_sort(const ls_opt_t *o, int v) { (void)o; s_sort = v >= 0 && v < SORT_N ? v : SORT_TABLE; s_top = 0; s_free = false; }
/* FILTER: which aircraft the pages show. The table keeps all of them. */
static const char *const F_KIND[ADSB_KIND_N] = { "ALL", "HELICOPTERS", "LIGHT, GLIDERS", "AIRLINERS" };
static const char *const F_HIGH[] = { "ALL", "BELOW 1,000 FT", "BELOW 3,000 FT", "BELOW 10,000 FT", "ABOVE 10,000 FT", "ABOVE 25,000 FT" };
static const int16_t F_FT[] = { 0, -1000, -3000, -10000, 10000, 25000 };
static const uint8_t F_FAR[] = { 0, 3, 5, 10, 25, 50, 100 };
static const char *const F_BY[] = { "ALL", "1090 MHZ", "978 MHZ", "ACARS, VDL2" };
enum { F_ROWS_KIND, F_ROWS_HIGH, F_ROWS_FAR, F_ROWS_BY, F_ROWS_AIR, F_ROWS_PLACE };
static double f_far_nm(int v) { return F_FAR[v] * (ls_units_imperial() ? 1609.344 : 1000.0) / 1852.0; }
static int o_filter(const ls_opt_t *o)
{
    const adsb_filter_t *f = &adsb_filter;
    switch (o->arg) {
    case F_ROWS_KIND: return f->kind;
    case F_ROWS_HIGH:
        for (int i = 1; i < (int)(sizeof(F_FT) / sizeof(F_FT[0])); i++)
            if (F_FT[i] < 0 ? f->below_ft == -F_FT[i] : f->above_ft == F_FT[i]) return i;
        return 0;
    case F_ROWS_FAR:
        for (int i = 1; i < (int)sizeof(F_FAR); i++) if (fabs(f_far_nm(i) - f->within_nm) < 0.05) return i;
        return 0;
    case F_ROWS_BY:   return f->source > 2 ? 3 : f->source;
    case F_ROWS_AIR:  return f->airborne;
    default:          return f->placed;
    }
}
static void o_set_filter(const ls_opt_t *o, int v)
{
    adsb_filter_t *f = &adsb_filter;
    switch (o->arg) {
    case F_ROWS_KIND: f->kind = (uint8_t)v; break;
    case F_ROWS_HIGH: f->below_ft = F_FT[v] < 0 ? -F_FT[v] : 0; f->above_ft = F_FT[v] > 0 ? F_FT[v] : 0; break;
    case F_ROWS_FAR:  f->within_nm = (float)f_far_nm(v); break;
    case F_ROWS_BY:   f->source = (uint8_t)(v == 3 ? 1 << ADSB_BY_VDL2 | 1 << ADSB_BY_ACARS : v); break;
    case F_ROWS_AIR:  f->airborne = v != 0; break;
    default:          f->placed = v != 0; break;
    }
    s_top = 0; s_free = false;
}
/* The same ranges in both units: only one row is in the list. */
static const char *const F_FAR_MI[] = { "ALL", "3 MI", "5 MI", "10 MI", "25 MI", "50 MI", "100 MI" };
static const char *const F_FAR_KM[] = { "ALL", "3 KM", "5 KM", "10 KM", "25 KM", "50 KM", "100 KM" };
static bool o_filter_other(const ls_opt_t *o) { return o->names == (ls_units_imperial() ? F_FAR_KM : F_FAR_MI); }
static const char *o_filter_far_why(const ls_opt_t *o) { (void)o; double a, b; return adsb_state_here(&a, &b) ? NULL : "set your place first"; }
static void o_show_all(const ls_opt_t *o) { (void)o; show_all(); }
static void o_show_hidden(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    snprintf(out, n, "%d hidden", adsb_filter_hidden(esp_timer_get_time()));
}
static const char *o_show_all_why(const ls_opt_t *o) { (void)o; return adsb_filter_on() ? NULL : "all show already"; }
static const ls_opt_t OPT_FILTER[] = {
    { .label = "KIND", .kind = LS_OPT_CYCLE, .arg = F_ROWS_KIND, .names = F_KIND, .n = ADSB_KIND_N, .step = 1, .get = o_filter, .set = o_set_filter },
    { .label = "HEIGHT", .kind = LS_OPT_CYCLE, .arg = F_ROWS_HIGH, .names = F_HIGH, .n = sizeof(F_FT) / sizeof(F_FT[0]), .step = 1, .get = o_filter, .set = o_set_filter },
#define WITHIN(w) { .label = "WITHIN", .kind = LS_OPT_CYCLE, .arg = F_ROWS_FAR, .names = (w), .n = sizeof(F_FAR), .step = 1, \
      .get = o_filter, .set = o_set_filter, .why_not = o_filter_far_why }
    WITHIN(F_FAR_MI), WITHIN(F_FAR_KM),
#undef WITHIN
    { .label = "HEARD ON", .kind = LS_OPT_CYCLE, .arg = F_ROWS_BY, .names = F_BY, .n = 4, .step = 1, .get = o_filter, .set = o_set_filter },
    { .label = "ONLY FLYING", .kind = LS_OPT_TOGGLE, .arg = F_ROWS_AIR, .get = o_filter, .set = o_set_filter },
    { .label = "WITH PLACE", .kind = LS_OPT_TOGGLE, .arg = F_ROWS_PLACE, .get = o_filter, .set = o_set_filter },
    { .label = "SHOW ALL", .kind = LS_OPT_ACTION, .act = o_show_all, .show = o_show_hidden, .why_not = o_show_all_why },
};
static const ls_opt_ctx_t CTX_FILTER = { .name = "FILTER", .job = -1, .radio = LS_RSEL_NONE, .page_has = o_filter_other, LS_OPT_ROWS(OPT_FILTER) };

static const ls_opt_t OPT_DISPLAY[] = {
    { .label = "VIEW", .kind = LS_OPT_CYCLE, .names = VIEW, .n = 3, .get = o_view, .set = o_set_view },
    { .label = "FOLLOW", .kind = LS_OPT_CYCLE, .names = ls_follow_names, .n = LS_FOLLOW_MODES,
      .get = o_follow, .set = o_set_follow },
    { .label = "MAP ZOOM", .kind = LS_OPT_LEVEL, .num = o_zoom, .set_num = o_set_zoom,
      .lo = 0, .hi = 22, .step = 1, .unit = "tile zoom, 0 to 22", .show = o_show_zoom },
    { .label = "SORT", .kind = LS_OPT_CYCLE, .names = SORT, .n = SORT_N, .get = o_sort, .set = o_set_sort },
};
static bool o_page_has(const ls_opt_t *o);
static const ls_opt_ctx_t CTX_DISPLAY = { .page_has = o_page_has, .name = "DISPLAY", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_DISPLAY) };

static void o_quality(const ls_opt_t *o, char *out, size_t n)
{
    static EXT_RAM_BSS_ATTR adsb_chip_diag_t d;
    if (o->arg == 0) snprintf(out, n, "%s", adsb_receiver_status());
    else if (o->arg == 1) snprintf(out, n, "%s", adsb_active_source_name());
    else if (adsb_active_source() == ADSB_SRC_LORA) {
        adsb_chip_diag_snapshot(&d);
        if (o->arg == 2) LS_SNPRINTF(t_scr_adsb_1f_trig_s_1f, out, n, "%.1f/%.1f",
                                  (double)d.trigger_per_s, (double)d.decoded_per_s);
        else LS_SNPRINTF(t_scr_adsb_lu_chips_lu_crc, out, n, "%lu chips %lu CRC %lu IO",
                      (unsigned long)d.bad_chips, (unsigned long)d.bad_crc,
                      (unsigned long)d.errors);
    } else if (o->arg == 2) snprintf(out, n, "%d/%d",
                                    perf_get_bursts_per_sec(), perf_get_msgs_per_sec());
    else snprintf(out, n, "%d ok %d CRC", perf_get_crc_good(), perf_get_crc_err());
}
static void o_reset_quality(const ls_opt_t *o)
{
    (void)o;
    adsb_chip_diag_reset();
    perf_init();
}
static const ls_opt_t OPT_QUALITY[] = {
    { .label = "STATUS", .kind = LS_OPT_ACTION, .show = o_quality, .arg = 0 },
    { .label = "SOURCE", .kind = LS_OPT_ACTION, .show = o_quality, .arg = 1 },
    { .label = "PER SECOND", .kind = LS_OPT_ACTION, .show = o_quality, .arg = 2 },
    { .label = "GOOD / BAD", .kind = LS_OPT_ACTION, .show = o_quality, .arg = 3 },
    { .label = "RESET QUALITY", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = o_reset_quality },
};
static const ls_opt_ctx_t CTX_QUALITY = { .name = "QUALITY", .job = -1,
    .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_QUALITY) };

static void o_weather(const ls_opt_t *o)
{
    (void)o;
    s_weather = true;
    s_weather_line = 0;
    s_detail = false;
}

static void o_uat_quality(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    uat_stats_t stats;
    adsb_uat_stats(&stats);
    LS_SNPRINTF(t_scr_adsb_lu_dn_lu_up, out, n, "%luD %luU %luE", (unsigned long)(stats.short_frames + stats.long_frames),
        (unsigned long)stats.uplink_frames, (unsigned long)stats.bad_frames);
}
static const ls_opt_t OPT_WEATHER[] = {
    { .label = "TEXT PRODUCTS", .kind = LS_OPT_ACTION, .act = o_weather, .leaves = true },
    { .label = "UAT FRAMES", .kind = LS_OPT_ACTION, .show = o_uat_quality },
};
static const ls_opt_ctx_t CTX_WEATHER = { .name = "FIS-B WEATHER", .job = -1,
    .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_WEATHER) };

static void o_flights(const ls_opt_t *o)
{
    s_log = true; s_detail = s_weather = false;
    if (o->arg) flights_save();
}
static void o_flights_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%d kept", s_fl_n); }

/* ------------------------------------------------------------ air log --- */

/* Every frame with its time, on the card, and the log back through the same
   decoder. While one plays, everything on this screen is that log's. */
#define LOGS_MAX 40
static EXT_RAM_BSS_ATTR char s_logs[LOGS_MAX][40];
static int s_logs_n;
static tui_rect s_rp_skip, s_rp_live;
static const ls_opt_ctx_t CTX_ADSB;
static bool hit(tui_rect r, int col, int row);

static void size_word(char *out, size_t n, unsigned long bytes)
{
    if (bytes < 1048576) snprintf(out, n, "%lu KB", (bytes + 1023) / 1024);
    else snprintf(out, n, "%.1f MB", bytes / 1048576.0);
}

/* Newest first: the names are dates, or numbers while the clock was not set. */
static int logs_order(const void *a, const void *b) { return strcmp((const char *)b, (const char *)a); }

static void replay_pick(int i)
{
    char path[96];
    if (i < 0 || i >= s_logs_n) return;
    snprintf(path, sizeof(path), LS_ADSB_LOG_DIR "/%s", s_logs[i]);
    if (!adsb_replay_start(path)) return;
    ls_opt_close();                      /* the log is on the page */
    s_log_centered = false;
    ls_follow_reset(&s_follow);
    s_log = s_detail = s_weather = s_free = false;
    s_top = 0;
}


static void o_replay(const ls_opt_t *o)
{
    (void)o;
    s_logs_n = 0;
    DIR *d = opendir(LS_ADSB_LOG_DIR);
    const struct dirent *e;
    while (d && (e = readdir(d)) != NULL) {
        const size_t n = strlen(e->d_name);
        if (n < 9 || n >= sizeof(s_logs[0]) || strncmp(e->d_name, "air_", 4) || strcmp(e->d_name + n - 4, ".log")) continue;
        /* FAT often returns the oldest entries first. Keep the newest
           names even on a card that holds more than the picker can show. */
        int at = s_logs_n;
        if (at < LOGS_MAX) s_logs_n++;
        else {
            at = 0;
            for (int j = 1; j < LOGS_MAX; j++) if (strcmp(s_logs[j], s_logs[at]) < 0) at = j;
            if (strcmp(e->d_name, s_logs[at]) <= 0) continue;
        }
        memcpy(s_logs[at], e->d_name, n + 1);
    }
    if (d) closedir(d);
    qsort(s_logs, s_logs_n, sizeof(s_logs[0]), logs_order);
    ls_picker_open("PLAY AN AIR LOG", replay_pick);
    for (int i = 0; i < s_logs_n; i++) {
        char path[96], size[24] = "";
        struct stat st;
        snprintf(path, sizeof(path), LS_ADSB_LOG_DIR "/%s", s_logs[i]);
        if (!stat(path, &st)) size_word(size, sizeof(size), (unsigned long)st.st_size);
        ls_picker_add(s_logs[i], size);
    }
    if (!s_logs_n) ls_picker_empty_reason("no air log on the card yet");
}
static const char *o_replay_why(const ls_opt_t *o)
{
    (void)o;
    air_tape_status_t t;
    air_tape_status(&t);
    if (adsb_replay_wanted() || adsb_state_replay()) return "one is playing";
    return t.wanted ? "recording is on" : t.open ? "finishing the log" : NULL;
}

static int o_tape(const ls_opt_t *o) { (void)o; air_tape_status_t t; air_tape_status(&t); return t.wanted; }
static void o_set_tape(const ls_opt_t *o, int v) { (void)o; air_tape_want(v != 0); }
static const char *o_tape_why(const ls_opt_t *o) { (void)o; return adsb_state_replay() || adsb_replay_wanted() ? "a log is playing" : NULL; }
static void o_tape_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    air_tape_status_t t;
    char size[24];
    air_tape_status(&t);
    size_word(size, sizeof(size), t.bytes);
    if (t.trouble) snprintf(out, n, "%s", t.trouble);
    else if (!t.wanted) snprintf(out, n, "OFF");
    else if (t.dropped) snprintf(out, n, "ON %lu, %lu LOST", (unsigned long)t.frames, (unsigned long)t.dropped);
    else snprintf(out, n, "ON %lu frames %s", (unsigned long)t.frames, size);
}
static const ls_opt_t OPT_AIRLOG[] = {
    { .label = "RECORD", .kind = LS_OPT_TOGGLE, .get = o_tape, .set = o_set_tape, .show = o_tape_show, .why_not = o_tape_why },
    { .label = "PLAY A LOG", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .act = o_replay, .why_not = o_replay_why },
};
static const ls_opt_ctx_t CTX_AIRLOG = { .name = "AIR LOG", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_AIRLOG) };

/* On top of every face of this screen while a log plays: which moment this is,
   how far in, and the way back to the air. Takes its rows from `area`. */
static void replay_strip(tui_surface *sf, tui_rect *area)
{
    s_rp_skip = s_rp_live = tui_rect_make(0, -1, 0, 0);
    const bool playing = adsb_replay_wanted() || adsb_state_replay();
    air_replay_status_t r;
    char when[40], left[24];
    air_replay_status(&r);
    if (!playing) {
        if (r.failed_until_us > esp_timer_get_time()) {
            tui_put_str(sf, *area, area->x + 1, area->y, ls_tr(" AIR LOG: no readable frames "), TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
            area->y++; area->h--;
        }
        return;
    }
    const time_t at = (time_t)r.unix_s;
    struct tm tm;
    if (r.unix_s > 0 && gmtime_r(&at, &tm)) strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%SZ", &tm);
    else snprintf(when, sizeof(when), "%.32s", r.name);
    const uint32_t togo = r.all_ms > r.at_ms ? (r.all_ms - r.at_ms) / 1000 : 0;
    if (r.ended) snprintf(left, sizeof(left), "ended");
    else snprintf(left, sizeof(left), "%lu:%02lu left", (unsigned long)(togo / 60), (unsigned long)(togo % 60));
    const uint8_t loud = TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT), ink = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    if (ls_tui_compact()) {
        const ls_btn_t skip = { .label = "+1 MIN" }, live = { .label = "BACK TO LIVE" };
        const tui_rect row = tui_rect_make(area->x, area->y, area->w, 1);
        int x = row.x + row.w - ls_key1_width(&live);
        s_rp_live = tui_rect_make(x, row.y, ls_key1_draw(sf, row, x, row.y, &live, false), 1);
        x -= ls_key1_width(&skip) + 1;
        if (!r.ended) s_rp_skip = tui_rect_make(x, row.y, ls_key1_draw(sf, row, x, row.y, &skip, false), 1);
        const tui_rect text = tui_rect_make(row.x, row.y, x - row.x - 1, 1);
        tui_put_str(sf, text, text.x, row.y, " REPLAY ", loud);
        tui_put_str(sf, text, text.x + 9, row.y, when, ink);
        tui_put_str(sf, text, text.x + 11 + (int)strlen(when), row.y, left, LS_ATTR_DIM);
        area->y++; area->h--;
        return;
    }
    const int keys = 24, w = area->w - keys - 1;
    const tui_rect text = tui_rect_make(area->x, area->y, w, 4);
    tui_put_str(sf, text, text.x + 1, text.y, " REPLAY ", loud);
    tui_put_str(sf, text, text.x + 10, text.y, left, LS_ATTR_DIM);
    tui_put_str(sf, text, text.x + 1, text.y + 1, when, ink);
    const int full = w - 2, done = r.ended ? full : r.all_ms ? (int)((uint64_t)r.at_ms * full / r.all_ms) : 0;
    for (int x = 0; x < full; x++)
        tui_put_char(sf, text, text.x + 1 + x, text.y + 2, x < done ? '=' : x == done ? '>' : '-', x <= done ? ink : LS_ATTR_FAINT);
    snprintf(left, sizeof(left), "%lu frames", (unsigned long)r.frames);
    tui_put_str(sf, text, text.x + 1, text.y + 3, left, LS_ATTR_DIM);
    s_rp_live = tui_rect_make(area->x + area->w - 12, area->y, 12, 4);
    action_key(sf, s_rp_live, "LIVE", TUI_GREEN);
    if (!r.ended) {
        s_rp_skip = tui_rect_make(s_rp_live.x - 12, area->y, 11, 4);
        action_key(sf, s_rp_skip, "+1 MIN", TUI_CYAN);
    }
    area->y += 4; area->h -= 4;
}

static bool replay_touch(int col, int row)
{
    if (hit(s_rp_live, col, row)) { adsb_replay_stop(); return true; }
    if (hit(s_rp_skip, col, row)) { air_replay_skip(60000); return true; }
    return false;
}

static const ls_opt_t OPT_TOP[] = {
    { .label = "RECEIVER", .kind = LS_OPT_MENU, .sub = &CTX_RX },
    { .label = "VOICE", .kind = LS_OPT_MENU, .sub = &ls_voice_ctx_adsb },
    { .label = "DISPLAY", .kind = LS_OPT_MENU, .sub = &CTX_DISPLAY },
    { .label = "FILTER", .kind = LS_OPT_MENU, .sub = &CTX_FILTER },
    { .label = "QUALITY", .kind = LS_OPT_MENU, .sub = &CTX_QUALITY },
    { .label = "FIS-B WEATHER", .kind = LS_OPT_MENU, .sub = &CTX_WEATHER },
    { .label = "AIR LOG", .kind = LS_OPT_MENU, .sub = &CTX_AIRLOG },
    { .label = "FLIGHT LOG", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .act = o_flights, .show = o_flights_show },
    { .label = "SAVE FLIGHTS", .kind = LS_OPT_ACTION, .arg = 1, .act = o_flights, .show = o_flights_show },
};
static const ls_opt_ctx_t CTX_ADSB = {  .page_has = o_page_has, .name = "ADS-B", .job = LS_RSEL_ADSB, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_TOP) };

static void draw_weather(tui_surface *sf, tui_rect area, int64_t now)
{
    tui_box(sf, area, ls_tr("FIS-B TEXT"), TUI_ATTR(TUI_CYAN, TUI_BLACK));
    tui_rect inside = tui_rect_make(area.x + 1, area.y + 1, area.w - 2, area.h - 2);
    if (inside.w < 8 || inside.h < 2) return;
    bool have = false;
    for (int i = 0; i < UAT_WX_TEXT_SLOTS; i++) {
        int slot = (s_weather_slot + i) % UAT_WX_TEXT_SLOTS;
        if (uat_weather_text_get(slot, now, &s_weather_text)) {
            s_weather_slot = slot;
            have = true;
            break;
        }
    }
    if (!have) {
        tui_put_str(sf, inside, inside.x, inside.y, ls_tr("No fresh FIS-B text received"), LS_ATTR_DIM);
        tui_put_str(sf, inside, inside.x, inside.y + 1, adsb_receiver_status(), LS_ATTR_DIM);
        return;
    }
    char line[80];
    LS_SNPRINTF(t_scr_adsb_s_s_issued_s, line, sizeof(line), "%s %s issued %s / received %llds ago",
        s_weather_text.type, s_weather_text.location, s_weather_text.issued,
        (long long)((now - s_weather_text.received_us) / 1000000));
    tui_put_str(sf, inside, inside.x, inside.y, line, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    int width = inside.w < (int)sizeof(line) - 1 ? inside.w : (int)sizeof(line) - 1;
    const char *p = s_weather_text.text;
    for (int row = 0; *p && row < s_weather_line; row++) {
        int n = 0;
        while (*p && *p != '\n' && n++ < width) p++;
        if (*p == '\n') p++;
    }
    for (int row = 2; *p && row < inside.h; row++) {
        int n = 0;
        while (*p && *p != '\n' && n < width) line[n++] = *p++;
        if (*p == '\n') p++;
        line[n] = 0;
        tui_put_str(sf, inside, inside.x, inside.y + row, line, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
}

#if LS_TUI_HAS_COMPACT
/* In a desk window ADS-B is laid out as a desktop program (scr_adsb_desk.c),
   except while one of the handheld's own pages is up. */
static bool desk_layout(void)
{
    return ls_tui_compact() && !ls_adsb_desk_classic() && !s_detail && !s_weather && !s_radar_only && !s_log;
}
#endif

static bool key(ls_tk_t k, char ch);
static bool hit(tui_rect r, int col, int row);
/* ------------------------------------------------------ the square face --- */

/* Four views a sideways swipe goes through: the map over the list, the map, the
   list, and the flights heard since start-up. A tap on an aircraft opens its
   page and a drag moves the list. Heights and colours are the map's: yellow
   under 5,000 ft, green under 20,000, cyan above. */
enum { SQ_BOTH, SQ_MAP, SQ_LIST, SQ_LOG, SQ_VIEWS };
enum { SK_VIEW, SK_FOLLOW = 10, SK_IN, SK_OUT, SK_SORT, SK_HOME, SK_RADIO, SK_RADIOS, SK_PREV, SK_BACK, SK_NEXT, SK_SAVE, SK_CLEAR, SK_SIDE, SK_ALL };
static bool s_sq_list;
static ls_sq_key_t s_sq_key[5];
static int s_sq_n;
static tui_rect s_sq_bar, s_sq_fix, s_sq_home, s_sq_alarm;
static int s_sq_fix_id;
static uint32_t s_sq_alarm_icao;
static ls_drag_scroll_t s_log_drag;

static int sq_view(void) { return s_log ? SQ_LOG : s_radar_only ? SQ_MAP : s_sq_list ? SQ_LIST : SQ_BOTH; }
static void sq_go(int v)
{
    s_side = false;
    v = (v + SQ_VIEWS) % SQ_VIEWS;
    s_detail = s_weather = false;
    s_log = v == SQ_LOG;
    s_radar_only = v == SQ_MAP;
    s_sq_list = v == SQ_LIST;
}
static uint8_t alt_hue(bool known, int ft) { return !known ? TUI_WHITE : ft < 5000 ? TUI_YELLOW : ft < 20000 ? TUI_GREEN : TUI_CYAN; }

/* A rule with a word in its left edge and one in its right. */
static void sq_rule(tui_surface *sf, tui_rect r, const char *left, uint8_t lat, const char *right, uint8_t rat)
{
    char t[48];
    tui_hline(sf, r, r.x, r.y, r.w, '=', TUI_ATTR(TUI_CYAN, TUI_BLACK));
    if (left) { snprintf(t, sizeof(t), " %.40s ", left); tui_put_str(sf, r, r.x + 1, r.y, t, lat); }
    if (right && right[0]) {
        snprintf(t, sizeof(t), " %.40s ", right);
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), r.y, t, rat);
    }
}

static bool sq_alarm(tui_surface *sf, tui_rect r, int64_t now)
{
    for (int s = 0; s < ADSB_MAX_TRACKED; s++) {
        const adsb_aircraft_t *a = adsb_state_get(s);
        const char *word = a && a->active ? emergency_word(s, now) : NULL;
        if (!word) continue;
        char t[40];
        if (a->callsign[0]) snprintf(t, sizeof(t), " ! %.8s %s ", a->callsign, word);
        else snprintf(t, sizeof(t), " ! %06lX %s ", (unsigned long)a->icao, word);
        s_sq_alarm = tui_rect_make(r.x + r.w - 1 - (int)strlen(t), r.y, (int)strlen(t), 1);
        s_sq_alarm_icao = adsb_state_key(a);
        tui_put_str(sf, r, s_sq_alarm.x, r.y, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED));
        return true;
    }
    return false;
}

static void sq_map(tui_surface *sf, tui_rect r, int64_t now)
{
    const uint8_t val = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK), head = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    double lat = 0, lon = 0;
    bool live = false;
    char t[48], w[24] = "";
    const bool have = map_center(&lat, &lon, &live);
    const tui_rect body = tui_rect_make(r.x, r.y + 1, r.w, r.h - 1);
    const int hidden = adsb_filter_hidden(now);
    snprintf(t, sizeof(t), "%d %s", adsb_state_active_count() - hidden, ls_tr("AIRCRAFT"));
    if (hidden) snprintf(t + strlen(t), sizeof(t) - strlen(t), ", %d hidden", hidden);
    if (!have) {
        if (adsb_state_replay()) {
            sq_rule(sf, r, t, head, ls_tr("no recorded position"), LS_ATTR_DIM);
            (void)sq_alarm(sf, r, now);
            return;
        }
        sq_rule(sf, r, t, head, ls_tr("no place set"), LS_ATTR_DIM);
        (void)sq_alarm(sf, r, now);
        s_sq_fix = tui_rect_make(body.x + 1, body.y + (body.h - 5) / 2, body.w - 2, 5);
        s_sq_fix_id = SK_HOME;
        ls_sq_key(sf, s_sq_fix, "SET HOME", "from GPS or the map", TUI_GREEN, true);
        return;
    }
    const char *why;
    const int state = mini_map(sf, body, &lat, lon, &why);
    int fw, ft;
    ls_map_preview_frame(body, &fw, NULL, &ft);
    ls_sq_range(w, sizeof(w) - 5, 40075.016686 * cos(lat * M_PI / 180.0) * fw / (ldexp(1.0, ls_map_zoom()) * ft));
    memcpy(w + strlen(w), " wide", 6);
    sq_rule(sf, r, t, head, state == 2 ? w : ls_tr(state == 1 ? "loading map" : "no map"), val);
    (void)sq_alarm(sf, r, now);
    s_radar_rect = body;
}

/* The altitude an aircraft reported, newest at the right, on its own scale. */
static void sq_climb(tui_surface *sf, tui_rect r, const adsb_aircraft_t *a, uint8_t ink)
{
    int lo = INT_MAX, hi = INT_MIN;
    for (int i = 0; i < 32; i++) {
        const int v = a->alt_history[i];
        if (v == ALT_SENTINEL) continue;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    if (hi < lo) return;
    if (hi - lo < 300) { const int mid = (hi + lo) / 2; lo = mid - 150; hi = mid + 150; }
    for (int x = 0; x < r.w; x++) {
        uint8_t bits = 0;
        for (int h = 0; h < 2; h++) {
            const int i = 32 - 2 * r.w + 2 * x + h;
            const int v = i < 0 ? ALT_SENTINEL : a->alt_history[(a->alt_history_head + i) % 32];
            if (v != ALT_SENTINEL) bits |= ls_braille_dot((unsigned)((v - lo) * 3 / (hi - lo)), h);
        }
        if (bits) ls_braille_put(sf, r, r.x + x, r.y, (int16_t)(0x2800 | bits), ink);
    }
}

/* What the receiver decodes, a second a step, as green columns; what it heard
   and could not read rides over them as yellow dots on its own scale. */
static void sq_rate(tui_surface *sf, tui_rect r)
{
    const uint16_t *good = perf_history_good(), *heard = perf_history_bursts();
    char l[24], h[24];
    snprintf(l, sizeof(l), "%d %s", perf_get_msgs_per_sec(), ls_tr("messages/s"));
    snprintf(h, sizeof(h), "%d %s", perf_get_bursts_per_sec(), ls_tr("heard/s"));
    sq_rule(sf, r, l, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK), h, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    if (!good || !heard || r.h < 2) return;
    unsigned pg = 1, ph = 1;
    for (int i = 0; i < 60; i++) { if (good[i] > pg) pg = good[i]; if (heard[i] > ph) ph = heard[i]; }
    const unsigned dots = (unsigned)(r.h - 1) * 4;
    for (int x = 0; x < r.w; x++) {
        unsigned g[2], b[2];
        for (int k = 0; k < 2; k++) {
            const int i = (2 * x + k) * 60 / (2 * r.w);
            g[k] = good[i] ? 1 + good[i] * (dots - 1) / pg : 0;
            b[k] = heard[i] ? 1 + heard[i] * (dots - 1) / ph : 0;
        }
        for (int y = 0; y < r.h - 1; y++) {
            const unsigned base = (unsigned)(r.h - 2 - y) * 4;
            uint8_t bits = 0, mark = 0;
            for (int k = 0; k < 2; k++) {
                bits |= ls_braille_column(g[k] > base ? g[k] - base > 4 ? 4 : g[k] - base : 0, k);
                if (b[k] > base && b[k] <= base + 4) mark |= ls_braille_dot(b[k] - base - 1, k);
            }
            if (bits | mark)
                ls_braille_put(sf, r, r.x + x, r.y + 1 + y, (int16_t)(0x2800 | bits | mark),
                               TUI_ATTR((bits ? TUI_GREEN : TUI_YELLOW) | TUI_BRIGHT, TUI_BLACK));
        }
    }
}

/* The radio is missing, or with another app. */
static bool sq_no_radio(char *why, size_t n, bool *gone)
{
    const ls_rsel_sdr_state_t sdr = ls_rsel_sdr_missing(LS_RSEL_ADSB);
    const char *st = adsb_receiver_status();
    *gone = sdr == LS_RSEL_SDR_NONE || sdr == LS_RSEL_SDR_GONE;
    if (*gone) { snprintf(why, n, "%s", sdr == LS_RSEL_SDR_GONE ? "RTL-SDR DROPPED OFF" : "NO RTL-SDR"); return true; }
    if (!(strstr(st, "busy") && strncmp(st, "decoder", 7)) && !strstr(st, "requested elsewhere")) return false;
    char who[24] = "";
    if (ls_radios_holder) {
        static const char *const ids[2] = { LS_RADIO_ENDPOINT_RTL_USB, LS_RADIO_ENDPOINT_HACKRF_USB };
        for (int i = 0; i < 2 && !who[0]; i++) if (!ls_radios_holder(ids[i], who, sizeof(who))) who[0] = 0;
    }
    snprintf(why, n, who[0] ? "%.20s has the radio" : "another app has it", who);
    return ls_radios_open != NULL;
}

/* No aircraft: the one thing that would change that, over the message rate. */
static void sq_nobody(tui_surface *sf, tui_rect r)
{
    char why[48];
    bool gone;
    if (sq_no_radio(why, sizeof(why), &gone)) {
        if (s_sq_fix.h > 0) return;      /* SET HOME comes first */
        s_sq_fix = tui_rect_make(r.x + 1, r.y + r.h - 5, r.w - 2, 5);
        s_sq_fix_id = gone ? SK_RADIO : SK_RADIOS;
        ls_sq_key(sf, s_sq_fix, gone ? "PICK RADIO" : "RADIOS", gone && !strcmp(why, "NO RTL-SDR") ? ls_rsel_sdr_need(false) : why, TUI_GREEN, true);
        return;
    }
    sq_rate(sf, r);
    const char *st = adsb_receiver_status();
    if (!perf_get_bursts_per_sec() && r.h > 3)
        tui_put_str(sf, r, r.x + (r.w - (int)strlen(st)) / 2, r.y + r.h / 2, st, LS_ATTR_DIM);
}

static void sq_list(tui_surface *sf, tui_rect r, int64_t now)
{
    static const char DIR[8][3] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    static const char *const BY[SORT_N] = { "by arrival", "nearest first", "lowest first" };
    int order[ADSB_MAX_TRACKED];
    const int n = list_order(order, now);
    if (n) ls_open_key(sf, &r, "DETAILS", TUI_CYAN);
    const int show = (r.h - 1) / 2;
    const int hidden = adsb_filter_hidden(now);
    if (!n && hidden) {
        char h[24];
        snprintf(h, sizeof(h), "%d hidden", hidden);
        s_sq_fix = tui_rect_make(r.x + 1, r.y + r.h - 5, r.w - 2, 5);
        s_sq_fix_id = SK_ALL;
        ls_sq_key(sf, s_sq_fix, "SHOW ALL", h, TUI_YELLOW, true);
        return;
    }
    if (!n) { sq_nobody(sf, r); return; }
    double hl = 0, ho = 0;
    const bool here = radar_center(&hl, &ho, NULL);
    const uint32_t key = adsb_select_get_icao();
    int at = -1;
    for (int i = 0; i < n; i++) if (adsb_state_key(adsb_state_get(order[i])) == key) at = i;
    s_list_rect = r;
    if (ls_slide_list(&s_drag, tui_rect_make(r.x, r.y + 1, r.w, show * 2), 2, &s_top, n, show, &at)) { s_free = true; choose(order, at); }
    if (!s_free) {
        if (at >= 0 && at < s_top) s_top = at;
        if (at >= s_top + show) s_top = at - show + 1;
    }
    if (s_top > n - show) s_top = n - show;
    if (s_top < 0) s_top = 0;
    char t[40], u[24];
    if (n > show) snprintf(t, sizeof(t), "%d-%d of %d", s_top + 1, s_top + show, n);
    else snprintf(t, sizeof(t), "%d %s", n, ls_tr(adsb_state_replay() ? "recorded" : "in range"));
    if (hidden) snprintf(t + strlen(t), sizeof(t) - strlen(t), ", %d hidden", hidden);
    snprintf(u, sizeof(u), "%d messages/s", perf_get_msgs_per_sec());
    sq_rule(sf, r, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK), sq_view() == SQ_LIST ? ls_tr(BY[s_sort]) : u,
            TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    if (sq_view() == SQ_LIST) (void)sq_alarm(sf, r, now);
    for (int k = s_top, y = r.y + 1; k < n && k < s_top + show; k++, y += 2) {
        const adsb_aircraft_t *a = adsb_state_get(order[k]);
        if (!a || !a->active) continue;
        s_row_icao[s_rows++] = adsb_state_key(a);
        const bool sel = k == at, alarm = emergency_word(order[k], now) != NULL;
        const bool old = a->altitude_valid && now - a->altitude_ts_us > ADSB_FIELD_STALE_US;
        const uint8_t hue = alarm ? TUI_RED : alt_hue(a->altitude_valid, a->altitude);
        const uint8_t ink = TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK), dim = LS_ATTR_DIM;
        const uint8_t text = sel ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : ink;
        for (int j = 0; sel && j < 2; j++) tui_put_char(sf, r, r.x, y + j, '|', TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        if (a->callsign[0]) snprintf(t, sizeof(t), "%.8s", a->callsign);
        else snprintf(t, sizeof(t), "%06lX", (unsigned long)a->icao);
        tui_put_str(sf, r, r.x + 2, y, t, sel ? TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT) : ink);
        if (grounded(a, now)) snprintf(t, sizeof(t), "ground");
        else if (a->altitude_valid) snprintf(t, sizeof(t), "%d ft", a->altitude);
        else snprintf(t, sizeof(t), "-- ft");
        tui_put_str(sf, r, r.x + 20 - (int)strlen(t), y, t, old ? dim : text);
        const bool vs = a->vert_rate_valid && (a->vert_rate > 200 || a->vert_rate < -200);
        if (vs) tui_put_char(sf, r, r.x + 21, y, a->vert_rate > 0 ? '^' : 'v', ink);
        if (a->velocity_valid) {
            ls_sq_speed(t, sizeof(t), a->velocity * 1.852);
            tui_put_str(sf, r, r.x + 31 - (int)strlen(t), y, t, now - a->velocity_ts_us > ADSB_FIELD_STALE_US ? dim : text);
        }
        if (here && a->pos_valid) {
            double brg = 0, nm = 0;
            bearing_range_nm(hl, ho, a->lat, a->lon, &brg, &nm);
            ls_sq_range(t, 16, nm * 1.852);
            snprintf(t + strlen(t), 4, " %s", DIR[((int)(brg + 22.5) / 45) & 7]);
        } else snprintf(t, sizeof(t), "%s", ls_tr(a->pos_valid ? "no range" : "no place"));
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), y, t, a->pos_valid ? text : dim);
        /* Under it: who by number, which way, the climb, and how old. */
        snprintf(t, sizeof(t), "%06lX", (unsigned long)a->icao);
        tui_put_str(sf, r, r.x + 2, y + 1, t, dim);
        if (a->heading_valid) {
            snprintf(u, sizeof(u), "%s %s", ls_tr("flying"), DIR[((a->heading + 22) / 45) & 7]);
            tui_put_str(sf, r, r.x + 11, y + 1, u, dim);
        }
        sq_climb(sf, tui_rect_make(r.x + 22, y + 1, 14, 1), a, TUI_ATTR(hue, TUI_BLACK));
        int age = (int)((now - a->last_seen_us) / 1000000);
        snprintf(t, sizeof(t), "%ds", age < 0 ? 0 : age);
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), y + 1, t, age > 15 ? TUI_ATTR(TUI_YELLOW, TUI_BLACK) : dim);
    }
    const int used = 1 + (n < show ? n : show) * 2;
    if (r.h - used >= 4) sq_rate(sf, tui_rect_make(r.x, r.y + used, r.w, r.h - used));
}

/* Every flight heard since start-up, newest first: who, how high, how near, and
   under it a line for when it was in range, on one clock for the whole page. */
static void sq_log(tui_surface *sf, tui_rect r, int64_t now)
{
    char t[64], u[24];
    char why[48];
    bool gone;
    if (!s_fl_n) { sq_nobody(sf, r); return; }
    if (!s_sq_fix.h && !adsb_state_active_count() && r.h >= 8 && sq_no_radio(why, sizeof(why), &gone)) {
        sq_nobody(sf, r);
        r.h -= 5;
    }
    int order[FL_N];
    fl_order(order);
    const int show = (r.h - 1) / 2;
    s_list_rect = tui_rect_make(0, -1, 0, 0);
    ls_drag_scroll(&s_log_drag, r, 2, &s_fl_top, s_fl_n, show);
    if (s_fl_top > s_fl_n - show) s_fl_top = s_fl_n - show;
    if (s_fl_top < 0) s_fl_top = 0;
    int64_t from = now;
    for (int i = 0; i < s_fl_n; i++) if (s_fl[i].first_us < from) from = s_fl[i].first_us;
    const int64_t span = now - from > 60000000 ? now - from : 60000000;
    from = now - span;
    const int mins = (int)(span / 60000000);
    if (mins < 120) snprintf(u, sizeof(u), "last %d min", mins);
    else snprintf(u, sizeof(u), "last %d h %02d", mins / 60, mins % 60);
    snprintf(t, sizeof(t), "%d %s", s_fl_n, ls_tr("FLIGHTS"));
    const bool said = s_fl_say[0] && now - s_fl_said_us < 5000000;
    sq_rule(sf, r, said ? s_fl_say : t, TUI_ATTR((said ? TUI_YELLOW : TUI_CYAN) | TUI_BRIGHT, TUI_BLACK), said ? NULL : u,
            TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    for (int k = s_fl_top, y = r.y + 1; k < s_fl_n && k < s_fl_top + show; k++, y += 2) {
        const flight_t *x = &s_fl[order[k]];
        const uint8_t hue = alt_hue(x->alt, x->alt_hi);
        const bool live = now - x->last_us < 30000000;
        const uint8_t ink = TUI_ATTR(hue | (live ? TUI_BRIGHT : 0), TUI_BLACK);
        if (x->callsign[0]) snprintf(t, sizeof(t), "%.8s", x->callsign);
        else snprintf(t, sizeof(t), "%06lX", (unsigned long)x->icao);
        tui_put_str(sf, r, r.x + 1, y, t, ink);
        const time_t at = time(NULL) - (time_t)((now - x->last_us) / 1000000);
        struct tm tm;
        const int64_t ago = (now - x->last_us) / 60000000;
        if (live) snprintf(t, sizeof(t), "%s", ls_tr("in range"));
        else if (ago < 60) snprintf(t, sizeof(t), "%d min", ago ? (int)ago : 1);
        else if (at > 1700000000) {
            localtime_r(&at, &tm);
            snprintf(t, sizeof(t), "%d:%02d%c", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min, tm.tm_hour < 12 ? 'a' : 'p');
        } else snprintf(t, sizeof(t), "%d min", (int)((now - x->last_us) / 60000000));
        tui_put_str(sf, r, r.x + 11, y, t, live ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
        if (x->alt) {
            snprintf(t, sizeof(t), "%d ft", x->alt_hi);
            tui_put_str(sf, r, r.x + 30 - (int)strlen(t), y, t, ink);
        }
        if (x->placed) {
            ls_sq_range(t, sizeof(t), x->near_nm * 1.852);
            tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), y, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        }
        const int half = 2 * (r.w - 2);
        const int a = (int)((x->first_us - from) * (half - 1) / span), b = (int)((x->last_us - from) * (half - 1) / span);
        for (int c = 0; c < r.w - 2; c++) {
            uint8_t bits = 0;
            for (int h = 0; h < 2; h++) if (2 * c + h >= a && 2 * c + h <= b) bits |= ls_braille_dot(1, h) | ls_braille_dot(2, h);
            if (bits) ls_braille_put(sf, r, r.x + 1 + c, y + 1, (int16_t)(0x2800 | bits), ink);
        }
    }
    const int used = 1 + (s_fl_n < show ? s_fl_n : show) * 2;
    if (r.h - used >= 4) sq_rate(sf, tui_rect_make(r.x, r.y + used, r.w, r.h - used));
}

/* No radio and no place either: the key for each over the flights heard before,
   or the keys alone when there were none. */
static bool sq_bare(tui_surface *sf, tui_rect a, int64_t now)
{
    double lat, lon;
    char why[48];
    bool gone;
    if (adsb_state_active_count() || radar_center(&lat, &lon, NULL) || !sq_no_radio(why, sizeof(why), &gone)) return false;
    const int h = s_fl_n ? 4 : (a.h - 1) / 2, y = a.y + a.h - h;
    if (s_fl_n) {
        s_sq_fix = tui_rect_make(a.x + 1, y, a.w / 2 - 2, h);
        s_sq_home = tui_rect_make(a.x + a.w / 2 + 1, y, a.w - a.w / 2 - 2, h);
    } else {
        s_sq_fix = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 1 - h);
        s_sq_home = tui_rect_make(a.x + 1, y, a.w - 2, h);
    }
    s_sq_fix_id = gone ? SK_RADIO : SK_RADIOS;
    ls_sq_key(sf, s_sq_fix, gone ? "PICK RADIO" : "RADIOS", gone && !strcmp(why, "NO RTL-SDR") ? ls_rsel_sdr_need(false) : why, TUI_GREEN, true);
    ls_sq_key(sf, s_sq_home, "SET HOME", s_fl_n ? "GPS or map" : "from GPS or the map", TUI_CYAN, false);
    if (s_fl_n) sq_log(sf, tui_rect_make(a.x, a.y, a.w, a.h - h), now);
    else sq_rule(sf, a, ls_tr("NO FLIGHTS"), TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK), why, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    return true;
}

static bool sq_keyed(int id)
{
    for (int i = 0; ls_tui_is_square() && i < s_sq_n; i++) if (s_sq_key[i].id == id) return true;
    return false;
}
/* One of the keys above the list, which keep their own places. */
static bool direct_key(char ch)
{
    for (int i = 0; i < s_direct_count; i++) if (s_direct[i].key == ch) return true;
    return ls_btn_key_visible(ch);
}
/* A row whose key the page shows now is not in OPTIONS too. */
static bool o_page_has(const ls_opt_t *o)
{
    if (o->get == o_follow) return sq_keyed(SK_FOLLOW) || direct_key('f');
    if (o->num == o_zoom) return sq_keyed(SK_IN) || direct_key('=');
    if (o->get == o_sort) return sq_keyed(SK_SORT);
    if (o->get == o_view) return sq_keyed(SK_SIDE);
    return o->act == o_flights && !o->arg && sq_keyed(SK_VIEW + SQ_LOG);
}

static void draw_square(tui_surface *sf, tui_rect a, const adsb_aircraft_t *sel, int64_t now)
{
    static char kept[12], wide[12];
    const ls_follow_mode_t fm = follow_mode();
    const ls_sq_key_t follow = { "FOLLOW", TUI_GREEN, fm != LS_FOLLOW_OFF, SK_FOLLOW, fm==LS_FOLLOW_SELECTED ? "PICKED" : ls_follow_name(fm) };
    static const char *const BY[SORT_N] = { "arrival", "nearest", "lowest" };
    const int v = sq_view();
    snprintf(kept, sizeof(kept), v == SQ_LOG ? "%d kept" : "%d", s_fl_n);   /* one of five keys: the number only */
    snprintf(wide, sizeof(wide), "zoom %d", ls_map_zoom());
    s_sq_n = 0;
    s_sq_fix = s_sq_home = s_sq_alarm = tui_rect_make(0, -1, 0, 0);
#define SQ_KEY(...) s_sq_key[s_sq_n++] = (ls_sq_key_t){ __VA_ARGS__ }
    if (s_detail || s_weather) {
        SQ_KEY("<", TUI_CYAN, false, SK_PREV, "previous");
        SQ_KEY("BACK", TUI_YELLOW, false, SK_BACK, s_weather ? "aircraft" : v == SQ_MAP ? "map" : "list");
        SQ_KEY(">", TUI_CYAN, false, SK_NEXT, "next");
    } else if (v == SQ_LOG) {
        SQ_KEY("MAP", TUI_CYAN, false, SK_VIEW + SQ_BOTH, "and list");
        SQ_KEY("SAVE", TUI_GREEN, false, SK_SAVE, "to card");
        SQ_KEY("CLEAR", TUI_RED, false, SK_CLEAR, kept);
    } else if (v == SQ_MAP) {
        SQ_KEY("LIST", TUI_CYAN, false, SK_VIEW + SQ_LIST, BY[s_sort]);
        SQ_KEY("ZOOM -", TUI_YELLOW, false, SK_OUT, wide);
        SQ_KEY("ZOOM +", TUI_YELLOW, false, SK_IN, wide);
        s_sq_key[s_sq_n++] = follow;
    } else {
        SQ_KEY("MAP", TUI_CYAN, false, SK_VIEW + SQ_MAP, wide);
        if (v == SQ_LIST) SQ_KEY("SORT", TUI_YELLOW, false, SK_SORT, BY[s_sort]);
        else SQ_KEY("LIST", TUI_YELLOW, false, SK_VIEW + SQ_LIST, BY[s_sort]);
        s_sq_key[s_sq_n++] = follow;
        SQ_KEY("SIDE", TUI_CYAN, s_side, SK_SIDE, "height");
        SQ_KEY("LOG", TUI_MAGENTA, false, SK_VIEW + SQ_LOG, kept);
    }
#undef SQ_KEY
    s_sq_bar = tui_rect_make(a.x, a.y + a.h - LS_SQ_KEY_H, a.w, LS_SQ_KEY_H);
    ls_sq_keys_draw(sf, s_sq_bar, s_sq_key, s_sq_n);
    a.h -= LS_SQ_KEY_H;
    /* The map's picture goes with the map, or it shows through the rows. */
    static bool mapped;
    const bool map = !s_weather && !s_detail && !s_side && v != SQ_LOG && v != SQ_LIST;
    if (mapped && !map) ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    mapped = map;
    if (s_weather) draw_weather(sf, a, now);
    else if (s_detail && sel) draw_detail(sf, a, sel, now);
    else if (sq_bare(sf, a, now)) return;
    else if (v == SQ_LOG) sq_log(sf, a, now);
    else if (s_side) {
        draw_side(sf, a, now);
        if (!s_side_rect.w) fk_mid(sf, a, a.y + a.h / 2, FK_B(TUI_YELLOW), "none with a height and a place yet");
    }
    else if (v == SQ_MAP) {
        sq_map(sf, a, now);
        if (s_nplot || s_sq_fix.h > 0) return;
        /* Nobody to plot: the rate says whether anything is heard at all. */
        const int h = sq_no_radio((char[48]){ 0 }, 48, &(bool){ false }) ? 5 : 8;
        const tui_rect low = tui_rect_make(a.x, a.y + a.h - h, a.w, h);
        tui_fill(sf, low, ' ', LS_ATTR_DIM);
        sq_nobody(sf, low);
    } else if (v == SQ_LIST) sq_list(sf, a, now);
    else {
        /* Nobody in range: the last flights take the list's place, and with
           none of those either the map has all but the key. */
        const bool empty = !adsb_state_active_count();
        const int rows = empty && !s_fl_n && sq_no_radio((char[48]){ 0 }, 48, &(bool){ false }) ? a.h - 5 : 11;
        const tui_rect low = tui_rect_make(a.x, a.y + rows, a.w, a.h - rows);
        sq_map(sf, tui_rect_make(a.x, a.y, a.w, rows), now);
        if (empty && s_fl_n) sq_log(sf, low, now);
        else sq_list(sf, low, now);
    }
}

static bool sq_do(int id)
{
    switch (id) {
    case SK_FOLLOW: return key(LS_TK_CHAR, 'f');
    case SK_IN:     return key(LS_TK_CHAR, '=');
    case SK_OUT:    return key(LS_TK_CHAR, '-');
    case SK_HOME:   return key(LS_TK_CHAR, 'h');
    case SK_RADIO:  return key(LS_TK_CHAR, 'r');
    case SK_RADIOS: if (ls_radios_open) ls_radios_open(); return true;
    case SK_PREV:   return key(LS_TK_UP, 0);
    case SK_NEXT:   return key(LS_TK_DOWN, 0);
    case SK_SIDE:   return key(LS_TK_CHAR, 'g');
    case SK_ALL:    show_all(); return true;
    case SK_BACK:   s_detail = s_weather = false; return true;
    case SK_SORT:   s_sort = (s_sort + 1) % SORT_N; s_top = 0; s_free = false; return true;
    case SK_SAVE:   flights_save(); return true;
    case SK_CLEAR:  s_fl_n = s_fl_top = 0; return true;
    default:        if (id >= 0) sq_go(id - SK_VIEW); return true;
    }
}

/* A tap the square face owns; the map and the list go on to touch(). */
static bool sq_touch(int col, int row)
{
    if (row >= LS_DECK_ROW) return false;
    if (hit(s_sq_bar, col, row)) return sq_do(ls_sq_keys_hit(s_sq_bar, s_sq_key, s_sq_n, col, row));
    if (s_sq_fix.h > 0 && hit(s_sq_fix, col, row)) return sq_do(s_sq_fix_id);
    if (s_sq_home.h > 0 && hit(s_sq_home, col, row)) return sq_do(SK_HOME);
    if (s_sq_alarm.h > 0 && row <= s_sq_alarm.y + 1 && col >= s_sq_alarm.x) {
        adsb_select_set_icao(s_sq_alarm_icao);
        s_detail = adsb_select_get() != NULL;
        return true;
    }
    return s_log;
}

/* Sideways: the next aircraft on its own page, otherwise the next view. */
static bool swipe(int dx, int dy, int col, int row)
{
    if (s_gain_tray.enabled && (s_gain_tray.moving || s_gain_tray.depth) && row >= s_gain_tray.top) return true;
    if (!ls_tui_is_square()) return false;
    (void)dy; (void)col; (void)row;
    if (!dx) return false;
    if (s_detail || s_weather) return key(dx < 0 ? LS_TK_DOWN : LS_TK_UP, 0);
    sq_go(sq_view() + (dx < 0 ? 1 : -1));
    return true;
}

static char s_more_keys[5];

static void draw_more(tui_surface *sf, tui_rect area, bool square)
{
    ls_btn_t more[5];
    int n = 0;
    if (square) {
        more[n++] = (ls_btn_t){.label = "FULL MAP", .key = 'm'};
        if (!s_sq_home.h) more[n++] = (ls_btn_t){.label = "SET HOME", .key = 'h'};
        if (!s_sq_fix.h || s_sq_fix_id != SK_RADIO) more[n++] = ls_rsel_button(LS_RSEL_ADSB);
        if (ls_opt_count(&CTX_ADSB)) more[n++] = ls_opt_button(&CTX_ADSB);
    } else {
        more[n++] = (ls_btn_t){.label = "FLIGHT LOG", .key = 'l'};
    }
    if (!s_log) more[n++] = (ls_btn_t){.label = "WEATHER", .value = "978 MHz", .key = 'w'};
    for (int i = 0; i < n; i++) s_more_keys[i] = more[i].key;
    ls_btn_bar_raised_slot(sf, tui_rect_make(area.x, area.y, area.w, 0), more, n, -1, LS_BTN_SLOT_SCREEN);
}

static void draw_content(tui_surface *sf, tui_rect area);
static void draw(tui_surface *sf, tui_rect area)
{
    /* The handle and heading each get a row above the gain key at every font size. */
    const int limit = ls_tui_is_square() ? 4 : ls_tray_grid(area.w, area.h).key + 1;
    ls_rf_begin(&s_gain_tray, area, true, limit);
    tui_rect body = area;
    body.h = s_gain_tray.boundary - area.y;
    if (s_gain_tray.enabled && !ls_picker_active())
        ls_tui_touch_limit(s_gain_tray.open ? s_gain_tray.top : s_gain_tray.bottom - 4);
    if (!s_gain_tray.enabled || ls_picker_active() ||
        !ls_tui_tray_freeze(sf, body, &s_gain_tray, s_gain_tray.moving || s_gain_tray.settling)) {
        draw_content(sf, body);
        ls_tui_tray_save();
    }
    if (!s_gain_tray.enabled) return;
    ls_tui_touch_limit(0);
    if (ls_picker_active()) return;
    const int64_t at = esp_timer_get_time();
    if (s_gain_tray.depth) ls_rf_gain(&s_gain_tray, LS_RSEL_ADSB);
    ls_rf_draw(&s_gain_tray, sf, area, NULL);
    ls_tui_tray_note(esp_timer_get_time() - at);
}

static int draw_tools(tui_surface *sf, tui_rect area)
{
    if (ls_tui_is_square()) return 0;
    const ls_follow_mode_t fm = follow_mode();
    const ls_btn_t tools[] = {
        { .label = "FULL MAP", .key = 'm' },
        { .label = "SET HOME", .key = 'h' },
        { .label = s_radar_only ? "LIST" : "MAP ONLY", .key = 'v', .on = s_radar_only },
        { .label = "FOLLOW", .value = ls_follow_name(fm), .key = 'f', .on = fm != LS_FOLLOW_OFF },
        { .label = "ZOOM+", .key = '=' },
        { .label = "ZOOM-", .key = '-' },
        ls_rsel_button(LS_RSEL_ADSB), ls_opt_button(&CTX_ADSB),
    };
    const int count = ls_opt_count(&CTX_ADSB) ? 8 : 7;
    if (ls_tui_compact()) {
        s_tools = tui_rect_make(area.x, area.y, area.w, 1);
        ls_btn_bar_raised_slot(sf, s_tools, tools, count, -1, LS_BTN_SLOT_QUICK);
        return 1;
    }
    static const uint8_t hues[] = {TUI_CYAN, TUI_GREEN, TUI_CYAN, TUI_CYAN,
                                   TUI_CYAN, TUI_CYAN, TUI_YELLOW, TUI_WHITE};
    ls_tray_grid_t grid = ls_tray_grid(area.w, area.h);
    grid.head = 0;
    int split;
    tui_rect first = ls_tray_slot(area, grid, 0, 1, &split);
    if (grid.cols == 4 && ls_key_room(first, split) < 8) grid.cols = 3;
    for (int i = 0; i < count; i++) {
        tui_rect box = ls_tray_slot(area, grid, i, 1, &split);
        uint8_t hue = hues[i] == TUI_WHITE ? TUI_WHITE : hues[i] | TUI_BRIGHT;
        ls_key_paint(sf, box, ls_tr(tools[i].label), tools[i].value, hue, tools[i].on, "tray", split);
        s_direct[i].box = box;
        s_direct[i].split = split;
        s_direct[i].key = tools[i].key;
    }
    s_direct_count = count;
    return (count + grid.cols - 1) / grid.cols * grid.key;
}

static void draw_content(tui_surface *sf, tui_rect area)
{
    const int64_t now = esp_timer_get_time();
    const adsb_aircraft_t *sel = s_detail ? adsb_select_get() : NULL;

    if (s_detail && !sel) s_detail = false;

    traffic_sample(now);
    flights_sample(now);
    replay_strip(sf, &area);
    s_direct_count = 0;
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) {
        s_list_rect = s_radar_rect = s_tools = s_radios_key = tui_rect_make(0, -1, 0, 0);
        s_nplot = 0;
        s_rows = 0;
        memset(s_nav, 0, sizeof(s_nav));
        ls_adsb_desk_draw(sf, area, now);
        return;
    }
#endif

    /* Nothing is claimed until a pane is drawn: a rect left over
       from the other posture, or from the list before the detail page
       opened, would take taps meant for whatever is there now. */
    s_list_rect  = tui_rect_make(0, -1, 0, 0);
    s_radar_rect = tui_rect_make(0, -1, 0, 0);
    s_nplot = 0;
    s_rows = 0;
    s_side_rect = tui_rect_make(0, -1, 0, 0);
    memset(s_nav, 0, sizeof(s_nav));
    s_tools=tui_rect_make(0,-1,0,0);
    s_radios_key = s_all_key = tui_rect_make(0, -1, 0, 0);
    if (area.h >= 18 && area.w >= 24) {
        const int rows = draw_tools(sf, area);
        area.y += rows;
        area.h -= rows;
    }

    if (ls_tui_is_square()) { draw_square(sf, area, sel, now); draw_more(sf, area, true); return; }
    if (!ls_tui_compact()) draw_more(sf, area, false);
    if (ls_tui_compact() && area.h >= 8 && area.w >= 42) {
        /* Desk: the three list keys on the window's last row. */
        const char *labels[] = {"UP prev", (s_detail || s_weather) ? "BACK" : "ENTER info", "DOWN next"};
        int x = area.x;
        const int y = area.y + area.h - 1;
        for (int i = 0; i < 3; i++) {
            const ls_btn_t b = { .label = labels[i] };
            const int w = ls_key1_draw(sf, area, x, y, &b, false);
            s_nav[i] = tui_rect_make(x, y, w, 1);
            x += w + 1;
        }
        area.h -= 1;
    } else if (area.h >= 18 && area.w >= 42) {
        ls_tray_grid_t grid = ls_tray_grid(area.w, area.h);
        grid.cols = 3;
        grid.head = 0;
        const bool wide=ls_tui_is_wide() && ls_tui_keys_shown();
        const char *labels[] = {wide ? "UP prev" : "PREVIOUS", (s_detail || s_weather) ? "BACK" :
                               wide ? "ENTER info" : "DETAILS", wide ? "DOWN next" : "NEXT"};
        tui_rect nav = tui_rect_make(area.x, area.y + area.h - grid.key, area.w, grid.key);
        for (int i = 0; i < 3; i++) {
            int split;
            s_nav[i] = ls_tray_slot(nav, grid, i, 1, &split);
            ls_key_paint(sf, s_nav[i], ls_tr(labels[i]), NULL, TUI_CYAN | TUI_BRIGHT, false, "tray", split);
        }
        area.h -= grid.key;
    }

    if (s_log) { draw_flights(sf, area, now); return; }
    if (s_weather) { draw_weather(sf, area, now); return; }
    if (s_detail && sel) {
        /* Its map beside its figures, or under them: ZOOM and FOLLOW on the
           bar above have something to act on. */
        tui_rect facts = area, map = tui_rect_make(0, -1, 0, 0);
        if (ls_tui_is_wide() && area.w >= 80) ls_tui_split_at(area, area.w / 2, &facts, &map);
        else if (!ls_tui_compact() && area.h >= DETAIL_ROWS + RADAR_MIN_ROWS) {
            facts.h = DETAIL_ROWS;
            map = tui_rect_make(area.x, area.y + facts.h, area.w, area.h - facts.h);
        }
        draw_detail(sf, facts, sel, now);
        if (map.h > 0) { draw_radar(sf, map); s_radar_rect = map; }
        return;
    }

    if (s_side) {
        ls_map_preview_leave();          /* its pixels lie under the grid */
        draw_side(sf, area, now);
        if (!s_side_rect.w) {
            ls_panel_box(sf, area, "FROM THE SIDE", TUI_CYAN);
            fk_mid(sf, area, area.y + area.h / 2, FK_B(TUI_YELLOW), "no aircraft with a height and a place yet");
        }
        return;
    }
    if (s_radar_only) {draw_radar(sf,area);s_radar_rect=area;return;}

    /* Landscape places the aircraft list beside the radar. */
    if (ls_tui_is_wide() && area.w >= 80) {
        /* The dashboard takes the bottom, and only if the table and
           the radar can still be read above it. Six rows is the trace, its
           scale and the figures; below about twenty rows left over, a list
           of aircraft stops being a list, and the table is the thing this
           screen is for. */
        tui_rect top = area;
        if (area.h >= 26) {
            top = tui_rect_make(area.x, area.y, area.w, area.h - 6);
            draw_dash(sf, tui_rect_make(area.x, area.y + top.h, area.w, 6),
                      now);
        }
        tui_rect list, radar;
        ls_tui_split_at(top, top.w / 2, &list, &radar);
        draw_list(sf, list, now);
        draw_radar(sf, radar);
        s_list_rect  = list;
        s_radar_rect = radar;
        return;
    }

    /* Sixteen contacts above the radar in portrait, more by scrolling.
   Keep the list height fixed so arriving contacts cannot move the scope. */
    int list_rows = LIST_SHOWN + LIST_CHROME_ROWS;
    if(list_rows>area.h-RADAR_MIN_ROWS) list_rows=area.h-RADAR_MIN_ROWS;
    if (list_rows >= LIST_CHROME_ROWS + 2) {
        const tui_rect list  = tui_rect_make(area.x, area.y, area.w, list_rows);
        const tui_rect radar = tui_rect_make(area.x, area.y + list_rows,
                                             area.w, area.h - list_rows);
        draw_list(sf, list, now);
        draw_radar(sf, radar);
        s_list_rect  = list;
        s_radar_rect = radar;
        return;
    }
    draw_list(sf, area, now);
    s_list_rect = area;
}

static bool key(ls_tk_t k, char ch)
{
    if (k == LS_TK_CHAR && s_rp_live.w && !ls_tui_compact()) {
        if (ch == 'b' || ch == 'B') { adsb_replay_stop(); return true; }
        if ((ch == 'j' || ch == 'J') && s_rp_skip.w) { air_replay_skip(60000); return true; }
    }
    if (ls_rf_key(&s_gain_tray, k, ch, NULL)) return true;
    if (k == LS_TK_CHAR && (ch == 'l' || ch == 'L') && !(ls_tui_input_mods() & LS_IMOD_CTRL)) { s_log = !s_log; s_detail = s_weather = false; return true; }
    if (s_log) {
        if (k == LS_TK_CHAR && (ch == 's' || ch == 'S')) { flights_save(); return true; }
        if (k == LS_TK_CHAR && (ch == 'c' || ch == 'C')) { s_fl_n = 0; s_fl_top = 0; fl_say("Flight log cleared"); return true; }
        if (k == LS_TK_UP) { s_fl_top -= s_fl_top > 0; return true; }
        if (k == LS_TK_DOWN) { s_fl_top++; return true; }
        if (k == LS_TK_ESC || k == LS_TK_ENTER) { s_log = false; return true; }
    }
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) { if (ls_adsb_desk_key(k, ch)) return true; }
    else if (ls_tui_compact() && ls_adsb_desk_classic_key(k, ch)) return true;
    /* The wheel is the desk layout's; here it is the arrows it always was. */
    if (k == LS_TK_WHEEL_UP) k = LS_TK_UP;
    if (k == LS_TK_WHEEL_DOWN) k = LS_TK_DOWN;
#endif
    if(k==LS_TK_CHAR && (ch=='='||ch=='+'||ch=='-')) {zoom_by(ch=='-'?-1:1);return true;}
    if(k==LS_TK_CHAR && (ch=='f'||ch=='F')) {follow_set(ls_follow_next(follow_mode()));return true;}
    if(k==LS_TK_CHAR && (ch=='r'||ch=='R')) {ls_rsel_open_capture(LS_RSEL_ADSB,radio_chosen,1090000000u);return true;}
    if(k==LS_TK_CHAR && (ch=='x'||ch=='X') && s_radios_key.w && ls_radios_open) {ls_radios_open();return true;}
    if(k==LS_TK_CHAR && ls_opt_key(&CTX_ADSB,ch)) return true;
    if(k==LS_TK_CHAR && (ch=='v'||ch=='V')) {s_radar_only=!s_radar_only;s_side=s_detail=false;return true;}
    if(k==LS_TK_CHAR && (ch=='g'||ch=='G')) {s_side=!s_side;s_radar_only=s_detail=false;return true;}
    if(k==LS_TK_CHAR && (ch=='m'||ch=='M'||ch=='h'||ch=='H')) {
        ls_args_t a={0};ls_val_t out;
        ls_action_call(ch=='m'||ch=='M'?"map.here":"map.home",&a,&out,ls_quick_grant_builtin());
        if(ch=='m'||ch=='M') {
            double lat, lon;
            bool live;
            if (map_center(&lat, &lon, &live) && !live) {
                ls_map_follow_set(false);
                ls_map_center(lat,lon);
            }
        }
        return true;
    }
    if (k == LS_TK_CHAR && (ch == 'w' || ch == 'W')) {
        s_weather = !s_weather;
        s_weather_line = 0;
        s_detail = false;
        return true;
    }
    if (s_weather) {
        if (k == LS_TK_ESC || k == LS_TK_ENTER) { s_weather = false; return true; }
        if (k == LS_TK_LEFT || k == LS_TK_RIGHT) {
            s_weather_line += k == LS_TK_LEFT ? -1 : 1;
            if (s_weather_line < 0) s_weather_line = 0;
            if (s_weather_line > UAT_WX_TEXT_MAX / 8) s_weather_line = UAT_WX_TEXT_MAX / 8;
            return true;
        }
        if (k == LS_TK_UP || k == LS_TK_DOWN) {
            int direction = k == LS_TK_UP ? -1 : 1;
            for (int i = 1; i <= UAT_WX_TEXT_SLOTS; i++) {
                int slot = (s_weather_slot + direction * i + UAT_WX_TEXT_SLOTS) % UAT_WX_TEXT_SLOTS;
                if (uat_weather_text_get(slot, esp_timer_get_time(), &s_weather_text)) {
                    s_weather_slot = slot;
                    s_weather_line = 0;
                    break;
                }
            }
            return true;
        }
    }
    /* UP/DOWN keep working in DETAIL - moving through contacts is the more
       useful reading of "next" while looking at one, and it is one selection
       state either way (), so nothing about switching pages needs to
       change to support it. */
    if (k == LS_TK_UP)   { select_step_shown(-1); return true; }
    if (k == LS_TK_DOWN) { select_step_shown(+1); return true; }
    if (k == LS_TK_ENTER) {
        if (!s_detail && !adsb_select_get()) return true;  /* nothing to open */
        s_detail = !s_detail;
        return true;
    }
    if (k == LS_TK_ESC && s_detail) { s_detail = false; return true; }
    return false;
}

#if LS_TUI_HAS_COMPACT
bool ls_scr_adsb_letter(char ch) { return key(LS_TK_CHAR, ch); }
#endif

/* Hit-test the last drawn panes. Radar taps select the nearest
   contact; a second tap opens it. List rows open their drawn ICAO directly. */
static bool hit(tui_rect r, int col, int row)
{
    return r.h > 0 && col >= r.x && col < r.x + r.w &&
           row >= r.y && row < r.y + r.h;
}

static bool touch(int col, int row)
{
    if (ls_rf_touch(&s_gain_tray, col, row, NULL)) return true;
    if (replay_touch(col, row)) return true;
    if (row >= LS_DECK_ROW) {
        const int i = ls_btn_hit(col, row);
        return i >= 0 && i < (int)sizeof(s_more_keys) && key(LS_TK_CHAR, s_more_keys[i]);
    }
#if LS_TUI_HAS_COMPACT
    /* The map in the desk layout is this one: its taps are handled below. */
    if (desk_layout() && !hit(s_radar_rect, col, row)) return ls_adsb_desk_touch(col, row);
#endif
    if (ls_open_key_hit(col, row)) { s_detail = adsb_select_get() != NULL; return true; }
    if (ls_tui_is_square() && sq_touch(col, row)) return true;
    if (s_direct_count) {
        int cw, ch;
        ls_tui_geometry(NULL, NULL, &cw, &ch);
        int x = col * cw + cw / 2, y = row * ch + ch / 2, x0 = x, y0 = y;
        ls_tui_touch_tap_px(&x0, &y0, &x, &y);
        for (int i = 0; i < s_direct_count; i++) {
            const tui_rect box = s_direct[i].box;
            const int split = s_direct[i].split;
            if (ls_tray_face_hit(box, split, x0, y0, cw, ch) &&
                ls_tray_face_hit(box, split, x, y, cw, ch)) return key(LS_TK_CHAR, s_direct[i].key);
        }
    }
    if(ls_btn_in_bar(s_tools,LS_BTN_SLOT_QUICK,col,row)) {
        int i=ls_btn_hit_slot(col,row,LS_BTN_SLOT_QUICK);
        if(i>=0 && i<8) return key(LS_TK_CHAR,"mhvf=-ro"[i]);
        return true;
    }

    for (int i = 0; i < 3; i++)
        if (hit(s_nav[i], col, row))
            return key(i == 0 ? LS_TK_UP : i == 1 ? LS_TK_ENTER : LS_TK_DOWN, 0);
    if (s_detail && !hit(s_radar_rect, col, row)) return true;   /* its map picks another one */
    if (ls_rsel_sdr_missing_touch(col, row, LS_RSEL_ADSB, radio_chosen, NULL)) return true;
    if (s_radios_key.w && hit(s_radios_key, col, row) && ls_radios_open) { ls_radios_open(); return true; }
    if (s_all_key.w && hit(s_all_key, col, row)) { show_all(); return true; }

    if (hit(s_radar_rect, col, row)) {
        int cw = 10, ch = 17;
        ls_tui_geometry(NULL, NULL, &cw, &ch);
        if (cw < 1) cw = 10;
        if (ch < 1) ch = 17;
        int  best = -1;
        long best_d = 0;
        for (int i = 0; i < s_nplot; i++) {
            const long dx = (long)(s_plot[i].x - col) * cw;
            const long dy = (long)(s_plot[i].y - row) * ch;
            const long d = dx * dx + dy * dy;
            if (best < 0 || d < best_d) { best = i; best_d = d; }
        }
        if (best < 0) return true;
        s_free = false;
        if (adsb_select_get_icao() == s_plot[best].icao) s_detail = true;
        else {
            adsb_select_set_icao(s_plot[best].icao);
            /* It is already on the map: SELECTED leaves it there for the
               second tap rather than snapping it to the middle. */
            if (follow_mode() == LS_FOLLOW_SELECTED)
                ls_follow_hold(&s_follow, s_plot[best].icao, esp_timer_get_time());
        }
        return true;
    }

    if (hit(s_side_rect, col, row)) {
        /* The nearest one picks it, a second tap opens it; a tap on open sky
           gives the picture the whole pane and back. */
        int best = -1, near = 7;
        for (int i = 0; i < s_nside; i++) {
            const int d = (int)hypot(s_side_plot[i].x - col, (s_side_plot[i].y - row) * 1.8);
            if (d < near) { near = d; best = i; }
        }
        if (best < 0) { s_side = !s_side; s_radar_only = false; return true; }
        s_free = false;
        if (adsb_select_get_icao() == s_side_plot[best].icao) s_detail = true;
        else adsb_select_set_icao(s_side_plot[best].icao);
        return true;
    }

    if (hit(s_list_rect, col, row)) {
        if (ls_slide_pick_tap_is_lift(&s_drag)) return true;   /* the end of a drag, not a choice */
        const int index = ls_tui_is_square() ? (row - s_list_rect.y - 1) / 2 : row - s_list_rect.y - 2;
        if (index >= 0 && index < s_rows) {
            s_free = false;
            adsb_select_set_icao(s_row_icao[index]);
            s_detail = adsb_select_get() != NULL;
        }
        return true;
    }
    return false;
}

static void enter(void)
{
    /* A useful regional overview; preserve the user zoom across relaunches. */
    static bool first=true;
    if(first) {ls_map_zoom_by(8-ls_map_zoom());first=false;}
    s_direct_count=0;
    /* The map is shared, and the full map may have moved it since: FOLLOW
       places the mini map afresh, keeping any ZOOM+ or - on its fit. */
    ls_follow_reset(&s_follow);
    s_mini_pending = false;
    ls_rsel_track(LS_RSEL_ADSB,adsb_in_use);
#if LS_TUI_HAS_COMPACT
    ls_adsb_desk_enter();
#endif
}

#if LS_TUI_HAS_COMPACT
/* For the desk layout (scr_adsb_desk.h). */
void ls_scr_adsb_radar(tui_surface *sf, tui_rect r) { draw_radar(sf, r); s_radar_rect = r; }
void ls_scr_adsb_dash(tui_surface *sf, tui_rect r, int64_t now) { draw_dash(sf, r, now); }
void ls_scr_adsb_trend(tui_surface *sf, tui_rect r, const adsb_aircraft_t *a) { draw_altitude_trend(sf, r, a); }
const char *ls_scr_adsb_alarm(int slot, int64_t now) { return emergency_word(slot, now); }
bool ls_scr_adsb_here(double *lat, double *lon) { return radar_center(lat, lon, NULL); }
bool ls_scr_adsb_category(const adsb_aircraft_t *a, char *out, size_t n)
{
    if (!a->emitter_tc) return false;
    const char *word = emitter_word(a->emitter_tc, a->emitter_ca);
    snprintf(out, n, "%c%d %s", 'A' + (4 - a->emitter_tc), a->emitter_ca, word ? word : "not given");
    return true;
}
int  ls_scr_adsb_sort_get(void) { return s_sort; }
void ls_scr_adsb_sort_set(int sort) { s_sort = sort >= 0 && sort < SORT_N ? sort : SORT_TABLE; s_top = 0; s_free = false; }
void ls_scr_adsb_page(bool on) { s_detail = on && adsb_select_get() != NULL; }
const char *ls_scr_adsb_follow(void) { return ls_follow_name(follow_mode()); }
void ls_scr_adsb_map_at(double lat, double lon)
{
    ls_args_t a = {0};
    ls_val_t out;
    ls_action_call("map.here", &a, &out, ls_quick_grant_builtin());
    ls_map_follow_set(false);
    ls_map_center(lat, lon);
}
#endif
static void leave(void) { s_side = s_detail = s_weather = s_log = false; ls_map_preview_leave(); }

const ls_tui_screen_t ls_scr_adsb = {
    /* an aircraft list with no receiver behind it is an empty table. */
    .radio = "ADS-B",
    .name = "ADSB",
    .hint = "UP/DOWN aircraft  ENTER details  F follow  L flight log  R radio  O options  ESC back",
    .hint_in_help = true,
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
    .swipe = swipe,
#if LS_TUI_HAS_COMPACT
    .wheel = true,
#endif
};

/* Before the module leaves memory (ls_mod.c). */
bool ls_adsb_release(void);
bool ls_adsb_release(void) { ls_rsel_track(LS_RSEL_ADSB, NULL); return true; }
