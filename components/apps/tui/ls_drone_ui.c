/* DRONES: early warning for drone control and video links, receive only.
 *
 * Four pages under one bar. WATCH lists every link the watch hears, strongest
 * and closing first. BANDS draws the 900 MHz, 2.4 GHz and 5.8 GHz lanes with
 * the scan position each source last actually measured. REMOTE ID is the
 * existing ASTM Remote ID radar/list/detail. FIND turns one link into a big
 * strength readout to walk toward or away from.
 *
 * Nothing here moves on a timer. The rotors turn one step per real
 * measurement, cursors sit where the radio last measured, bars and
 * sparklines are the watch's own RSSI history. */
#include "ls_rf_panel.h"
static const char gain_owner;
#include "ls_drone_watch.h"
#include "ls_rid_ui.h"
#include "ls_rid_lent.h"
#include "ls_rid.h"
#include "ls_rid_wifi.h"
#include "../../../app-sdk/lib/lap_drone.h"
#include "ls_drone_wide.h"
#include "ls_drone_video.h"
#include "ls_options.h"
#include "ls_tui_ui.h"
#include "ls_slide.h"
#include "ls_desk_appbar.h"
#include "ls_compass_art.h"
#include "ls_braille.h"
#include "ls_bearing_view.h"
#include "ls_i18n.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ls_textpack.h"
#include "ls_gps.h"
#include "ls_mesh.h"
#include "ls_radios_stop.h"
#include <errno.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
static struct tm *gmtime_r(const time_t *t, struct tm *m) { return gmtime_s(m, t) ? NULL : m; }
#endif

#define INK(c)  ls_ink_hue(TUI_ATTR((c), TUI_BLACK))
#define BRIGHT(c) INK((c) | TUI_BRIGHT)

enum { PG_WATCH, PG_BANDS, PG_RID, PG_FIND, PG_LOG, PG_N };

/* PSRAM .bss is zeroed at boot: no initializers on these. */
#define VIEW_N (LS_DW_ENTRIES + LS_RID_GEAR + LS_DRONE_WIDES)
static EXT_RAM_BSS_ATTR ls_drone_watch_entry_t s_view[VIEW_N];
static EXT_RAM_BSS_ATTR ls_dot_t s_dots[112 * 66];
static int s_count, s_links, s_order[VIEW_N], s_row_y[VIEW_N];     /* s_links: those of s_count that may be a drone's own signal */
static int s_page, s_pick;
static const char *s_has;          /* the app that has the LoRa radio and keeps the watch from it */
static bool s_let_go;              /* nobody has it any more; the watch finds that out source by source */
static uint64_t s_pick_id;
static int64_t s_refreshed;
EXT_RAM_BSS_ATTR static ls_drone_watch_status_t s_status;
/* The page's rows: the watch's six sources and the search for digital video, which runs with the page alone. */
#define SRC_VIDEO LS_DW_SOURCES
#define SRC_N (LS_DW_SOURCES + 1)
static ls_drone_video_state_t s_video;
static ls_dw_cursor_t s_cur[LS_DW_SOURCES];
static int64_t s_cur_seen[LS_DW_SOURCES];
static unsigned s_rotor;            /* advances once per real measurement */
static bool s_session_on;           /* watch switched on by opening the app */
static bool s_background;           /* keep it on after leaving */
static tui_rect s_list;

static const char *label(ls_dw_source_t s);
static const char *conf_word(ls_dw_confidence_t c);

#ifndef LS_DRONES_ROOT
#define LS_DRONES_ROOT "/sdcard/lakeshark"
#endif
#define LOG_N 48
#define HEARD_Q 8
typedef struct {
    uint64_t id, centre_hz;
    int64_t first_us, last_us;
    ls_dw_source_t source;
    ls_dw_confidence_t conf;
    unsigned band_mhz;
    float peak;
    bool calibrated, placed;
    double lat, lon;
    char channel[16], identity[24];
} contact_t;
static EXT_RAM_BSS_ATTR contact_t s_log[LOG_N];
static int s_log_n, s_log_top;
static EXT_RAM_BSS_ATTR ls_drone_watch_entry_t s_heard[HEARD_Q];
static EXT_RAM_BSS_ATTR ls_gps_state_t s_heard_gps, s_ui_gps;
static double s_heard_at[HEARD_Q][2];

/* FIND's bearing map (ls_bearing.h): the picked link's levels filed under
   the heading the board pointed at when each was heard. A new link starts a
   new map. The blips are the levels filed, where they were heard. */
#define HITS 16
typedef struct { float deg, dbm; int64_t us; } hit_t;
static EXT_RAM_BSS_ATTR ls_brg_map_t s_brg;
static EXT_RAM_BSS_ATTR hit_t s_hits[HITS];
static EXT_RAM_BSS_ATTR ls_brg_live_t s_live;
static int s_hit_n, s_hit_next;
static uint64_t s_brg_id;
static int64_t s_brg_last;
static uint16_t s_brg_seen[2];
/* FIND's switches, kept as how each differs from its default so a zeroed
   boot reads the defaults: the map on, north up, the bubble on, walking
   kept out, face down holds, a shake does not. */
enum { FO_MAP = 1, FO_UP = 2, FO_BUBBLE = 4, FO_WEIGH = 8, FO_FLIP = 16, FO_SHAKE = 32 };
#define FO_DEFAULT (FO_MAP | FO_BUBBLE | FO_WEIGH | FO_FLIP)
static unsigned s_find_flip;
static bool fo(unsigned bit) { return ((FO_DEFAULT ^ s_find_flip) & bit) != 0; }
static bool s_heard_fix[HEARD_Q];
static volatile uint32_t s_q_head, s_q_tail;
static bool s_q_busy;
static bool s_hooked;
static char s_said[64];
static int64_t s_said_us;

static void heard(uint64_t id, bool approaching, void *ctx)
{
    (void)approaching; (void)ctx;
    if (__atomic_test_and_set(&s_q_busy, __ATOMIC_ACQUIRE)) return;
    const uint32_t h = __atomic_load_n(&s_q_head, __ATOMIC_RELAXED);
    if (h - __atomic_load_n(&s_q_tail, __ATOMIC_ACQUIRE) < HEARD_Q && ls_drone_watch_read(id, &s_heard[h % HEARD_Q])) {
        ls_gps_get(&s_heard_gps);
        s_heard_fix[h % HEARD_Q] = s_heard_gps.fix;
        s_heard_at[h % HEARD_Q][0] = s_heard_gps.lat_deg;
        s_heard_at[h % HEARD_Q][1] = s_heard_gps.lon_deg;
        __atomic_store_n(&s_q_head, h + 1, __ATOMIC_RELEASE);
    }
    __atomic_clear(&s_q_busy, __ATOMIC_RELEASE);
}

static void log_merge(const ls_drone_watch_entry_t *e, bool fix, double lat, double lon)
{
    contact_t *c = NULL;
    for (int i = 0; i < s_log_n && !c; i++) if (s_log[i].id == e->id) c = &s_log[i];
    if (!c) {
        if (s_log_n < LOG_N) c = &s_log[s_log_n++];
        else {
            c = &s_log[0];
            for (int i = 1; i < s_log_n; i++) if (s_log[i].last_us < c->last_us) c = &s_log[i];
        }
        memset(c, 0, sizeof(*c));
        c->id = e->id;
        c->first_us = e->first_us;
        c->peak = -999.0f;
    }
    c->source = e->source;
    c->centre_hz = e->centre_hz;
    c->band_mhz = e->band_mhz;
    c->calibrated = e->calibrated;
    if (e->last_us > c->last_us) c->last_us = e->last_us;
    if (e->first_us && e->first_us < c->first_us) c->first_us = e->first_us;
    if (e->confidence > c->conf) c->conf = e->confidence;
    snprintf(c->channel, sizeof(c->channel), "%s", e->channel);
    if (e->identity[0]) snprintf(c->identity, sizeof(c->identity), "%.23s", e->identity);
    if (e->peak_dbm > c->peak) {
        c->peak = e->peak_dbm;
        if (fix) { c->placed = true; c->lat = lat; c->lon = lon; }
    }
}

static void log_take(int64_t now)
{
    uint32_t t = __atomic_load_n(&s_q_tail, __ATOMIC_RELAXED);
    const uint32_t h = __atomic_load_n(&s_q_head, __ATOMIC_ACQUIRE);
    for (; t != h; t++)
        log_merge(&s_heard[t % HEARD_Q], s_heard_fix[t % HEARD_Q], s_heard_at[t % HEARD_Q][0], s_heard_at[t % HEARD_Q][1]);
    __atomic_store_n(&s_q_tail, t, __ATOMIC_RELEASE);
    static int64_t gps_us;
    if (!gps_us || now - gps_us > 1000000) { ls_gps_get(&s_ui_gps); gps_us = now; }
}

static void said(const char *s) { snprintf(s_said, sizeof(s_said), "%s", s); s_said_us = esp_timer_get_time(); }

static void wall(char *out, size_t n, int64_t us, int64_t now)
{
    const time_t t = time(NULL);
    struct tm tm;
    if (t > 1600000000) {
        const time_t at = t - (time_t)((now - us) / 1000000);
        if (gmtime_r(&at, &tm)) { strftime(out, n, "%H:%M:%SZ", &tm); return; }
    }
    snprintf(out, n, "-%lds", (long)((now - us) / 1000000));
}

static void log_save(void)
{
    if (!s_log_n) { said("Nothing in the log to save"); return; }
#ifdef _WIN32
    _mkdir(LS_DRONES_ROOT); _mkdir(LS_DRONES_ROOT "/drones");
#else
    mkdir(LS_DRONES_ROOT, 0775); mkdir(LS_DRONES_ROOT "/drones", 0775);
#endif
    const int64_t now = esp_timer_get_time();
    const time_t t = time(NULL);
    struct tm tm;
    char name[40], path[96];
    if (t > 1600000000 && gmtime_r(&t, &tm)) strftime(name, sizeof(name), "contacts-%Y%m%d-%H%M%S.csv", &tm);
    else snprintf(name, sizeof(name), "contacts-up%lld.csv", (long long)(now / 1000000));
    snprintf(path, sizeof(path), LS_DRONES_ROOT "/drones/%s", name);
    FILE *f = fopen(path, "w");
    if (!f) { said(errno == ENOENT ? "SAVE needs the SD card" : "The card would not take the file"); return; }
    fputs("first,last,seconds,source,channel,band_mhz,centre_hz,peak,unit,confidence,identity,lat,lon\n", f);
    for (int i = 0; i < s_log_n; i++) {
        const contact_t *c = &s_log[i];
        char a[24], b[24];
        wall(a, sizeof(a), c->first_us, now);
        wall(b, sizeof(b), c->last_us, now);
        fprintf(f, "%s,%s,%lld,%s,%s,%u,%llu,%.1f,%s,%s,%s,", a, b, (long long)((c->last_us - c->first_us) / 1000000),
                label(c->source), c->channel, c->band_mhz, (unsigned long long)c->centre_hz, (double)c->peak,
                c->calibrated ? "dBm" : "dB", conf_word(c->conf), c->identity);
        if (c->placed) fprintf(f, "%.6f,%.6f\n", c->lat, c->lon);
        else fputs(",\n", f);
    }
    const bool ok = !ferror(f);
    if (fclose(f) || !ok) { said("SD write failed"); return; }
    snprintf(s_said, sizeof(s_said), "%d contacts to %s", s_log_n, name);
    s_said_us = esp_timer_get_time();
}

static const char *label(ls_dw_source_t s)
{
    static const char *const L[] = { "ELRS 900", "ELRS 2.4", "900 HOPPER",
                                     "2.4 WIDEBAND", "5.8 ANALOG FPV", "REMOTE ID", "WI-FI", "2.4 VIDEO" };
    return (unsigned)s <= LS_DW_VIDEO24 ? ls_tr(L[s]) : "?";
}
static uint8_t conf_hue(ls_dw_confidence_t c)
{
    return c == LS_DW_CONFIRMED ? TUI_MAGENTA : c == LS_DW_LIKELY ? TUI_RED : c == LS_DW_SEEN ? TUI_WHITE : TUI_YELLOW;
}
static const char *conf_word(ls_dw_confidence_t c)
{
    return ls_tr(c == LS_DW_CONFIRMED ? "NAMED" : c == LS_DW_LIKELY ? "LIKELY" : c == LS_DW_SEEN ? "SIGNAL" : "POSSIBLE");
}

/* WATCH's three groups, and for each entry why it stands where it does. */
_Static_assert((int)LS_DW_RID == LAP_DRONE_RID && (int)LS_DW_GEAR == LAP_DRONE_GEAR, "watch source order");
static lap_drone_group_t group(const ls_drone_watch_entry_t *e)
{
    return lap_drone_group((lap_drone_source_t)e->source, e->identity[0] != 0, e->confidence != LS_DW_SEEN);
}
static const char *reason(const ls_drone_watch_entry_t *e)
{
    if (e->source == LS_DW_VIDEO24) {
        static char t[64];
        ls_drone_video_reason(e->centre_hz, t, sizeof(t));
        return t;
    }
    return lap_drone_reason((lap_drone_source_t)e->source, group(e), e->confidence >= LS_DW_LIKELY,
                            e->link_rate_hz != 0, e->link_hits == LAP_WIDE_NARROW);
}

/* ----------------------------------------------------------- data */

static bool closer(int a, int b)
{
    const ls_drone_watch_entry_t *x = &s_view[a], *y = &s_view[b];
    if (group(x) != group(y)) return group(x) < group(y);
    const bool ax = x->trend == LS_DW_APPROACHING, ay = y->trend == LS_DW_APPROACHING;
    if (ax != ay) return ax;
    if (!!x->link_rate_hz != !!y->link_rate_hz) return !x->link_rate_hz;
    if (x->link_rate_hz) return x->last_us > y->last_us;
    return x->rssi_dbm > y->rssi_dbm;
}

static void ears(int64_t now);
static void cover_note(int src, uint32_t lo_mhz, uint32_t hi_mhz, int64_t now);
static void cover_box(tui_surface *sf, tui_rect r, int64_t now);
static bool covered(void);

/* An app left running keeps the LoRa radio until something stops it, and then four of the six sources hear nothing.
   RADIOS knows whose task has it, and how to switch that app off. */
#define HELD "another app holds the radio"
static bool radio_taken(char owner[32], const char **app)
{
    static EXT_RAM_BSS_ATTR ls_mesh_socket_t so;
    ls_mesh_socket_get(&so);
    snprintf(owner, 32, "%s", so.owner);
    s_let_go = !so.held || !strncmp(so.owner, "drone", 5);
    return !s_let_go && ls_radios_who(so.owner, app) && *app;
}
static void has_it(void)
{
    char owner[32];
    const char *app = NULL;
    bool said = false;
    for (int i = 0; i < LS_DW_SOURCES; i++) said |= !strcmp(s_status.reason[i], HELD);
    s_has = s_status.enabled && said && radio_taken(owner, &app) ? app : NULL;
}
static void take_radio(void)
{
    char owner[32];
    const char *app = NULL;
    if (radio_taken(owner, &app)) (void)ls_radios_stop(owner, &app);
    s_has = NULL;
}
static bool take_shown(void) { return s_has && (s_page == PG_WATCH || s_page == PG_BANDS); }

static void refresh(int64_t now)
{
    ls_dw_cursor_t cur[LS_DW_SOURCES];
    ls_drone_watch_cursor(cur);
    for (int i = 0; i < LS_DW_SOURCES; i++) {
        if (cur[i].us && cur[i].us != s_cur[i].us) {
            s_rotor++; s_cur_seen[i] = now;
            cover_note(i, cur[i].lo_mhz, cur[i].hi_mhz, now);
        }
        s_cur[i] = cur[i];
    }
    const int64_t before = s_video.last_us;
    ls_drone_video_state(&s_video);
    if (s_video.last_us != before) { s_rotor++; cover_note(LS_DW_VIDEO24, s_video.lo_mhz, s_video.hi_mhz, now); }
    if (now - s_refreshed < 250000) return;
    s_refreshed = now;
    size_t n = ls_drone_watch_snapshot(s_view, LS_DW_ENTRIES);
    if (n != (size_t)-1) {
        s_count = (int)(n > LS_DW_ENTRIES ? LS_DW_ENTRIES : n);
        /* A drone that sends its number over Bluetooth and Wi-Fi is one drone. */
        for (int i = 0; i < s_count; i++) for (int j = i + 1; j < s_count; j++) {
            if (s_view[i].source != LS_DW_RID || s_view[j].source != LS_DW_RID || !s_view[i].identity[0] ||
                strcmp(s_view[i].identity, s_view[j].identity)) continue;
            if (s_view[j].last_us > s_view[i].last_us) s_view[i] = s_view[j];
            s_view[j--] = s_view[--s_count];
        }
        s_count += ls_rid_wifi_gear(s_view + s_count, VIEW_N - s_count, now);
        const int own = s_count;
        s_count += ls_drone_wide(s_view + s_count, VIEW_N - s_count, now);
        /* A wide signal whose symbols say what it is has its entry already. */
        for (int i = own; i < s_count; i++) for (int j = 0; j < own; j++)
            if (s_view[j].source == LS_DW_VIDEO24 && llabs((long long)(s_view[i].centre_hz - s_view[j].centre_hz)) < 7000000) {
                s_view[i--] = s_view[--s_count];
                break;
            }
    }
    ls_drone_watch_status_t st;
    if (ls_drone_watch_status(&st)) s_status = st;
    has_it();
    ears(now);
    s_links = 0;
    for (int i = 0; i < s_count; i++) { s_order[i] = i; s_links += s_view[i].confidence != LS_DW_SEEN && s_view[i].source != LS_DW_GEAR; }
    for (int i = 1; i < s_count; i++) {
        int v = s_order[i], j = i;
        while (j > 0 && closer(v, s_order[j - 1])) { s_order[j] = s_order[j - 1]; j--; }
        s_order[j] = v;
    }
    s_pick = 0;
    for (int i = 0; i < s_count; i++) if (s_view[s_order[i]].id == s_pick_id) { s_pick = i; break; }
    if (s_count) s_pick_id = s_view[s_order[s_pick]].id;
    log_take(now);
    for (int i = 0; i < s_count; i++)
        log_merge(&s_view[i], s_ui_gps.fix, s_ui_gps.lat_deg, s_ui_gps.lon_deg);
}

static const ls_drone_watch_entry_t *picked(void)
{
    return s_count ? &s_view[s_order[s_pick]] : NULL;
}

/* What a quiet sky is worth: the sources that really listened within the last
   round, one bit each. The bands share one radio, so a source that waits its
   turn counts for as long as the watch keeps coming round to it. */
#define EARS_ALL ((1u << SRC_N) - 1)
static unsigned s_ears;
static int64_t s_quiet_us;      /* since when nothing was heard with these ears */
static void ears(int64_t now)
{
    unsigned got = 0;
    int64_t round = (int64_t)s_status.cycle_ms * 2000;
    if (round < 5000000) round = 5000000;
    for (int i = 0; s_status.enabled && i < LS_DW_SOURCES; i++)
        if (s_status.running[i] || (i != LS_DW_RID && s_cur[i].us && now - s_cur_seen[i] < round)) got |= 1u << i;
    if (s_status.enabled && ls_drone_video_holds() && (s_status.sources >> LS_DW_RID & 1)) got |= 1u << LS_DW_RID;    /* it waits its turn */
    if (s_status.enabled && s_video.hears) got |= 1u << SRC_VIDEO;
    if (got != s_ears || s_count || !s_quiet_us) s_quiet_us = now;
    s_ears = got;
}
static int running_sources(void) { return __builtin_popcount(s_ears); }
/* Why a source hears nothing, in words that name the part it needs: the watch
   passes on what the radio layer said, which is "unavailable" for no HackRF. */
static const char *why_silent(int src, const char *none)
{
    static const struct { int8_t src; const char *said, *means; } WORD[] = {
        { LS_DW_ANALOG58, "unavailable", "no HackRF plugged in" },
        { LS_DW_ANALOG58, "busy", "another app has the HackRF" },
        { LS_DW_ANALOG58, "HackRF disconnected/read failed", "HackRF unplugged" },
        { -1, "LR2021 HF RSSI input unavailable", "this LoRa radio has no 2.4 GHz" },
        { -1, "RSSI_INST unavailable", "this LoRa radio cannot measure" },
        { -1, "BLE hardware unavailable", "no Bluetooth receiver" },
        { -1, "radio lease busy", "the radio is not free yet" },
    };
    const char *said = s_status.reason[src];
    if (s_has && !strcmp(said, HELD)) {
        static char t[40];
        snprintf(t, sizeof(t), ls_tr("used by %s"), s_has);
        return t;
    }
    if (s_let_go && !strcmp(said, HELD)) return ls_tr("waiting for its turn");
    for (unsigned i = 0; i < sizeof(WORD) / sizeof(WORD[0]); i++)
        if ((WORD[i].src < 0 || WORD[i].src == src) && !strcmp(said, WORD[i].said)) return ls_tr(WORD[i].means);
    return said[0] ? ls_tr(said) : none;
}
/* Remote ID is switched on here and an app has its radio (ls_drone_watch.c's words). */
static bool rid_lent(void) { return s_status.enabled && !ls_drone_video_holds() && !strncmp(s_status.reason[LS_DW_RID], "paused: Wi-Fi", 13); }
/* The most that can be said of a sky without a link in it, in the colour it
   deserves, and what is missing from it. */
static const char *quiet_word(char *t, size_t n, const char **miss, uint8_t *ink)
{
    *ink = BRIGHT(TUI_YELLOW);
    if (!s_status.enabled) { *miss = LS_KEYS("Tap WATCH or press W to listen.", "Tap WATCH to listen."); return "WATCH OFF"; }
    *miss = "";
    /* A watch that is deaf says so before anything it did not hear. */
    if (rid_lent()) { static char who[64]; ls_rid_lent_text(who, sizeof(who)); *miss = who; return "REMOTE ID NOT LISTENING"; }
    if (!s_ears) return "NO RADIO LISTENING";
    if (s_ears == 1u << LS_DW_RID) { *miss = "Hears drones that say who they are."; return "REMOTE ID ONLY"; }
    if (s_ears == EARS_ALL) { *miss = "No drone link heard on any band."; *ink = BRIGHT(TUI_GREEN); return "SKY QUIET"; }
    *miss = "What the others would hear is missed.";
    snprintf(t, n, "QUIET, %d OF %d LISTENING", running_sources(), SRC_N);
    return t;
}
static int approaching(void)
{
    int n = 0;
    for (int i = 0; i < s_count; i++) n += s_view[i].trend == LS_DW_APPROACHING && s_view[i].confidence != LS_DW_SEEN;
    return n;
}

/* ---------------------------------------------------------- drawing */

static void put(tui_surface *sf, tui_rect a, int x, int y, const char *s, uint8_t ink)
{
    tui_put_str(sf, a, x, y, s, ink);
}

/* Quad art. Rotors step through - \ | / once per real measurement; the
   eye is red while any link is heard. 17 columns by 5 rows. */
static void art(tui_surface *sf, tui_rect a, int x, int y, bool compact)
{
    static const char spin[] = "-\\|/";
    const char r = spin[s_rotor & 3], r2 = spin[(s_rotor + 2) & 3];
    const uint8_t rotor = s_status.enabled ? BRIGHT(TUI_CYAN) : LS_ATTR_FAINT;
    const uint8_t arm = INK(TUI_WHITE), body = BRIGHT(TUI_YELLOW);
    const uint8_t eye = s_links ? BRIGHT(TUI_RED) : BRIGHT(TUI_GREEN);
    char rp[4] = { '(', r, ')', 0 }, rq[4] = { '(', r2, ')', 0 };
    if (compact) {   /* landscape: three rows */
        put(sf, a, x, y, rp, rotor); put(sf, a, x + 3, y, "\\_____/", arm); put(sf, a, x + 10, y, rq, rotor);
        put(sf, a, x + 3, y + 1, " [", arm); put(sf, a, x + 5, y + 1, "=", body);
        tui_put_char(sf, a, x + 6, y + 1, 'O', eye); put(sf, a, x + 7, y + 1, "=", body);
        put(sf, a, x + 8, y + 1, "] ", arm);
        put(sf, a, x, y + 2, rq, rotor); put(sf, a, x + 3, y + 2, "/     \\", arm); put(sf, a, x + 10, y + 2, rp, rotor);
        return;
    }
    put(sf, a, x, y, rp, rotor);              put(sf, a, x + 14, y, rq, rotor);
    put(sf, a, x + 2, y + 1, "\\\\  ___  //", arm);
    put(sf, a, x + 3, y + 2, "[=|", arm);
    put(sf, a, x + 6, y + 2, "_", body); tui_put_char(sf, a, x + 7, y + 2, 'O', eye);
    put(sf, a, x + 8, y + 2, "_", body); put(sf, a, x + 9, y + 2, "|=]", arm);
    put(sf, a, x + 2, y + 3, "//       \\\\", arm);
    put(sf, a, x, y + 4, rq, rotor);          put(sf, a, x + 14, y + 4, rp, rotor);
}

static const char *scanning_now(int64_t now)
{
    int best = -1;
    for (int i = 0; i < LS_DW_SOURCES; i++)
        if (s_cur[i].us && now - s_cur_seen[i] < 3000000 && (best < 0 || s_cur_seen[i] > s_cur_seen[best])) best = i;
    static char out[40];
    if (best < 0) return !s_status.enabled ? "" : s_ears ? "Remote ID" : ls_tr("waiting for a radio");
    snprintf(out, sizeof(out), "%s %lu %s", label((ls_dw_source_t)best), (unsigned long)((s_cur[best].lo_mhz + s_cur[best].hi_mhz) / 2), ls_tr("MHz"));
    return out;
}

static int header(tui_surface *sf, tui_rect a, int64_t now, bool slim)
{
    const bool wide = ls_tui_is_wide();
    if (slim) {         /* the rows are the page's: one line for the watch, and the page's name */
        static const char *const PAGE[] = { "WATCH", "BANDS", "REMOTE ID", "FIND", "LOG" };
        const int ap = approaching();
        char t[96];
        /* RID counts all broadcasters. WATCH counts links, on its own scan cycle. */
        if (s_page == PG_RID) snprintf(t, sizeof(t), "DRONE WATCH %s", s_status.enabled ? "ON" : "OFF");
        else snprintf(t, sizeof(t), ap ? "DRONE WATCH %s  %d heard  %d CLOSING" : "DRONE WATCH %s  %d heard", s_status.enabled ? "ON" : "OFF", s_links, ap);
        put(sf, a, a.x + 1, a.y, t, ap ? BRIGHT(TUI_RED) : s_status.enabled ? BRIGHT(TUI_GREEN) : LS_ATTR_DIM);
        if (s_page < (int)(sizeof(PAGE) / sizeof(PAGE[0])) && a.w - 2 > (int)(strlen(t) + strlen(PAGE[s_page]))) put(sf, a, a.x + a.w - 1 - (int)strlen(PAGE[s_page]), a.y, PAGE[s_page], BRIGHT(TUI_CYAN));
        return 1;
    }
    art(sf, a, a.x + 1, a.y, wide);
    const int tx = a.x + (wide ? 15 : 20);
    char s[96];
    const char *title = ls_tr("DRONE WATCH");
    put(sf, a, tx, a.y, title, BRIGHT(TUI_WHITE));
    put(sf, a, tx + (int)strlen(title) + 1, a.y, ls_tr(s_status.enabled ? "ON" : "OFF"),
        s_status.enabled ? BRIGHT(TUI_GREEN) : BRIGHT(TUI_RED));
    if (s_status.enabled) {
        snprintf(s, sizeof(s), ls_tr("%d/%d sources  cycle %.1fs"), running_sources(), SRC_N,
                 s_status.cycle_ms / 1000.0);
        const bool lent = rid_lent();
        put(sf, a, tx, a.y + 1, lent ? ls_tr("REMOTE ID NOT LISTENING") : s, lent ? BRIGHT(TUI_YELLOW) : LS_ATTR_DIM);
        put(sf, a, tx, a.y + 2, scanning_now(now), INK(TUI_CYAN));
    } else {
        put(sf, a, tx, a.y + 1, ls_tr("receive only, nothing sent"), LS_ATTR_DIM);
        put(sf, a, tx, a.y + 2, ls_tr(ls_tui_is_square() ? "not listening" : LS_KEYS("Tap WATCH or W to start", "Tap WATCH to start")), INK(TUI_YELLOW));
    }
    if (!wide) {
        if (s_links == 1) snprintf(s, sizeof(s), "%s", ls_tr("1 link heard"));
        else snprintf(s, sizeof(s), ls_tr("%d links heard"), s_links);
        put(sf, a, tx, a.y + 3, s, s_links ? BRIGHT(TUI_RED) : INK(TUI_GREEN));
        const int ap = approaching();
        if (ap) { snprintf(s, sizeof(s), ls_tr("%d CLOSING"), ap); put(sf, a, tx, a.y + 4, s, BRIGHT(TUI_RED)); }
        else put(sf, a, tx, a.y + 4, ls_tr(s_status.alerts ? "alerts on" : "alerts off"), LS_ATTR_DIM);
        return 6;
    }
    return 4;
}

/* RSSI history as a dot line, -110..-30 dBm over the cell box. */
static void spark(tui_surface *sf, tui_rect box, const ls_drone_watch_entry_t *e, uint8_t hue)
{
    const int w = box.w * 2, h = box.h * 3;
    if (w < 4 || h < 3 || w * h > (int)(sizeof(s_dots) / sizeof(s_dots[0]))) return;
    memset(s_dots, 0, (size_t)w * h * sizeof(s_dots[0]));
    const unsigned n = e->history_count > LS_DW_HISTORY ? LS_DW_HISTORY : e->history_count;
    for (int x = 0; x < w; x++) s_dots[(h - 1) * w + x] = (ls_dot_t){ TUI_BLACK | TUI_BRIGHT, true };
    for (unsigned i = 0; n >= 1 && i < n; i++) {
        const int x = n == 1 ? w - 1 : (int)(i * (w - 1) / (n - 1));
        float v = (e->history[i].dbm + 110.0f) / 80.0f;
        if (v < 0) v = 0;
        if (v > 1) v = 1;
        const int top = h - 1 - (int)lroundf(v * (h - 1));
        for (int y = top; y < h; y++)
            s_dots[y * w + x] = (ls_dot_t){ (uint8_t)(y == top ? hue | TUI_BRIGHT : hue), true };
    }
    ls_dots_blit(sf, box, s_dots, w);
}

static void trend_words(const ls_drone_watch_entry_t *e, char *out, size_t n, uint8_t *ink)
{
    if (e->trend == LS_DW_APPROACHING) { snprintf(out, n, ls_tr("<<< CLOSER %+.0fdB"), e->db_per_10s); *ink = BRIGHT(TUI_RED); }
    else if (e->trend == LS_DW_RECEDING) { snprintf(out, n, ls_tr("FARTHER >>> %+.0fdB"), e->db_per_10s); *ink = BRIGHT(TUI_GREEN); }
    else { snprintf(out, n, "%s", ls_tr("steady")); *ink = LS_ATTR_DIM; }
}

static void sources(tui_surface *sf, tui_rect a, int64_t now, int top, bool rid)
{
    static const char *const BAND[SRC_N] = { "902-928 MHz", "2400-2480 MHz", "902-928 MHz", "2400-2480 MHz", "5650-5925 MHz", "Wi-Fi, Bluetooth", "2400-2483 MHz" };
    /* Each source: its name and band, what it hears or what is missed without it, and how it stands. Two rows
       where it is tight, one line in columns where it is wide, and with room to spare its place on a dial that is
       the same for all of them. */
    static const uint16_t MHZ[SRC_N][2] = { { 902, 928 }, { 2400, 2480 }, { 902, 928 }, { 2400, 2480 }, { 5650, 5925 }, { 2402, 2480 }, { 2400, 2483 } };
    static const char *const HEARS[SRC_N] = { "controls of long range drones", "controls of racing drones", "other controls and telemetry",
        "wide signals, video or Wi-Fi", "analog video to FPV goggles", "number and place sent by law", "video links by their symbols" };
    const bool cols = a.w >= 96;
    int per = (a.h - top - 1) / (SRC_N - !rid);
    per = per < 2 ? 2 : per > (cols ? 3 : 7) ? (cols ? 3 : 7) : per;
    for (int i = 0, row = 0; i < SRC_N; i++) {
        if (i == LS_DW_RID && !rid) continue;
        char s[128];
        const int y = a.y + top + row * per, room = cols ? a.w - 80 : a.w - 8;
        if (y + (cols ? 0 : 1) >= a.y + a.h - 1) break;
        const bool on = s_ears >> i & 1;
        tui_put_char(sf, a, a.x + 2, y, on ? '*' : '.', on ? BRIGHT(TUI_GREEN) : LS_ATTR_FAINT);
        put(sf, a, a.x + 4, y, label(i == SRC_VIDEO ? LS_DW_VIDEO24 : (ls_dw_source_t)i), on ? BRIGHT(TUI_CYAN) : INK(TUI_WHITE));
        put(sf, a, a.x + a.w - 2 - (int)strlen(BAND[i]), y, BAND[i], on ? INK(TUI_CYAN) : LS_ATTR_DIM);
        if (cols || per > 2) {
            snprintf(s, sizeof(s), "%s %s", ls_tr(on ? "hears" : "misses"), ls_tr(HEARS[i]));
            put(sf, a, a.x + (cols ? 22 : 6), y + (cols ? 0 : 1), s, on ? INK(TUI_GREEN) : INK(TUI_YELLOW));
        }
        if (i == SRC_VIDEO || (i == LS_DW_RID && on && !s_status.running[i]))
            snprintf(s, sizeof(s), "%.*s", room > 0 ? room : 0, ls_tr(i == LS_DW_RID ? "shares the C6" : !s_status.enabled ? "watch off" : s_video.reason));
        else if (on && !s_status.running[i]) snprintf(s, sizeof(s), "%s %d s", ls_tr("shares the radio, last listened"), (int)((now - s_cur_seen[i]) / 1000000));
        else snprintf(s, sizeof(s), "%.*s", room > 0 ? room : 0, why_silent(i, "-"));
        put(sf, a, a.x + (cols ? 61 : 6), y + (cols ? 0 : per > 2 ? 2 : 1), s, LS_ATTR_DIM);
        for (int k = 0, w = a.w - 16; per > 4 && !cols && k < w; k++) {
            const int lo = (MHZ[i][0] - 800) * w / 5200, hi = (MHZ[i][1] - 800) * w / 5200;
            const bool in = k >= lo && k <= hi;
            tui_put_char(sf, a, a.x + 6 + k, y + 3, in ? '=' : '-', in ? on ? BRIGHT(TUI_CYAN) : BRIGHT(TUI_YELLOW) : LS_ATTR_FAINT);
            if (!k) put(sf, a, a.x + 7 + w, y + 3, "6 GHz", LS_ATTR_FAINT);
        }
        row++;
    }
}
/* Without the chip Remote ID needs, its page says so and shows who listens meanwhile. */
static void rid_page(tui_surface *sf, tui_rect a, int64_t now)
{
    ls_rid_draw_body(sf, a);
    if (!ls_rid_lent_page() || a.h < LS_RID_LENT_ROWS + 5) return;
    a.y += LS_RID_LENT_ROWS; a.h -= LS_RID_LENT_ROWS;
    const int n = __builtin_popcount(s_ears & ~(1u << LS_DW_RID));
    char s[40];
    ls_panel_box(sf, a, "STILL LISTENING", n ? TUI_GREEN : TUI_YELLOW);
    snprintf(s, sizeof(s), ls_tr("%d of %d"), n, SRC_N - 1);
    put(sf, a, a.x + a.w - 3 - (int)strlen(s), a.y, s, n ? BRIGHT(TUI_GREEN) : BRIGHT(TUI_YELLOW));
    sources(sf, a, now, 1, false);
}
/* Entry i on a page that begins with entry `first`: four rows, one more for the name of its group or, where there is room,
   for a gap to the entry above. */
static bool heads(int i, int first) { return i == first || group(&s_view[s_order[i]]) != group(&s_view[s_order[i - 1]]); }
static int entry_rows(int i, int first, int gap) { return 4 + (heads(i, first) ? 1 : gap); }
static int list_rows(int gap)
{
    int n = 2;
    for (int i = 0; i < s_count; i++) n += entry_rows(i, 0, gap);
    return n;
}

static void watch_page(tui_surface *sf, tui_rect a, int64_t now)
{
    /* The list takes the rows it needs; LISTENED, where the watch has
       actually measured, takes what is left when that is enough to read.
       Nothing measured: the sources have the page to themselves. */
    int gap = 1;
    if (!covered()) {
    } else if (!ls_tui_is_wide() && a.w >= 40) {
        gap = a.h - list_rows(1) >= 15;
        const int need = s_count ? list_rows(gap) : 6 + SRC_N * 2;
        if (a.h - need >= 15) {
            cover_box(sf, tui_rect_make(a.x, a.y + need, a.w, a.h - need), now);
            a.h = need;
        }
    } else if (ls_tui_is_wide() && a.w >= 96 && a.h >= 15) {
        const int w = a.w / 2;
        cover_box(sf, tui_rect_make(a.x + w, a.y, a.w - w, a.h), now);
        a.w = w;
    }
    ls_panel_box(sf, a, s_links ? "LINKS HEARD / BY GROUP" : s_count && group(&s_view[s_order[0]]) == LAP_DRONE_PROBABLE ? "GEAR OF A DRONE MAKER" :
                 s_count ? "2.4 GHz SIGNAL, NO DRONE BY ITSELF" : "SKY",
                 s_links ? TUI_RED : s_count ? TUI_WHITE : TUI_GREEN);
    s_list = a;
    if (!s_count) {
        char word[40];
        const char *miss;
        uint8_t ink;
        const char *quiet = quiet_word(word, sizeof(word), &miss, &ink);    /* first: it sets the ink */
        put(sf, a, a.x + 2, a.y + 2, ls_tr(quiet), ink);
        put(sf, a, a.x + 2, a.y + 3, ls_tr(miss), LS_ATTR_DIM);
        if (s_ears) {
            const int sec = (int)((now - s_quiet_us) / 1000000);
            snprintf(word, sizeof(word), "for %d:%02d", sec / 60, sec % 60);
            put(sf, a, a.x + a.w - 2 - (int)strlen(word), a.y + 2, word, BRIGHT(TUI_WHITE));
        }
        sources(sf, a, now, 5, true);
        return;
    }
    /* The page that holds the picked one. */
    if (list_rows(1) > a.h) gap = 0;
    int first = 0, i;
    for (int k = 0, at = 0; k <= s_pick; k++) {
        if (at && at + entry_rows(k, first, gap) > a.h - 2) { first = k; at = 0; }
        at += entry_rows(k, first, gap);
    }
    for (i = 0; i < s_count; i++) s_row_y[i] = -1;
    int y = a.y + 1;
    for (i = first; i < s_count; i++, y += 4) {
        const ls_drone_watch_entry_t *e = &s_view[s_order[i]];
        const int g = group(e);
        if (y + entry_rows(i, first, gap) > a.y + a.h - 1 && i > first) break;
        const uint8_t hue = conf_hue(e->confidence);
        if (!heads(i, first)) y += gap;
        else {
            static const char *const NAME[] = { "IDENTIFIED", "PROBABLE", "UNKNOWN" };
            static const uint8_t HUE[] = { TUI_MAGENTA, TUI_RED, TUI_WHITE };
            int k = 0;
            for (int j = 0; j < s_count; j++) k += group(&s_view[j]) == g;
            char t[16];
            snprintf(t, sizeof(t), " %d ", k);
            const char *name = ls_tr(NAME[g]);
            for (int x = a.x + 3 + (int)strlen(name); x < a.x + a.w - 2; x++) tui_put_char(sf, a, x, y, '-', INK(HUE[g]));
            put(sf, a, a.x + 2, y, name, BRIGHT(HUE[g]));
            put(sf, a, a.x + a.w - 3 - (int)strlen(t), y, t, BRIGHT(HUE[g]));
            y++;
        }
        s_row_y[i] = y;
        char s[96], t[40];
        uint8_t tink;
        snprintf(s, sizeof(s), "%c%s", i == s_pick ? '>' : ' ', conf_word(e->confidence));
        put(sf, a, a.x + 1, y, s, i == s_pick ? BRIGHT(TUI_WHITE) : BRIGHT(hue));
        const char *where = e->channel[0] ? e->channel : NULL;
        if (e->link_rate_hz) snprintf(s, sizeof(s), "%s %u", where, e->band_mhz);
        else if (where) snprintf(s, sizeof(s), "%s  %s", label(e->source), where);
        else if (e->centre_hz) snprintf(s, sizeof(s), "%s  %.1f %s", label(e->source), e->centre_hz / 1e6, ls_tr("MHz"));
        else snprintf(s, sizeof(s), "%s  %.20s", label(e->source), e->identity[0] ? e->identity : "");
        snprintf(t, sizeof(t), "%.0fs", (now - e->last_us) / 1e6);
        const int age_x = a.x + a.w - 1 - (int)strlen(t);
        /* A Remote ID serial is 20 letters: on 48 columns it gives way to its age. */
        put(sf, tui_rect_make(a.x, a.y, age_x - 1 - a.x, a.h), a.x + 13, y, s, BRIGHT(TUI_CYAN));
        put(sf, a, age_x, y, t, LS_ATTR_DIM);
        put(sf, tui_rect_make(a.x, a.y, a.w - 1, a.h), a.x + 13, y + 1, ls_tr(reason(e)), LS_ATTR_DIM);
        float v = (e->rssi_dbm + 110.0f) / 80.0f;
        if (e->link_rate_hz) {
            snprintf(s, sizeof(s), "%u Hz  %u ch  %u hits  %u/100", e->link_rate_hz,
                     e->link_channels, e->link_hits, e->link_score);
            put(sf, a, a.x + 2, y + 2, s, BRIGHT(hue));
            continue;
        }
        snprintf(s, sizeof(s), e->calibrated ? "%4.0f dBm" : "%4.0f dB", e->rssi_dbm);
        put(sf, a, a.x + 2, y + 2, s, BRIGHT(TUI_WHITE));
        ls_meter_ascii(sf, a, a.x + 12, y + 2, a.w / 3, v < 0 ? 0 : v > 1 ? 1 : v, hue);
        trend_words(e, t, sizeof(t), &tink);
        put(sf, a, a.x + 13 + a.w / 3, y + 2, t, tink);
        /* the history line is a graph: a black strip of its own on the desk */
        ls_dab_art_strip(sf, tui_rect_make(a.x + 2, y + 3, a.w - 4, 1));
        spark(sf, tui_rect_make(a.x + 2, y + 3, a.w - 4, 1), e, hue);
        ls_dab_art_end();
    }
    if (i - first < s_count) {
        char t[32];
        snprintf(t, sizeof(t), " %d-%d of %d ", first + 1, i, s_count);
        put(sf, a, a.x + a.w - 2 - (int)strlen(t), a.y + a.h - 1, t, BRIGHT(TUI_WHITE));
    }
}

typedef struct { const char *title, *brief; unsigned lo, hi; ls_dw_source_t a, b; uint8_t hue; } lane_t;
static const lane_t LANES[] = {
    { "900 MHz  ELRS / HOPPERS", "900 MHz", 860, 930, LS_DW_ELRS900, LS_DW_HOPPER900, TUI_YELLOW },
    { "2.4 GHz  ELRS / WIDEBAND", "2.4 GHz", 2400, 2484, LS_DW_ELRS24, LS_DW_WIDE24, TUI_CYAN },
    { "5.8 GHz  ANALOG FPV", "5.8 GHz", 5645, 5945, LS_DW_ANALOG58, LS_DW_ANALOG58, TUI_MAGENTA },
};

static bool of_lane(const lane_t *L, ls_dw_source_t s) { return s == L->a || s == L->b || (s == LS_DW_VIDEO24 && L->b == LS_DW_WIDE24); }

static void lane(tui_surface *sf, tui_rect box, const lane_t *L, int64_t now)
{
    ls_panel_box(sf, box, ls_fit(box.w - 6, L->title, L->brief), L->hue);
    const int status_rows = L->b == L->a ? 1 : 2;
    tui_rect plot = tui_rect_make(box.x + 1, box.y + 1, box.w - 2, box.h - 3 - status_rows);
    const int w = plot.w * 2, h = plot.h * 3;
    if (w < 8 || h < 3 || w * h > (int)(sizeof(s_dots) / sizeof(s_dots[0]))) return;
    memset(s_dots, 0, (size_t)w * h * sizeof(s_dots[0]));
    for (int x = 0; x < w; x += 2) s_dots[(h - 1) * w + x] = (ls_dot_t){ TUI_BLACK | TUI_BRIGHT, true };
    for (int i = 0; i < s_count; i++) {
        const ls_drone_watch_entry_t *e = &s_view[i];
        if (e->link_rate_hz || !of_lane(L, e->source) || !e->centre_hz) continue;
        const double mhz = e->centre_hz / 1e6;
        if (mhz < L->lo || mhz > L->hi) continue;
        const int x = (int)((mhz - L->lo) * (w - 1) / (L->hi - L->lo));
        float v = (e->rssi_dbm + 110.0f) / 80.0f;
        if (v < 0.08f) v = 0.08f;
        if (v > 1) v = 1;
        const int top = h - 1 - (int)lroundf(v * (h - 1));
        const uint8_t hue = conf_hue(e->confidence);
        /* A line from the floor with a cap at the level: ASCII weight, not a block. */
        for (int y = top + 1; y < h; y++) s_dots[y * w + x] = (ls_dot_t){ hue, true };
        for (int dx = -2; dx <= 2; dx++)
            if (x + dx >= 0 && x + dx < w) s_dots[top * w + x + dx] = (ls_dot_t){ (uint8_t)(hue | TUI_BRIGHT), true };
    }
    ls_dots_blit(sf, plot, s_dots, w);
    /* Each link's level over its cap. */
    for (int i = 0; i < s_count; i++) {
        const ls_drone_watch_entry_t *e = &s_view[i];
        if (e->link_rate_hz || !of_lane(L, e->source) || !e->centre_hz) continue;
        const double mhz = e->centre_hz / 1e6;
        if (mhz < L->lo || mhz > L->hi) continue;
        float v = (e->rssi_dbm + 110.0f) / 80.0f;
        if (v < 0.08f) v = 0.08f;
        if (v > 1) v = 1;
        const int cx = plot.x + (int)((mhz - L->lo) * (plot.w - 1) / (L->hi - L->lo));
        const int cy = plot.y + (plot.h - 1) - (int)lroundf(v * (plot.h - 1)) - 1;
        char lv[8];
        snprintf(lv, sizeof(lv), "%.0f", e->rssi_dbm);
        int lx = cx - (int)strlen(lv) / 2;
        if (lx < plot.x) lx = plot.x;
        if (lx + (int)strlen(lv) > plot.x + plot.w) lx = plot.x + plot.w - (int)strlen(lv);
        if (cy >= plot.y) put(sf, box, lx, cy, lv, BRIGHT(conf_hue(e->confidence)));
    }
    char s[64];
    snprintf(s, sizeof(s), "%u", L->lo); put(sf, box, plot.x, plot.y + plot.h, s, LS_ATTR_DIM);
    snprintf(s, sizeof(s), "%u %s", L->hi, ls_tr("MHz")); put(sf, box, plot.x + plot.w - (int)strlen(s), plot.y + plot.h, s, LS_ATTR_DIM);
    /* The cursor: where a source in this lane last actually measured. */
    for (int k = 0; k < 2; k++) {
        const ls_dw_source_t src = k ? L->b : L->a;
        if (k && L->b == L->a) break;
        if (!s_cur[src].us || now - s_cur_seen[src] > 3000000) continue;
        const unsigned mid = (s_cur[src].lo_mhz + s_cur[src].hi_mhz) / 2;
        if (mid < L->lo || mid > L->hi) continue;
        const int cx = plot.x + (int)((mid - L->lo) * (unsigned)(plot.w - 1) / (L->hi - L->lo));
        tui_put_char(sf, box, cx, plot.y + plot.h, '^', BRIGHT(TUI_WHITE));
    }
    for (int k = 0; k < 2; k++) {
        const ls_dw_source_t src = k ? L->b : L->a;
        if (k && L->b == L->a) break;
        const bool on = s_ears >> src & 1;
        const char *l = label(src);
        if ((int)strlen(l) + 4 > box.w && strchr(l, ' ')) l = strchr(l, ' ') + 1;     /* the lane names the band */
        snprintf(s, sizeof(s), "%c %s %.*s", on ? '*' : '.', l, box.w - 18 > 0 ? box.w - 18 : 0,
                 on ? ls_tr("scanning") : why_silent(src, ls_tr("off")));
        put(sf, box, box.x + 2, box.y + box.h - 1 - status_rows + k, s, on ? INK(TUI_GREEN) : LS_ATTR_DIM);
    }
}

static void bands_page(tui_surface *sf, tui_rect a, int64_t now)
{
    const int n = 3;
    if (ls_tui_is_wide()) {
        const int w = a.w / n;
        for (int i = 0; i < n; i++)
            lane(sf, tui_rect_make(a.x + i * w, a.y, i == n - 1 ? a.w - i * w : w, a.h), &LANES[i], now);
    } else {
        const int h = a.h / n;
        for (int i = 0; i < n; i++)
            lane(sf, tui_rect_make(a.x, a.y + i * h, a.w, i == n - 1 ? a.h - i * h : h), &LANES[i], now);
    }
}

/* LISTENED: where in each band the watch has actually measured since this
   screen began keeping count. A measurement is a cursor the watch reports
   (ls_drone_watch_cursor), so every dot here is a real pass of the radio
   over that slice: a braille column per slice as tall as its passes, bright
   for the last five seconds. Links heard sit on the lane's scale in their
   confidence colour. Nothing moves until the radio measures again. A band
   nobody measured is one line. */
#define COVER_BINS 64
typedef struct { uint16_t hits[COVER_BINS]; int64_t last[COVER_BINS]; uint32_t passes; int64_t at; } cover_t;
static EXT_RAM_BSS_ATTR cover_t s_cover[3];
static EXT_RAM_BSS_ATTR uint8_t s_cover_on[3];   /* any pass yet */

static int cover_lane(int src)
{
    switch (src) {
    case LS_DW_ELRS900: case LS_DW_HOPPER900: return 0;
    case LS_DW_ELRS24: case LS_DW_WIDE24: case LS_DW_RID: case LS_DW_VIDEO24: return 1;
    case LS_DW_ANALOG58: return 2;
    }
    return -1;
}

static void cover_note(int src, uint32_t lo_mhz, uint32_t hi_mhz, int64_t now)
{
    const int k = cover_lane(src);
    if (k < 0) return;
    const lane_t *L = &LANES[k];
    if (hi_mhz < lo_mhz) { const uint32_t t = lo_mhz; lo_mhz = hi_mhz; hi_mhz = t; }
    if (hi_mhz < L->lo || lo_mhz > L->hi) return;
    if (lo_mhz < L->lo) lo_mhz = L->lo;
    if (hi_mhz > L->hi) hi_mhz = L->hi;
    const int span = (int)(L->hi - L->lo);
    int b0 = (int)((lo_mhz - L->lo) * (COVER_BINS - 1) / (unsigned)span);
    int b1 = (int)((hi_mhz - L->lo) * (COVER_BINS - 1) / (unsigned)span);
    cover_t *c = &s_cover[k];
    for (int b = b0; b <= b1 && b < COVER_BINS; b++) {
        if (c->hits[b] < 0xFFFF) c->hits[b]++;
        c->last[b] = now;
    }
    c->passes++;
    c->at = now;
    s_cover_on[k] = 1;
}

static bool covered(void) { return s_cover_on[0] || s_cover_on[1] || s_cover_on[2]; }

static void cover_box(tui_surface *sf, tui_rect r, int64_t now)
{
    ls_panel_box(sf, r, "LISTENED / WHERE THE RADIO MEASURED", TUI_CYAN);
    const int x = r.x + 2, w = r.w - 4, on = s_cover_on[0] + s_cover_on[1] + s_cover_on[2];
    if (w < 20 || !on) return;
    const int per = (r.h - 2 - (3 - on) * 2) / on;     /* title, braille rows, scale */
    int rows = per - 3;                        /* and a blank row between lanes */
    if (rows > 8) rows = 8;
    if (rows < 1) rows = per - 2;
    if (rows < 1) return;
    char s[48];
    for (int k = 0, y = r.y + 1; k < 3; y += s_cover_on[k++] ? per : 2) {
        const lane_t *L = &LANES[k];
        const cover_t *c = &s_cover[k];
        static const char *const NAME[3] = { "900 MHz", "2.4 GHz", "5.8 GHz" };
        /* the plan: where the links this lane watches for live */
        static const char *const PLAN[3] = { "ELRS/FHSS", "ELRS 2.4", "RACEBAND" };
        static const unsigned PLO[3] = { 902, 2400, 5645 }, PHI[3] = { 928, 2480, 5945 };
        put(sf, r, x, y, NAME[k], BRIGHT(L->hue));
        if (!s_cover_on[k]) snprintf(s, sizeof(s), "%s", ls_tr("not measured"));
        else {
            const long ago = (long)((now - c->at) / 1000000);
            snprintf(s, sizeof(s), "%lu %s, %ld s ago", (unsigned long)c->passes, ls_tr(c->passes == 1 ? "pass" : "passes"), ago);
        }
        put(sf, r, x + w - (int)strlen(s), y, s, s_cover_on[k] ? LS_ATTR_DIM : LS_ATTR_FAINT);
        if (x + 8 + (int)strlen(PLAN[k]) < x + w - (int)strlen(s)) put(sf, r, x + 8, y, PLAN[k], INK(L->hue));
        if (!s_cover_on[k]) continue;
        const int dots = rows * 4;
        for (int col = 0; col < w; col++) {
            int lv[2] = { 0, 0 };
            bool fresh = false, seen = false;
            for (int half = 0; half < 2; half++) {
                const int b = (col * 2 + half) * COVER_BINS / (w * 2);
                const int n = c->hits[b];
                if (!n) continue;
                seen = true;
                if (now - c->last[b] < 5000000) fresh = true;
                /* two dots a doubling: one pass is one dot, a thousand is twenty */
                int l = 1 + (int)(2.0f * log2f((float)n));
                lv[half] = l > dots ? dots : l;
            }
            const uint8_t at = fresh ? BRIGHT(L->hue) : INK(L->hue);
            for (int rr = 0; rr < rows; rr++) {
                unsigned bits = 0;
                const int floor_dot = (rows - 1 - rr) * 4;     /* dots below this row */
                for (int half = 0; half < 2; half++)
                    for (int d = 0; d < 4; d++)
                        if (lv[half] > floor_dot + d) bits |= ls_braille_dot((unsigned)d, half);
                if (bits) ls_braille_put(sf, r, x + col, y + 1 + rr, (int16_t)(0x2800 | bits), at);
                else if (rr == rows - 1 && !seen) tui_put_char(sf, r, x + col, y + 1 + rr, '.', LS_ATTR_FAINT);
            }
        }
        /* the scale, with the links heard on it and the cursor under it */
        const int sy = y + 1 + rows;
        for (int col = 0; col < w; col++) {
            const unsigned mhz = L->lo + (unsigned)col * (L->hi - L->lo) / (unsigned)(w - 1);
            const bool in = mhz >= PLO[k] && mhz <= PHI[k];
            tui_put_char(sf, r, x + col, sy, in ? '=' : '-', in ? INK(L->hue) : INK(TUI_BLUE));
        }
        if (k == 2)                       /* raceband R1..R8, where analog video sits */
            for (int ch = 0; ch < 8; ch++) {
                const unsigned f = 5658 + (unsigned)ch * 37;
                const int cx = x + (int)((f - L->lo) * (unsigned)(w - 1) / (L->hi - L->lo));
                if (cx > x + 4 && cx < x + w - 5)
                    tui_put_char(sf, r, cx, sy, (char)('1' + ch), INK(TUI_MAGENTA | TUI_BRIGHT));
            }
        snprintf(s, sizeof(s), "%u", L->lo);
        put(sf, r, x, sy, s, LS_ATTR_DIM);
        snprintf(s, sizeof(s), "%u", L->hi);
        put(sf, r, x + w - (int)strlen(s), sy, s, LS_ATTR_DIM);
        for (int i = 0; i < s_count; i++) {
            const ls_drone_watch_entry_t *e = &s_view[i];
            if (cover_lane(e->source) != k || !e->centre_hz) continue;
            const double mhz = e->centre_hz / 1e6;
            if (mhz < L->lo || mhz > L->hi) continue;
            tui_put_char(sf, r, x + (int)((mhz - L->lo) * (w - 1) / (L->hi - L->lo)), sy, '!',
                         BRIGHT(conf_hue(e->confidence)));
        }
        for (int src = 0; src < LS_DW_SOURCES; src++) {
            if (cover_lane(src) != k || !s_cur[src].us || now - s_cur_seen[src] > 3000000) continue;
            const unsigned mid = (s_cur[src].lo_mhz + s_cur[src].hi_mhz) / 2;
            if (mid < L->lo || mid > L->hi) continue;
            tui_put_char(sf, r, x + (int)((mid - L->lo) * (unsigned)(w - 1) / (L->hi - L->lo)), sy, '^', BRIGHT(TUI_WHITE));
        }
    }
}

/* The tower: one row per 8 dB from -110, lit to the current level. */
static void tower(tui_surface *sf, tui_rect a, const ls_drone_watch_entry_t *e, uint8_t hue, int64_t now)
{
    (void)now;
    char s[96], t[40];
    uint8_t tink;
    const int rows = a.h - 14 > 16 ? 16 : a.h - 14;
    float v = (e->rssi_dbm + 110.0f) / 80.0f;
    if (v < 0) v = 0;
    if (v > 1) v = 1;
    const int lit = (int)lroundf(v * rows);
    for (int r = 0; r < rows; r++) {
        const int level = rows - r;                 /* top row is strongest */
        const int bw = 4 + level * (a.w - 12) / (rows > 0 ? rows : 1);
        const uint8_t ink = level <= lit ? BRIGHT(level > rows * 2 / 3 ? TUI_RED : level > rows / 3 ? TUI_YELLOW : TUI_GREEN)
                                         : LS_ATTR_FAINT;
        for (int x = 0; x < bw && x < a.w - 6; x++)
            tui_put_char(sf, a, a.x + 3 + x, a.y + 4 + r, level <= lit ? '=' : '-', ink);
    }
    snprintf(s, sizeof(s), "%.0f %s   %s %.0f", e->rssi_dbm, e->calibrated ? "dBm" : ls_tr("dB"), ls_tr("peak"), e->peak_dbm);
    put(sf, a, a.x + 3, a.y + 5 + rows, s, BRIGHT(TUI_WHITE));
    trend_words(e, t, sizeof(t), &tink);
    put(sf, a, a.x + 3, a.y + 6 + rows, t, tink);
    spark(sf, tui_rect_make(a.x + 2, a.y + 8 + rows, a.w - 4, 2), e, hue);
    put(sf, a, a.x + 2, a.y + a.h - 2, ls_fit(a.w - 3, ls_tr("Turn slowly; stronger is closer or facing it."), ls_tr("Turn slowly; stronger is closer")), LS_ATTR_DIM);
}

static void brg_feed(const ls_drone_watch_entry_t *e, int64_t now)
{
    if (e->id != s_brg_id) {
        s_brg_id = e->id;
        ls_brg_clear(&s_brg);
        ls_brg_hold(&s_brg, false);
        s_hit_n = s_hit_next = 0;
        s_brg_last = 0;
    }
    if (e->last_us == s_brg_last) return;
    s_brg_last = e->last_us;
    /* A level from before the board last turned belongs to another heading. */
    if (now - e->last_us > 1500000) return;
    if (!ls_brg_add(&s_brg, &s_live.head, s_live.motion, fo(FO_WEIGH), e->rssi_dbm, now)) return;
    s_hits[s_hit_next] = (hit_t){ s_live.head.deg, e->rssi_dbm, now };
    s_hit_next = (s_hit_next + 1) % HITS;
    if (s_hit_n < HITS) s_hit_n++;
}

/* The bearing map in place of the tower: turn slowly on the spot and the
   strongest way shows as a lobe and a line, with how sure it is; walk and
   HOTTER / COLDER says which way the level goes. */
static void find_map(tui_surface *sf, tui_rect a, int top, const ls_drone_watch_entry_t *e, uint8_t hue, int64_t now)
{
    ls_brg_live(&s_live);
    if (ls_brg_gesture(&s_live, s_brg_seen, fo(FO_FLIP), fo(FO_SHAKE))) ls_brg_hold(&s_brg, !s_brg.frozen);
    brg_feed(e, now);
    ls_brg_fix_t f;
    ls_brg_fix(&s_brg, LS_BRG_PEAK, now, 0, &f);
    ls_compass_blip_t bl[HITS];
    int nb = 0;
    const float span = f.top - f.floor > 6 ? f.top - f.floor : 6;
    for (int i = 0; i < s_hit_n; i++) {
        const hit_t *h = &s_hits[i];
        const float age = (float)(now - h->us) / (float)LS_BRG_AGE_US;
        if (age >= 1 || !isfinite(h->deg)) continue;
        bl[nb++] = (ls_compass_blip_t){ h->deg, isfinite(f.floor) ? (h->dbm - f.floor) / span : 0.5f, age };
    }
    const tui_rect sc = tui_rect_make(a.x + 2, top, a.w - 4, a.y + a.h - 8 - top);
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) ls_dab_art_strip(sf, sc);
    else
#endif
    ls_ink_keep(sc);
    const ls_brg_view_t v = { &s_brg, &f, &s_live.head, s_live.pitch, s_live.roll, fo(FO_BUBBLE), fo(FO_UP),
                              s_brg.frozen, bl, nb, now };
    ls_brg_draw(sf, sc, &v);
    ls_dab_art_end();
    const int y = a.y + a.h - 8;
    ls_brg_readout(sf, a, a.x + 2, y, a.w - 4, &f, &s_live, e->calibrated ? "dBm" : "dB");
    spark(sf, tui_rect_make(a.x + 2, y + 3, a.w - 4, 2), e, hue);
    put(sf, a, a.x + 2, a.y + a.h - 2, ls_tui_is_square() ? (s_brg.frozen ? "HELD" : "Turn slowly once round")
                                          : ls_tr(s_brg.frozen ? "HELD: H or face down again to go on" : "Turn slowly once round  H hold  C clear"),
        s_brg.frozen ? BRIGHT(TUI_MAGENTA) : LS_ATTR_DIM);
}

static void find_page(tui_surface *sf, tui_rect a, int64_t now)
{
    const ls_drone_watch_entry_t *e = picked();
    ls_panel_box(sf, a, LS_TEXT(t_ls_drone_ui_find_walk_toward_the, "FIND / WALK TOWARD THE STRONGEST"), TUI_MAGENTA);
    if (!e) {
        put(sf, a, a.x + 2, a.y + 2, ls_tr("Nothing to find yet."), BRIGHT(TUI_GREEN));
        put(sf, a, a.x + 2, a.y + 3, ls_tr("A link heard on WATCH shows here."), LS_ATTR_DIM);
        return;
    }
    char s[96];
    const uint8_t hue = conf_hue(e->confidence);
    if (e->link_rate_hz) snprintf(s, sizeof(s), "%s  %u MHz", e->channel,e->band_mhz);
    else snprintf(s, sizeof(s), "%s  %s", label(e->source), e->channel[0] ? e->channel : "");
    put(sf, a, a.x + 2, a.y + 1, s, BRIGHT(TUI_CYAN));
    snprintf(s, sizeof(s), ls_tr("%s  heard %.0fs ago  %u/%u"), conf_word(e->confidence), (now - e->last_us) / 1e6,
             (unsigned)s_pick + 1, (unsigned)s_count);
    put(sf, a, a.x + 2, a.y + 2, s, BRIGHT(hue));
    /* A tap anywhere here steps to the next link (touch()): say so. */
    if (s_count > 1 && !ls_tui_is_square() && !ls_tui_compact()) put(sf, a, a.x + 2, a.y + a.h - 3, ls_tr("Tap for the next link  [ ] step"), INK(TUI_YELLOW));
    if (e->link_rate_hz) {
        snprintf(s, sizeof(s), "%u Hz  %u channels  %u/100", e->link_rate_hz,e->link_channels,e->link_score);
        put(sf, a, a.x + 2, a.y + 4, s, BRIGHT(hue));
        snprintf(s, sizeof(s), "%.3f MHz  %u channel hits", e->centre_hz/1e6,e->channel_hits);
        put(sf, a, a.x + 2, a.y + 5, s, LS_ATTR_DIM);
        snprintf(s, sizeof(s), "%u%% of intervals fit cadence", e->cadence_percent);
        put(sf, a, a.x + 2, a.y + 6, s, LS_ATTR_DIM);
        /* a link with a cadence has a level too: the map under its numbers */
        if (fo(FO_MAP) && a.h >= 26 && a.w >= 30) find_map(sf, a, a.y + 7, e, hue, now);
        return;
    }
    if (!fo(FO_MAP) || a.h < 22 || a.w < 30) { tower(sf, a, e, hue, now); return; }
    find_map(sf, a, a.y + 3, e, hue, now);
}

static void log_page(tui_surface *sf, tui_rect a, int64_t now)
{
    char t[96];
    snprintf(t, sizeof(t), "CONTACT LOG %d", s_log_n);
    ls_panel_box(sf, a, t, TUI_YELLOW);
    int y = a.y + 1;
    const int y_end = a.y + a.h - 1;
    if (!s_log_n) {
        put(sf, a, a.x + 2, y + 1, ls_tr("No contacts yet."), BRIGHT(TUI_GREEN));
        put(sf, a, a.x + 2, y + 2, ls_tr("Every link WATCH hears is kept here after it fades,"), LS_ATTR_DIM);
        put(sf, a, a.x + 2, y + 3, ls_tr("and alerts heard with DRONES closed land here too."), LS_ATTR_DIM);
        put(sf, a, a.x + 2, y + 5, "   .---------.", INK(TUI_YELLOW));
        put(sf, a, a.x + 2, y + 6, "   | - - - - |", INK(TUI_YELLOW));
        put(sf, a, a.x + 2, y + 7, "   | - - - - |", INK(TUI_YELLOW));
        put(sf, a, a.x + 2, y + 8, "   '---------'", INK(TUI_YELLOW));
        return;
    }
    const bool wide = a.w >= 60, mid = a.w >= 48;
    snprintf(t, sizeof(t), wide ? " LAST       SRC       CHANNEL          PEAK   SECS  CONF" :
             mid ? " LAST      SRC       CHANNEL / ID  PEAK  SECS" : " LAST      SRC    PEAK  SECS");
    put(sf, a, a.x + 1, y++, t, LS_ATTR_FAINT);
    int order[LOG_N];
    for (int i = 0; i < s_log_n; i++) order[i] = i;
    for (int i = 1; i < s_log_n; i++) {
        const int v = order[i];
        int j = i;
        while (j > 0 && s_log[order[j - 1]].last_us < s_log[v].last_us) { order[j] = order[j - 1]; j--; }
        order[j] = v;
    }
    const int rows = y_end - y;
    if (s_log_top > s_log_n - rows) s_log_top = s_log_n - rows;
    if (s_log_top < 0) s_log_top = 0;
    for (int k = s_log_top; k < s_log_n && y < y_end; k++) {
        const contact_t *c = &s_log[order[k]];
        bool live = false;
        for (int i = 0; i < s_count && !live; i++) live = s_view[i].id == c->id;
        char when[16];
        wall(when, sizeof(when), c->last_us, now);
        const long secs = (long)((c->last_us - c->first_us) / 1000000);
        if (wide)
            snprintf(t, sizeof(t), "%c%-10s %-9.9s %-15.15s %5.0f %6ld  %s", live ? '*' : ' ', when, label(c->source),
                     c->identity[0] ? c->identity : c->channel, (double)c->peak, secs, conf_word(c->conf));
        else if (mid)
            snprintf(t, sizeof(t), "%c%-9.9s %-9.9s %-12.12s %5.0f %5ld", live ? '*' : ' ', when, label(c->source),
                     c->identity[0] ? c->identity : c->channel, (double)c->peak, secs);
        else
            snprintf(t, sizeof(t), "%c%-9.9s %-6.6s %4.0f %5ld", live ? '*' : ' ', when, label(c->source), (double)c->peak, secs);
        put(sf, a, a.x + 1, y++, t, live ? BRIGHT(conf_hue(c->conf)) : INK(TUI_WHITE));
    }
    if (s_said[0] && now - s_said_us < 5000000) {
        snprintf(t, sizeof(t), " %.*s ", a.w - 6 > 60 ? 60 : (a.w - 6 > 0 ? a.w - 6 : 0), s_said);
        put(sf, a, a.x + 2, y_end, t, BRIGHT(TUI_YELLOW));
    } else {
        snprintf(t, sizeof(t), "%s", LS_KEYS(" * live  S save  C clear  [ ] scroll ", " * live "));
        put(sf, a, a.x + 2, y_end, t, LS_ATTR_DIM);
    }
}

/* ----------------------------------------------------------- options */

static void opt_act(const ls_opt_t *o)
{
    if (o->arg == 102) s_page = PG_LOG;
    if (o->arg == 103) { s_page = PG_LOG; log_save(); }
    if (o->arg == 104) { ls_brg_clear(&s_brg); ls_brg_hold(&s_brg, false); s_hit_n = s_hit_next = 0; s_page = PG_FIND; }
}
static void opt_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    snprintf(out, n, "%d kept", s_log_n);
}
static int opt_get(const ls_opt_t *o)
{
    if (o->arg >= 200) return fo(1u << (o->arg - 200));
    if (o->arg == 100) return s_background;
    if (o->arg == 101) return s_status.alerts;
    if (o->arg == LS_DW_VIDEO24) return ls_drone_video_on();
    return (s_status.sources >> o->arg) & 1;
}
static void opt_set(const ls_opt_t *o, int v)
{
    if (o->arg >= 200) { if (fo(1u << (o->arg - 200)) != !!v) s_find_flip ^= 1u << (o->arg - 200); return; }
    if (o->arg == 100) {
        s_background = v;
        if (v) { (void)ls_drone_watch_enable(true); s_session_on = false; }
        else s_session_on = true;   /* on for this visit only: leaving stops it */
        return;
    }
    if (o->arg == 101) { (void)ls_drone_watch_alerts(v); return; }
    if (o->arg == LS_DW_VIDEO24) { ls_drone_video_set(v); return; }
    (void)ls_drone_watch_source_enable((ls_dw_source_t)o->arg, v);
}
static const ls_opt_t SOURCES[] = {
    {.label = "ELRS 900",       .kind = LS_OPT_TOGGLE, .arg = LS_DW_ELRS900,   .get = opt_get, .set = opt_set},
    {.label = "ELRS 2.4",       .kind = LS_OPT_TOGGLE, .arg = LS_DW_ELRS24,    .get = opt_get, .set = opt_set},
    {.label = "900 HOPPER",     .kind = LS_OPT_TOGGLE, .arg = LS_DW_HOPPER900, .get = opt_get, .set = opt_set},
    {.label = "2.4 WIDEBAND",   .kind = LS_OPT_TOGGLE, .arg = LS_DW_WIDE24,    .get = opt_get, .set = opt_set},
    {.label = "5.8 ANALOG FPV", .kind = LS_OPT_TOGGLE, .arg = LS_DW_ANALOG58,  .get = opt_get, .set = opt_set},
    {.label = "REMOTE ID",      .kind = LS_OPT_TOGGLE, .arg = LS_DW_RID,       .get = opt_get, .set = opt_set},
    {.label = "2.4 VIDEO", .kind = LS_OPT_TOGGLE, .arg = LS_DW_SOURCES + 1, .get = opt_get, .set = opt_set},
};
/* FIND: the bearing map and what the motion sensor does for it. */
static const ls_opt_t FIND_OPTS[] = {
    {.label = "BEARINGS",       .kind = LS_OPT_TOGGLE, .arg = 200, .get = opt_get, .set = opt_set},
    {.label = "HEADING UP",        .kind = LS_OPT_TOGGLE, .arg = 201, .get = opt_get, .set = opt_set},
    {.label = "LEVEL",      .kind = LS_OPT_TOGGLE, .arg = 202, .get = opt_get, .set = opt_set},
    {.label = "WHEN STILL",.kind = LS_OPT_TOGGLE, .arg = 203, .get = opt_get, .set = opt_set},
    {.label = "FLIP HOLD", .kind = LS_OPT_TOGGLE, .arg = 204, .get = opt_get, .set = opt_set},
    {.label = "SHAKE HOLD",     .kind = LS_OPT_TOGGLE, .arg = 205, .get = opt_get, .set = opt_set},
    {.label = "CLEAR MAP",         .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .arg = 104, .act = opt_act},
};
static const ls_opt_ctx_t FIND_CTX = {.name = "FIND SETUP", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(FIND_OPTS)};
static const ls_opt_ctx_t SOURCES_CTX = {.name = "SOURCES", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(SOURCES)};
static const ls_opt_t OPTIONS[] = {
    {.label = "KEEP WATCHING IN BACKGROUND", .kind = LS_OPT_TOGGLE, .arg = 100, .get = opt_get, .set = opt_set},
    {.label = "ALERTS",  .kind = LS_OPT_TOGGLE, .arg = 101, .get = opt_get, .set = opt_set},
    {.label = "SOURCES", .kind = LS_OPT_MENU, .sub = &SOURCES_CTX},
    {.label = "FIND SETUP", .kind = LS_OPT_MENU, .sub = &FIND_CTX},
    {.label = "CONTACT LOG", .kind = LS_OPT_ACTION, .arg = 102, .act = opt_act, .show = opt_show},
    {.label = "SAVE CONTACTS", .kind = LS_OPT_ACTION, .arg = 103, .act = opt_act, .show = opt_show},
};
static const ls_opt_ctx_t CTX = {.name = "DRONES", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPTIONS)};

/* ------------------------------------------------------------ screen */

static void watch_toggle(void)
{
    const bool on = !s_status.enabled;
    (void)ls_drone_watch_enable(on);
    s_status.enabled = on;
    s_session_on = on && !s_background;
}

#if LS_TUI_HAS_COMPACT
/* The desk window: Watch and View menus over one toolbar of the same keys,
   the watch's state in a group with the link count on a VFD. */
static bool key(ls_tk_t k, char ch);
static const char *const DESK_MENUS[] = { "Watch", "View" };
static void desk_fill(int menu, ls_dui_menu_t *m)
{
    if (menu == 0) {
        ls_dui_menu_item(m, s_status.enabled ? "Stop watching" : "Start watching", "W", LS_DAB_CH('w'), 0);
        ls_dui_menu_item(m, "Take the LoRa radio", "T", LS_DAB_CH('t'), take_shown() ? 0 : LS_DUI_OFF);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Options...", "O", LS_DAB_CH('o'), 0);
    } else {
        ls_dui_menu_item(m, "Links heard", "1", LS_DAB_CH('1'), s_page == PG_WATCH ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Bands", "2", LS_DAB_CH('2'), s_page == PG_BANDS ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Remote ID", "3", LS_DAB_CH('3'), s_page == PG_RID ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Find a link", "4", LS_DAB_CH('4'), s_page == PG_FIND ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Contact log", "5", LS_DAB_CH('5'), s_page == PG_LOG ? LS_DUI_CHECK : 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Previous link", "[", LS_DAB_CH('['), s_count && s_page != PG_RID ? 0 : LS_DUI_OFF);
        ls_dui_menu_item(m, "Next link", "]", LS_DAB_CH(']'), s_count && s_page != PG_RID ? 0 : LS_DUI_OFF);
    }
}
static const ls_dab_t DAB = { DESK_MENUS, 2, desk_fill, key, NULL, TUI_RED };

static void desk_draw(tui_surface *sf, tui_rect a, int64_t now)
{
    const tui_rect whole = a;
    const ls_btn_t b[] = {
        {"Watch", s_status.enabled ? "on" : "off", 'w', s_page == PG_WATCH, false, false},
        {"Bands", NULL, '2', s_page == PG_BANDS, false, false},
        {"Remote ID", NULL, '3', s_page == PG_RID, false, false},
        {"Find", NULL, '4', s_page == PG_FIND, !s_count, false},
        {"Options", NULL, 'o', false, false, false},
    };
    char right[32];
    snprintf(right, sizeof(right), "%s", s_status.enabled ? "watching" : "not watching");
    a = ls_dab_frame(sf, a, &DAB, b, 5, right);
    a = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h);
    /* the quad is art: on its own glass; the watch's words beside it on the face */
    const tui_rect qa = ls_dab_art_begin(sf, tui_rect_make(a.x, a.y, 17, 5));
    art(sf, qa, qa.x + 1, qa.y, true);
    ls_dab_art_end();
    const tui_rect g = ls_dui_group(sf, tui_rect_make(a.x + 18, a.y, a.w - 18, 5), "Drone watch");
    {
        char t[96];
        tui_put_str(sf, g, g.x + 1, g.y, ls_tr(s_status.enabled ? "Watching" : "Not watching"),
                    ls_ink_hue(s_status.enabled ? BRIGHT(TUI_GREEN) : BRIGHT(TUI_RED)));
        if (s_status.enabled) {
            snprintf(t, sizeof(t), ls_tr("%d/%d sources  cycle %.1fs"), running_sources(), SRC_N, s_status.cycle_ms / 1000.0);
            const bool lent = rid_lent();
            tui_put_str(sf, g, g.x + 1, g.y + 1, lent ? ls_tr("REMOTE ID NOT LISTENING") : t, lent ? ls_ink_hue(BRIGHT(TUI_YELLOW)) : ls_ink(LS_INK_TEXT, LS_ATTR_DIM));
            tui_put_str(sf, g, g.x + 1, g.y + 2, scanning_now(now), ls_ink(LS_INK_STRONG, INK(TUI_CYAN)));
        } else {
            tui_put_str(sf, g, g.x + 1, g.y + 1, ls_tr("receive only, nothing sent"), ls_ink(LS_INK_TEXT, LS_ATTR_DIM));
            tui_put_str(sf, g, g.x + 1, g.y + 2, ls_tr("Watch > Start watching"), ls_ink(LS_INK_TEXT, LS_ATTR_DIM));
        }
    }
    char s[24];
    snprintf(s, sizeof(s), "%d LINK%s", s_links, s_links == 1 ? "" : "S");
    if (g.w > 70) ls_dui_vfd(sf, tui_rect_make(g.x + g.w - 16, g.y + 1, 14, 1), s, (s_links ? LS_DUI_VFD_AMBER : LS_DUI_VFD_GREEN) | LS_DUI_VFD_SMALL);
    const tui_rect body = tui_rect_make(a.x, a.y + 5, a.w, a.h - 5);
    switch (s_page) {
    case PG_BANDS: bands_page(sf, body, now); break;
    case PG_RID:   rid_page(sf, body, now); break;
    case PG_FIND:  find_page(sf, body, now); break;
    case PG_LOG:   log_page(sf, body, now); break;
    default:       watch_page(sf, body, now); break;
    }
    static char word[40];       /* the status line keeps the pointer */
    const char *miss;
    uint8_t ink;
    const char *quiet = quiet_word(word, sizeof(word), &miss, &ink);
    ls_tui_status_set(rid_lent() ? quiet : s_links ? (s_links == 1 ? "1 drone link heard" : "Drone links by group") :
                      s_count ? (group(&s_view[s_order[0]]) == LAP_DRONE_PROBABLE ? "Gear of a drone maker, no link heard" : "A 2.4 GHz signal, no drone by itself") :
                      s_status.enabled ? quiet : "Watch off: receive only, nothing is sent", NULL);
    ls_dab_end(sf, whole, &DAB);
}
#endif

static void draw_content(tui_surface *sf, tui_rect area);
static void draw(tui_surface *sf, tui_rect area)
{
    tui_rect body=ls_rf_aux_begin(area,LS_GAIN_DRONE,&gain_owner);
    draw_content(sf,body);
    ls_rf_aux_draw(sf,area);
}

static void draw_content(tui_surface *sf, tui_rect a)
{
    const int64_t now = esp_timer_get_time();
    ls_rid_wifi_step(now,ls_rid_wifi_check_gear);
    refresh(now);
    if (a.w < 30 || a.h < 16) { ls_panel_notice(sf, a, NULL, LS_TEXT(t_ls_drone_ui_more_screen_space_needed, "More screen space needed"), "Use a smaller font"); return; }
    const bool wide = ls_tui_is_wide();
    /* Portrait: two rows of thumb-sized keys. Square: the bottom sheet. Sideways with the keyboard on: its keys, and the
       page has the rows. */
    const bool typed = wide && ls_tui_keyboard_mode();
    const int bar_h = ls_tui_is_square() || typed ? 0 : wide ? 4 : 8;
    ls_btn_t b[] = {
        {"WATCH", s_status.enabled ? "ON" : "OFF", 'w', s_page == PG_WATCH, false, false},
        {"BANDS", ls_tui_is_square() ? "3 bands" : "900/2.4/5.8", '2', s_page == PG_BANDS, false, false},
        {"REMOTE", "ID", '3', s_page == PG_RID, false, false},
        {"FIND", s_count ? "LINK" : "--", '4', s_page == PG_FIND, false, false},
        ls_opt_button(&CTX),
    };
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && a.h >= 14 && a.w >= 60) { desk_draw(sf, a, now); return; }
#endif
    if (ls_tui_compact()) {
        /* Desk: the pages and OPTIONS are the one toolbar under the menu bar. */
        ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, 1), b, 5, -1);
        a.y++; a.h--;
    } else {
        ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y + a.h - bar_h, a.w, bar_h), b, typed ? 0 : 5, -1);
        a.h -= bar_h;
    }
    const int top = header(sf, a, now, typed || s_page == PG_RID);
    tui_rect body = tui_rect_make(a.x, a.y + top, a.w, a.h - top);
    if (ls_tui_is_square() && s_page == PG_WATCH && !s_status.enabled) {
        static const ls_btn_t go = { "START", NULL, 'w', true, false, false };
        body.h -= 5;
        ls_btn_bar_slot(sf, tui_rect_make(a.x + 8, body.y + body.h + 1, a.w - 16, 4), &go, 1, -1, LS_BTN_SLOT_QUICK);
    } else if (take_shown() && !ls_tui_compact()) {
        char t[32];
        snprintf(t, sizeof(t), ls_tr("%s HAS IT"), s_has);
        const ls_btn_t take = { ls_tr("TAKE THE LORA RADIO"), t, 't', true, false, false };
        const int h = 4;
        body.h -= h;
        ls_btn_bar_slot(sf, tui_rect_make(a.x + a.w / 8, body.y + body.h, a.w - a.w / 4, h), &take, 1, -1, LS_BTN_SLOT_QUICK);
    }
    switch (s_page) {
    case PG_BANDS: bands_page(sf, body, now); break;
    case PG_RID:   rid_page(sf, body, now); break;
    case PG_FIND:  find_page(sf, body, now); break;
    case PG_LOG:   log_page(sf, body, now); break;
    default:       watch_page(sf, body, now); break;
    }
}

static void select_step(int d)
{
    if (!s_count) return;
    s_pick = (s_pick + s_count + d) % s_count;
    s_pick_id = s_view[s_order[s_pick]].id;
}

static bool key(ls_tk_t k, char ch)
{
    if (ls_rf_aux_key(&gain_owner,k,ch)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_key(&DAB, k, ch)) return true;
#endif
    /* The Remote ID page has its own OPTIONS (sort, units, alerts, BLE
       receiver), which its own text points at: O opens those there. */
    if (s_page == PG_RID && (ch == 'o' || ch == 'O')) return ls_rid_key(k, ch);
    if (ls_opt_key(&CTX, ch)) return true;
    if (s_page == PG_RID && ls_rid_in_detail()) {
        if (k == LS_TK_ESC || ch == 'b' || ch == 'B') { ls_rid_close_detail(); return true; }
        return ls_rid_key(k, ch);
    }
    if (k == LS_TK_ESC || ch == 'b' || ch == 'B') {
        if (s_page != PG_WATCH) { s_page = PG_WATCH; return true; }
        if (k == LS_TK_ESC) return false;
        ls_tui_screen_show(0);
        return true;
    }
    if (ch == 'w' || ch == 'W') { if (s_page == PG_WATCH) watch_toggle(); s_page = PG_WATCH; return true; }
    if ((ch == 't' || ch == 'T') && take_shown()) { take_radio(); return true; }
    if (ch == '1') { s_page = PG_WATCH; return true; }
    if (ch == '2') { s_page = PG_BANDS; return true; }
    if (ch == '3') { s_page = PG_RID; return true; }
    if (ch == '4') { s_page = PG_FIND; return true; }
    if (ch == '5') { s_page = PG_LOG; return true; }
    if (s_page == PG_RID) return ls_rid_key(k, ch);
    if (s_page == PG_LOG) {
        if (ch == 's' || ch == 'S') { log_save(); return true; }
        if (ch == 'c' || ch == 'C') { s_log_n = 0; s_log_top = 0; said("Log cleared"); return true; }
        if (k == LS_TK_UP || ch == '[') { s_log_top -= s_log_top > 0; return true; }
        if (k == LS_TK_DOWN || ch == ']') { s_log_top++; return true; }
        return false;
    }
    if (s_page == PG_FIND && (ch == 'h' || ch == 'H')) { ls_brg_hold(&s_brg, !s_brg.frozen); return true; }
    if (s_page == PG_FIND && (ch == 'c' || ch == 'C')) { ls_brg_clear(&s_brg); ls_brg_hold(&s_brg, false); s_hit_n = s_hit_next = 0; return true; }
    if (k == LS_TK_UP || ch == '[') { select_step(-1); return true; }
    if (k == LS_TK_DOWN || ch == ']') { select_step(1); return true; }
    if (k == LS_TK_ENTER && s_count) { s_page = PG_FIND; return true; }
    return false;
}

static bool touch(int x, int y)
{
    if (ls_rf_aux_touch(&gain_owner,x,y)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_touch(&DAB, x, y)) return true;
#endif
    if (ls_tui_is_square() && s_page == PG_WATCH && !s_status.enabled && ls_btn_hit_slot(x, y, LS_BTN_SLOT_QUICK) == 0) { watch_toggle(); return true; }
    if (take_shown() && !ls_tui_compact() && ls_btn_hit_slot(x, y, LS_BTN_SLOT_QUICK) == 0) { take_radio(); return true; }
    const int hit = ls_btn_hit(x, y);
    if (hit == 0) { if (s_page == PG_WATCH) watch_toggle(); s_page = PG_WATCH; return true; }
    if (hit == 1) { s_page = PG_BANDS; return true; }
    /* REMOTE ID again closes a drone's detail: the bar has no BACK. */
    if (hit == 2) { if (s_page == PG_RID && ls_rid_in_detail()) ls_rid_close_detail(); s_page = PG_RID; return true; }
    if (hit == 3) { s_page = PG_FIND; return true; }
    if (hit == 4) {
        if (s_page == PG_RID) return ls_rid_key(LS_TK_CHAR, 'o');
        ls_opt_open(&CTX);
        return true;
    }
    if (s_page == PG_RID) return ls_rid_touch_body(x, y);
    if (s_page == PG_WATCH && s_count && x >= s_list.x && x < s_list.x + s_list.w &&
        y > s_list.y && y < s_list.y + s_list.h - 1) {
        int i = 0;
        while (i < s_count && (s_row_y[i] < 0 || y < s_row_y[i] || y >= s_row_y[i] + 4)) i++;
        if (i < s_count) { s_pick = i; s_pick_id = s_view[s_order[i]].id; s_page = PG_FIND; }
        return true;
    }
    if (s_page == PG_FIND) { select_step(1); return true; }
    return false;
}

static void enter(void)
{
    s_refreshed = 0;
    ls_brg_live_begin();
    ls_drone_video_start();
    if (!s_hooked) { ls_drone_watch_notice_hook(heard, NULL); s_hooked = true; }
    ls_drone_watch_foreground(true);   /* on screen: may pause MeshCore to scan */
    (void)ls_drone_watch_status(&s_status);
    /* Already on when the app opens means it was left watching: the stored
       switch survives a reboot and this one did not, so the row said OFF
       while the watch ran, and OFF could not stop it. */
    if (s_status.enabled && !s_session_on) s_background = true;
    /* Opening the app listens; leaving stops it unless asked to keep going. */
    if (!s_status.enabled) { (void)ls_drone_watch_enable(true); s_status.enabled = true; s_session_on = !s_background; }
}
#if LS_TUI_HAS_COMPACT
/* The desk's answer (desk/ls_desk.c); a build without a desk has none open. */
__attribute__((weak)) bool ls_desk_app_open(const char *id) { (void)id; return false; }
#endif
static void leave(void)
{
    ls_rid_leave();
    ls_brg_live_end();
    ls_drone_video_stop();
    ls_drone_watch_foreground(false);
#if LS_TUI_HAS_COMPACT
    /* A desk window behind another is still open: the watch goes on feeding
       MAP's drone markers until the window closes. */
    if (ls_desk_app_open("drones")) return;
#endif
    if (s_session_on && !s_background) { (void)ls_drone_watch_enable(false); s_session_on = false; }
}

/* Sideways turns the page. */
static bool swipe(int dx, int dy, int col, int row)
{
    static const uint8_t PAGES[] = { PG_WATCH, PG_BANDS, PG_RID, PG_FIND };
    (void)dy; (void)col; (void)row;
    if (!dx) return false;
    int at = 0;
    for (int i = 0; i < 4; i++) if (PAGES[i] == s_page) at = i;
    s_page = PAGES[(at + (dx < 0 ? 1 : 3)) % 4];
    return true;
}

const ls_tui_screen_t ls_scr_drones = {
    .swipe = swipe,
    .name = "DRONES",
    .hint = "W watch  2 bands  3 Remote ID  4 find  5 log  [ ] select  H hold  O options",
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch,
};

/* Before the module leaves memory (ls_mod.c); false: it watches, or its log has contacts. */
bool ls_drones_release(void);
bool ls_drones_release(void)
{
    (void)ls_drone_watch_status(&s_status);
    if (s_status.enabled || s_session_on || s_background || s_log_n || ls_drone_video_running()) return false;
    ls_drone_watch_notice_hook(NULL, NULL);
    s_hooked = false;
    return true;
}
