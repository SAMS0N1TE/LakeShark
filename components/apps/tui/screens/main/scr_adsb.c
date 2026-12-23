/* ADS-B screen: the aircraft table.

   Selection already lives in the model - `adsb_select_next/_prev/
   _index` are in adsb_state.h, not in the LVGL app - so this screen holds no
   selection state of its own. That is worth preserving: the moment a view
   owns the selection, two views disagree about it. */
#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "../../ls_i18n.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
static struct tm *gmtime_r(const time_t *t, struct tm *m) { return gmtime_s(m, t) ? NULL : m; }
#endif

#include "esp_attr.h"
#include "esp_timer.h"

#include "../../ls_follow.h"
#include "../../ls_geo.h"
#include "../../ls_map.h"
#include "../../ls_map_motion.h"
#include "../../ls_quick.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_radio_select.h"
#include "../../ls_options.h"
#include "../../ls_rffe_ui.h"
#include "../../ls_voice_opts.h"
#include "lakeshark_backend.h"
#include "ls_lora.h"
#include "apps/adsb/adsb_app.h"
#include "apps/adsb/adsb_state.h"
#include "radio/radio_endpoint.h"
#include "apps/adsb/uat_weather.h"
#include "core/perf.h"
#include "core/settings.h"
#include "ls_gps.h"
#include "ls_textpack.h"
#include "../../ls_drag_scroll.h"
#include "scr_adsb_desk.h"
#include "../../ls_input_ev.h"
#include "../../ls_tui_touch.h"

static bool s_radar_only;
static tui_rect s_tools;
static int  s_top;      /* first visible row of the list                  */
/* A finger dragged on the rows moves the window by itself; the selection
   stays put until a key, a tap or a new sort moves it, and then the window
   follows the selection again. */
static ls_drag_scroll_t s_drag;
static bool s_free;
static bool s_weather;
static int s_weather_slot;
static int s_weather_line;
static EXT_RAM_BSS_ATTR uat_weather_text_t s_weather_text;
static bool s_detail;   /* the list, or the selected aircraft's own page   */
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
static uint32_t s_row_icao[ADSB_MAX_TRACKED];
static int s_rows;

/* The width the wide row needs: 48 characters, two columns of margin and
   two of border. Below it the narrow set is the only one that fits. */
#define WIDE_COLS 52

/* The rows draw_list spends on something other than a contact: the
   box's top border, the column header and its bottom border, and the
   four-row TRAFFIC strip under it. ADSB_MAX_TRACKED plus these is the whole
   table with nothing scrolled off. */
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
    if (area.w < 20 || area.h < 13) return;

    int row = 1;
    snprintf(buf, sizeof(buf), "%.8s", a->callsign[0] ? a->callsign : "unknown");
    ls_kv(sf, area, row++, "CALLSIGN", buf, val);
    /* How long ago each link last heard it, and only the links that did:
       a link that never heard it printed as "-1s", and the UAT address
       qualifier means nothing on a 1090-only aircraft. */
    {
        char m[24] = "", u[28] = "", line[56];
        if (a->sources & 1)
            snprintf(m, sizeof(m), "1090 %ds ago", (int)((now - a->source_seen_us[0]) / 1000000));
        if (a->sources & 2)
            snprintf(u, sizeof(u), "UAT %ds ago q%u",
                     (int)((now - a->source_seen_us[1]) / 1000000), (unsigned)a->uat_qualifier);
        if (m[0] || u[0])
            snprintf(line, sizeof(line), "%s%s%s", m, m[0] && u[0] ? "  " : "", u);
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

    reading(buf, sizeof(buf), a->altitude, "ft", a->altitude_valid, a->altitude_ts_us, now);
    ls_kv(sf, area, row++, "ALTITUDE", buf, val);

    const uint8_t vs_at = a->vert_rate > 100 ? good
                        : a->vert_rate < -100 ? warn : val;
    reading(buf, sizeof(buf), a->vert_rate, "ft/min", a->vert_rate_valid, a->vert_rate_ts_us, now);
    ls_kv(sf, area, row++, "V/S", buf, vs_at);

    if (a->airspeed_valid && (!a->velocity_valid || a->airspeed_ts_us > a->velocity_ts_us))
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

    int age = (int)((now - a->last_seen_us) / 1000000);
    if (age < 0) age = 0;
    int tracked = (int)((now - a->first_seen_us) / 1000000);
    if (tracked < 0) tracked = 0;
    LS_SNPRINTF(t_scr_adsb_ds_ago_tracked_ds, buf, sizeof(buf), "%ds ago, tracked %ds", age, tracked);
    ls_kv(sf, area, row++, "LAST SEEN", buf, age > 15 ? warn : val);

    snprintf(buf, sizeof(buf), "%d ok, %d crc err",
             perf_get_crc_good(), perf_get_crc_err());
    ls_kv(sf, area, row++, "RX CRC", buf, perf_get_crc_err() ? warn : val);

    row += 1;
    if (row < area.h - 4) {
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
    if (now >= s_fl_last_us && now - s_fl_last_us < 500000) return;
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
    snprintf(t, sizeof(t), LS_KEYS("FLIGHT LOG %d / L back", "FLIGHT LOG %d"), s_fl_n);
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
        snprintf(t, sizeof(t), "%s", LS_KEYS(" * live  S save  C clear  UP DOWN scroll ", " * live "));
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
        const adsb_aircraft_t *a = adsb_state_get(s);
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
    ls_follow_pt_t air[ADSB_MAX_TRACKED];
    ls_follow_in_t in = {
        .mode = mode, .zoom = ls_map_zoom(), .busy = ls_map_render_busy(),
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
            snprintf(out, n, "NEAREST %s %.1fnm%s", who, nm, nudge);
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
    snprintf(text, sizeof(text), "%s %.4f, %.4f", live ? "GPS" : ls_tr_ctx("place|HOME", "HOME"), rx_lat, rx_lon);
    const int room = cx - 1 - (area.x + 2);
    if ((int)strlen(text) > room) snprintf(text, sizeof(text), "%s", live ? "GPS" : ls_tr_ctx("place|HOME", "HOME"));
    if ((int)strlen(text) <= room)
        tui_put_str(sf, area, area.x + 2, area.y + 1, text,
                    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
}

static void draw_radar(tui_surface *sf, tui_rect area)
{
    const uint8_t bright=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK);
    char title[40];
    snprintf(title,sizeof(title),ls_tr("MINI MAP / %s ADS-B"),ls_rsel_name(ls_rsel_effective(LS_RSEL_ADSB)));
    tui_box(sf,area,title,bright);
    if(area.w<20 || area.h<10) return;
    art_rows(sf,tui_rect_make(area.x+1,area.y+1,area.w-2,area.h-2));   /* the map, its legend and scale: one picture */
    double lat,lon; bool live;
    if(!radar_center(&lat,&lon,&live)) {
        ls_panel_notice(sf,area,"SET HOME",LS_TEXT(t_scr_adsb_gps_coordinates_or_map, "GPS, coordinates or map"),"Saved for next time");
        return;
    }
    const tui_rect body=tui_rect_make(area.x+1,area.y+3,area.w-2,area.h-6);
    double vlat=lat,vlon=lon;
    follow_place(body,lat,lon,&vlat,&vlon);
    ls_map_preview(sf,body,vlat,vlon);
    char text[80];
    follow_row(sf,area,live,lat,lon);
    tui_put_str(sf,area,area.x+2,area.y+2,ls_tr("^N  alt: yellow<5k green<20k cyan  trails"),LS_ATTR_DIM);
    /* The full map's aircraft, drawn the same way here: one look for a
       plane wherever it is shown. */
    ls_map_plot_t plots[ADSB_MAX_TRACKED];
    const int n=ls_map_preview_air(sf,body,plots,ADSB_MAX_TRACKED);
    for(int i=0;i<n && s_nplot<ADSB_MAX_TRACKED;i++)
        s_plot[s_nplot++]=(radar_plot_t){(int16_t)plots[i].x,(int16_t)plots[i].y,plots[i].icao};
    ls_map_preview_labels(sf,body);
    /* The frame's own width and tile size: CartoCore draws two dots a cell
       on 256-pixel tiles, the picture engine three on tiles sized to the font. */
    int frame_w=body.w*3,frame_tile=ls_map_tile_px();
    ls_map_preview_frame(body,&frame_w,NULL,&frame_tile);
    double width_nm=40075016.686*cos(vlat*M_PI/180.0)*frame_w/
        (ldexp(1.0,ls_map_zoom())*frame_tile*LS_GEO_M_PER_NM);
    snprintf(text,sizeof(text),ls_tr("%s z%d  %.1f NM across"),ls_tr(ls_map_render_busy()?"LOADING":"OFFLINE"),ls_map_zoom(),width_nm);
    tui_put_str(sf,area,area.x+2,area.y+area.h-3,text,LS_ATTR_DIM);
    /* that question is the picture engine's; CartoCore's maps are not its */
    const char *why=ls_map_cartocore_style()?NULL:ls_map_status();
    tui_put_str(sf,area,area.x+2,area.y+area.h-2,
        why && !ls_map_render_busy()?ls_tr("No tiles here; MAPS in full map"):"",LS_ATTR_DIM);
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
        const adsb_aircraft_t *a = adsb_state_get(s);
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

static void select_step_shown(int dir)
{
    s_free = false;
    if (s_sort == SORT_TABLE) {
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

/* A square face lists each aircraft on two rows: a row is 1.7 mm of glass. */
static void draw_pair(tui_surface *sf, tui_rect list, int y, const adsb_aircraft_t *a, int age,
                      const char *alt, const char *speed, bool chosen, bool alarm)
{
    const uint8_t hue = alarm ? TUI_RED : !a->pos_valid ? TUI_WHITE : a->altitude_valid && a->altitude < 10000 ? TUI_YELLOW : TUI_CYAN;
    const uint8_t hot = chosen ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, (alarm ? TUI_RED : TUI_CYAN) | TUI_BRIGHT))
                               : TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim = chosen ? hot : LS_ATTR_DIM;
    static const char DIR[8][3] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    char t[32];
    if (chosen) tui_fill(sf, tui_rect_make(list.x + 1, y, list.w - 2, 2), ' ', hot);
    tui_put_char(sf, list, list.x + 2, y, alarm ? '!' : a->pos_valid ? '>' : '.', hot);
    if (a->callsign[0]) snprintf(t, sizeof(t), "%.8s", a->callsign);
    else snprintf(t, sizeof(t), "%06lX", (unsigned long)a->icao);
    tui_put_str(sf, list, list.x + 4, y, t, hot);
    snprintf(t, sizeof(t), "%s ft", alt);
    tui_put_str(sf, list, list.x + list.w - 3 - (int)strlen(t), y, t, hot);
    snprintf(t, sizeof(t), "%06lX", (unsigned long)a->icao);
    tui_put_str(sf, list, list.x + 4, y + 1, t, dim);
    snprintf(t, sizeof(t), "%s kt", speed);
    tui_put_str(sf, list, list.x + 14, y + 1, t, dim);
    if (a->heading_valid) {
        snprintf(t, sizeof(t), "%03d %s", a->heading, DIR[((a->heading + 22) / 45) & 7]);
        tui_put_str(sf, list, list.x + 24, y + 1, t, dim);
    }
    snprintf(t, sizeof(t), "%d s ago", age);
    tui_put_str(sf, list, list.x + list.w - 3 - (int)strlen(t), y + 1, t, dim);
}

static void draw_list(tui_surface *sf, tui_rect area, int64_t now)
{
    const bool pair = ls_tui_is_square();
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
    int foot_h = area.h < 4 ? (area.h < 0 ? 0 : area.h) : 4;
    int list_hh = area.h - foot_h;
    if (list_hh < 0) list_hh = 0;

    int list_h = list_hh - 2;
    tui_rect list = tui_rect_make(area.x, area.y, area.w, list_hh);
    tui_box(sf, list, ls_tr("AIRCRAFT (* stale)"), frame);

    /* Two column sets, because one of them does not fit portrait. */

    const bool narrow = list.w < WIDE_COLS;

    if (!pair) {
    tui_fill(sf, tui_rect_make(list.x + 1, list.y + 1, list.w - 2, 1), ' ', head);
    tui_put_str(sf, list, list.x + 2, list.y + 1,
                ls_tr(narrow ? "ICAO   CALLSIGN S    ALT  AGE"
                       : "ICAO   CALLSIGN S    ALT  SPD DIR  AGE  MSGS"),
                head);
    }

    int order[ADSB_MAX_TRACKED];
    const int ordered = list_order(order, now);
    const uint32_t sel_key = adsb_select_get_icao();
    int sel_index = -1;
    for (int i = 0; i < ordered; i++)
        if (adsb_state_key(adsb_state_get(order[i])) == sel_key) sel_index = i;
    int active = adsb_state_active_count();

    /* Keep the selection on screen without letting the list jump around: only
       scroll when the selection has actually left the window. */
    const int nvis = pair ? list_h / 2 : list_h - 1;
    if (nvis > 0 && ordered > nvis &&
        ls_drag_scroll(&s_drag, tui_rect_make(list.x + 1, list.y + (pair ? 1 : 2), list.w - 2, pair ? nvis * 2 : nvis),
                       pair ? 2 : 1, &s_top, ordered, nvis)) s_free = true;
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
        if (a->altitude_valid) snprintf(alt, sizeof(alt), "%d%s", a->altitude,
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
        if (pair) draw_pair(sf, list, list.y + 1 + row * 2, a, age, alt, speed, k == sel_index, alarm);
        else tui_put_str(sf, list, list.x + 2, list.y + 2 + row, buf, at);
        if (s_rows < ADSB_MAX_TRACKED) s_row_icao[s_rows++] = adsb_state_key(a);
        row++;
    }
    int how_y = list.y + 5;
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
            "F follows the nearest   R picks the radio",
        };
        /* The same, for a list the width of a square face. */
        static const char *const HOW_NARROW[] = {
            "Aircraft show here as heard on 1090 MHz;",
            "the map plots those that send a place.",
            "",
            "Hear further: a 6.9 cm vertical antenna,",
            "high up and clear of walls.",
            "F follows the nearest   R picks the radio",
        };
        const char *const *how = list.w < 50 ? HOW_NARROW : HOW;
        for (int i = 0; i < (int)(sizeof(HOW) / sizeof(HOW[0])) && how_y + i < list.y + list.h - 1; i++)
            tui_put_str(sf, list, list.x + 2, how_y + i, ls_tr(i == 5 ? LS_KEYS(how[i], "FOLLOW keeps the nearest in view") : how[i]),
                        i == 5 ? ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }

    /* A sparkline of message rate, from the model's own 60-sample ring - the
       GUI kept its own copy of this and did not need to. */
    tui_rect foot = tui_rect_make(area.x, area.y + list_hh, area.w, foot_h);
    tui_box(sf, foot, ls_tr("TRAFFIC"), frame);
    const uint16_t *hist = perf_history_good();
    if (hist) art_rows(sf, tui_rect_make(foot.x + 1, foot.y + 1, foot.w - 2, 1));
    if (hist) {
        int w = foot.w - 4;
        if (w > 60) w = 60;
        uint16_t peak = 1;
        for (int i = 0; i < 60; i++) if (hist[i] > peak) peak = hist[i];
        for (int x = 0; x < w && x < 60; x++) {
            uint16_t v = hist[x * 59 / (w > 1 ? w - 1 : 1)];
            int eighths = (int)((uint32_t)v * 8u / peak);
            if (v && !eighths) eighths = 1;
            /* A floor where nothing came in, so the strip reads as a
               timeline of quiet, not as a missing graph. */
            tui_put_char(sf, foot, foot.x + 2 + x, foot.y + 1,
                         LS_TUI_TRACE(eighths ? eighths : 1),
                         eighths ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : TUI_ATTR(LS_FAINT_FG, TUI_BLACK));
        }
    }
    snprintf(buf, sizeof(buf), ls_tr("%d active   %d msg/s   %d crc err"),
             active, perf_get_msgs_per_sec(), perf_get_crc_err());
    tui_put_str(sf, foot, foot.x + 2, foot.y + 2,
                buf, ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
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
    { .label = "DETECTION", .kind = LS_OPT_TOGGLE, .radios = (LS_OPT_LORA | LS_OPT_RADIO(LS_RSEL_ADSB_DUAL)), .names = DETECT,
      .get = o_detect, .set = o_set_detect, .why_not = o_live },
    { .label = "DETECT LEVEL", .kind = LS_OPT_NUMBER, .radios = (LS_OPT_LORA | LS_OPT_RADIO(LS_RSEL_ADSB_DUAL)), .num = o_level, .set_num = o_set_level,
      .lo = -64, .hi = 63, .unit = "dB, -64 to 63", .show = o_show_level, .why_not = o_level_why },
};
static const ls_opt_ctx_t CTX_RX = { .name = "RECEIVER", .job = LS_RSEL_ADSB, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_ADSB) };

/* DISPLAY: what V, F and +/- do on the screen. */
static const char *const VIEW[] = { "LIST + MAP", "MAP ONLY" };
static int o_view(const ls_opt_t *o) { (void)o; return s_radar_only; }
static void o_set_view(const ls_opt_t *o, int v) { (void)o; s_radar_only = v != 0; s_detail = false; }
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
static const ls_opt_t OPT_DISPLAY[] = {
    { .label = "VIEW", .kind = LS_OPT_TOGGLE, .names = VIEW, .get = o_view, .set = o_set_view },
    { .label = "FOLLOW", .kind = LS_OPT_CYCLE, .names = ls_follow_names, .n = LS_FOLLOW_MODES,
      .get = o_follow, .set = o_set_follow },
    { .label = "MAP ZOOM", .kind = LS_OPT_LEVEL, .num = o_zoom, .set_num = o_set_zoom,
      .lo = 0, .hi = 22, .step = 1, .unit = "tile zoom, 0 to 22", .show = o_show_zoom },
    { .label = "SORT", .kind = LS_OPT_CYCLE, .names = SORT, .n = SORT_N, .get = o_sort, .set = o_set_sort },
};
static const ls_opt_ctx_t CTX_DISPLAY = { .name = "DISPLAY", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_DISPLAY) };

static void o_quality(const ls_opt_t *o, char *out, size_t n)
{
    static EXT_RAM_BSS_ATTR adsb_chip_diag_t d;
    if (o->arg == 0) snprintf(out, n, "%s", adsb_receiver_status());
    else if (o->arg == 1) snprintf(out, n, "%s", adsb_active_source_name());
    else if (adsb_active_source() == ADSB_SRC_LORA) {
        adsb_chip_diag_snapshot(&d);
        if (o->arg == 2) LS_SNPRINTF(t_scr_adsb_1f_trig_s_1f, out, n, "%.1f trig/s %.1f ok/s",
                                  (double)d.trigger_per_s, (double)d.decoded_per_s);
        else LS_SNPRINTF(t_scr_adsb_lu_chips_lu_crc, out, n, "%lu chips %lu CRC %lu IO",
                      (unsigned long)d.bad_chips, (unsigned long)d.bad_crc,
                      (unsigned long)d.errors);
    } else if (o->arg == 2) snprintf(out, n, "%d trig/s %d ok/s",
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
    { .label = "RATES", .kind = LS_OPT_ACTION, .show = o_quality, .arg = 2 },
    { .label = "VERDICTS", .kind = LS_OPT_ACTION, .show = o_quality, .arg = 3 },
    { .label = "RESET QUALITY", .kind = LS_OPT_ACTION, .act = o_reset_quality },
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
    LS_SNPRINTF(t_scr_adsb_lu_dn_lu_up, out, n, "%lu DN %lu UP %lu bad", (unsigned long)(stats.short_frames + stats.long_frames),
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

static const ls_opt_t OPT_TOP[] = {
    { .label = "RECEIVER", .kind = LS_OPT_MENU, .sub = &CTX_RX },
    { .label = "VOICE", .kind = LS_OPT_MENU, .sub = &ls_voice_ctx_adsb },
    { .label = "DISPLAY", .kind = LS_OPT_MENU, .sub = &CTX_DISPLAY },
    { .label = "QUALITY", .kind = LS_OPT_MENU, .sub = &CTX_QUALITY },
    { .label = "FIS-B WEATHER", .kind = LS_OPT_MENU, .sub = &CTX_WEATHER },
    { .label = "FLIGHT LOG", .kind = LS_OPT_ACTION, .act = o_flights, .show = o_flights_show },
    { .label = "SAVE FLIGHTS", .kind = LS_OPT_ACTION, .arg = 1, .act = o_flights, .show = o_flights_show },
};
static const ls_opt_ctx_t CTX_ADSB = { .name = "ADS-B", .job = LS_RSEL_ADSB, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_TOP) };

static void draw_weather(tui_surface *sf, tui_rect area, int64_t now)
{
    tui_box(sf, area, ls_tr(LS_KEYS("FIS-B TEXT / W aircraft / LEFT RIGHT scroll", "FIS-B TEXT")), TUI_ATTR(TUI_CYAN, TUI_BLACK));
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

static const char *s_square_keys;   /* the square face's bottom keys, as letters */

static void draw(tui_surface *sf, tui_rect area)
{
    const int64_t now = esp_timer_get_time();
    const adsb_aircraft_t *sel = s_detail ? adsb_select_get() : NULL;

    if (s_detail && !sel) s_detail = false;

    traffic_sample(now);
    flights_sample(now);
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
    memset(s_nav, 0, sizeof(s_nav));
    s_tools=tui_rect_make(0,-1,0,0);
    s_radios_key = tui_rect_make(0, -1, 0, 0);
    if(area.h>=18 && area.w>=24) {
    /* MAP ONLY is V, for view: R is RADIO, as in every app. F is FOLLOW,
       which says beside it what the mini map is following. */
    const ls_follow_mode_t fm=follow_mode();
    const ls_btn_t tools[]={{"FULL MAP",NULL,'m',false,false},
        {"SET HOME",NULL,'h',false,false},{s_radar_only?"LIST":"MAP ONLY",NULL,'v',s_radar_only,false},
        {"FOLLOW",ls_follow_name(fm),'f',fm!=LS_FOLLOW_OFF,false},
        {"ZOOM+",NULL,'=',false,false},{"ZOOM-",NULL,'-',false,false},
        ls_rsel_button(LS_RSEL_ADSB),ls_opt_button(&CTX_ADSB)};
    const int ntools=ls_opt_count(&CTX_ADSB)?8:7;
    int th=ls_tui_compact()?1:ls_tui_is_square()?0:ls_tui_is_wide()?3:10;
    s_tools=tui_rect_make(area.x,area.y,area.w,th);
    if(!ls_tui_is_wide() && !ls_tui_compact() && s_tools.w>49) {s_tools.x+=(s_tools.w-49)/2;s_tools.w=49;}
    /* Eight across a landscape row leave no room for a value beside its
       label, which the three-row bar needs: the four-row bar gives the value
       its own line rather than cutting RADIO's in half. */
    if(th && ls_tui_is_wide() && !ls_btn_compact_fits(s_tools,tools,ntools)) s_tools.h=th=4;
    ls_btn_bar_raised_slot(sf,s_tools,tools,ntools,-1,LS_BTN_SLOT_QUICK);
    area.y+=th;area.h-=th;
    }

    s_square_keys = NULL;
    if (ls_tui_is_square() && area.h >= 18) {
        /* Three or four keys for what is on the glass; a tap on an aircraft
           opens it. The rest is on the bottom sheet. */
        const bool page = s_detail || s_weather || s_log;
        const ls_btn_t paged[] = {{"PREVIOUS"}, {"BACK"}, {"NEXT"}};
        const ls_btn_t mapped[] = {{"LIST"}, {"ZOOM-"}, {"ZOOM+"}, {.label = "FOLLOW", .on = follow_mode() != LS_FOLLOW_OFF}};
        const ls_btn_t listed[] = {{"MAP"}, {.label = "FOLLOW", .on = follow_mode() != LS_FOLLOW_OFF}, {"DETAILS"}};
        s_square_keys = page ? "ubd" : s_radar_only ? "v-=f" : "vfe";
        ls_btn_bar_grid_slot(sf, tui_rect_make(area.x, area.y + area.h - 3, area.w, 3), page ? paged : s_radar_only ? mapped : listed,
                             (int)strlen(s_square_keys), -1, LS_BTN_SLOT_SCREEN, 1, NULL);
        area.h -= 3;
    } else if (ls_tui_compact() && area.h >= 8 && area.w >= 42) {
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
        const int nav_h = ls_tui_is_wide() ? 3 : 5;
        const bool wide=ls_tui_is_wide() && ls_tui_keys_shown();
        const char *labels[] = {wide ? "UP prev" : "PREVIOUS", (s_detail || s_weather) ? "BACK" :
                               wide ? "ENTER info" : "DETAILS", wide ? "DOWN next" : "NEXT"};
        const int step = (area.w - 1) / 3;
        for (int i = 0; i < 3; i++) {
            const int x = area.x + i * step;
            const int w = i == 2 ? area.x + area.w - x : step + 1;
            const tui_rect box = tui_rect_make(x, area.y + area.h - nav_h, w, nav_h);
            s_nav[i] = box;
            if (i < 2) s_nav[i].w--;
            ls_panel_box(sf, box, NULL, TUI_CYAN);
            const tui_rect face = tui_rect_make(x + 1, box.y + 1, w - 2, nav_h - 2);
            ls_fill_dither(sf, face, LS_DITHER_LIGHT, TUI_CYAN);
            ls_dither_label(sf, face, (face.h - 1) / 2, labels[i],
                            TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        }
        area.h -= nav_h;
    }

    if (s_log) { draw_flights(sf, area, now); return; }
    if (s_weather) { draw_weather(sf, area, now); return; }
    if (s_detail && sel) { draw_detail(sf, area, sel, now); return; }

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

    /* Stack all sixteen contacts above the radar in portrait.
   Keep the list height fixed so arriving contacts cannot move the scope. */
    int list_rows = ADSB_MAX_TRACKED + LIST_CHROME_ROWS;
    if(list_rows>area.h-RADAR_MIN_ROWS) list_rows=area.h-RADAR_MIN_ROWS;
    if(ls_tui_is_square()) list_rows=0;   /* the map has a page */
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
    if(k==LS_TK_CHAR && (ch=='r'||ch=='R')) {ls_rsel_open(LS_RSEL_ADSB,radio_chosen);return true;}
    if(k==LS_TK_CHAR && (ch=='x'||ch=='X') && s_radios_key.w && ls_radios_open) {ls_radios_open();return true;}
    if(k==LS_TK_CHAR && ls_opt_key(&CTX_ADSB,ch)) return true;
    if(k==LS_TK_CHAR && (ch=='v'||ch=='V')) {s_radar_only=!s_radar_only;s_detail=false;return true;}
    if(k==LS_TK_CHAR && (ch=='m'||ch=='M'||ch=='h'||ch=='H')) {
        ls_args_t a={0};ls_val_t out;
        ls_action_call(ch=='m'||ch=='M'?"map.here":"map.home",&a,&out,ls_quick_grant_builtin());
        if(ch=='m'||ch=='M') {
            float lat,lon;
            if(settings_get_home(&lat,&lon) && fabs(lat)<=85) {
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
#if LS_TUI_HAS_COMPACT
    /* The map in the desk layout is this one: its taps are handled below. */
    if (desk_layout() && !hit(s_radar_rect, col, row)) return ls_adsb_desk_touch(col, row);
#endif
    if (s_square_keys) {
        const int i = ls_btn_hit(col, row);
        if (i >= 0 && i < (int)strlen(s_square_keys)) {
            const char c = s_square_keys[i];
            if (c == 'b' && s_log) return key(LS_TK_ESC, 0);
            return c == 'u' ? key(LS_TK_UP, 0) : c == 'd' ? key(LS_TK_DOWN, 0)
                 : c == 'b' || c == 'e' ? key(LS_TK_ENTER, 0) : key(LS_TK_CHAR, c);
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
    if (s_detail) return true;
    if (ls_rsel_sdr_missing_touch(col, row, LS_RSEL_ADSB, radio_chosen, NULL)) return true;
    if (s_radios_key.w && hit(s_radios_key, col, row) && ls_radios_open) { ls_radios_open(); return true; }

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

    if (hit(s_list_rect, col, row)) {
        if (ls_drag_scroll_tap_is_lift(&s_drag)) return true;   /* the end of a drag, not a choice */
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
    /* The map is shared, and the full map may have moved it since: FOLLOW
       places the mini map afresh, keeping any ZOOM+ or - on its fit. */
    ls_follow_reset(&s_follow);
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
static void leave(void) { s_detail = s_weather = s_log = false; ls_map_preview_leave(); }

const ls_tui_screen_t ls_scr_adsb = {
    /* an aircraft list with no receiver behind it is an empty table. */
    .radio = "ADS-B",
    .name = "ADSB",
    .hint = "UP/DOWN aircraft  ENTER details  F follow  L flight log  R radio  O options  ESC back",
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
#if LS_TUI_HAS_COMPACT
    .wheel = true,
#endif
};
