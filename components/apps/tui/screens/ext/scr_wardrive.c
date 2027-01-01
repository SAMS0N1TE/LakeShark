/* WARDRIVE: Wi-Fi, Bluetooth, cells and drones on the move, every one logged
   with where and when, in one session with one START.

   LIVE   the drive as it happens: speed in big stroke digits, a heading tape,
          counters by kind and by Wi-Fi security, and the names of new
          networks raining down as they are found, newest underneath.
   3D     the drive over the streets: the route, a road sign per find.
   LIST   strongest or newest, by kind; a row opens its address and where.
   MAP    MAP with the drive drawn over it (the RF SURVEY layer's frame),
          framed to fit the whole drive.
   REPLAY a saved drive played back through all of the above (wd_replay.h):
          R, OPTIONS > REPLAY A DRIVE, or the REPLAY chip on the idle page.

   A session keeps running when the app is left (a worker task does the
   scanning and the writing). STOP writes the GPX and closes the WiGLE CSV in
   /sdcard/wardrive; OPTIONS sends both to the locker.

   Nothing moves on a timer: a drop falls because a network was just found,
   the arcs step and the 3D ring goes out because a scan finished, the
   digits and the tape follow the GPS. */
#include "../../wardrive/wd_core.h"
#include "../../wardrive/wd_feed.h"
#include "../../wardrive/wd_view3d.h"
#include "../../wardrive/wd_replay.h"
#include "../../wardrive/wd_route.h"
#include "../../wardrive/wd_page.h"
#include "../../ls_wireless.h"
#include "../../ls_rid_lent.h"
#include "../../ls_plate.h"
#include "../../ls_desk_appbar.h"
#include "../../ls_calls.h"
#include "../../wardrive/wd_sig.h"
#include "../../wardrive/wd_radio.h"
#include "../../wardrive/wd_atlas.h"
#include "../../wardrive/wd_names.h"
#include "../../ls_lsx_svc.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_picker.h"
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_key_face.h"
#include "../../ls_deskui.h"
#include "../../ls_slide.h"
#include "square_key.h"
#include "../../ls_dist.h"
#include "../../wardrive/wd_place.h"
#include "../../ls_text.h"
#include "../../ls_options.h"
#include "../../ls_app.h"
#include "../../ls_braille.h"
#include "../../ls_rfmap.h"
#include "../../ls_map_ink.h"
#include "../../ls_map.h"
#include "ls_location.h"
#include "core/settings.h"
#include "core/ls_tz.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

/* everything sits on the plates' slate ground (ls_plate.h) */
#define G       LS_PLATE_GROUND
#define INK(c)  ls_ink_hue(TUI_ATTR((c), G))
#define LIT(c)  INK((c) | TUI_BRIGHT)
#define FALL_MS 1600u

enum { PG_LIVE, PG_3D, PG_LIST, PG_HUNT, PG_RADIO, PG_ATLAS, PG_N };
/* the pages that live in their own files (wd_page.h), by PG_ - PG_HUNT */
static const wd_page_t *const XPAGE[PG_N - PG_HUNT] = { &wd_page_hunt, &wd_page_radio, &wd_page_atlas };
static const wd_page_t *xpage(int p) { return p >= PG_HUNT && p < PG_N ? XPAGE[p - PG_HUNT] : NULL; }
enum { F_ALL, F_WIFI, F_OPEN, F_BLE, F_CELL, F_DRONE, F_RF, F_AIR, F_LORA, F_HITS, F_N };

static int s_page;
static bool s_src[WD_KINDS] = { true, true, true, true, true, true, true };
static int s_pace = WD_PACE_NORMAL, s_units, s_only_fix;
static int s_filter, s_sort, s_sel, s_top, s_rows_shown;
static int s_sel_dev = -1;           /* the device the selection is on, kept across re-sorts */
static ls_slide_pick_t s_drag;
static tui_rect s_bar;               /* the list's scroll bar */
static EXT_RAM_BSS_ATTR char s_say[64];               /* a one-line answer to the last key (MAP with nothing to show) */
static uint32_t s_say_ms;
static tui_rect s_replay_chip, s_rp_bar, s_rp_btn[4], s_show_chip;
/* The 3D page's keys: a D-pad (tilt up/down, turn left/right, FOLLOW in the
   middle), the zooms over it, FIT ALL and CHASE under it, then BACK, LIGHT
   MAP and HIDE. HIDE gives the view the page until SHOW KEYS. */
enum { K_BACK = -1, K_HIDE = -2 };
static const int GRID[] = {
    WD3D_OUT,  WD3D_UP,     WD3D_IN,
    WD3D_LEFT, WD3D_FOLLOW, WD3D_RIGHT,
    WD3D_FIT,  WD3D_DOWN,   WD3D_CHASE,
    K_BACK,    WD3D_LIGHT,  K_HIDE,
};
#define GRID_N ((int)(sizeof(GRID) / sizeof(GRID[0])))
/* Colour by what a key does: zoom blue, tilt magenta, turn yellow, where the
   camera goes (FOLLOW, FIT ALL, CHASE) green, leaving the view (BACK, HIDE)
   red, the map's look cyan. A lit key is its bright shade. */
static const uint8_t GRID_HUE[] = {
    TUI_BLUE,   TUI_MAGENTA, TUI_BLUE,
    TUI_YELLOW, TUI_GREEN,   TUI_YELLOW,
    TUI_GREEN,  TUI_MAGENTA, TUI_GREEN,
    TUI_RED,    TUI_CYAN,    TUI_RED,
};
_Static_assert(sizeof(GRID_HUE) == sizeof(GRID) / sizeof(GRID[0]), "a colour for every key");
static bool s_keys_hidden;
static EXT_RAM_BSS_ATTR uint16_t s_order[WD_CAP];
static int s_norder;
static uint32_t s_order_ms, s_step_ms;
static bool s_perf;
static EXT_RAM_BSS_ATTR tui_rect s_3d, s_list, s_chip[F_N + 1];
static EXT_RAM_BSS_ATTR wd_stats_t st;                       /* this frame's copy */
static EXT_RAM_BSS_ATTR wd_drop_t drops[WD_DROPS];
static int ndrops;

static uint32_t real_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
/* The session's clock: the board's, or a replay's own. */
static uint32_t now_ms(void) { return wd_replay_now(real_ms()); }
static uint8_t a_text(void)   { return ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK)); }
static uint8_t a_strong(void) { return ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)); }
/* Quiet words. On the desk the scheme's greyed ink is for what cannot be
   had, and in the dark schemes it falls under the contrast line: there they
   are plain text, the bright and coloured values still stand out. */
static uint8_t a_dim(void)    { return ls_dui_desk() ? ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK)) : ls_ink(LS_INK_DIM, LS_ATTR_FAINT); }
static uint8_t a_rule(void)   { return ls_ink(LS_INK_RULE, LS_ATTR_FAINT); }
static uint8_t a_accent(void) { return ls_ink(LS_INK_ACCENT, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)); }

static void put(tui_surface *sf, tui_rect clip, int x, int y, const char *s, uint8_t at)
{
    if (y >= clip.y && y < clip.y + clip.h) tui_put_str(sf, clip, x, y, s, at);
}

static uint8_t kind_hue(int kind, int sec)
{
    if (kind == WD_WIFI) {
        static const uint8_t H[WD_SECS] = { TUI_GREEN, TUI_YELLOW, TUI_YELLOW, TUI_CYAN, TUI_BLUE };
        return H[sec >= 0 && sec < WD_SECS ? sec : 3];
    }
    static const uint8_t K[WD_KINDS] = { TUI_GREEN, TUI_MAGENTA, TUI_WHITE, TUI_RED, TUI_YELLOW, TUI_CYAN, TUI_GREEN };
    return kind >= 0 && kind < WD_KINDS ? K[kind] : TUI_WHITE;
}
static char kind_glyph(int kind) { return kind >= 0 && kind < WD_KINDS ? "WBCDRAL"[kind] : '?'; }
static const char *sec_word(int sec) { static const char *const W[] = { "OPEN", "WEP", "WPA", "WPA2", "WPA3" }; return W[sec % WD_SECS]; }

static void clock_text(char *out, size_t n, uint32_t ms)
{
    const unsigned s = ms / 1000;
    snprintf(out, n, "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
}

/* Units are kept across a restart. Until someone picks them, a board whose
   GPS puts it in the US or the UK shows mph and miles, any other km/h. */
#define UNITS_UNSET 2u
static bool s_units_chosen;
static bool imperial_place(double lat, double lon)
{
    return (lat > 24 && lat < 50 && lon > -125 && lon < -66) ||      /* lower 48 */
           (lat > 51 && lat < 72 && lon > -170 && lon < -129) ||     /* Alaska */
           (lat > 18 && lat < 23 && lon > -161 && lon < -154) ||     /* Hawaii */
           (lat > 49.8 && lat < 61 && lon > -8.7 && lon < 1.9);      /* UK */
}
static void units_settle(void)
{
    static bool read;
    if (s_units_chosen) return;
    if (!read) {
        read = true;
        const uint32_t v = settings_get_rec("wd_units", UNITS_UNSET);
        if (v != UNITS_UNSET) { s_units = v ? 1 : 0; s_units_chosen = true; return; }
    }
    const wd_stats_t *st = wd_stats();
    if (st->fix.fix) s_units = imperial_place(st->fix.lat, st->fix.lon);
    else if (ls_tui_is_square()) s_units = ls_sq_miles();        /* where it last was */
    else if (!st->ever && !st->running) s_units = ls_units_imperial();      /* no drive yet: as everywhere else */
}

static float speed_shown(float mps) { return s_units ? mps * 2.23694f : mps * 3.6f; }
static const char *speed_unit(void) { return s_units ? "mph" : "km/h"; }
bool wd_units_mph(void) { units_settle(); return s_units != 0; }
static float dist_shown(float m) { return s_units ? m / 1609.344f : m / 1000.0f; }
static const char *dist_unit(void) { return s_units ? "mi" : "km"; }

/* A signal level as rising braille columns: -100 dBm empty, -40 full. */
static void meter(tui_surface *sf, tui_rect clip, int x, int y, int cells, int rssi, uint8_t at)
{
    const float f = fmaxf(0, fminf(1, (rssi + 100) / 60.0f));
    const int cols = cells * 2, lit = (int)lroundf(f * cols);
    for (int c = 0; c < cells; c++) {
        uint8_t bits = 0;
        for (int half = 0; half < 2; half++) {
            const int k = c * 2 + half;
            if (k < lit) bits |= ls_braille_column(1 + k * 4 / cols, half);
            else bits |= ls_braille_dot(0, half);
        }
        ls_braille_put(sf, clip, x + c, y, (int16_t)(0x2800 | bits), at);
    }
}

/* ------------------------------------------------------------ session */

static void say_now(const char *t) { snprintf(s_say, sizeof(s_say), "%s", t); s_say_ms = real_ms(); }
static void map_layer(const ls_rfmap_frame_t *f);

static void session_start(void)
{
    if (wd_replay_on()) wd_replay_close();
    const uint32_t now = real_ms();
    bool src[WD_KINDS];
    for (int k = 0; k < WD_KINDS; k++) src[k] = s_src[k] && wd_feed_has(k);
    wd_lock();
    const bool ok = wd_begin(now, src, s_only_fix);
    wd_unlock();
    if (!ok) return;
    wd_feed_start(src, s_pace);
    (void)wd_feed_spawn();
    /* The drive goes on MAP as it is driven, with or without M: MAP in a
       desk window beside this one shows it live. */
    ls_rfmap_set_extra(map_layer);
    s_sel = s_top = 0;
    s_order_ms = 0;
}

static void session_stop(void)
{
    wd_lock();
    wd_end(real_ms());
    wd_request(WD_REQ_EXPORT);
    wd_unlock();
    wd_feed_stop();
    (void)wd_feed_spawn();
}

static void session_toggle(void)
{
    if (wd_replay_on()) { wd_replay_close(); s_sel = s_top = 0; s_sel_dev = -1; s_order_ms = 0; return; }
    if (wd_stats()->running) session_stop(); else session_start();
}

/* Running in the background: HOME's lamp. A replay is not a drive. */
bool ls_wardrive_running(void) { return wd_stats()->running && !wd_stats()->replay; }

/* ------------------------------------------------------------ REPLAY */

/* Going back empties the scene and feeds it again from the start, so a
   replay that has ended, or a tap on the seek bar behind the playhead, asks
   for a second tap first: one stray touch near the end used to throw the
   whole drive away (11-27). The second tap must come within CONFIRM_MS. */
#define CONFIRM_MS 5000u
enum { CF_NONE, CF_AGAIN, CF_BACK };
static int s_cf;
static uint32_t s_cf_ms;
static float s_cf_frac;

static bool confirm_armed(int what)
{
    return s_cf == what && real_ms() - s_cf_ms < CONFIRM_MS;
}
static void confirm_arm(int what, const char *say)
{
    s_cf = what;
    s_cf_ms = real_ms();
    say_now(say);
}

/* PAUSE / PLAY, or AGAIN once the drive has ended. */
static void replay_again(uint32_t r)
{
    wd_replay_info_t ri;
    wd_replay_info(&ri);
    if (!ri.on) return;
    if (!ri.done) { s_cf = CF_NONE; wd_replay_pause(r); return; }
    if (!confirm_armed(CF_AGAIN)) { confirm_arm(CF_AGAIN, "ended: AGAIN once more starts it over"); return; }
    s_cf = CF_NONE;
    s_say[0] = 0;
    wd_replay_pause(r);         /* at the end this starts it from the top */
}

/* A tap on the seek bar: ahead goes there at once, behind asks first. */
static void replay_bar(float frac, uint32_t r)
{
    wd_replay_info_t ri;
    wd_replay_info(&ri);
    if (!ri.on) return;
    frac = frac < 0 ? 0 : frac > 1 ? 1 : frac;
    const float at = ri.len_s ? (float)ri.pos_s / (float)ri.len_s : 0;
    if (frac >= at - 0.02f) { s_cf = CF_NONE; wd_replay_seek(frac, r); return; }
    /* a second tap anywhere behind the playhead takes it to the first's place */
    if (!confirm_armed(CF_BACK)) {
        char c[16], t[64];
        clock_text(c, sizeof(c), (uint32_t)(frac * (float)ri.len_s) * 1000u);
        snprintf(t, sizeof(t), "back to %s? tap the bar again", c);
        s_cf_frac = frac;
        confirm_arm(CF_BACK, t);
        return;
    }
    s_cf = CF_NONE;
    s_say[0] = 0;
    wd_replay_seek(s_cf_frac, r);
}

static EXT_RAM_BSS_ATTR char s_logs[WD_REPLAY_LIST][WD_REPLAY_NAME];
static int s_nlogs;
static void page(int p);
static void replay_list_cancel(void);
static void replay_stem(const char *stem)
{
    char why[64];
    /* The 3D view and its map hold megabytes a long drive needs (more the
       longer it was looked around): give them back first. While the drive
       is read the 3D page draws only the notice, so it takes them back after. */
    wd3d_leave();
    if (!wd_replay_open(stem, real_ms(), why, sizeof(why))) { say_now(why); return; }
    ls_opt_close();                    /* show the loading notice after an OPTIONS pick */
    ls_rfmap_set_extra(NULL);
    s_sel = s_top = 0; s_sel_dev = -1; s_order_ms = 0;
    page(PG_3D);
}
static void replay_picked(int i)
{
    if (i < 0 || i >= s_nlogs) return;
    replay_list_cancel();
    replay_stem(s_logs[i]);
}
/* The drives as a table: when (local time, in the zone SET > Time zone
   has, with its daylight time on the day), how long, how far, how many
   finds, how big. Newest first, as the stems sort. */
static EXT_RAM_BSS_ATTR wd_drive_info_t s_drive[WD_REPLAY_LIST];

/* "TUE NOV 24  8:57 PM", or "TUE NOV 24 20:57" on a 24 h clock: the time
   always from column 11. */
static void when_text(char *out, size_t n, uint32_t utc)
{
    static const char *const DAY[7] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
    static const char *const MON[12] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
    if (ls_tui_is_square()) { square_when(out, n, (time_t)utc); return; }
    if (!utc) { snprintf(out, n, "no clock"); return; }
    struct tm tm;
    if (!ls_tz_local((time_t)utc, &tm)) { snprintf(out, n, "?"); return; }
    if (ls_tz_24h()) {
        snprintf(out, n, "%s %s %2d %02d:%02d", DAY[tm.tm_wday % 7], MON[tm.tm_mon % 12], tm.tm_mday, tm.tm_hour, tm.tm_min);
        return;
    }
    const int h = tm.tm_hour % 12 ? tm.tm_hour % 12 : 12;
    snprintf(out, n, "%s %s %2d %2d:%02d %s", DAY[tm.tm_wday % 7], MON[tm.tm_mon % 12], tm.tm_mday, h, tm.tm_min,
             tm.tm_hour >= 12 ? "PM" : "AM");
}

/* The zone's abbreviation at `utc` ("EST", "EDT", "UTC"). */
static void when_zone(char *out, size_t n, uint32_t utc)
{
    struct tm tm;
    if (!ls_tz_local((time_t)utc, &tm)) { snprintf(out, n, "UTC"); return; }
    ls_tz_abbr(&tm, out, n);
}

/* Over the list: the drive under the cursor in full (its date big, from
   and to, how long and far, what was found, its folder), and the column
   names at the bottom, over the rows they name. */
static void replay_header(tui_surface *sf, tui_rect a)
{
    char t[72];
    const int cy = a.y + a.h - 1;
    units_settle();
    const char *cols = s_units ? "LONG     MI FINDS SIZE" : "LONG     KM FINDS SIZE";
    if (ls_tui_is_wide()) {
        /* the card sits beside the list: name the columns in words */
        tui_put_str(sf, a, a.x + 2, cy, s_units ? "rows: when, length, miles, finds, size" : "rows: when, length, km, finds, size", LS_ATTR_FAINT);
    } else {
        char zone[12], head[24];
        when_zone(zone, sizeof(zone), s_nlogs > 0 && s_drive[0].start_utc ? s_drive[0].start_utc : 0);
        snprintf(head, sizeof(head), "WHEN (%s)", zone);
        tui_put_str(sf, a, a.x + 2, cy, head, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, a, a.x + a.w - 2 - (int)strlen(cols), cy, cols, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    }
    const int i = ls_picker_current();
    if (i < 0 || i >= s_nlogs || a.h < 9) return;
    const wd_drive_info_t *d = &s_drive[i];
    int y = a.y + 1;
    if (d->start_utc) {
        /* the day, big: "NOV 24" */
        char w[32];
        when_text(w, sizeof(w), d->start_utc);              /* "TUE NOV 24  8:57 PM" */
        snprintf(t, sizeof(t), "%.3s %.2s", w + 4, w + 8);
        if (t[4] == ' ') memmove(t + 4, t + 5, strlen(t + 5) + 1);
        ls_calls_big_text(sf, a, a.x + 2, y, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        char w2[32] = "";
        if (d->secs) when_text(w2, sizeof(w2), d->start_utc + d->secs);
        snprintf(t, sizeof(t), "%.3s %s%s%s", w, w + 11, w2[0] ? "  to " : "", w2[0] ? w2 + 11 : "");
        tui_put_str(sf, a, a.x + 2, y + 4, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        when_zone(t, sizeof(t), d->start_utc);
        tui_put_str(sf, a, a.x + a.w - 2 - (int)strlen(t), y + 4, t, LS_ATTR_FAINT);
    }
    y += 6;
    if (y + 2 >= cy) return;
    snprintf(t, sizeof(t), "%s%s", d->secs ? "" : "length unknown", "");
    if (d->secs) {
        if (d->secs < 3600) snprintf(t, sizeof(t), "%u min", (unsigned)((d->secs + 30) / 60));
        else snprintf(t, sizeof(t), "%u h %02u min", (unsigned)(d->secs / 3600), (unsigned)(d->secs / 60 % 60));
    }
    char k[24] = "";
    if (d->km > 0) snprintf(k, sizeof(k), "   %.1f %s", (double)dist_shown(d->km * 1000.0f), dist_unit());
    char f[40] = "";
    if (d->finds) snprintf(f, sizeof(f), "   %u found%s", d->finds, d->targets ? "" : "");
    char line[96];
    snprintf(line, sizeof(line), "%s%s%s", t, k, f);
    tui_put_str(sf, a, a.x + 2, y, line, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    if (d->targets) {
        snprintf(t, sizeof(t), " %u TARGETS ", d->targets);
        tui_put_str(sf, a, a.x + a.w - 2 - (int)strlen(t), y, t, TUI_ATTR(TUI_BLACK, TUI_RED | TUI_BRIGHT));
    }
    snprintf(line, sizeof(line), "%s/  %s%s", s_logs[i], d->track ? "track" : "no track", d->log ? " + log" : "");
    tui_put_str(sf, a, a.x + 2, y + 1, line, LS_ATTR_FAINT);
}

static void drive_detail(const wd_drive_info_t *d, char *det, size_t n)
{
    char len[8], km[8], fd[8], sz[8];
    if (!d->summary && !d->secs) snprintf(len, sizeof(len), "..");
    else if (!d->secs) snprintf(len, sizeof(len), "--");
    else if (d->secs < 3600) snprintf(len, sizeof(len), "%um", (unsigned)((d->secs + 30) / 60));
    else snprintf(len, sizeof(len), "%uh%02u", (unsigned)(d->secs / 3600), (unsigned)(d->secs / 60 % 60));
    if (d->km <= 0) snprintf(km, sizeof(km), d->summary ? "--" : "..");
    else { const float v = dist_shown(d->km * 1000.0f); snprintf(km, sizeof(km), v < 10 ? "%.1f" : "%.0f", (double)v); }
    if (d->finds) snprintf(fd, sizeof(fd), "%u", d->finds);
    else snprintf(fd, sizeof(fd), d->summary ? "--" : "..");
    if (d->bytes < 1024 * 1024) snprintf(sz, sizeof(sz), "%ldK", (d->bytes + 1023) / 1024);
    else snprintf(sz, sizeof(sz), "%.1fM", (double)d->bytes / (1024.0 * 1024.0));
    snprintf(det, n, "%4s %6s %5s %4s", len, km, fd, sz);
}

enum { SCAN_IDLE, SCAN_RUNNING, SCAN_DONE };
static int s_scan;
#if LS_TUI_HAS_COMPACT
static int s_dr_scan;
#endif
static bool s_sq_drives;        /* a square face lists them as a page of its own */
static void sq_shape_read(int i, const char *stem);
static void sq_shapes_reset(void);
static EXT_RAM_BSS_ATTR wd_drive_info_t s_list_summary[WD_REPLAY_LIST];
static int s_list_count, s_list_done;
static int s_list_shown;
static bool s_list_square, s_list_cancel, s_list_working;
static enum { LIST_CLOSED, LIST_QUEUED, LIST_SCANNING, LIST_READY, LIST_FAILED } s_list_state;

static bool replay_list_cancelled(void)
{
    return __atomic_load_n(&s_list_cancel, __ATOMIC_ACQUIRE);
}

/* The worker publishes the initial table first, then one detail row at a
   time. Only the worker opens and closes the summary stream while it runs. */
static bool replay_list_step(void)
{
    if (!replay_list_cancelled()) {
        const int count = __atomic_load_n(&s_list_count, __ATOMIC_RELAXED);
        if (count < 0) {
            wd_drive_summarize(NULL, 0, NULL);
            const int n = wd_replay_list(s_logs, s_drive, WD_REPLAY_LIST, replay_list_cancelled);
            __atomic_store_n(&s_list_count, n, __ATOMIC_RELEASE);
            if (n) return true;
        } else {
            const int i = __atomic_load_n(&s_list_done, __ATOMIC_RELAXED);
            if (!s_drive[i].summary && wd_drive_summarize(s_logs[i], 48 * 1024, &s_list_summary[i]) != 1) return true;
            if (s_list_square) sq_shape_read(i, s_logs[i]);
            __atomic_store_n(&s_list_done, i + 1, __ATOMIC_RELEASE);
            if (i + 1 < count) return true;
        }
    }
    wd_drive_summarize(NULL, 0, NULL);
    __atomic_store_n(&s_list_working, false, __ATOMIC_RELEASE);
    return false;
}

#ifdef ESP_PLATFORM
static void replay_list_job(void)
{
    while (replay_list_step()) vTaskDelay(1);
}
#endif

static void replay_list_cancel(void)
{
    if (s_list_state == LIST_SCANNING || s_list_state == LIST_READY) {
        __atomic_store_n(&s_list_cancel, true, __ATOMIC_RELEASE);
#ifndef ESP_PLATFORM
        if (s_list_working) replay_list_step();
#endif
    }
    s_list_state = LIST_CLOSED;
}

static const char *replay_list_message(void)
{
    if (s_list_state == LIST_QUEUED || s_list_state == LIST_SCANNING) return "Loading saved drives...";
    if (s_list_state == LIST_FAILED) return "Cannot start the card reader";
    return wd_feed_card() ? "No saved drives in /sdcard/wardrive yet" : "No card in the board";
}

static void replay_list_poll(void)
{
#ifdef ESP_PLATFORM
    /* Reap a finished reader even if the picker stays open. */
    const bool busy = wd_feed_replay_busy();
#endif
    if (!s_sq_drives && !ls_picker_is(replay_picked)) {
        replay_list_cancel();
        return;
    }
    if (s_list_state == LIST_QUEUED) {
        /* The idle count and the desktop list also migrate loose files. */
        if (__atomic_load_n(&s_scan, __ATOMIC_ACQUIRE) == SCAN_RUNNING) return;
#if LS_TUI_HAS_COMPACT
        if (__atomic_load_n(&s_dr_scan, __ATOMIC_ACQUIRE) == SCAN_RUNNING) return;
#endif
#ifdef ESP_PLATFORM
        if (busy) return;
#endif
        s_list_state = LIST_SCANNING;
        s_list_square = s_sq_drives;
        if (s_list_square) sq_shapes_reset();
        __atomic_store_n(&s_list_cancel, false, __ATOMIC_RELAXED);
        __atomic_store_n(&s_list_count, -1, __ATOMIC_RELAXED);
        __atomic_store_n(&s_list_done, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&s_list_working, true, __ATOMIC_RELAXED);
#ifdef ESP_PLATFORM
        if (!wd_feed_replay_start(replay_list_job)) {
            s_list_state = LIST_FAILED;
            __atomic_store_n(&s_list_working, false, __ATOMIC_RELAXED);
            if (!s_sq_drives) ls_picker_empty_reason(replay_list_message());
        }
#endif
        return;
    }
    if (s_list_state != LIST_SCANNING && s_list_state != LIST_READY) return;
#ifndef ESP_PLATFORM
    if (s_list_working) replay_list_step();
#endif
    const int n = __atomic_load_n(&s_list_count, __ATOMIC_ACQUIRE);
    if (n < 0) return;
    if (s_list_state == LIST_SCANNING) {
        s_list_state = LIST_READY;
        s_nlogs = n;
        if (!s_sq_drives) {
            ls_picker_empty_reason(n ? NULL : replay_list_message());
            for (int i = 0; i < n; i++) {
                char when[32], det[LS_PICKER_DETAIL];
                when_text(when, sizeof(when), s_drive[i].start_utc);
                drive_detail(&s_drive[i], det, sizeof(det));
                ls_picker_add(when, det);
            }
        }
    }
    const int done = __atomic_load_n(&s_list_done, __ATOMIC_ACQUIRE);
    while (s_list_shown < done) {
        const int i = s_list_shown++;
        if (s_drive[i].summary) continue;
        s_drive[i] = s_list_summary[i];
        if (!s_sq_drives) {
            char det[LS_PICKER_DETAIL];
            drive_detail(&s_drive[i], det, sizeof(det));
            ls_picker_set_detail(i, det);
        }
    }
}

static void replay_pick(void)
{
    if (wd_stats()->running && !wd_stats()->replay) { say_now("STOP the drive first, then replay"); return; }
    replay_list_cancel();
    s_nlogs = s_list_shown = 0;
    s_list_state = LIST_QUEUED;
    if (ls_tui_is_square()) { ls_opt_close(); s_sq_drives = true; return; }
    ls_picker_open("REPLAY A DRIVE", replay_picked);
    ls_picker_header(replay_header);
    ls_picker_empty_reason(replay_list_message());
}

/* ------------------------------------------------------------ MAP layer */

/* The atlas on MAP (ATLAS > ON MAP): every place cell ever driven, stippled
   by how many runs went through it on the heat ramp, and every device in the
   atlas a dot in its kind's colour where it was heard best, bright when it
   was heard on more than one drive. Under the drive's own layer.

   Thousands of devices through MAP's projection each frame took 125 ms a
   frame on the P4 (wdperf, 11-27: it has no double-precision FPU), so the
   frame is linearised about the middle of the view, once a frame: central
   differences give dots per 1e-7 degree each way there. Places stay 1e-7
   degree integers (a cell's edge is cx * 15625 of them) and only the
   difference from the middle goes to float. Lon is linear; lat's mercator
   curve is flat enough across one screen. */
typedef struct { int32_t lat0, lon0; float x0, y0, ax, ay; int w, h; } proj_t;
#define CELL_E7 15625               /* 1e7 / WD_ATLAS_CELL_DEG */

static bool proj_at(const ls_rfmap_frame_t *f, double lat, double lon, proj_t *p)
{
    const double d = 0.25;
    int xa, ya, xb, yb, xc, yc, xd, yd;
    if (lat > 80) lat = 80;
    if (lat < -80) lat = -80;
    if (!f->dot(lat, lon - d, &xa, &ya) || !f->dot(lat, lon + d, &xb, &yb) ||
        !f->dot(lat - d, lon, &xc, &yc) || !f->dot(lat + d, lon, &xd, &yd)) return false;
    p->lat0 = (int32_t)lrint(lat * 1e7); p->lon0 = (int32_t)lrint(lon * 1e7);
    p->ax = (float)((xb - xa) / (2 * d * 1e7));
    p->ay = (float)((yd - yc) / (2 * d * 1e7));
    p->x0 = (float)((xa + xb) / 2.0);
    p->y0 = (float)((yc + yd) / 2.0);
    p->w = f->w; p->h = f->h;
    return p->ax != 0 && p->ay != 0;
}
/* About the middle of the view, starting from any place in the atlas. */
static bool proj_view(const ls_rfmap_frame_t *f, double lat, double lon, proj_t *p)
{
    if (!proj_at(f, lat, lon, p)) return false;
    const double mlat = (p->lat0 + (p->h / 2.0 - p->y0) / p->ay) * 1e-7, mlon = (p->lon0 + (p->w / 2.0 - p->x0) / p->ax) * 1e-7;
    return proj_at(f, mlat, mlon, p);
}
static inline void proj(const proj_t *p, int32_t lat, int32_t lon, float *x, float *y)
{
    *x = p->x0 + (float)(lon - p->lon0) * p->ax;
    *y = p->y0 + (float)(lat - p->lat0) * p->ay;
}

typedef struct { const proj_t *p; int n; } cells_ctx_t;
static void cell_draw(int32_t cx, int32_t cy, uint16_t visits, uint8_t mask, void *v)
{
    (void)mask;
    cells_ctx_t *c = v;
    const proj_t *p = c->p;
    float x0, y0, x1, y1;
    proj(p, cy * CELL_E7, cx * CELL_E7, &x0, &y0);
    proj(p, (cy + 1) * CELL_E7, (cx + 1) * CELL_E7, &x1, &y1);
    if (x1 < x0) { const float t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { const float t = y0; y0 = y1; y1 = t; }
    if (x1 < 0 || y1 < 0 || x0 >= p->w || y0 >= p->h) return;
    const int step = visits >= 9 ? 4 : visits >= 5 ? 3 : visits >= 3 ? 2 : visits >= 2 ? 1 : 0;
    const uint8_t at = TUI_ATTR(ls_rfmap_hue(step), TUI_BLACK);
    int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0), ix1 = (int)ceilf(x1), iy1 = (int)ceilf(y1);
    if (ix1 - ix0 < 2 && iy1 - iy0 < 2) { ls_ink_dot(ix0, iy0, at, 2); c->n++; return; }
    ix0 = ix0 < 0 ? 0 : ix0; iy0 = iy0 < 0 ? 0 : iy0;
    ix1 = ix1 > p->w ? p->w : ix1; iy1 = iy1 > p->h ? p->h : iy1;
    /* a stipple, sparser where fewer runs went and on big (zoomed in) cells,
       so the map reads through */
    const int side = ix1 - ix0 > iy1 - iy0 ? ix1 - ix0 : iy1 - iy0;
    const int gap = (step >= 3 ? 2 : 3) + side / 12;
    for (int y = iy0; y < iy1; y += gap)
        for (int x = ix0 + ((y / gap) & 1) * (gap / 2); x < ix1; x += gap) ls_ink_dot(x, y, at, 1);
    c->n++;
}

/* MAP is the only reader of these batches. No pointer into the live
   drive or atlas survives an unlock. Keep one line endpoint across batches. */
enum { MAP_BATCH = 64 };
static EXT_RAM_BSS_ATTR union {
    wd_atlas_sample_t cells[MAP_BATCH];
    struct { int32_t lat, lon; uint8_t kind, drives; } pin[MAP_BATCH];
    struct { double lat, lon; uint8_t kind, sec; } pt[MAP_BATCH];
} batch;

static void atlas_layer(const ls_rfmap_frame_t *f)
{
    const wd_atlas_pin_t *pin;
    double ext[4];
    if (!wd_try_lock()) return;
    const int np = wd_atlas_pins(&pin, ext);
    proj_t p;
    double lat, lon;
    if (np > 0) { lat = (ext[0] + ext[1]) / 2; lon = (ext[2] + ext[3]) / 2; }
    else if (st.origin) { lat = st.lat0; lon = st.lon0; }
    else if (st.fix.fix) { lat = st.fix.lat; lon = st.fix.lon; }
    else { wd_unlock(); return; }
    wd_unlock();
    if (!proj_view(f, lat, lon, &p)) return;
    cells_ctx_t c = { &p, 0 };
    int cursor = 0;
    for (;;) {
        if (!wd_try_lock()) return;
        const int n = wd_atlas_batch(&cursor, batch.cells, MAP_BATCH);
        wd_unlock();
        for (int i = 0; i < n; i++)
            cell_draw(batch.cells[i].x, batch.cells[i].y, batch.cells[i].visits, 0, &c);
        if (n < MAP_BATCH) break;
    }
    for (int first = 0; first < np; first += MAP_BATCH) {
        if (!wd_try_lock()) return;
        if (wd_atlas_pins(&pin, NULL) != np) { wd_unlock(); return; }
        const int n = np - first < MAP_BATCH ? np - first : MAP_BATCH;
        for (int i = 0; i < n; i++) {
            batch.pin[i].lat = pin[first + i].lat; batch.pin[i].lon = pin[first + i].lon;
            batch.pin[i].kind = pin[first + i].kind; batch.pin[i].drives = pin[first + i].drives;
        }
        wd_unlock();
        for (int i = 0; i < n; i++) {
            float x, y;
            proj(&p, batch.pin[i].lat, batch.pin[i].lon, &x, &y);
            if (x < 0 || y < 0 || x >= p.w || y >= p.h) continue;
            const bool reg = batch.pin[i].drives >= 2;
            ls_ink_dot((int)x, (int)y, TUI_ATTR(kind_hue(batch.pin[i].kind, 0) | (reg ? TUI_BRIGHT : 0), TUI_BLACK), reg ? 3 : 2);
        }
    }
}

static void map_layer(const ls_rfmap_frame_t *f)
{
    if (wd3d_atlas()) atlas_layer(f);
    int px = 0, py = 0;
    bool have = false;
    for (int devices = 0; devices < 2; devices++) {
        for (int first = 0; ; first += MAP_BATCH) {
            if (!wd_try_lock()) return;
            const int count = devices ? wd_dev_count() : wd_trail_count();
            int n = 0;
            for (int j = first; j < count && j < first + MAP_BATCH; j++) {
                if (devices) {
                    const wd_dev_t *e = wd_dev_at(j);
                    if (!(e->flags & WD_F_PLACED)) continue;
                    batch.pt[n].lat = e->lat; batch.pt[n].lon = e->lon;
                    batch.pt[n].kind = e->kind;
                    batch.pt[n].sec = e->kind == WD_WIFI ? wd_sec_class(e->auth) : 0;
                } else {
                    const wd_pt_t *pt = wd_trail_at(j);
                    batch.pt[n].lat = pt->lat; batch.pt[n].lon = pt->lon;
                }
                n++;
            }
            wd_unlock();
            for (int i = 0; i < n; i++) {
                int x, y;
                if (!f->dot(batch.pt[i].lat, batch.pt[i].lon, &x, &y)) { have = false; continue; }
                if (devices) {
                    const int k = batch.pt[i].kind;
                    ls_ink_dot(x, y, TUI_ATTR(kind_hue(k, batch.pt[i].sec) | TUI_BRIGHT, TUI_BLACK), k == WD_DRONE ? 5 : 2);
                } else {
                    if (have) ls_ink_line(px, py, x, y, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK), 3, 0);
                    px = x; py = y; have = true;
                }
            }
            if (first + MAP_BATCH >= count) break;
        }
    }
}

/* MAP with WARDRIVE's layer, centred on the box and at the zoom where it
   fills most of the screen. */
static void map_show(const ls_app_t *m, double lo_lat, double hi_lat, double lo_lon, double hi_lon, const char *label)
{
    const double lat = (lo_lat + hi_lat) / 2, lon = (lo_lon + hi_lon) / 2;
    /* metres across, then the zoom whose 256-dot tiles put that in ~250 dots */
    const double span = fmax(fmax((hi_lat - lo_lat) * 111320.0, (hi_lon - lo_lon) * 111320.0 * cos(lat * M_PI / 180)), 150.0);
    int z = (int)floor(log2(156543.0 * cos(lat * M_PI / 180) * 250.0 / span));
    z = z < 3 ? 3 : z > 17 ? 17 : z;
    ls_rfmap_set_extra(map_layer);
    ls_rfmap_set_extra_label(label);
    ls_map_follow_set(false);
    ls_map_center(lat, lon);
    ls_map_zoom_by(z - ls_map_zoom());
    ls_tui_screen_show(ls_tui_screen_index_of(m->screen));
}

/* MAP with the drive on it, framed so the whole drive is in view: the
   route's and the finds' extent, at the zoom where it fills most of the
   screen. With nothing placed yet there is nothing to show, and it says so
   here instead of opening a map with nothing of the drive on it. */
static void open_atlas_flat(const ls_app_t *m);
static void open_map(void)
{
    const ls_app_t *m = ls_app_by_id("map");
    if (!m || !m->screen) return;
    if (wd3d_atlas()) { open_atlas_flat(m); return; }      /* 3D shows the atlas: MAP shows it too */
    double lo_lat = 90, hi_lat = -90, lo_lon = 180, hi_lon = -180;
    int n = 0;
    wd_lock();
    for (int i = 0; i < wd_trail_count(); i++) {
        const wd_pt_t *p = wd_trail_at(i);
        lo_lat = fmin(lo_lat, p->lat); hi_lat = fmax(hi_lat, p->lat);
        lo_lon = fmin(lo_lon, p->lon); hi_lon = fmax(hi_lon, p->lon); n++;
    }
    for (int i = 0; i < wd_dev_count(); i++) {
        const wd_dev_t *e = wd_dev_at(i);
        if (!(e->flags & WD_F_PLACED)) continue;
        lo_lat = fmin(lo_lat, e->lat); hi_lat = fmax(hi_lat, e->lat);
        lo_lon = fmin(lo_lon, e->lon); hi_lon = fmax(hi_lon, e->lon); n++;
    }
    const bool fix = st.origin && st.fix_ms && st.fix.fix;
    wd_unlock();
    if (!n && !fix) {
        say_now(st.running ? "MAP: nothing placed yet, waiting for a GPS fix" : "MAP: START a drive or REPLAY one first");
        return;
    }
    if (!n) { lo_lat = hi_lat = st.fix.lat; lo_lon = hi_lon = st.fix.lon; }
    char label[40];
    wd_replay_info_t ri;
    wd_replay_info(&ri);
    if (ri.on) snprintf(label, sizeof(label), "REPLAY %.18s  %u found", ri.name, st.total[0] + st.total[1] + st.total[2] + st.total[3]);
    else snprintf(label, sizeof(label), "WARDRIVE %.1f %s  %u found", (double)dist_shown(st.dist_m), dist_unit(),
                  st.total[0] + st.total[1] + st.total[2] + st.total[3]);
    map_show(m, lo_lat, hi_lat, lo_lon, hi_lon, label);
}

/* M while the 3D view shows the atlas: MAP with every place driven and every
   device heard, framed so all the places are in view (the 3D view asked the
   worker for the devices; they join the layer once read). */
typedef struct { int32_t x0, x1, y0, y1; int n; } cext_t;
static void cell_ext(int32_t cx, int32_t cy, uint16_t visits, uint8_t mask, void *v)
{
    (void)visits; (void)mask;
    cext_t *e = v;
    if (cx < e->x0) e->x0 = cx;
    if (cx > e->x1) e->x1 = cx;
    if (cy < e->y0) e->y0 = cy;
    if (cy > e->y1) e->y1 = cy;
    e->n++;
}
static void open_atlas_flat(const ls_app_t *m)
{
    cext_t e = { INT32_MAX, INT32_MIN, INT32_MAX, INT32_MIN, 0 };
    wd_lock();
    wd_atlas_cells_each(cell_ext, &e);
    wd_unlock();
    if (!e.n) { say_now("ATLAS: nothing driven yet to show on MAP"); return; }
    wd_atlas_info_t in;
    wd_atlas_info(&in);
    char label[40];
    snprintf(label, sizeof(label), "ATLAS %u devices  %u runs", (unsigned)in.devices, (unsigned)in.runs);
    map_show(m, e.y0 / WD_ATLAS_CELL_DEG, (e.y1 + 1) / WD_ATLAS_CELL_DEG, e.x0 / WD_ATLAS_CELL_DEG, (e.x1 + 1) / WD_ATLAS_CELL_DEG, label);
}

/* ATLAS > ON MAP: the 3D page showing the whole atlas, with its turn, tilt
   and zoom (wd_view3d.c SHOW ATLAS). */
void wd_open_atlas_map(void)
{
    if (!wd_atlas_cell_count()) { say_now("ATLAS: nothing driven yet to show"); return; }
    wd3d_show_atlas();
    page(PG_3D);
}

/* ------------------------------------------------------------ LIVE */

/* The app's own picture: a car with an aerial, its arcs one step per scan. */
static void car_art(tui_surface *sf, tui_rect a, int x, int y, unsigned arcs, bool on)
{
    static const char *const CAR[] = {
        "           |   )  )  )",
        "      _____|___________",
        "     /  __    __    __ \\____",
        "    |  |  |  |  |  |  |  [] \\",
        "    |__|__|__|__|__|__|______|",
        "  ====(@)============(@)=====",
        "   .  :  .  :  .  :  .  :  .",
    };
    for (int r = 0; r < 7; r++)
        for (int c = 0; CAR[r][c]; c++) {
            const char ch = CAR[r][c];
            if (ch == ' ') continue;
            uint8_t at = LIT(TUI_YELLOW);
            if (r == 0 && ch == ')') {
                const int n = (c - 15) / 3;            /* which arc, inner first */
                at = on && (unsigned)n < arcs ? LIT(TUI_CYAN) : a_dim();
            } else if (ch == '|' && r == 0) at = LIT(TUI_WHITE);
            else if (ch == '@' || ch == '(' || ch == ')') at = LIT(TUI_WHITE);
            else if (ch == '=' || r == 6) at = a_rule();
            else if (ch == '[' || ch == ']') at = LIT(TUI_CYAN);
            tui_put_char(sf, a, x + c, y + r, ch, at);
        }
}

/* What is on the card, counted when the screen opens and after a drive ends
   (not per frame: a directory read is I/O). Names are the session stems.
   The count runs off the screen's task (wd_feed_run): with 14 drives the
   folder listing alone took 2.5 s, which froze every open (wdperf, 11-27).
   The page keeps the last count until the new one lands. */
typedef struct { int logs, tracks; uint32_t stop_ms; bool known; char newest[28]; } card_count_t;
static EXT_RAM_BSS_ATTR card_count_t s_card;         /* what the page shows */
static EXT_RAM_BSS_ATTR card_count_t s_card_next;    /* the job's while SCAN_RUNNING, the screen's after */
static uint32_t s_scan_stop;        /* the drive end the running count is for */
static bool s_card_stale;           /* count again (the screen was opened) */

static void card_scan_job(void)
{
    card_count_t *c = &s_card_next;
    memset(c, 0, sizeof(*c));
    c->known = true;
    c->stop_ms = s_scan_stop;
    const int64_t t0 = esp_timer_get_time();
    /* drives, each in its folder (old loose ones moved in); the newest by when */
    (void)wd_drives_tidy(NULL);
    const int64_t t1 = esp_timer_get_time();
    static EXT_RAM_BSS_ATTR char stems[WD_REPLAY_LIST][WD_STEM];
    const int n = wd_drives(stems, WD_REPLAY_LIST, NULL);
    const int64_t t2 = esp_timer_get_time();
    c->logs = n;
    if (n) {
        wd_drive_info_t d;
        wd_drive_info(stems[0], &d);
        c->tracks = d.track;
        when_text(c->newest, sizeof(c->newest), d.start_utc);
    }
    const int64_t t3 = esp_timer_get_time();
    ESP_LOGW("wdperf", "card scan: %u ms (tidy %u, list %u for %d drives, newest info %u)",
             (unsigned)((t3 - t0) / 1000), (unsigned)((t1 - t0) / 1000), (unsigned)((t2 - t1) / 1000), n,
             (unsigned)((t3 - t2) / 1000));
    __atomic_store_n(&s_scan, SCAN_DONE, __ATOMIC_RELEASE);
}

/* From the frame that shows the files: take a finished count, start one
   when the screen was opened or a drive has ended since the last. */
static void card_poll(void)
{
    if (__atomic_load_n(&s_scan, __ATOMIC_ACQUIRE) == SCAN_DONE) {
        s_card = s_card_next;
        __atomic_store_n(&s_scan, SCAN_IDLE, __ATOMIC_RELAXED);
    }
    if (__atomic_load_n(&s_scan, __ATOMIC_RELAXED) != SCAN_IDLE || s_list_state != LIST_CLOSED ||
        __atomic_load_n(&s_list_working, __ATOMIC_ACQUIRE)) return;
    if (s_card.known && !s_card_stale && s_card.stop_ms == st.stop_ms) return;
    s_card_stale = false;
    s_scan_stop = st.stop_ms;
    __atomic_store_n(&s_scan, SCAN_RUNNING, __ATOMIC_RELAXED);
    if (!wd_feed_run(card_scan_job)) card_scan_job();   /* no task (the simulator): here */
}

/* The empty middle of the idle page: what the GPS has right now (its own
   numbers, no animation) and what the card holds. */
static void idle_extras(tui_surface *sf, tui_rect a, int *py)
{
    int y = *py;
    const int bottom = a.y + a.h - 1;
    ls_location_t loc;
    ls_location_get(&loc);
    if (y + 3 <= bottom) {
        y++;
        tui_hline(sf, a, a.x + 1, y++, a.w - 2, '-', a_rule());
        put(sf, a, a.x + 2, y, "SKY", a_strong());
        const int cells = 12, lit = loc.sats > cells ? cells : loc.sats;
        char bar[16];
        for (int i = 0; i < cells; i++) bar[i] = i < lit ? '|' : '.';
        bar[cells] = 0;
        put(sf, a, a.x + 18, y, bar, loc.fix ? LIT(TUI_GREEN) : a_dim());
        char t[40];
        if (loc.fix) snprintf(t, sizeof(t), " %u sats  %s", (unsigned)loc.sats, loc.dim == 3 ? "3D" : "2D");
        else snprintf(t, sizeof(t), " %s", loc.state == LS_LOC_NO_GPS ? "no receiver" : loc.state == LS_LOC_OFF ? "GPS off" : "searching");
        put(sf, a, a.x + 18 + cells, y++, t, a_text());
        if (loc.fix && y <= bottom) {
            snprintf(t, sizeof(t), "HDOP %.1f  alt %.0f %s", (double)loc.hdop, (double)(s_units ? loc.alt_m * 3.28084f : loc.alt_m), s_units ? "ft" : "m");
            put(sf, a, a.x + 18, y++, t, a_dim());
        }
    }
    if (wd_feed_card() && y + 2 <= bottom) {
        card_poll();
        char t[48];
        if (s_card.known)
            snprintf(t, sizeof(t), "%d drive%s, each in its folder", s_card.logs, s_card.logs == 1 ? "" : "s");
        else
            snprintf(t, sizeof(t), "counting the drives...");
        put(sf, a, a.x + 2, y, "FILES", a_strong());
        put(sf, a, a.x + 18, y++, t, s_card.known ? a_text() : a_dim());
        if (s_card.newest[0] && y <= bottom) {
            put(sf, a, a.x + 2, y, "NEWEST", a_strong());
            put(sf, a, a.x + 18, y++, s_card.newest, a_accent());
        }
        if (s_card.logs > 0 && y <= bottom) {
            const char *chip = LS_KEYS(" REPLAY A DRIVE IN 3D (D) ", " REPLAY A DRIVE IN 3D ");
            put(sf, a, a.x + 18, y, chip, ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_CYAN)));
            s_replay_chip = tui_rect_make(a.x + 18, y, (int)strlen(chip), 1);
            y++;
        }
    }
    *py = y;
}

#if LS_TUI_HAS_COMPACT
/* ------------------------------------------- a desk window, stopped -- */

/* The saved drives as a table, the picked one's route and figures under it.
   The card is read off the screen's task, once when the window opens and
   again after a drive ends; the figures of an old drive are summed a slice
   a frame, as the picker does. */
enum { DR_WHEN, DR_LONG, DR_FAR, DR_FINDS, DR_TARGETS, DR_SIZE, DR_NAME, DR_N };
static const ls_dui_col_t DRCOL[DR_N] = {
    { "WHEN", 21, 0, 0, 0 }, { "LONG", 7, 0, LS_DUI_RIGHT, 0 }, { "FAR", 9, 0, LS_DUI_RIGHT, 0 }, { "FOUND", 7, 0, LS_DUI_RIGHT, 0 },
    { "TARGETS", 8, 0, LS_DUI_RIGHT, 2 }, { "SIZE", 7, 0, LS_DUI_RIGHT, 1 }, { "FOLDER", 12, 8, LS_DUI_FLEX, 3 } };
typedef struct { int n; char stem[WD_REPLAY_LIST][WD_REPLAY_NAME]; wd_drive_info_t d[WD_REPLAY_LIST]; } drives_t;
static EXT_RAM_BSS_ATTR drives_t s_dr, s_dr_next;
static ls_dui_table_t s_drt;
#define DRIVES_W 84                     /* from here a stopped window is the saved drives */
static bool s_drives_on, s_dr_known, s_dr_stale, s_dr_free;
static int s_dr_sel, s_dr_sum = -1;
static uint32_t s_dr_stop;
static tui_rect s_dr_play, s_dr_bars;
static void drives_job(void)
{
    s_dr_next.n = wd_replay_list(s_dr_next.stem, s_dr_next.d, WD_REPLAY_LIST, NULL);
    __atomic_store_n(&s_dr_scan, SCAN_DONE, __ATOMIC_RELEASE);
}
static void drives_poll(void)
{
    if (__atomic_load_n(&s_dr_scan, __ATOMIC_ACQUIRE) == SCAN_DONE) {
        s_dr = s_dr_next;
        s_dr_known = true;
        s_dr_sum = 0;
        if (s_dr_sel >= s_dr.n) s_dr_sel = 0;
        __atomic_store_n(&s_dr_scan, SCAN_IDLE, __ATOMIC_RELAXED);
    }
    if (s_list_state == LIST_CLOSED && !__atomic_load_n(&s_list_working, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&s_dr_scan, __ATOMIC_RELAXED) == SCAN_IDLE &&
        (!s_dr_known || s_dr_stale || s_dr_stop != st.stop_ms)) {
        s_dr_stale = false;
        s_dr_stop = st.stop_ms;
        __atomic_store_n(&s_dr_scan, SCAN_RUNNING, __ATOMIC_RELAXED);
        if (!wd_feed_run(drives_job)) drives_job();
    }
    if (s_dr_sum < 0 || ls_picker_is(replay_picked) || __atomic_load_n(&s_list_working, __ATOMIC_ACQUIRE)) return;
    while (s_dr_sum < s_dr.n && s_dr.d[s_dr_sum].summary) s_dr_sum++;
    if (s_dr_sum >= s_dr.n) { s_dr_sum = -1; return; }
    wd_drive_info_t d;
    if (wd_drive_summarize(s_dr.stem[s_dr_sum], 48 * 1024, &d) == 1) s_dr.d[s_dr_sum++] = d;
}
static void drives_leave(void)
{
    if (s_dr_sum >= 0) {
        if (!__atomic_load_n(&s_list_working, __ATOMIC_ACQUIRE)) wd_drive_summarize(NULL, 0, NULL);
        s_dr_sum = 0;
    }
    wd_route_leave();
    s_drives_on = false;
}
static void drives_replay(void)
{
    if (s_dr_sel >= s_dr.n) return;
    drives_leave();
    replay_stem(s_dr.stem[s_dr_sel]);
}
static void long_text(char *t, size_t n, const wd_drive_info_t *d)
{
    if (!d->secs) snprintf(t, n, d->summary ? "--" : "..");
    else if (d->secs < 3600) snprintf(t, n, "%u min", (unsigned)((d->secs + 30) / 60));
    else snprintf(t, n, "%u:%02u h", (unsigned)(d->secs / 3600), (unsigned)(d->secs / 60 % 60));
}
static void far_text(char *t, size_t n, const wd_drive_info_t *d)
{
    if (d->km > 0) snprintf(t, n, "%.1f %s", (double)dist_shown(d->km * 1000.0f), dist_unit());
    else snprintf(t, n, d->summary ? "--" : "..");
}
static uint8_t home_text(char *t, size_t n, int w);
static bool drives_page(tui_surface *sf, tui_rect a)
{
    if (a.w < DRIVES_W || a.h < 20 || !wd_feed_card()) return false;
    drives_poll();
    if (s_dr_known && !s_dr.n) return false;
    s_drives_on = true;
    char t[64];
    /* the left column: the car, what is logged, how the board stands */
    const bool side = a.w >= 112 && a.h >= 28;          /* a narrower window is the drives alone */
    const int lw = side ? 38 : -1;
    if (side) {
    const tui_rect g = ls_dab_art_begin(sf, tui_rect_make(a.x, a.y, lw, 11));
    car_art(sf, g, g.x + 3, g.y + 1, 3, false);
    ls_dab_art_end();
    int y = a.y + 12;
    const tui_rect kinds = ls_dui_group(sf, tui_rect_make(a.x, y, lw, WD_KINDS + 2), "Logged");
    for (int k = 0; k < WD_KINDS; k++) {
        const bool has = wd_feed_has(k), on = s_src[k] && has;
        snprintf(t, sizeof(t), "[%c] %-10s", on ? 'x' : ' ', wd_kind_name(k));
        put(sf, kinds, kinds.x + 1, kinds.y + k, t, on ? LIT(kind_hue(k, 3)) : a_dim());
        put(sf, kinds, kinds.x + 17, kinds.y + k, has ? (on ? "logged" : "off") : k == WD_CELL ? "needs an RTL-SDR" : "not here", on ? a_text() : a_dim());
    }
    y += WD_KINDS + 3;
    if (y + 6 <= a.y + a.h) {
        const tui_rect b = ls_dui_group(sf, tui_rect_make(a.x, y, lw, 5), "Ready");
        ls_location_t loc;
        ls_location_get(&loc);
        const ls_loc_state_t ls = ls_location_key(t, sizeof(t));
        put(sf, b, b.x + 1, b.y, "GPS", a_dim());
        put(sf, b, b.x + 11, b.y, t, ls == LS_LOC_FIX ? LIT(TUI_GREEN) : ls == LS_LOC_NO_FIX ? LIT(TUI_YELLOW) : LIT(TUI_RED));
        put(sf, b, b.x + 1, b.y + 1, "HDOP", a_dim());
        if (loc.fix && loc.hdop > 0) snprintf(t, sizeof(t), "%.1f", (double)loc.hdop); else snprintf(t, sizeof(t), "--");
        put(sf, b, b.x + 11, b.y + 1, t, a_text());
        const uint8_t at = home_text(t, sizeof(t), b.w - 11);
        put(sf, b, b.x + 1, b.y + 2, "HOME", a_dim());
        put(sf, b, b.x + 11, b.y + 2, t, at);
        y += 6;
    }
    if (s_dr.n && y + 8 <= a.y + a.h) {
        /* every drive on the card: what they come to, and what each found */
        const tui_rect b = ls_dui_group(sf, tui_rect_make(a.x, y, lw, a.y + a.h - y), "All drives");
        wd_drive_info_t all = { .summary = true };
        unsigned top = 1;
        for (int i = 0; i < s_dr.n; i++) {
            const wd_drive_info_t *d = &s_dr.d[i];
            all.secs += d->secs; all.km += d->km; all.finds += d->finds; all.targets += d->targets;
            if (d->finds > top) top = d->finds;
        }
        char len[16], fa[16];
        long_text(len, sizeof(len), &all);
        far_text(fa, sizeof(fa), &all);
        snprintf(t, sizeof(t), "%d%s in %s", s_dr.n, s_dr.n >= WD_REPLAY_LIST ? "+" : "", len);
        put(sf, b, b.x + 1, b.y, "DRIVES", a_dim());
        put(sf, b, b.x + 11, b.y, t, a_text());
        put(sf, b, b.x + 1, b.y + 1, "FAR", a_dim());
        put(sf, b, b.x + 11, b.y + 1, fa, INK(TUI_CYAN));
        snprintf(t, sizeof(t), all.targets ? "%u, %u targets" : "%u", all.finds, all.targets);
        put(sf, b, b.x + 1, b.y + 2, "FOUND", a_dim());
        put(sf, b, b.x + 11, b.y + 2, t, INK(TUI_GREEN));
        const int bw = b.w - 18;
        for (int i = 0; i < s_dr.n && b.y + 4 + i < b.y + b.h; i++) {
            const wd_drive_info_t *d = &s_dr.d[i];
            char w[32];
            when_text(w, sizeof(w), d->start_utc);
            snprintf(t, sizeof(t), "%.6s", d->start_utc ? w + 4 : "  --");
            const int yy = b.y + 4 + i, n = (int)((unsigned long long)d->finds * bw / top);
            put(sf, b, b.x + 1, yy, t, i == s_dr_sel ? a_strong() : a_dim());
            tui_put_char(sf, b, b.x + 8, yy, '[', a_rule());
            for (int c = 0; c < bw; c++) tui_put_char(sf, b, b.x + 9 + c, yy, c < n ? '=' : '-', c < n ? (i == s_dr_sel ? LIT(TUI_YELLOW) : INK(TUI_GREEN)) : a_rule());
            tui_put_char(sf, b, b.x + 9 + bw, yy, ']', a_rule());
            snprintf(t, sizeof(t), "%u", d->finds);
            put(sf, b, b.x + 11 + bw, yy, t, i == s_dr_sel ? a_strong() : a_text());
        }
        s_dr_bars = tui_rect_make(b.x, b.y + 4, b.w, b.h - 4);
    } else s_dr_bars = tui_rect_make(0, -1, 0, 0);
    } else s_dr_bars = tui_rect_make(0, -1, 0, 0);
    /* the table */
    const tui_rect r = tui_rect_make(a.x + lw + 1, a.y, a.w - lw - 1, a.h);
    int th = s_dr.n + 3;
    if (th < 6) th = 6;
    if (th > r.h * 45 / 100) th = r.h * 45 / 100;
    ls_dui_table_layout(&s_drt, ls_dui_well(sf, tui_rect_make(r.x, r.y, r.w, th), NULL), DRCOL, DR_N, ~0u);
    ls_dui_table_head(sf, &s_drt, DRCOL, DR_N, DR_WHEN, true, TUI_YELLOW);
    if (!s_dr_known) { ls_dui_empty(sf, s_drt.body, "Reading the drives on the card", NULL); return true; }
    if (s_dr_free) ls_dui_table_clamp(&s_drt, s_dr.n); else ls_dui_table_follow(&s_drt, s_dr_sel, s_dr.n);
    for (int k = 0; k < s_drt.rows && s_drt.first + k < s_dr.n; k++) {
        const int i = s_drt.first + k;
        const wd_drive_info_t *d = &s_dr.d[i];
        ls_dui_table_row(sf, &s_drt, k, i == s_dr_sel, true);
        when_text(t, sizeof(t), d->start_utc);
        ls_dui_table_cell(sf, &s_drt, DRCOL, DR_WHEN, k, t, a_strong());
        long_text(t, sizeof(t), d);
        ls_dui_table_cell(sf, &s_drt, DRCOL, DR_LONG, k, t, a_text());
        far_text(t, sizeof(t), d);
        ls_dui_table_cell(sf, &s_drt, DRCOL, DR_FAR, k, t, INK(TUI_CYAN));
        if (d->finds) snprintf(t, sizeof(t), "%u", d->finds); else snprintf(t, sizeof(t), d->summary ? "--" : "..");
        ls_dui_table_cell(sf, &s_drt, DRCOL, DR_FINDS, k, t, INK(TUI_GREEN));
        if (d->targets) { snprintf(t, sizeof(t), "%u", d->targets); ls_dui_table_cell(sf, &s_drt, DRCOL, DR_TARGETS, k, t, LIT(TUI_RED)); }
        if (d->bytes < 1024 * 1024) snprintf(t, sizeof(t), "%ld KB", (d->bytes + 1023) / 1024);
        else snprintf(t, sizeof(t), "%.1f MB", (double)d->bytes / (1024.0 * 1024.0));
        ls_dui_table_cell(sf, &s_drt, DRCOL, DR_SIZE, k, t, a_dim());
        ls_dui_table_cell(sf, &s_drt, DRCOL, DR_NAME, k, s_dr.stem[i], a_dim());
    }
    ls_dui_table_strip(sf, &s_drt, s_dr.n, TUI_YELLOW);
    /* the picked drive */
    const wd_drive_info_t *d = &s_dr.d[s_dr_sel];
    const tui_rect low = tui_rect_make(r.x, r.y + th, r.w, r.h - th);
    const int pw = 32;
    wd_route_saved(sf, tui_rect_make(low.x, low.y, low.w - pw - 1, low.h), s_dr.stem[s_dr_sel], s_units != 0);
    const tui_rect p = ls_dui_group(sf, tui_rect_make(low.x + low.w - pw, low.y, pw, low.h), "This drive");
    int py = p.y;
    when_text(t, sizeof(t), d->start_utc);
    put(sf, p, p.x + 1, py++, t, a_strong());
    if (d->start_utc && d->secs) {
        char w[32];
        when_text(w, sizeof(w), d->start_utc + d->secs);
        snprintf(t, sizeof(t), "to %.28s", w + 11);
        put(sf, p, p.x + 1, py, t, a_text());
    }
    py += 2;
    static const char *const ROW[] = { "LONG", "FAR", "SPEED", "FOUND", "TARGETS", "FILES" };
    for (int i = 0; i < 6 && py < p.y + p.h - 2; i++) {
        uint8_t at = a_text();
        if (i == 0) long_text(t, sizeof(t), d);
        else if (i == 1) { far_text(t, sizeof(t), d); at = INK(TUI_CYAN); }
        else if (i == 2) {
            if (!d->secs || d->km <= 0) continue;
            snprintf(t, sizeof(t), "%.0f %s average", (double)speed_shown(d->km * 1000.0f / (float)d->secs), speed_unit());
        } else if (i == 3) { if (!d->finds) continue; snprintf(t, sizeof(t), "%u", d->finds); at = LIT(TUI_GREEN); }
        else if (i == 4) { if (!d->targets) continue; snprintf(t, sizeof(t), "%u", d->targets); at = LIT(TUI_RED); }
        else snprintf(t, sizeof(t), "%s%s", d->log ? "log " : "", d->track ? "track" : "");
        put(sf, p, p.x + 1, py, ROW[i], a_dim());
        put(sf, p, p.x + 10, py++, t, at);
    }
    const ls_btn_t kb = { "Replay in 3D", NULL, 0, false, !d->track && !d->log, false };
    s_dr_play = tui_rect_make(p.x + 1, p.y + p.h - 1, ls_key1_width(&kb), 1);
    ls_key1_draw(sf, p, s_dr_play.x, s_dr_play.y, &kb, false);
    return true;
}
static bool drives_key(ls_tk_t k)
{
    const int step = k == LS_TK_UP ? -1 : k == LS_TK_DOWN ? 1 : k == LS_TK_PGUP ? -s_drt.rows : k == LS_TK_PGDN ? s_drt.rows :
                     k == LS_TK_HOME ? -s_dr.n : k == LS_TK_END ? s_dr.n : 0;
    if (step && s_dr.n) {
        s_dr_free = false;
        s_dr_sel += step;
        s_dr_sel = s_dr_sel < 0 ? 0 : s_dr_sel >= s_dr.n ? s_dr.n - 1 : s_dr_sel;
        return true;
    }
    if (k == LS_TK_ENTER && s_dr.n) { drives_replay(); return true; }
    return false;
}
static bool drives_touch(int x, int y)
{
    int what = 0;
    switch (ls_dui_table_hit(&s_drt, DR_N, x, y, &what)) {
    case LS_DUI_T_HEAD: return true;
    case LS_DUI_T_STRIP: s_dr_free = true; s_drt.first += what * (s_drt.rows > 1 ? s_drt.rows - 1 : 1); ls_dui_table_clamp(&s_drt, s_dr.n); return true;
    case LS_DUI_T_ROW: if (what < s_dr.n) { s_dr_free = false; s_dr_sel = what; } return true;
    }
    if (tui_rect_contains(s_dr_play, x, y)) { drives_replay(); return true; }
    if (s_dr_bars.h > 0 && tui_rect_contains(s_dr_bars, x, y) && y - s_dr_bars.y < s_dr.n) { s_dr_free = false; s_dr_sel = y - s_dr_bars.y; return true; }
    return false;
}
#endif

/* The last drive's counts as bars against its biggest one. */
static void last_bars(tui_surface *sf, tui_rect a, int *py)
{
    unsigned top = 1;
    for (int k = 0; k < WD_KINDS; k++) if (st.total[k] > top) top = st.total[k];
    const int w = a.w - 24 > 20 ? 20 : a.w - 24;
    if (w < 4) return;
    for (int k = 0; k < WD_KINDS && *py <= a.y + a.h - 1; k++) {
        if (!st.total[k]) continue;
        char t[16];
        const int n = (int)((unsigned long long)st.total[k] * w / top);
        put(sf, a, a.x + 2, *py, wd_kind_short(k), a_dim());
        for (int i = 0; i < w; i++)
            tui_put_char(sf, a, a.x + 9 + i, *py, i < n ? '=' : '.', i < n ? LIT(kind_hue(k, 3)) : a_rule());
        snprintf(t, sizeof(t), "%u", st.total[k]);
        put(sf, a, a.x + 10 + w, (*py)++, t, a_text());
    }
}

bool wd_hears(int kind)
{
    /* the Wi-Fi add-on some boards take: without it Wi-Fi, Bluetooth and Remote ID hear nothing */
    static EXT_RAM_BSS_ATTR ls_wireless_snapshot_t air;
    static uint32_t at;
    if (!at || real_ms() - at > 1000) { ls_wireless_get(&air); at = real_ms() | 1; }
    return st.replay ? true : st.src[kind] && wd_feed_has(kind) && !(air.no_module && (kind == WD_WIFI || kind == WD_BLE || kind == WD_DRONE));
}
void wd_hears_text(char *out, size_t n)
{
    size_t k = (size_t)snprintf(out, n, "This drive hears");
    const size_t from = k;
    for (int i = 0; i < WD_KINDS && k < n; i++) if (wd_hears(i)) k += (size_t)snprintf(out + k, n - k, " %s", wd_kind_short(i));
    if (k == from) snprintf(out, n, "No radio here listens.");
}
/* What an empty list is worth. */
static const char *nobody(void)
{
    static const int8_t KIND[F_N] = { -1, WD_WIFI, WD_WIFI, WD_BLE, WD_CELL, WD_DRONE, WD_RF, WD_AIR, WD_LORA, -1 };
    static char t[64];
    if (!st.ever && !st.running) return ls_tui_is_square() ? "no drive yet" : "START a drive and what it hears is listed here";
    if (KIND[s_filter] >= 0) return wd_hears(KIND[s_filter]) ? "none heard yet" : "nothing listened for these";
    wd_hears_text(t, sizeof(t));
    return t;
}

/* How a drive goes, drawn once in the room that is left. Static: it says
   where each key leads, it does not move. */
static void idle_flow(tui_surface *sf, tui_rect a, int *py)
{
    static const char *const STEP[4] = { "START", "DRIVE", "STOP", "OPTIONS" };
    static const char *const NOTE[4] = { "scans", "logs", "GPX+CSV", "to locker" };
    static const uint8_t HUE[4] = { TUI_GREEN, TUI_CYAN, TUI_RED, TUI_YELLOW };
    const int bw = 9, gap = 3;
    if (a.w < 4 * bw + 3 * gap + 2 || a.y + a.h - 1 - *py < 8) return;
    int y = *py + 1;
    tui_hline(sf, a, a.x + 1, y++, a.w - 2, '-', a_rule());
    const int x0 = a.x + (a.w - (4 * bw + 3 * gap)) / 2;
    y++;
    for (int i = 0; i < 4; i++) {
        const int x = x0 + i * (bw + gap);
        const uint8_t at = LIT(HUE[i]);
        char top[12];
        memset(top, '-', bw); top[0] = top[bw - 1] = '+'; top[bw] = 0;
        put(sf, a, x, y, top, at);
        put(sf, a, x, y + 2, top, at);
        tui_put_char(sf, a, x, y + 1, '|', at);
        tui_put_char(sf, a, x + bw - 1, y + 1, '|', at);
        const int n = (int)strlen(STEP[i]);
        put(sf, a, x + (bw - n) / 2, y + 1, STEP[i], a_strong());
        const int m = (int)strlen(NOTE[i]);
        put(sf, a, x + (bw - m) / 2 > a.x ? x + (bw - m) / 2 : x, y + 3, NOTE[i], a_dim());
        if (i < 3) put(sf, a, x + bw, y + 1, "-->", a_rule());
    }
    y += 5;
    put(sf, a, a.x + 2, y++, "LIVE the dash  3D the ribbon  LIST each address", a_dim());
    put(sf, a, a.x + 2, y++, "MAP draws the drive over the survey layer", a_dim());
    *py = y;
}

/* The home base's link (ls_lsx), when the field role runs: its words and ink. */
static uint8_t home_text(char *t, size_t n, int w)
{
    ls_lsx_home_status_t h;
    ls_lsx_home_status(&h);
    if (!h.on) snprintf(t, n, "%s", ls_fit(w, "home sync off ('lsx field on')", "home sync off"));
    else if (h.syncing) { snprintf(t, n, "%.12s syncing %d%%  %s", h.home, h.progress_pct, h.mode ? h.mode : ""); return LIT(TUI_CYAN); }
    else if (h.in_range) { snprintf(t, n, "%.12s in range %d dBm", h.home, h.rssi); return LIT(TUI_GREEN); }
    else if (h.last_sync_ago_s != UINT32_MAX) {
        const uint32_t m = h.last_sync_ago_s / 60;
        if (m < 120) snprintf(t, n, "last sync %lu min ago", (unsigned long)m);
        else snprintf(t, n, "last sync %lu h ago", (unsigned long)(m / 60));
        return a_text();
    } else snprintf(t, n, "out of range, never synced");
    return a_dim();
}

static void idle_page(tui_surface *sf, tui_rect a)
{
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && drives_page(sf, a)) return;
#endif
    int y = a.y + 1;
    const bool wide = a.w >= 92;
    tui_rect kinds = tui_rect_make(0, 0, 0, 0);
    if (ls_dui_desk() && a.w >= 80 && a.h >= 22) {
        /* A desk window: the car on black glass as tall as the car, what
           is logged in a group under it, the particulars in a white well. */
        const tui_rect g = ls_dab_art_begin(sf, tui_rect_make(a.x, a.y, 38, 11));
        car_art(sf, g, g.x + 3, g.y + 1, 3, false);
        ls_dab_art_end();
        kinds = ls_dui_group(sf, tui_rect_make(a.x, a.y + 12, 38, WD_KINDS + 3), "Logged");
        a = ls_dui_well(sf, tui_rect_make(a.x + 39, a.y, a.w - 39, a.h), NULL);
        y = a.y;
    } else if (ls_tui_compact()) {
        /* A desk window: the car on black glass, the particulars in a white well. */
        const tui_rect g = ls_dab_art_begin(sf, wide ? tui_rect_make(a.x, a.y, 36, a.h) : tui_rect_make(a.x + (a.w - 36) / 2, a.y, 36, 10));
        car_art(sf, g, g.x + 2, g.y + (wide ? g.h / 3 - 3 : 1), 3, false);
        ls_dab_art_end();
        a = ls_dui_well(sf, wide ? tui_rect_make(a.x + 37, a.y, a.w - 37, a.h) : tui_rect_make(a.x, a.y + 10, a.w, a.h - 10), NULL);
        y = a.y;
    } else {
    const int ax = wide ? a.x + 3 : a.x + (a.w - 30) / 2;
    car_art(sf, a, ax > a.x ? ax : a.x, wide ? a.y + 3 : y, 3, false);
    if (wide) a = tui_rect_make(a.x + 38, a.y, a.w - 38, a.h);
    else y += 8;
    }
    put(sf, a, a.x + 2, y++, "Wi-Fi, Bluetooth, cells and drones, each", a_text());
    put(sf, a, a.x + 2, y++, "logged with where you were. One START.", a_text());
    y++;
    static const char *const WHAT[WD_KINDS] = { "networks, BSSID, security", "devices advertising",
                                               "LTE towers, with an RTL-SDR", "Remote ID + DRONES watch",
                                               "TPMS, sensors, remotes", "aircraft, ADS-B", "Meshtastic, MeshCore nodes" };
    static const char *const BRIEF[WD_KINDS] = { "networks, security", "advertisers", "LTE cells", "Remote ID, DRONES",
                                                "TPMS, remotes", "ADS-B", "mesh nodes" };
    for (int k = 0; k < WD_KINDS; k++) {
        const bool has = wd_feed_has(k), on = s_src[k] && has;
        char line[80];
        snprintf(line, sizeof(line), "[%c] %-10s", on ? 'x' : ' ', wd_kind_name(k));
        if (kinds.w > 0) {          /* the desk: in the group under the car, one line each */
            put(sf, kinds, kinds.x + 1, kinds.y + 1 + k, line, on ? LIT(kind_hue(k, 3)) : a_dim());
            put(sf, kinds, kinds.x + 17, kinds.y + 1 + k, has ? (on ? "logged" : "off") : "not here", on ? a_text() : a_dim());
            continue;
        }
        put(sf, a, a.x + 2, y, line, on ? LIT(kind_hue(k, 3)) : a_dim());
        put(sf, a, a.x + 18, y++, has ? ls_fit(a.w - 18, WHAT[k], BRIEF[k]) : k == WD_CELL ? "needs an RTL-SDR" : "not on this board", on ? a_text() : a_dim());
    }
    char key[32];
    const ls_loc_state_t ls = ls_location_key(key, sizeof(key));
    put(sf, a, a.x + 2, ++y, "GPS", a_strong());
    put(sf, a, a.x + 18, y++, key, ls == LS_LOC_FIX ? LIT(TUI_GREEN) : ls == LS_LOC_NO_FIX ? LIT(TUI_YELLOW) : LIT(TUI_RED));
    put(sf, a, a.x + 2, y, "CARD", a_strong());
    put(sf, a, a.x + 18, y++, wd_feed_card() ? "/sdcard/wardrive" : "no card: nothing is saved", wd_feed_card() ? a_text() : LIT(TUI_YELLOW));
    {
        char t[64];
        const uint8_t at = home_text(t, sizeof(t), a.w - 18);
        put(sf, a, a.x + 2, y, "HOME", a_strong());
        put(sf, a, a.x + 18, y++, t, at);
    }
    idle_extras(sf, a, &y);
    if (st.ever) {
        char t[16], line[96];
        y++;
        tui_hline(sf, a, a.x + 1, y++, a.w - 2, '-', a_rule());
        clock_text(t, sizeof(t), st.stop_ms - st.start_ms);
        snprintf(line, sizeof(line), "LAST DRIVE  %s  %.1f %s", t, (double)dist_shown(st.dist_m), dist_unit());
        put(sf, a, a.x + 2, y++, line, a_strong());
        snprintf(line, sizeof(line), "%u Wi-Fi  %u BT  %u cells  %u drones  %u rows",
                 st.total[WD_WIFI], st.total[WD_BLE], st.total[WD_CELL], st.total[WD_DRONE], st.rows);
        put(sf, a, a.x + 2, y++, line, a_text());
        for (int f = 0; f < 2; f++) {
            const char *p = f ? st.gpx : st.csv, *b = strrchr(p, '/');
            if (!p[0]) continue;
            snprintf(line, sizeof(line), "%s %s", f ? "TRACK" : "LOG  ", b ? b + 1 : p);
            put(sf, a, a.x + 2, y++, line, a_accent());
        }
        if (st.note[0]) put(sf, a, a.x + 2, y++, st.note, a_dim());
        last_bars(sf, a, &y);
    }
    if (!ls_tui_compact()) idle_flow(sf, a, &y);
}

/* An app has the Wi-Fi chip: nothing is found by Wi-Fi or Bluetooth meanwhile, the drive has a hole there. */
static const char DEAF[] = "WIFI+BT NOT LISTENING";
static bool deaf(void)
{
    return st.running && !st.replay && (st.src[WD_WIFI] || st.src[WD_BLE] || st.src[WD_DRONE]) && ls_wireless_rid_status() == LS_RID_RX_LENT;
}
/* The top row of a page while that lasts, and who has the chip where it fits. */
static void deaf_row(tui_surface *sf, tui_rect *a)
{
    if (!deaf()) return;
    char t[64];
    ls_rid_lent_text(t, sizeof(t));
    tui_fill(sf, tui_rect_make(a->x, a->y, a->w, 1), ' ', LS_ATTR_DIM);
    put(sf, *a, a->x + 1, a->y, DEAF, LIT(TUI_YELLOW));
    if (a->w >= (int)(sizeof(DEAF) + strlen(t) + 3)) put(sf, *a, a->x + 2 + (int)sizeof(DEAF), a->y, t, LS_ATTR_DIM);
    a->y++; a->h--;
}
/* REC, the time, the arcs, GPS and the card on one row. */
static void band(tui_surface *sf, tui_rect a, int y)
{
    char t[16], key[32];
    int x = a.x + 1;
    tui_fill(sf, tui_rect_make(a.x, y, a.w, 1), ' ', TUI_ATTR(TUI_WHITE, G));
    if (st.replay) { put(sf, a, x, y, " REPLAY ", ls_ink(LS_INK_KEY_ON, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT))); x += 9; }
    else { put(sf, a, x, y, " REC ", ls_ink(LS_INK_KEY_ON, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED))); x += 6; }
    clock_text(t, sizeof(t), now_ms() - st.start_ms);
    put(sf, a, x, y, t, a_strong());
    x += (int)strlen(t) + 1;
    for (unsigned k = 0; k < 3; k++) tui_put_char(sf, a, x + (int)k, y, ')', k < 1 + st.scans % 3 ? LIT(TUI_CYAN) : a_dim());
    x += 5;
    if (deaf()) {
        x -= 5;
        put(sf, a, x, y, DEAF, LIT(TUI_YELLOW));
        x += (int)sizeof(DEAF) + 1;
    }
    const ls_loc_state_t ls = ls_location_key(key, sizeof(key));
    if (st.wifi_fix) {
        /* the known access points are steering, the GPS is not */
        snprintf(key, sizeof(key), "WIFI FIX +-%.0fm (%u)", (double)st.wifi_err_m, (unsigned)st.wifi_used);
        put(sf, a, x, y, key, LIT(TUI_CYAN));
    } else if (ls == LS_LOC_FIX && st.fix_weak) {
        /* a position, not trusted yet: the track and the finds wait for it */
        snprintf(key, sizeof(key), st.settle ? "GPS SETTLING %u/3" : "GPS WEAK", (unsigned)st.settle);
        put(sf, a, x, y, key, LIT(TUI_YELLOW));
    } else put(sf, a, x, y, key, ls == LS_LOC_FIX ? LIT(TUI_GREEN) : ls == LS_LOC_NO_FIX ? LIT(TUI_YELLOW) : LIT(TUI_RED));
    x += (int)strlen(key) + 2;
    const char *card = st.card > 0 ? (st.csv[0] ? "LOG" : "CARD") : st.card == 0 ? "NO CARD" : "CARD ERR";
    if (x + (int)strlen(card) < a.x + a.w) put(sf, a, a.x + a.w - 1 - (int)strlen(card), y, card, st.card > 0 ? a_dim() : LIT(TUI_YELLOW));
}

/* A seven-segment figure in braille dots, `k` rows to a half: lit segments in
   `at`, the rest faint behind them, the way a VFD shows its unlit ones. */
static void segments(tui_surface *sf, tui_rect a, int x, int y, int k, char c, uint8_t at)
{
    static const uint8_t SEG[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
    const uint8_t on = c >= '0' && c <= '9' ? SEG[c - '0'] : c == '-' ? 0x40 : 0;
    const uint8_t ghost = LS_ATTR_FAINT;
    /* A lit segment is two dots thick, an unlit one a single row of dots. */
#define SEG_PUT(px, py, bit, lit, unlit) ls_braille_put(sf, a, (px), (py), (on & (bit)) ? (lit) : (unlit), (on & (bit)) ? at : ghost)
    for (int i = 1; i <= k + 1; i++) {
        SEG_PUT(x + i, y, 0x01, 0x281B, 0x2809);              /* top    */
        SEG_PUT(x + i, y + k, 0x40, 0x2836, 0x2812);          /* middle */
        SEG_PUT(x + i, y + 2 * k, 0x08, 0x28E4, 0x28C0);      /* bottom */
    }
    for (int r = 1; r <= k; r++) {
        SEG_PUT(x, y + r, 0x20, 0x28B8 | 0x47, 0x28B8);       /* left, upper  */
        SEG_PUT(x + k + 2, y + r, 0x02, 0x2847 | 0xB8, 0x2847);
        SEG_PUT(x, y + k + r, 0x10, 0x28B8 | 0x47, 0x28B8);   /* left, lower  */
        SEG_PUT(x + k + 2, y + k + r, 0x04, 0x2847 | 0xB8, 0x2847);
    }
#undef SEG_PUT
}

/* Speed in big stroke digits (twice the size where there is room), and the
   drive's distance, average and fix beside them. Returns the rows used. */
static int speed_block(tui_surface *sf, tui_rect a, int x, int y, bool big)
{
    char s[8];
    /* The GPS's own fix, not the logging gate: FIX on the screen means a speed. */
    const bool fix = st.fix.fix && st.speed >= 0;
    if (fix) snprintf(s, sizeof(s), "%3.0f", (double)speed_shown(st.speed));
    else snprintf(s, sizeof(s), " --");
    const int k = big ? 4 : 2, gw = k + 4, gh = 2 * k + 1;
    int cx = x;
    if (ls_tui_compact()) {     /* a desk window: the speed on a VFD */
        ls_dui_vfd(sf, tui_rect_make(x, y, 3 * gw, gh), s, LS_DUI_VFD_GREEN);
        cx += 3 * gw;
    } else
    for (const char *c = s; *c; c++, cx += gw)
        segments(sf, a, cx, y, k, *c, fix ? LIT(TUI_WHITE) : a_dim());
    put(sf, a, cx, y + gh - 1, speed_unit(), a_dim());
    const int tx = cx + 6;
    char d[40];
    snprintf(d, sizeof(d), "%.2f %s", (double)dist_shown(st.dist_m), dist_unit());
    put(sf, a, tx, y, "DISTANCE", a_dim());
    put(sf, a, tx, y + 1, d, a_strong());
    const uint32_t el = now_ms() - st.start_ms;
    snprintf(d, sizeof(d), "%.0f %s", el > 60000 ? (double)speed_shown(st.dist_m * 1000.0f / (float)el) : 0.0, speed_unit());
    put(sf, a, tx, y + (big ? 3 : 2), "AVERAGE", a_dim());
    put(sf, a, tx, y + (big ? 4 : 3), d, a_text());
    if (big) {
        put(sf, a, tx, y + 6, "FIX", a_dim());
        snprintf(d, sizeof(d), "%u sats  %.1f", (unsigned)st.fix.sats, (double)st.fix.hdop);
        put(sf, a, tx, y + 7, fix ? d : "no fix", fix ? a_text() : LIT(TUI_YELLOW));
        snprintf(d, sizeof(d), "%u rows", st.rows);
        put(sf, a, tx, y + 9, d, st.rows ? a_accent() : a_dim());
    } else {
        snprintf(d, sizeof(d), "%u sats  %u rows", (unsigned)st.fix.sats, st.rows);
        put(sf, a, tx, y + 4, fix ? d : "no fix", fix ? a_dim() : LIT(TUI_YELLOW));
    }
    return gh;
}

/* A strip of the compass, 120 degrees wide, centred on the heading. */
static void tape(tui_surface *sf, tui_rect a, int x, int y, int w)
{
    static const char *const P[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    const float h = st.heading;
    if (h < 0) { put(sf, a, x, y, "heading --  (moves with the fix or the compass)", a_dim()); return; }
    const float span = 120.0f;
    char row[160];
    if (w > (int)sizeof(row) - 1) w = (int)sizeof(row) - 1;
    for (int i = 0; i < w; i++) row[i] = ' ';
    row[w] = 0;
    for (int i = 0; i < w; i++) {
        const float d0 = h + (i - w / 2) * span / w, d1 = h + (i + 1 - w / 2) * span / w;
        for (int m = (int)ceilf(d0 / 15.0f) * 15; m < d1; m += 15) {
            const int deg = ((m % 360) + 360) % 360;
            row[i] = deg % 45 ? '.' : ':';
            if (deg % 45 == 0) {
                const char *p = P[deg / 45];
                const int l = (int)strlen(p), at = i - l / 2;
                for (int k = 0; k < l; k++) if (at + k >= 0 && at + k < w) row[at + k] = p[k];
            }
        }
    }
    for (int i = 0; i < w; i++) {
        const char c = row[i];
        tui_put_char(sf, a, x + i, y, c, c == 'N' && (i == 0 || row[i - 1] != 'S') && (i + 1 >= w || (row[i + 1] != 'E' && row[i + 1] != 'W')) ?
                     LIT(TUI_RED) : (c >= 'A' && c <= 'Z') ? LIT(TUI_YELLOW) : a_rule());
    }
    char t[16];
    snprintf(t, sizeof(t), "^ %03.0f", (double)h);
    put(sf, a, x + w / 2, y + 1, t, a_strong());
}

static void counters(tui_surface *sf, tui_rect a, int x, int y, int w, bool rows, uint32_t now)
{
    char s[80];
    const bool wifi = st.total[WD_WIFI] || wd_hears(WD_WIFI);
    if (wifi) snprintf(s, sizeof(s), "WI-FI %u", st.total[WD_WIFI]);
    else snprintf(s, sizeof(s), "WI-FI -");
    put(sf, a, x, y, s, a_strong());
    unsigned per_min = 0;
    wd_lock();
    per_min = wd_new_last_minute(now);
    unsigned hist[30], top = 1;
    for (int i = 0; i < 30; i++) { hist[i] = wd_new_in_minute(now, 29 - i); if (hist[i] > top) top = hist[i]; }
    wd_unlock();
    snprintf(s, sizeof(s), "+%u/min", per_min);
    put(sf, a, x + 12, y, s, per_min ? LIT(TUI_GREEN) : a_dim());
    /* New finds a minute, the last half hour, as braille columns. */
    const int sx = x + 22, cells = w - 23 < 15 ? w - 23 : 15;
    for (int c = 0; c < cells; c++) {
        uint8_t bits = 0;
        for (int half = 0; half < 2; half++) {
            const unsigned v = hist[30 - cells * 2 + c * 2 + half];
            bits |= v ? ls_braille_column(1 + (v * 3 + top - 1) / top, half) : ls_braille_dot(0, half);
        }
        ls_braille_put(sf, a, sx + c, y, (int16_t)(0x2800 | bits), INK(TUI_GREEN));
    }
    const unsigned total = st.total[WD_WIFI] ? st.total[WD_WIFI] : 1;
    const int bw = w - 13 > 30 ? 30 : w - 13;
    for (int k = 0; k < WD_SECS; k++) {
        const int yy = y + 1 + k;
        put(sf, a, x + 1, yy, sec_word(k), LIT(kind_hue(WD_WIFI, k)));
        const int lit = (int)ceilf((float)st.sec[k] * bw / total);
        for (int i = 0; i < bw; i++)
            tui_put_char(sf, a, x + 6 + i, yy, i < lit ? '=' : '-', i < lit ? INK(kind_hue(WD_WIFI, k)) : a_rule());
        snprintf(s, sizeof(s), "%5u", st.sec[k]);
        put(sf, a, x + 6 + bw + 1, yy, wifi ? s : "    -", st.sec[k] ? a_text() : a_dim());
    }
    if (rows) {                                /* room for a row each: how many, against the most of them */
        unsigned most = 1;
        for (int k = WD_BLE; k < WD_KINDS; k++) if (st.total[k] > most) most = st.total[k];
        for (int k = WD_BLE; k < WD_KINDS; k++) {
            const int ry = y + WD_SECS + k;
            put(sf, a, x, ry, wd_kind_short(k), st.src[k] ? LIT(kind_hue(k, 0)) : a_dim());
            const int lit = (int)ceilf((float)st.total[k] * bw / (float)most);
            for (int i = 0; i < bw; i++) tui_put_char(sf, a, x + 6 + i, ry, i < lit ? '=' : '-', i < lit ? INK(kind_hue(k, 0)) : a_rule());
            snprintf(s, sizeof(s), "%5u", st.total[k]);
            put(sf, a, x + 6 + bw + 1, ry, st.total[k] || wd_hears(k) ? s : st.src[k] ? "    -" : "  off", st.total[k] ? a_text() : a_dim());
        }
        return;
    }
    int cx = x;
    const int yy = y + 1 + WD_SECS;
    for (int k = WD_BLE; k < WD_KINDS; k++) {
        if (k > WD_DRONE && !st.total[k] && !st.src[k]) continue;
        const bool can = st.total[k] || wd_hears(k);        /* a 0 only where something listens */
        if (can) snprintf(s, sizeof(s), "%s %u", wd_kind_short(k), st.total[k]);
        else snprintf(s, sizeof(s), "%s -", wd_kind_short(k));
        if (cx + (int)strlen(s) > x + w) break;        /* stay inside the plate */
        put(sf, a, cx, yy, s, can ? LIT(kind_hue(k, 0)) : a_dim());
        cx += (int)strlen(s) + 3;
    }
}

/* The road just driven, the board at the right end: a column for each twentieth of a mile, what was new on it stacked by
   kind in the kinds' colours, and over it what the targets there are. Parked, the last column grows. */
static void road(tui_surface *sf, tui_rect r)
{
    if (r.w < 20 || r.h < 5) return;
    ls_ink_keep(r);
    tui_fill(sf, r, ' ', TUI_ATTR(TUI_WHITE, G));
    const int cols = r.w < WD_ROAD ? r.w : WD_ROAD, x0 = r.x + r.w - cols, dots = (r.h - 2) * 4;
    unsigned top = 4, all = 0;
    for (int back = 0; back < cols && (uint32_t)back <= st.road_at; back++) {
        unsigned n = 0;
        for (int k = 0; k < WD_KINDS; k++) n += st.road[(st.road_at - back) % WD_ROAD][k];
        /* where a drive starts everything around is new at once: that piece may run off the top */
        if (n > top && ((uint32_t)back < st.road_at || !back)) top = n;
        all += n;
    }
    int free_to = r.x + r.w;
    for (int back = 0; back < cols && (uint32_t)back <= st.road_at; back++) {
        const int slot = (st.road_at - back) % WD_ROAD, x = r.x + r.w - 1 - back;
        unsigned sum = 0;
        int from = 0;
        uint8_t bits = 0, hue = 0;
        for (int k = 0; k < WD_KINDS; k++) {
            if (!st.road[slot][k]) continue;
            sum += st.road[slot][k];
            int to = (int)((sum * (unsigned)dots + top - 1) / top);
            if (to <= from) to = from + 1;
            for (; from < to && from < dots; from++) {
                bits |= ls_braille_dot((unsigned)(from % 4), 0) | ls_braille_dot((unsigned)(from % 4), 1);
                hue = kind_hue(k, WD_SEC_WPA2);
                if (from % 4 == 3) { ls_braille_put(sf, r, x, r.y + r.h - 2 - from / 4, (int16_t)(0x2800 | bits), LIT(hue)); bits = 0; }
            }
        }
        if (bits) ls_braille_put(sf, r, x, r.y + r.h - 2 - (from - 1) / 4, (int16_t)(0x2800 | bits), LIT(hue));
        const char *w = st.road_tags[slot] ? wd_tag_word(st.road_tags[slot]) : "";
        const int wl = (int)strlen(w);
        if (wl && x + 1 < free_to && x + 1 - wl >= x0) { free_to = x + 1 - wl; put(sf, r, free_to, r.y, w, LIT(TUI_RED)); free_to--; }
    }
    char t[64], far[16], each[16];
    ls_dist_text(far, sizeof(far), cols * WD_ROAD_M);
    ls_dist_text(each, sizeof(each), WD_ROAD_M);
    const int y = r.y + r.h - 1;
    for (int x = x0; x < r.x + r.w; x++) tui_put_char(sf, r, x, y, '-', a_rule());
    snprintf(t, sizeof(t), "%s back ", far);
    put(sf, r, x0, y, t, a_text());
    snprintf(t, sizeof(t), " up to %u in %s ", top, each);
    put(sf, r, x0 + (cols - (int)strlen(t)) / 2, y, t, a_dim());
    put(sf, r, r.x + r.w - 5, y, " here", LIT(TUI_GREEN));
    if (!all) {
        char w[64] = "waiting for a GPS fix";
        if (st.fix.fix) wd_hears_text(w, (size_t)r.w < sizeof(w) ? (size_t)r.w : sizeof(w));
        put(sf, r, r.x + (r.w - (int)strlen(w)) / 2, r.y + r.h / 2, w, a_dim());
    }
}

/* The newest finds, one a row. */
static void latest(tui_surface *sf, tui_rect r, uint32_t now)
{
    for (int i = 0; i < ndrops && i < r.h; i++) {
        const wd_drop_t *d = &drops[i];
        const int y = r.y + i;
        const uint8_t hue = (d->tags & WD_HIT_TAGS) ? TUI_RED : kind_hue(d->kind, d->sec);   /* a target in red */
        const bool fresh = now - d->ms < FALL_MS;
        tui_put_char(sf, r, r.x, y, fresh ? '+' : ' ', LIT(TUI_GREEN));
        tui_put_char(sf, r, r.x + 1, y, kind_glyph(d->kind), LIT(hue));
        char s[48];
        snprintf(s, sizeof(s), "%4d", d->rssi);
        put(sf, r, r.x + 3, y, s, a_text());
        meter(sf, r, r.x + 8, y, 2, d->rssi, INK(hue));
        put(sf, r, r.x + 11, y, d->kind == WD_WIFI ? sec_word(d->sec) : wd_kind_tag(d->kind), INK(hue));
        char lb[LS_BLE_NAMES_LEN];
        bool guess;
        const char *name = wd_label(d->kind, d->name, d->addr, d->ad_have, d->ble_type, d->company, d->uuid16, lb, sizeof(lb), &guess);
        if (!name) name = d->kind == WD_WIFI ? "<hidden>" : "(no name)";
        snprintf(s, sizeof(s), "%.*s", r.w - 17 > 0 ? (r.w - 17 < 40 ? r.w - 17 : 40) : 0, name);
        /* a maker or company in its own ink: who made it, not what it calls itself */
        put(sf, r, r.x + 16, y, s, guess ? INK(TUI_CYAN) : fresh ? a_strong() : a_text());
        const unsigned age = (now - d->ms) / 1000;
        if (age < 60) snprintf(s, sizeof(s), "%us", age);
        else snprintf(s, sizeof(s), "%um", age / 60);
        if (r.w > 40) put(sf, r, r.x + r.w - (int)strlen(s), y, s, a_dim());
    }
}

static void list_page(tui_surface *sf, tui_rect a, uint32_t now);
static void order(uint32_t now);
static void sel_set(int i);
static bool s_list_on;          /* the list is on the page: its rows and keys answer */
#if LS_TUI_HAS_COMPACT
/* A desk window while a drive runs: the dash down the left, the route on
   black glass, and the list under it. One pick for all three: a click on the
   road picks the strongest find there, a click on a row circles it. */
static bool live_desk(tui_surface *sf, tui_rect a, uint32_t now)
{
    if (a.w < 110 || a.h < 30) return false;
    const int lw = 48;
    band(sf, a, a.y);
    const tui_rect l = tui_rect_make(a.x, a.y + 2, lw, a.h - 2);
    const tui_rect r = tui_rect_make(a.x + lw + 1, a.y + 2, a.w - lw - 1, a.h - 2);
    int y = l.y;
    const tui_rect drive = tui_rect_make(l.x, y, l.w, 10);
    ls_plate(sf, a, drive, TUI_YELLOW, "DRIVE", NULL, 0);
    speed_block(sf, drive, drive.x + 2, drive.y + 1, false);
    tape(sf, drive, drive.x + 2, drive.y + 7, drive.w - 4);
    y += drive.h;
    const tui_rect found = tui_rect_make(l.x, y, l.w, WD_SECS + 4);
    ls_plate(sf, a, found, TUI_GREEN, "FOUND", NULL, 0);
    counters(sf, found, found.x + 2, found.y + 1, found.w - 4, false, now);
    y += found.h;
    if (st.card <= 0 && st.note[0]) put(sf, l, l.x + 2, y++, st.note, LIT(TUI_YELLOW));
    const tui_rect np = tui_rect_make(l.x, y, l.w, l.y + l.h - y);
    if (np.h >= 6) {
        char cap[32];
        snprintf(cap, sizeof(cap), "NEW  %u/min", wd_new_last_minute(now));
        ls_plate(sf, a, np, TUI_CYAN, cap, NULL, 0);
        ls_dab_art_strip(sf, tui_rect_make(np.x + 1, np.y + 1, np.w - 2, np.h - 2));
        road(sf, tui_rect_make(np.x + 1, np.y + 1, np.w - 2, np.h - 2));
        ls_dab_art_end();
    }
    order(now);
    if (s_sel_dev < 0 && s_norder) sel_set(s_sel);
    char nm[40] = "", lb[LS_BLE_NAMES_LEN];
    wd_lock();
    const wd_dev_t *e = s_sel_dev >= 0 ? wd_dev_at(s_sel_dev) : NULL;
    const char *n = e ? WD_DEV_LABEL(e, lb, NULL) : NULL;
    if (e) snprintf(nm, sizeof(nm), "%.39s", n ? n : e->kind == WD_WIFI ? "<hidden>" : "(no name)");
    wd_unlock();
    const int rh = r.h * 48 / 100;
    wd_route_live(sf, tui_rect_make(r.x, r.y, r.w, rh), s_order, s_norder, s_sel_dev, nm, s_units != 0, kind_hue);
    list_page(sf, tui_rect_make(r.x, r.y + rh, r.w, r.h - rh), now);
    s_list_on = true;
    return true;
}
#endif

static void live_page(tui_surface *sf, tui_rect a, uint32_t now)
{
    if (!st.running) {
        /* a desk window has its name on the title bar: no plate round the page */
        if (ls_dui_desk()) { idle_page(sf, a); return; }
        const tui_rect in = ls_plate(sf, a, a, TUI_YELLOW, "WARDRIVE", st.ever ? "LAST DRIVE" : "READY", st.ever ? TUI_CYAN : TUI_GREEN);
        idle_page(sf, tui_rect_make(in.x - 1, in.y, in.w + 2, in.h));
        return;
    }
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && live_desk(sf, a, now)) return;
#endif
    const bool wide = a.w >= 92 && a.h < 40;
    tui_rect left = a, right = a;
    if (wide) { left.w = 52; right.x = a.x + 53; right.w = a.w - 53; }
    /* A landscape camera hole at the right edge: the NEW panel stops one cell short of it. */
    tui_rect hole;
    if (wide && ls_tui_cutout(&hole) && hole.x > right.x && hole.x < right.x + right.w) right.w = hole.x - 1 - right.x;
    band(sf, a, a.y);
    int y = a.y + 1;
    /* DRIVE: speed, distance, the heading tape. */
    const bool big = !wide && a.h >= 52;
    const int gh = big ? 10 : 5;
    const tui_rect drive = tui_rect_make(left.x, y, left.w, gh + 5);
    ls_plate(sf, a, drive, TUI_YELLOW, "DRIVE", NULL, 0);
    speed_block(sf, drive, drive.x + 2, drive.y + 1, big);
    tape(sf, drive, drive.x + 2, drive.y + gh + 2, drive.w - 4);
    y += drive.h;
    /* FOUND: the counters. */
    const bool rows = wide && a.y + a.h - y >= WD_SECS + WD_KINDS + 2;
    const tui_rect found = tui_rect_make(left.x, y, left.w, rows ? a.y + a.h - y : WD_SECS + 4);
    ls_plate(sf, a, found, TUI_GREEN, "FOUND", NULL, 0);
    counters(sf, found, found.x + 2, found.y + 1, found.w - 4, rows, now);
    y += found.h;
    if (st.card <= 0 && st.note[0]) put(sf, left, left.x + 2, y++, st.note, LIT(TUI_YELLOW));
    /* NEW: how many on each piece of the road behind, and the newest listed. */
    char cap[32];
    snprintf(cap, sizeof(cap), "NEW  %u/min", wd_new_last_minute(now));
    const tui_rect np = wide ? tui_rect_make(right.x, right.y + 1, right.w, right.h - 1)
                             : tui_rect_make(a.x, y, a.w, a.y + a.h - y);
    ls_plate(sf, a, np, TUI_CYAN, cap, NULL, 0);
    const int inner = np.h - 2, lh = inner / 2 < 12 ? inner / 2 : 12;
    /* a graph on glass: black, its own colours, on the desk */
    ls_dab_art_strip(sf, tui_rect_make(np.x + 1, np.y + 1, np.w - 2, inner - lh));
    road(sf, tui_rect_make(np.x + 2, np.y + 1, np.w - 4, inner - lh));
    ls_dab_art_end();
    if (ls_tui_compact()) {
        const tui_rect w = ls_dui_well(sf, tui_rect_make(np.x + 1, np.y + 1 + inner - lh, np.w - 2, lh), NULL);
        latest(sf, tui_rect_make(w.x + 1, w.y, w.w - 2, w.h), now);
    } else
    latest(sf, tui_rect_make(np.x + 2, np.y + 1 + inner - lh, np.w - 4, lh), now);
}

/* ------------------------------------------------------------ 3D */

static void page_3d(tui_surface *sf, tui_rect a, uint32_t now)
{
    /* a desk window: the view is art, on black glass in its own colours (draw_page ends it) */
    if (ls_tui_compact()) a = ls_dab_art_begin(sf, a);
    s_3d = a;
    {
        wd_replay_info_t ri;
        wd_replay_info(&ri);
        if (ri.loading) {
            char t[48];
            snprintf(t, sizeof(t), "%.27s  %d%%", ri.name, ri.read_pct);
            ls_panel_notice(sf, a, "REPLAY", "Reading the drive", t);
            return;
        }
    }
    wd_replay_info_t ri;
    wd_replay_info(&ri);
    /* the top row says where and what; the replay's bar and keys take the
       bottom two; the view and its keys get the rest */
    /* the top row says where, what and how fast; the view gets the rest */
    const tui_rect view = tui_rect_make(a.x, a.y + 1, a.w, a.h - 1);
    if (!wd3d_draw(sf, view, now)) {
        ls_panel_notice(sf, a, "3D", "Not enough memory for the 3D view", "Close other apps and try again");
        return;
    }
    char s[96];
    tui_fill(sf, tui_rect_make(a.x, a.y, a.w, 1), ' ', TUI_ATTR(TUI_WHITE, G));
    int x = a.x;
    if (ri.on) {
        snprintf(s, sizeof(s), " REPLAY %.14s ", ri.name);
        put(sf, a, x, a.y, s, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT));
        x += (int)strlen(s) + 1;
    }
    /* the speed, live or as the replay drove it */
    if (st.fix.fix && st.speed >= 0) {
        snprintf(s, sizeof(s), "%.0f %s", (double)speed_shown(st.speed), speed_unit());
        put(sf, a, x, a.y, s, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, G));
        x += (int)strlen(s) + 2;
    } else {
        const char *fix = st.wifi_fix ? "WI-FI FIX" : st.fix_ms ? "LAST FIX" : "NO FIX";
        put(sf, a, x, a.y, fix, TUI_ATTR(TUI_YELLOW, G));
        x += (int)strlen(fix) + 2;
    }
    if (st.heading >= 0) {
        snprintf(s, sizeof(s), "%03dT", (int)lroundf(st.heading) % 360);
        put(sf, a, x, a.y, s, TUI_ATTR(TUI_WHITE, G));
        x += (int)strlen(s) + 2;
    }
    /* SHOW: which finds have a sign, a tap steps it */
    char lab[16];
    const char *sh = wd3d_label(WD3D_SHOW, lab, sizeof(lab));
    snprintf(s, sizeof(s), " SHOW %s ", sh);
    const bool sq = ls_tui_is_square();         /* there SHOW is a key under the view, REPLAY on the first page */
    const int cw = sq ? 0 : (int)strlen(s), cx = a.x + a.w - cw;
    if (!sq) put(sf, a, cx, a.y, s, ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, wd3d_lit(WD3D_SHOW) ? TUI_CYAN | TUI_BRIGHT : TUI_WHITE)));
    s_show_chip = tui_rect_make(cx, a.y, cw, 1);
    snprintf(s, sizeof(s), "W%u B%u ", st.total[WD_WIFI], st.total[WD_BLE]);
    int right = cx;             /* where the top row's right-hand items begin */
    if (x + (int)strlen(s) <= cx) {
        right = cx - (int)strlen(s);
        put(sf, a, right, a.y, s, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, G));
    }
    if (!st.running) {
        /* A drive that would not open says why in the middle for a few
           seconds; after that, and whenever there is a scene to look at, the
           note and the REPLAY key live on the top row so nothing sits on the
           view. The middle is only used when the view is empty. */
        static EXT_RAM_BSS_ATTR char err_seen[48];
        static uint32_t err_ms;
        const char *err = wd_replay_error();
        if (!err || !*err) err_seen[0] = 0;
        else if (strncmp(err, err_seen, sizeof(err_seen) - 1) != 0) {
            snprintf(err_seen, sizeof(err_seen), "%s", err);
            err_ms = now;
        }
        const bool fresh_err = err_seen[0] && now - err_ms < 5000;
        const bool scene = st.ever || wd_trail_count() > 0 || wd3d_atlas();
        if (!scene || fresh_err) {
            char m[72];
            if (err_seen[0]) snprintf(m, sizeof(m), " %.20s: %.26s ", ri.name, err_seen);   /* fits the 50-cell view */
            else snprintf(m, sizeof(m), "%s", sq ? " no drive yet " : " START a drive to see it here ");
            put(sf, a, a.x + (a.w - (int)strlen(m)) / 2, a.y + a.h / 2 - 1, m, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, G));
            const char *chip = sq ? "" : LS_KEYS(" REPLAY A SAVED DRIVE (D) ", " REPLAY A SAVED DRIVE ");
            const int ccx = a.x + (a.w - (int)strlen(chip)) / 2;
            put(sf, a, ccx, a.y + a.h / 2 + 1, chip, ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_CYAN)));
            s_replay_chip = tui_rect_make(ccx, a.y + a.h / 2 + 1, (int)strlen(chip), 1);
        } else {
            /* top row: [D REPLAY] then ENDED or the reason, as room allows */
            const char *chip = LS_KEYS(" D REPLAY ", " REPLAY ");
            const int cl = (int)strlen(chip);
            int room = right - x;
            if (room >= cl) {
                if (!sq) {
                put(sf, a, x, a.y, chip, ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_CYAN)));
                s_replay_chip = tui_rect_make(x, a.y, cl, 1);
                x += cl + 1;
                }
                room = right - x - 1;
                char m[40];
                snprintf(m, sizeof(m), "%s", err_seen[0] ? err_seen : "ENDED");
                if (room > 2) {
                    if ((int)strlen(m) > room) m[room] = 0;
                    put(sf, a, x, a.y, m, TUI_ATTR(err_seen[0] ? TUI_RED | TUI_BRIGHT : TUI_YELLOW, G));
                }
            } else {
                s_replay_chip = tui_rect_make(0, 0, 0, 0);
            }
        }
    } else if (!st.origin) {
        const char *m = " waiting for a GPS fix ";
        put(sf, a, a.x + (a.w - (int)strlen(m)) / 2, a.y + a.h / 2, m, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, G));
    }
}

/* ------------------------------------------------------------ LIST */

static bool wanted(const wd_dev_t *e)
{
    switch (s_filter) {
    case F_WIFI: return e->kind == WD_WIFI;
    case F_OPEN: return e->kind == WD_WIFI && wd_sec_class(e->auth) == WD_SEC_OPEN;
    case F_BLE: return e->kind == WD_BLE;
    case F_CELL: return e->kind == WD_CELL;
    case F_DRONE: return e->kind == WD_DRONE;
    case F_RF: return e->kind == WD_RF;
    case F_AIR: return e->kind == WD_AIR;
    case F_LORA: return e->kind == WD_LORA;
    case F_HITS: return (e->tags & WD_HIT_TAGS) != 0;
    default: return true;
    }
}

static int by_order(const void *pa, const void *pb)
{
    const wd_dev_t *a = wd_dev_at(*(const uint16_t *)pa), *b = wd_dev_at(*(const uint16_t *)pb);
    if (s_sort) return a->first_ms < b->first_ms ? 1 : a->first_ms > b->first_ms ? -1 : 0;
    return b->rssi - a->rssi;
}

static void order(uint32_t now)
{
    if (s_order_ms && now - s_order_ms < 700) return;
    s_order_ms = now ? now : 1;
    wd_lock();
    s_norder = 0;
    const int n = wd_dev_count();
    for (int i = 0; i < n; i++) if (wanted(wd_dev_at(i))) s_order[s_norder++] = (uint16_t)i;
    qsort(s_order, (size_t)s_norder, sizeof(s_order[0]), by_order);
    wd_unlock();
    /* Strongest first re-sorts as signals change: the selection stays on
       the network it was on, not on the row number. */
    if (s_sel_dev >= 0) {
        for (int i = 0; i < s_norder; i++)
            if (s_order[i] == s_sel_dev) {
                const int moved = i - s_sel;
                s_sel = i;
                s_top += moved;      /* and its row stays where it was on screen */
                if (s_top < 0) s_top = 0;
                break;
            }
    }
    if (s_sel >= s_norder) s_sel = s_norder ? s_norder - 1 : 0;
}

static void sel_set(int i)
{
    s_sel = i < 0 ? 0 : i >= s_norder ? (s_norder ? s_norder - 1 : 0) : i;
    s_sel_dev = s_norder ? s_order[s_sel] : -1;
}

static void list_rows(tui_surface *sf, tui_rect lr, uint32_t now, tui_rect dr);

/* The list's picked find (wd_place.h). */
static void place(tui_surface *sf, tui_rect r, uint32_t now)
{
    wd_lock();
    const wd_dev_t *e = s_sel < s_norder ? wd_dev_at(s_order[s_sel]) : NULL;
    const uint8_t kind = e ? e->kind : 0;
    uint8_t addr[6] = { 0 };
    if (e) memcpy(addr, e->addr, 6);
    wd_unlock();
    if (e) wd_place_draw(sf, r, kind, addr, now);
}

static void list_page(tui_surface *sf, tui_rect a, uint32_t now)
{
    order(now);
    static const char *const CH[F_N] = { "ALL", "WI-FI", "OPEN", "BT", "CELL", "DRONE", "RF", "AIR", "LORA", "TARGETS" };
    int x = a.x + 1, cy = a.y;
    if (ls_tui_compact()) {
        /* A desk window: the kinds as tabs, the sort as a key beside them,
           the list in a white well and the picked one in a group box. */
        int16_t tx[F_N], tw[F_N];
        const tui_rect page = ls_dui_tabs(sf, a, CH, F_N, s_filter, tx, tw);
        for (int f = 0; f < F_N; f++) s_chip[f] = tui_rect_make(tx[f], a.y + 1, tx[f] >= 0 ? tw[f] : 0, 1);
        const ls_btn_t sk = {"SORT", s_sort ? "NEWEST" : "STRONGEST", 'n', false, false, false};
        const int kw = ls_key1_width(&sk);
        ls_key1_draw(sf, a, a.x + a.w - kw - 1, a.y + 1, &sk, false);
        s_chip[F_N] = tui_rect_make(a.x + a.w - kw - 1, a.y + 1, kw, 1);
        const tui_rect in = tui_rect_make(page.x + 1, page.y, page.w - 2, page.h);
        const tui_rect lw = ls_dui_well(sf, tui_rect_make(in.x, in.y, in.w, in.h - 5), NULL);
        const tui_rect dg = ls_dui_group(sf, tui_rect_make(in.x, in.y + in.h - 5, in.w, 5), "Selected");
        list_rows(sf, lw, now, tui_rect_make(dg.x + 1, dg.y, dg.w - 2, 3));
        return;
    }
    for (int f = 0; f < F_N; f++) {
        char s[16];
        snprintf(s, sizeof(s), " %s ", CH[f]);
        const int w = (int)strlen(s);
        if (x + w > a.x + a.w - 1) { x = a.x + 1; cy++; }       /* the chips wrap onto a second row */
        const uint8_t idle = f == F_HITS ? LIT(TUI_RED) : a_text();
        put(sf, a, x, cy, s, f == s_filter ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, f == F_HITS ? TUI_RED : TUI_CYAN)) : idle);
        s_chip[f] = tui_rect_make(x, cy, w, 1);
        x += w + 1;
    }
    const char *srt = s_sort ? " NEWEST " : " STRONGEST ";
    const int sw = (int)strlen(srt);
    const int sx = x + sw < a.x + a.w ? a.x + a.w - sw - 1 : x;
    const int sy = x + sw < a.x + a.w ? cy : cy + 1;
    put(sf, a, sx, sy, srt, ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_WHITE)));
    s_chip[F_N] = tui_rect_make(sx, sy, sw, 1);
    const int top = sy + 2;
    const int detail = 3;
    /* where the picked one stands: beside the list sideways, under it upright */
    if (a.w >= 92) { place(sf, tui_rect_make(a.x + a.w - 47, top - 1, 47, a.y + a.h - top + 1), now); a.w -= 48; }
    else if (a.h >= 46) { place(sf, tui_rect_make(a.x, a.y + a.h - 19, a.w, 19), now); a.h -= 19; }
    list_rows(sf, tui_rect_make(a.x, top, a.w, a.y + a.h - top - detail - 1), now, tui_rect_make(a.x, a.y + a.h - detail, a.w, detail));
}

/* The detail line's names, joined. */
typedef struct { char t[96]; int n; } names_t;
static void names_add(void *ctx, const char *key, const char *value)
{
    names_t *nl = ctx;
    const size_t at = strlen(nl->t);
    if (at + 4 >= sizeof(nl->t)) return;
    snprintf(nl->t + at, sizeof(nl->t) - at, "%s%s%s", nl->n ? " / " : "", strcmp(key, "NAME") ? "" : "\"", value);
    if (!strcmp(key, "NAME")) { const size_t e = strlen(nl->t); if (e + 1 < sizeof(nl->t)) { nl->t[e] = '"'; nl->t[e + 1] = 0; } }
    nl->n++;
}

/* The rows in `lr`, the picked one's particulars in the three rows of `dr`. */
static void list_rows(tui_surface *sf, tui_rect lr, uint32_t now, tui_rect dr)
{
    const tui_rect a = tui_rect_make(lr.x, lr.y, lr.w, dr.y + dr.h - lr.y);
    const int top = lr.y;
    s_list = lr;
    s_rows_shown = s_list.h > 0 ? s_list.h : 0;
    if (!s_norder) {
        put(sf, a, a.x + 2, top + 1, nobody(), a_dim());
        return;
    }
    /* A finger dragged up or down carries the list (the selection stays in
       view); otherwise the list follows the selection. */
    const int last_top = s_norder > s_rows_shown ? s_norder - s_rows_shown : 0;
    int at = s_sel;
    bool scrolled;
    if (ls_slide_pick(&s_drag, s_list, 1, &s_top, s_norder, s_rows_shown, &at, &scrolled)) sel_set(at);
    else if (scrolled) {
        if (s_sel < s_top) sel_set(s_top);
        else if (s_sel >= s_top + s_rows_shown) sel_set(s_top + s_rows_shown - 1);
    } else {
        if (s_sel < s_top) s_top = s_sel;
        if (s_sel >= s_top + s_rows_shown) s_top = s_sel - s_rows_shown + 1;
    }
    if (s_top > last_top) s_top = last_top;
    if (s_top < 0) s_top = 0;
    const bool wide = a.w >= 80;
    /* a desk window writes the whole tag: VEHICLE, TRACKER */
    const int tagw = wide && ls_tui_compact() ? 9 : 7;
    const int namew = a.w - (wide ? 52 : 25) - 1 - (tagw - 6);     /* one column for the scroll bar */
    /* The scroll bar: where this screenful sits in the whole list. */
    s_bar = tui_rect_make(0, -1, 0, 0);
    if (s_norder > s_rows_shown && s_rows_shown > 2) {
        const int bx = a.x + a.w - 1, h = s_rows_shown;
        int th = h * s_rows_shown / s_norder;
        if (th < 1) th = 1;
        const int ty = last_top ? (h - th) * s_top / last_top : 0;
        for (int r = 0; r < h; r++)
            tui_put_char(sf, a, bx, top + r, r >= ty && r < ty + th ? '#' : '|',
                         r >= ty && r < ty + th ? LIT(TUI_CYAN) : a_rule());
        s_bar = tui_rect_make(bx - 1, top, 2, h);
        char cnt[24];
        snprintf(cnt, sizeof(cnt), "%d-%d/%d", s_top + 1, s_top + s_rows_shown < s_norder ? s_top + s_rows_shown : s_norder, s_norder);
        put(sf, a, a.x + a.w - 1 - (int)strlen(cnt), top - 1, cnt, a_dim());
    }
    wd_lock();
    for (int r = 0; r < s_rows_shown && s_top + r < s_norder; r++) {
        const wd_dev_t *e = wd_dev_at(s_order[s_top + r]);
        if (!e) continue;
        const int y = top + r;
        const bool sel = s_top + r == s_sel;
        const int sec = e->kind == WD_WIFI ? wd_sec_class(e->auth) : 0;
        const uint8_t hue = kind_hue(e->kind, sec);
        /* on a desk the picked row is one band in the scheme's selection
           colours: hues and dim text on it could not be read */
        const uint8_t band = sel && ls_tui_compact() ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLUE)) : 0;
        if (sel) tui_fill(sf, tui_rect_make(a.x, y, a.w, 1), ' ', band ? band : ls_ink(LS_INK_SELECT_DIM, TUI_ATTR(TUI_WHITE, TUI_BLUE)));
        const uint8_t bg = sel ? TUI_BLUE : G;
#define ROW_AT(at) (band ? band : (at))
        tui_put_char(sf, a, a.x + 1, y, kind_glyph(e->kind), ROW_AT(TUI_ATTR(hue | TUI_BRIGHT, bg)));
        char s[64], lb[LS_BLE_NAMES_LEN];
        bool guess;
        const char *nm = WD_DEV_LABEL(e, lb, &guess);
        snprintf(s, sizeof(s), "%-*.*s", namew > 0 ? namew : 0, namew > 0 ? namew : 0,
                 nm ? nm : e->kind == WD_WIFI ? "<hidden>" : "(no name)");
        put(sf, a, a.x + 3, y, s, band ? band : sel ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg) : guess ? TUI_ATTR(TUI_CYAN, bg) : a_text());
        int cx = a.x + 3 + (namew > 0 ? namew : 0) + 1;
        /* a target says what it is where the security would be */
        const uint16_t hit = e->tags & WD_HIT_TAGS;
        if (hit) {
            char tw[12];
            snprintf(tw, sizeof(tw), "%.*s", tagw, wd_tag_word(hit));
            put(sf, a, cx, y, tw, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, sel ? TUI_BLUE : TUI_RED));
        } else
            put(sf, a, cx, y, e->kind == WD_WIFI ? wd_auth_short(e->auth) : wd_kind_tag(e->kind),
                ROW_AT(TUI_ATTR(hue | TUI_BRIGHT, bg)));
        cx += tagw + 1;
        if (wide) {
            put(sf, a, cx, y, wd_addr_text(s, sizeof(s), e->kind, e->addr), ROW_AT(TUI_ATTR(TUI_BLACK | TUI_BRIGHT, bg)));
            cx += 18;
            snprintf(s, sizeof(s), e->kind == WD_WIFI && e->channel ? "ch%-3u" : "     ", (unsigned)e->channel);
            put(sf, a, cx, y, s, ROW_AT(TUI_ATTR(TUI_WHITE, bg)));
            cx += 6;
        }
        snprintf(s, sizeof(s), "%4d", e->rssi);
        put(sf, a, cx, y, s, ROW_AT(TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg)));
        meter(sf, a, cx + 5, y, 2, e->rssi, ROW_AT(TUI_ATTR(hue, bg)));
        const unsigned age = (now - e->last_ms) / 1000;
        if (age < 60) snprintf(s, sizeof(s), "%3us", age);
        else if (age < 3600) snprintf(s, sizeof(s), "%3um", age / 60);
        else snprintf(s, sizeof(s), "%3uh", age / 3600);
        put(sf, a, cx + 8, y, s, ROW_AT(TUI_ATTR(TUI_BLACK | TUI_BRIGHT, bg)));
#undef ROW_AT
    }
    /* The selected one, in full. */
    const wd_dev_t *e = s_sel < s_norder ? wd_dev_at(s_order[s_sel]) : NULL;
    const int dy = dr.y;
    if (!ls_tui_compact()) tui_hline(sf, a, a.x, dy - 1, a.w, '-', a_rule());
    if (e) {
        char s[120];
        /* Bluetooth: what the names say, after the address, in their own ink */
        names_t nl = { "", 0 };
        wd_names_detail(e, names_add, &nl);
        char at[24];
        if (e->kind == WD_CELL)
            snprintf(s, sizeof(s), "EARFCN %s  %.1f MHz  heard %lux", wd_addr_text(at, sizeof(at), e->kind, e->addr),
                     e->freq_khz / 1000.0, (unsigned long)e->seen);
        else snprintf(s, sizeof(s), "%s  %s  heard %lux", wd_addr_text(at, sizeof(at), e->kind, e->addr),
                 e->kind == WD_WIFI ? wd_auth_name(e->auth) : e->kind == WD_BLE ? (nl.n ? "BLE" : "Bluetooth LE") : e->kind == WD_DRONE ? "drone link" : wd_kind_name(e->kind),
                 (unsigned long)e->seen);
        put(sf, a, a.x + 1, dy, s, a_text());
        if (nl.n) {
            const int nx = a.x + 1 + (int)strlen(s) + 2, room = a.x + a.w - 1 - nx;
            if (room > 4) {
                char t[96];
                snprintf(t, sizeof(t), "%.*s", room < 95 ? room : 95, nl.t);
                put(sf, a, nx, dy, t, LIT(TUI_CYAN));
            }
        }
        if (e->sig) {
            /* what the signature table says it is, over the line's end */
            const wd_sig_info_t *si = wd_sig_at(e->sig - 1);
            if (si && si->label) {
                char lb[28];
                snprintf(lb, sizeof(lb), " %.24s ", si->label);
                const int lx = a.x + a.w - 1 - (int)strlen(lb);
                if (lx > a.x) put(sf, a, lx, dy - 1, lb, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED));
            }
        }
        char f[16], l[16];
        clock_text(f, sizeof(f), e->first_ms - st.start_ms);
        clock_text(l, sizeof(l), e->last_ms - st.start_ms);
        snprintf(s, sizeof(s), "first %s  last %s  best %d dBm", f, l, e->rssi);
        if (e->kind == WD_CELL) {           /* what its broadcast says it is */
            if (e->mcc) snprintf(s, sizeof(s), "%03u-%0*u  area %u  cell %lu  last %s", e->mcc, e->mnc_digits == 3 ? 3 : 2, e->mnc,
                                 e->tac, (unsigned long)e->cell_id, l);
            else snprintf(s, sizeof(s), "operator not read yet  last %s  best %d dBm", l, e->rssi);
        }
        put(sf, a, a.x + 1, dy + 1, s, e->mcc ? LIT(TUI_CYAN) : a_dim());
        if (e->flags & WD_F_PLACED) snprintf(s, sizeof(s), "strongest at %.5f, %.5f", e->lat, e->lon);
        else snprintf(s, sizeof(s), "no position (heard without a fix)");
        put(sf, a, a.x + 1, dy + 2, s, a_accent());
    }
    wd_unlock();
}

/* ------------------------------------------------------------ OPTIONS */

static const char *const PACE_N[] = { "FAST", "NORMAL", "SAVER" };
static const char *const UNIT_N[] = { "KM/H", "MPH" };
static const char *const POCKET_N[] = { "OFF", "30 S", "1 MIN", "2 MIN" };
static const uint32_t POCKET_MS[] = { 0, 30000, 60000, 120000 };
static int s_pocket_auto;
/* RADIO's SWAP in OPTIONS: AUTO, then the jobs each radio can pin */
static const char *const PIN_LORA_N[] = { "AUTO", "TPMS", "ISM", "MESH" };
static const int PIN_LORA_J[] = { -1, WD_JOB_TPMS, WD_JOB_ISM, WD_JOB_MESH };
static const char *const PIN_SDR_N[] = { "AUTO", "TPMS", "ISM", "ADS-B", "CELL" };
static const int PIN_SDR_J[] = { -1, WD_JOB_TPMS, WD_JOB_ISM, WD_JOB_AIR, WD_JOB_CELL };
#define PINS(J) ((int)(sizeof(J) / sizeof((J)[0])))
static int pin_index(const int *J, int n, int job)
{
    for (int i = 0; i < n; i++) if (J[i] == job) return i;
    return 0;
}

static void apply_sources(void)
{
    if (!wd_stats()->running) return;
    bool src[WD_KINDS];
    for (int k = 0; k < WD_KINDS; k++) src[k] = s_src[k] && wd_feed_has(k);
    wd_lock();
    wd_set_sources(src, s_only_fix);
    wd_unlock();
    wd_feed_stop();
    wd_feed_start(src, s_pace);
}

static int opt_get(const ls_opt_t *o)
{
    if (o->arg < WD_KINDS) return s_src[o->arg] && wd_feed_has(o->arg);
    if (o->arg == 13) return s_pocket_auto;
    if (o->arg == 20) return pin_index(PIN_LORA_J, PINS(PIN_LORA_J), wd_radio_pinned(WD_RJ_LORA));
    if (o->arg == 21) return pin_index(PIN_SDR_J, PINS(PIN_SDR_J), wd_radio_pinned(WD_RJ_SDR));
    return o->arg == 10 ? s_pace : o->arg == 11 ? s_units : s_only_fix;
}
static void opt_set(const ls_opt_t *o, int v)
{
    if (o->arg < WD_KINDS) { s_src[o->arg] = v; apply_sources(); return; }
    if (o->arg == 20 || o->arg == 21) {
        const bool chip = o->arg == 20;
        const int i = v >= 0 && v < (chip ? PINS(PIN_LORA_J) : PINS(PIN_SDR_J)) ? v : 0;
        wd_radio_pin(chip ? WD_RJ_LORA : WD_RJ_SDR, (chip ? PIN_LORA_J : PIN_SDR_J)[i]);
        return;
    }
    if (o->arg == 13) {
        s_pocket_auto = v >= 0 && v < 4 ? v : 0;
        settings_set_rec("wd_pocket", (uint32_t)s_pocket_auto);
        ls_tui_pocket_auto(POCKET_MS[s_pocket_auto]);
        return;
    }
    if (o->arg == 10) { s_pace = v; wd_feed_pace(v); }
    else if (o->arg == 11) { s_units = v; s_units_chosen = true; settings_set_rec("wd_units", v ? 1u : 0u); }
    else { s_only_fix = v; apply_sources(); }
}
/* The bottom row: what the two radios are on, whatever page is up. */
static char s_hint[96] = "WARDRIVE";
static void hint_line(uint32_t now)
{
    static EXT_RAM_BSS_ATTR wd_radio_state_t v;
    static uint32_t at;
    if (at && now - at < 1000) return;
    at = now ? now : 1;
    wd_radio_view(&v);
    int n = 0;
    s_hint[0] = 0;
    for (int r = 0; r < WD_RJ_N; r++) {
        const wd_radio_view_t *q = &v.r[r];
        if (!q->present) continue;
        n += snprintf(s_hint + n, sizeof(s_hint) - (size_t)n, "%s%s ", n ? "   " : "", q->name);
        if (!v.on || !wd_stats()->running || wd_stats()->replay) n += snprintf(s_hint + n, sizeof(s_hint) - (size_t)n, "ready");
        else if (q->job < 0) n += snprintf(s_hint + n, sizeof(s_hint) - (size_t)n, "free");
        else if (q->state == WD_RS_YIELD) n += snprintf(s_hint + n, sizeof(s_hint) - (size_t)n, "lent: %.20s", q->why);
        else {
            n += snprintf(s_hint + n, sizeof(s_hint) - (size_t)n, "%s", wd_radio_job_name(q->job));
            if (q->freq_khz) n += snprintf(s_hint + n, sizeof(s_hint) - (size_t)n, " %.3f", q->freq_khz / 1000.0);
            if (q->hits) n += snprintf(s_hint + n, sizeof(s_hint) - (size_t)n, " +%u", q->hits);
        }
        if (n > (int)sizeof(s_hint) - 40) break;
    }
    if (!n) snprintf(s_hint, sizeof(s_hint), "Wi-Fi and Bluetooth: no SDR or LoRa chip fitted");
}
static const char *why_source(const ls_opt_t *o) { return wd_feed_has(o->arg) ? NULL : o->arg == WD_CELL ? "needs an RTL-SDR" : "not on this board"; }
static void act_pocket(const ls_opt_t *o) { (void)o; ls_tui_pocket_set(true); }
static void act_export(const ls_opt_t *o)
{
    (void)o;
    wd_lock(); wd_request(WD_REQ_EXPORT); wd_unlock();
    (void)wd_feed_spawn();
}
/* The hub's status line is shared (CHAT, LOCKER, reports): SEND TO LOCKER
   reads it only once it has sent something itself. */
static bool s_locker_used;
static void act_locker(const ls_opt_t *o)
{
    (void)o;
    s_locker_used = true;
    wd_lock(); wd_request(WD_REQ_EXPORT | WD_REQ_LOCKER); wd_unlock();
    (void)wd_feed_spawn();
}
static const char *why_saved(const ls_opt_t *o) { (void)o; return wd_stats()->ever && !wd_stats()->replay ? NULL : "drive first"; }
static void act_replay(const ls_opt_t *o) { (void)o; replay_pick(); }
static const char *why_replay(const ls_opt_t *o) { (void)o; return wd_stats()->running && !wd_stats()->replay ? "STOP first" : NULL; }
static void show_files(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const wd_stats_t *s = wd_stats();
    snprintf(out, n, "%u rows", (unsigned)s->rows);
}
static void show_locker(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    bool busy = false;
    if (!s_locker_used || !wd_feed_hub(out, n, &busy) || !out[0]) out[0] = 0;
}

static const ls_opt_t SOURCES[] = {
    {.label = "WI-FI",     .kind = LS_OPT_TOGGLE, .arg = WD_WIFI,  .get = opt_get, .set = opt_set, .why_not = why_source},
    {.label = "BLUETOOTH", .kind = LS_OPT_TOGGLE, .arg = WD_BLE,   .get = opt_get, .set = opt_set, .why_not = why_source},
    {.label = "CELL",      .kind = LS_OPT_TOGGLE, .arg = WD_CELL,  .get = opt_get, .set = opt_set, .why_not = why_source},
    {.label = "DRONES",    .kind = LS_OPT_TOGGLE, .arg = WD_DRONE, .get = opt_get, .set = opt_set, .why_not = why_source},
    {.label = "SUB-GHZ",   .kind = LS_OPT_TOGGLE, .arg = WD_RF,    .get = opt_get, .set = opt_set, .why_not = why_source},
    {.label = "AIRCRAFT",  .kind = LS_OPT_TOGGLE, .arg = WD_AIR,   .get = opt_get, .set = opt_set, .why_not = why_source},
    {.label = "LORA",      .kind = LS_OPT_TOGGLE, .arg = WD_LORA,  .get = opt_get, .set = opt_set, .why_not = why_source},
};
static const ls_opt_t RADIOS[] = {
    {.label = "LORA CHIP", .kind = LS_OPT_CYCLE, .arg = 20, .names = PIN_LORA_N, .n = 4, .get = opt_get, .set = opt_set},
    {.label = "SDR",       .kind = LS_OPT_CYCLE, .arg = 21, .names = PIN_SDR_N, .n = 5, .get = opt_get, .set = opt_set},
};
static const ls_opt_ctx_t RADIOS_CTX = {.name = "RADIO JOBS", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(RADIOS)};

/* LISTEN ON: what each radio job tunes to, four slots a job, in MHz (0 or
   blank empties a slot). Every decoder the job has runs on every frequency:
   rtl_433's on the SDR, the chip's TPMS/sensor/mesh sessions on the LoRa chip.
   Saved, and used in every region until DEFAULTS. */
static int listen_region(void)
{
    static EXT_RAM_BSS_ATTR wd_radio_state_t v;
    wd_radio_view(&v);
    if (v.on) return v.region;
    return st.fix.fix ? wd_radio_region_of(st.fix.lat, st.fix.lon) : WD_REGION_NA;
}
static void listen_save(int j)
{
    char k[16];
    snprintf(k, sizeof(k), "wdf%don", j);
    settings_set_rec(k, wd_radio_freqs_custom(j) ? 1u : 0u);
    for (int s = 0; s < WD_FREQ_SLOTS; s++) {
        snprintf(k, sizeof(k), "wdf%ds%d", j, s);
        settings_set_rec(k, wd_radio_freqs_custom(j) ? wd_radio_slot_khz(j, 0, s) : 0u);
    }
}
static void listen_load(void)
{
    static bool done;
    if (done) return;
    done = true;
    for (int j = 0; j < WD_JOBS; j++) {
        char k[16];
        snprintf(k, sizeof(k), "wdf%don", j);
        if (!settings_get_rec(k, 0)) continue;
        uint32_t khz[WD_FREQ_SLOTS];
        for (int s = 0; s < WD_FREQ_SLOTS; s++) {
            snprintf(k, sizeof(k), "wdf%ds%d", j, s);
            khz[s] = settings_get_rec(k, 0);
        }
        wd_radio_freqs_load(j, khz);
    }
}
static double listen_num(const ls_opt_t *o) { return wd_radio_slot_khz(o->arg / 10, listen_region(), o->arg % 10) / 1000.0; }
static void listen_set(const ls_opt_t *o, double mhz)
{
    const int j = o->arg / 10;
    const uint32_t khz = mhz > 0 ? (uint32_t)lround(mhz * 1000.0) : 0;
    wd_radio_set_slot(j, listen_region(), o->arg % 10, khz);
    listen_save(j);
}
static void listen_show(const ls_opt_t *o, char *out, size_t n)
{
    const uint32_t khz = wd_radio_slot_khz(o->arg / 10, listen_region(), o->arg % 10);
    if (khz) snprintf(out, n, "%u.%03u MHz", (unsigned)(khz / 1000), (unsigned)(khz % 1000));
    else snprintf(out, n, "empty");
}
static void listen_reset(const ls_opt_t *o) { wd_radio_freqs_reset(o->arg); listen_save(o->arg); }
static void listen_reset_show(const ls_opt_t *o, char *out, size_t n)
{
    snprintf(out, n, "%s", wd_radio_freqs_custom(o->arg) ? "custom" : "regional");
}
#define LISTEN_SLOT(j, s, name) {.label = name, .kind = LS_OPT_NUMBER, .arg = (j) * 10 + (s), .num = listen_num, \
    .set_num = listen_set, .lo = 0, .hi = 3000, .unit = "MHz, 0 empties", .show = listen_show}
#define LISTEN_JOB(j, n) \
    static const ls_opt_t LISTEN_##n[] = { \
        LISTEN_SLOT(j, 0, "FREQ 1"), LISTEN_SLOT(j, 1, "FREQ 2"), \
        LISTEN_SLOT(j, 2, "FREQ 3"), LISTEN_SLOT(j, 3, "FREQ 4"), \
        {.label = "DEFAULTS", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .arg = (j), .act = listen_reset, .show = listen_reset_show}, \
    }; \
    static const ls_opt_ctx_t LISTEN_##n##_CTX = {.name = #n, .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(LISTEN_##n)};
LISTEN_JOB(WD_JOB_TPMS, TPMS)
LISTEN_JOB(WD_JOB_ISM, ISM)
LISTEN_JOB(WD_JOB_MESH, MESH)
static void listen_job_show(const ls_opt_t *o, char *out, size_t n)
{
    uint32_t khz[WD_FREQ_SLOTS];
    const int k = wd_radio_job_freqs(o->arg, listen_region(), khz);
    snprintf(out, n, "%d freq", k);
}
static const ls_opt_t LISTEN[] = {
    {.label = "TPMS", .kind = LS_OPT_MENU, .arg = WD_JOB_TPMS, .sub = &LISTEN_TPMS_CTX, .show = listen_job_show},
    {.label = "ISM",  .kind = LS_OPT_MENU, .arg = WD_JOB_ISM,  .sub = &LISTEN_ISM_CTX,  .show = listen_job_show},
    {.label = "MESH", .kind = LS_OPT_MENU, .arg = WD_JOB_MESH, .sub = &LISTEN_MESH_CTX, .show = listen_job_show},
};
static const ls_opt_ctx_t LISTEN_CTX = {.name = "FREQUENCIES", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(LISTEN)};
static const ls_opt_ctx_t SOURCES_CTX = {.name = "SOURCES", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(SOURCES)};
/* The 3D page's keys that a held keyboard has no key drawn for. */
static void act_3d(const ls_opt_t *o) { page(PG_3D); wd3d_act(o->arg); }
static int get_3d(const ls_opt_t *o) { return o->arg == WD3D_SHOW ? wd3d_show() : wd3d_lit(o->arg); }
static void set_3d(const ls_opt_t *o, int v)
{
    page(PG_3D);
    if (o->arg == WD3D_SHOW) wd3d_show_set(v);
    else wd3d_act(o->arg);
}
static const ls_opt_t VIEW[] = {
    {.label = "SHOW", .kind = LS_OPT_CYCLE, .arg = WD3D_SHOW, .names = wd3d_show_names, .n = WD3D_SHOWS, .get = get_3d, .set = set_3d},
    {.label = "FOLLOW", .kind = LS_OPT_TOGGLE, .arg = WD3D_FOLLOW, .get = get_3d, .set = set_3d},
    {.label = "LIGHT MAP", .kind = LS_OPT_TOGGLE, .arg = WD3D_LIGHT, .get = get_3d, .set = set_3d},
    {.label = "FIT ALL", .kind = LS_OPT_ACTION, .arg = WD3D_FIT, .act = act_3d},
    {.label = "CHASE", .kind = LS_OPT_ACTION, .arg = WD3D_CHASE, .act = act_3d},
};
static const ls_opt_ctx_t VIEW_CTX = {.name = "3D VIEW", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(VIEW)};
static const ls_opt_t OPTIONS[] = {
    {.label = "REPLAY A DRIVE",   .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .act = act_replay, .why_not = why_replay},
    {.label = "3D VIEW",          .kind = LS_OPT_MENU, .sub = &VIEW_CTX},
    {.label = "SOURCES",          .kind = LS_OPT_MENU, .sub = &SOURCES_CTX},
    {.label = "RADIO JOBS",       .kind = LS_OPT_MENU, .sub = &RADIOS_CTX},
    {.label = "FREQUENCIES",        .kind = LS_OPT_MENU, .sub = &LISTEN_CTX},
    {.label = "SCAN PACE",        .kind = LS_OPT_CYCLE, .arg = 10, .names = PACE_N, .n = 3, .get = opt_get, .set = opt_set},
    {.label = "UNITS",            .kind = LS_OPT_CYCLE, .arg = 11, .names = UNIT_N, .n = 2, .get = opt_get, .set = opt_set},
    {.label = "ONLY WITH A FIX",  .kind = LS_OPT_TOGGLE, .arg = 12, .get = opt_get, .set = opt_set},
    {.label = "POCKET LOCK",      .kind = LS_OPT_ACTION, .act = act_pocket},
    {.label = "AUTO POCKET LOCK", .kind = LS_OPT_CYCLE, .arg = 13, .names = POCKET_N, .n = 4, .get = opt_get, .set = opt_set},
    {.label = "SAVE CSV + GPX",   .kind = LS_OPT_ACTION, .act = act_export, .show = show_files, .why_not = why_saved},
    {.label = "SEND TO LOCKER",   .kind = LS_OPT_ACTION, .act = act_locker, .show = show_locker, .why_not = why_saved},
};
static const ls_opt_ctx_t CTX = {.name = "WARDRIVE", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPTIONS)};

/* ------------------------------------------------------------ screen */

static void seek_bar(tui_surface *sf, tui_rect *ap, const wd_replay_info_t *rip);
/* The 3D page's keys and, while a replay plays, its transport and seek bar,
   from the bottom of `*ap` up; `*ap` is left with what the view gets. */
static void keys_3d(tui_surface *sf, tui_rect *ap, bool wide)
{
    /* The 3D page's own keys take the bar's place, big enough for a
       thumb: the view's controls and the way back, then the replay's. */
    /* The keys run to the bottom of the panel: the grid fits the outer
       keys' sides to its rounded corners (ls_btn_bar_grid_slot). */
    if (s_keys_hidden) {
        /* HIDE: the view gets the page; one key brings the keys back */
        static const ls_btn_t k1[1] = { { "SHOW KEYS", NULL, 'h', false, false, false } };
        static const uint8_t h1[1] = { TUI_RED };
        const int kb = ls_tui_compact() ? 1 : 4;
        ls_btn_bar_grid_slot(sf, tui_rect_make(ap->x, ap->y + ap->h - kb, ap->w, kb), k1, 1, -1, LS_BTN_SLOT_SCREEN, 1, h1);
        ap->h -= kb;
        s_rp_bar = tui_rect_make(0, -1, 0, 0);
        return;
    }
    char lab[GRID_N][16];
    ls_btn_t v[GRID_N];
    for (int i = 0; i < GRID_N; i++) {
        const int k = GRID[i];
        if (k == K_BACK) { v[i] = (ls_btn_t){ "BACK", NULL, 0, false, false, false }; continue; }
        if (k == K_HIDE) { v[i] = (ls_btn_t){ "HIDE", NULL, 'h', false, false, false }; continue; }
        const char *l = wd3d_label(k, lab[i], sizeof(lab[i]));
        if (l != lab[i]) snprintf(lab[i], sizeof(lab[i]), "%s", l);
        v[i] = (ls_btn_t){ lab[i], NULL, 0, wd3d_lit(k), false, false };
    }
    /* a D-pad, three to a row and four rows, each key a full third of the
       width (no margins either side) and six rows tall in portrait */
    const int vb = ls_tui_compact() ? 4 : wide ? 8 : 24;
    ls_btn_bar_grid_slot(sf, tui_rect_make(ap->x, ap->y + ap->h - vb, ap->w, vb), v, GRID_N, -1, LS_BTN_SLOT_SCREEN, wide && !ls_tui_compact() ? 2 : GRID_N / 3,
                         GRID_HUE);
    ap->h -= vb;
    wd_replay_info_t ri;
    wd_replay_info(&ri);
    if (ri.on) {
        ls_btn_t r[4] = {
            { "SLOWER", NULL, ',', false, ri.speed <= 1, false },
            /* armed: the next tap starts it over (replay_again) */
            { ri.done ? (confirm_armed(CF_AGAIN) ? "SURE?" : "AGAIN") : ri.paused ? "PLAY" : "PAUSE",
              ri.done && confirm_armed(CF_AGAIN) ? "START OVER" : NULL, ' ', ri.paused || confirm_armed(CF_AGAIN), false, false },
            { "FASTER", NULL, '.', false, ri.speed >= 32, false },
            { "END", "REPLAY", 'x', false, false, false },
        };
        const int rb = ls_tui_compact() ? 1 : wide ? 3 : 4;
        ls_btn_bar_raised_slot(sf, tui_rect_make(ap->x, ap->y + ap->h - rb, ap->w, rb), r, 4, -1, LS_BTN_SLOT_QUICK);
        ap->h -= rb;
        seek_bar(sf, ap, &ri);
    } else s_rp_bar = tui_rect_make(0, -1, 0, 0);
}

/* The replay's seek bar on the bottom row of `*ap`, with where and how fast. */
static void seek_bar(tui_surface *sf, tui_rect *ap, const wd_replay_info_t *rip)
{
    const wd_replay_info_t ri = *rip;
    {
        const int by = ap->y + ap->h - 1, bw = ap->w - 18 > 8 ? ap->w - 18 : ap->w - 2;
        tui_fill(sf, tui_rect_make(ap->x, by, ap->w, 1), ' ', TUI_ATTR(TUI_WHITE, G));
        const int lit = ri.len_s ? (int)((uint64_t)ri.pos_s * (unsigned)bw / ri.len_s) : bw;
        for (int i = 0; i < bw; i++)
            tui_put_char(sf, *ap, ap->x + 1 + i, by, i < lit ? '=' : '-', i < lit ? TUI_ATTR(TUI_CYAN | TUI_BRIGHT, G) : TUI_ATTR(TUI_BLUE, G));
        if (lit < bw) tui_put_char(sf, *ap, ap->x + 1 + lit, by, '>', TUI_ATTR(TUI_WHITE | TUI_BRIGHT, G));
        s_rp_bar = tui_rect_make(ap->x + 1, by, bw, 1);
        char t1[16], t2[16], t[40];
        clock_text(t1, sizeof(t1), ri.pos_s * 1000u);
        clock_text(t2, sizeof(t2), ri.len_s * 1000u);
        if (ri.done) snprintf(t, sizeof(t), "ENDED %s", t1);    /* the scene holds the whole drive */
        else snprintf(t, sizeof(t), "%dx %s", ri.speed, t1);
        if (bw + 3 + (int)strlen(t) <= ap->w) tui_put_str(sf, *ap, ap->x + bw + 2, by, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, G));
        (void)t2;
        ap->h -= 1;
    }
}

/* wdperf: a frame over 40 ms (one at 25 fps; once a second at most) logs
   where it went, so a stall like the launch freeze names itself. */
#define WDPERF_SLOW_US 40000
static EXT_RAM_BSS_ATTR int64_t s_pt[4];         /* marks inside a frame; 0 when it returned before them */
static void perf_mark(int i) { s_pt[i] = esp_timer_get_time(); }
static unsigned perf_ms(int64_t a, int64_t b) { return a && b ? (unsigned)((b - a) / 1000) : 0; }

#if LS_TUI_HAS_COMPACT
/* ---------------------------------------------------------- the desk window

       Drive  View  3D   Desk  Window  Help                  Recording 0:12:40
       [Stop] [Live] [3D] [List 212] [Hunt] [Radio] [Atlas] [Map] [Options]
       ...the page...

   The nine keys and the 3D page's D-pad and replay keys are the menus and
   one toolbar; every one is still its key. */
static bool key(ls_tk_t k, char ch);
static void desk_cmd(int k)
{
    if (s_page != PG_3D) page(PG_3D);
    wd3d_act(k);
}
static const char *const DESK_MENUS[] = { "Drive", "View", "3D" };
static void desk_fill(int menu, ls_dui_menu_t *m)
{
    wd_replay_info_t ri;
    wd_replay_info(&ri);
    const int rp = ri.on ? 0 : LS_DUI_OFF;
    if (menu == 0) {
        ls_dui_menu_item(m, st.replay ? "End the replay" : st.running ? "Stop the drive" : "Start a drive", "S", LS_DAB_CH('s'), 0);
        ls_dui_menu_item(m, "Replay a drive in 3D...", "D", LS_DAB_CH('d'), 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, ri.paused || ri.done ? "Play the replay" : "Pause the replay", "Space", LS_DAB_CH(' '), rp);
        ls_dui_menu_item(m, "Slower", ",", LS_DAB_CH(','), rp | (ri.on && ri.speed <= 1 ? LS_DUI_OFF : 0));
        ls_dui_menu_item(m, "Faster", ".", LS_DAB_CH('.'), rp | (ri.on && ri.speed >= 32 ? LS_DUI_OFF : 0));
        ls_dui_menu_item(m, "Back a tenth", "[", LS_DAB_CH('['), rp);
        ls_dui_menu_item(m, "On a tenth", "]", LS_DAB_CH(']'), rp);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Show on MAP", "M", LS_DAB_CH('m'), !st.origin && !st.ever ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Options...", "O", LS_DAB_CH('o'), 0);
    } else if (menu == 1) {
        static const char *const NAME[] = { "Live dash", "3D view", "List", "Hunt targets", "Radio jobs", "Atlas of routes" };
        static const int PG[] = { PG_LIVE, PG_3D, PG_LIST, PG_HUNT, PG_RADIO, PG_ATLAS };
        for (int i = 0; i < 6; i++) {
            const char k[2] = { (char)('1' + i), 0 };
            ls_dui_menu_item(m, NAME[i], k, LS_DAB_CH('1' + i), s_page == PG[i] ? LS_DUI_CHECK : 0);
        }
    } else {
        char lab[16];
        for (int i = 0; i < GRID_N; i++) {
            const int k = GRID[i];
            if (k < 0) continue;
            const char *l = wd3d_label(k, lab, sizeof(lab));
            ls_dui_menu_item(m, l, NULL, LS_DAB_CMD(k), wd3d_lit(k) ? LS_DUI_CHECK : 0);
        }
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Frame times", "P", LS_DAB_CH('p'), (s_page == PG_3D ? 0 : LS_DUI_OFF) | (s_perf ? LS_DUI_CHECK : 0));
    }
}
static const ls_dab_t DAB = { DESK_MENUS, 3, desk_fill, key, desk_cmd, TUI_GREEN };

/* The menu bar, the toolbar and the status line; answers the page's room. */
static tui_rect desk_frame(tui_surface *sf, tui_rect a, const ls_btn_t *b, uint32_t now, unsigned all, bool say_on)
{
    char t[72], c[16];
    clock_text(c, sizeof(c), st.running ? now - st.start_ms : st.stop_ms - st.start_ms);
    if (say_on) snprintf(t, sizeof(t), "%s", s_say);
    else if (st.replay) snprintf(t, sizeof(t), "Replaying a drive, %u found", all);
    else if (st.running) snprintf(t, sizeof(t), "Recording %s  %u found  %u rows", c, all, st.rows);
    else if (st.ever) snprintf(t, sizeof(t), "Stopped; last drive %s, %u found", c, all);
    else snprintf(t, sizeof(t), "Ready: Start logs what is heard, and where");
    ls_tui_status_set(t, NULL);
    char right[32];
    if (st.replay) snprintf(right, sizeof(right), "replay");
    else if (st.running) snprintf(right, sizeof(right), "recording %s", c);
    else snprintf(right, sizeof(right), "stopped");
    tui_fill(sf, a, ' ', a_text());
    if (s_page != PG_3D) {
        ls_btn_t bt[9];
        static const char *const NAME[9] = { NULL, "Live", "3D", "List", "Hunt", "Radio", "Atlas", "Map", "Options" };
        for (int i = 0; i < 9; i++) {
            bt[i] = b[i];
            bt[i].label = NAME[i] ? NAME[i] : st.replay ? "End replay" : st.running ? "Stop" : "Start";
            if (i != 3) bt[i].value = NULL;
        }
        bt[8].key = 'o';
        return ls_dab_frame(sf, a, &DAB, bt, 9, right);
    }
    /* the 3D page: its view keys, and the replay's while one plays */
    ls_btn_t k[16];
    int id[16], n = 0;
    char lab[GRID_N][16];
    k[n] = (ls_btn_t){ "Live", NULL, '1', false, false, false }; id[n++] = LS_DAB_CH('1');
    for (int i = 0; i < GRID_N && n < 12; i++) {
        const int g = GRID[i];
        if (g < 0) continue;
        const char *l = wd3d_label(g, lab[i], sizeof(lab[i]));
        if (l != lab[i]) snprintf(lab[i], sizeof(lab[i]), "%s", l);
        for (char *c = lab[i] + 1; *c; c++)           /* "FIT ALL" reads "Fit all" on a desk */
            if (*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
        k[n] = (ls_btn_t){ lab[i], NULL, 0, wd3d_lit(g), false, false };
        id[n++] = LS_DAB_CMD(g);
    }
    wd_replay_info_t ri;
    wd_replay_info(&ri);
    if (ri.on) {
        k[n] = (ls_btn_t){ ri.done ? "Again" : ri.paused ? "Play" : "Pause", NULL, ' ', ri.paused, false, false }; id[n++] = LS_DAB_CH(' ');
        k[n] = (ls_btn_t){ "Slower", NULL, ',', false, ri.speed <= 1, false }; id[n++] = LS_DAB_CH(',');
        k[n] = (ls_btn_t){ "Faster", NULL, '.', false, ri.speed >= 32, false }; id[n++] = LS_DAB_CH('.');
        k[n] = (ls_btn_t){ "End replay", NULL, 'x', false, false, false }; id[n++] = LS_DAB_CH('x');
    }
    return ls_dab_frame_ids(sf, a, &DAB, k, id, n, right);
}
#endif

static void draw_page(tui_surface *sf, tui_rect a, uint32_t now);
#include "wardrive_square.h"

static void draw_frame(tui_surface *sf, tui_rect a)
{
    units_settle();                 /* the first fix decides, until someone picks */
    replay_list_poll();
    perf_mark(0);
    {
        static bool was;
        wd_replay_tick(real_ms());
        wd_replay_info_t ri;
        wd_replay_info(&ri);
        if (was && !ri.loading && !ri.on && wd_replay_error()[0]) say_now(wd_replay_error());
        if (was && !ri.loading && ri.on && ri.full) say_now("long drive: replaying the part that fits");
        was = ri.loading;
    }
    perf_mark(1);
    const uint32_t now = now_ms();
    s_replay_chip = tui_rect_make(0, -1, 0, 0);
    /* If the board cannot start the worker, try again on a later frame. The
       simulator has no board task and steps the same work on its own clock. */
    if (!wd_feed_worker_alive() && now - s_step_ms >= 250 && wd_busy()) {
        s_step_ms = now;
#ifdef ESP_PLATFORM
        (void)wd_feed_spawn();
#else
        wd_step(now);
#endif
    }
    const bool view3d = s_page == PG_3D;
    if (!view3d) wd_lock();
    if (!view3d || wd_try_lock()) {
        st = *wd_stats();
        if (!view3d) {
            ndrops = 0;
            for (const wd_drop_t *d; ndrops < WD_DROPS && (d = wd_drop_at(ndrops)); ndrops++) drops[ndrops] = *d;
        }
        wd_unlock();
    }
    perf_mark(2);
    if (a.w < 30 || a.h < 16) { ls_panel_notice(sf, a, NULL, "More screen space needed", "Use a smaller font"); return; }
    const bool say_on = s_say[0] && real_ms() - s_say_ms < 4000;
    if (ls_tui_is_square()) { deaf_row(sf, &a); sq_frame(sf, a, now, say_on); return; }
    const bool wide = ls_tui_is_wide();
    /* nine keys: three rows of three in portrait, one row on a wide screen */
    const int bar_rows = ls_tui_compact() || wide ? 1 : 3;
    /* sideways with the keyboard on, its keys do it all and the page has the rows */
    const bool typed = wide && !ls_tui_compact() && ls_tui_keyboard_mode();
    const int bar_h = typed ? 0 : ls_btn_bar_height(ls_tui_compact() ? 1 : wide ? 4 : 12);
    char list_count[12];
    unsigned all = 0;
    for (int k = 0; k < WD_KINDS; k++) all += st.total[k];
    if (all) snprintf(list_count, sizeof(list_count), "%u", all);
    else snprintf(list_count, sizeof(list_count), "--");
    ls_btn_t b[] = {
        {st.replay ? "END" : st.running ? "STOP" : "START", st.replay ? "REPLAY" : st.running ? "REC" : "DRIVE", 's', st.running, false, false},
        {"LIVE", "DASH", '1', s_page == PG_LIVE, false, false},
        {"3D", "VIEW", '2', s_page == PG_3D, false, false},
        {"LIST", list_count, '3', s_page == PG_LIST, false, false},
        {"HUNT", "TARGETS", '4', s_page == PG_HUNT, false, false},
        {"RADIO", "JOBS", '5', s_page == PG_RADIO, false, false},
        {"ATLAS", "ROUTES", '6', s_page == PG_ATLAS, false, false},
        {"MAP", "LAYER", 'm', false, !st.origin && !st.ever, false},
        ls_opt_button(&CTX),
    };
    static const uint8_t hues[9] = { TUI_RED, 0, 0, 0, TUI_YELLOW, 0, 0, 0, 0 };
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) {
        const tui_rect area = a;
        a = desk_frame(sf, a, b, now, all, say_on);
        if (!say_on) s_say[0] = 0;
        if (s_page == PG_3D) {
            wd_replay_info_t ri;
            wd_replay_info(&ri);
            if (ri.on) seek_bar(sf, &a, &ri);
            else s_rp_bar = tui_rect_make(0, -1, 0, 0);
        } else a = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h);
        if (s_page != PG_3D) wd3d_leave();
        draw_page(sf, a, now);
        ls_dab_end(sf, area, &DAB);
        return;
    }
#endif
    if (ls_tui_compact()) {
        /* A desk window: the keys are the toolbar under the menu bar, the
           pages draw under it, the state goes to the status bar. The 3D
           page keeps its own keys (they take the toolbar's place, as on the
           handheld), at the bottom of the window. */
        tui_fill(sf, a, ' ', a_text());
        if (s_page == PG_3D) {
            keys_3d(sf, &a, wide);
        } else {
            /* nine keys on one row: the one-word names (the LIST count
               stays), so all of them fit a Medium window */
            ls_btn_t bt[9];
            for (int i = 0; i < 9; i++) { bt[i] = b[i]; if (i != 3) bt[i].value = NULL; }
            ls_btn_bar_raised_hued(sf, tui_rect_make(a.x, a.y, a.w, 1), bt, 9, -1, hues);
            a = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 1);
        }
        char t[72], c[16];
        clock_text(c, sizeof(c), st.running ? now - st.start_ms : st.stop_ms - st.start_ms);
        if (say_on) snprintf(t, sizeof(t), "%s", s_say);
        else if (st.replay) snprintf(t, sizeof(t), "Replaying a drive, %u found", all);
        else if (st.running) snprintf(t, sizeof(t), "Recording %s  %u found  %u rows", c, all, st.rows);
        else if (st.ever) snprintf(t, sizeof(t), "Stopped; last drive %s, %u found", c, all);
        else snprintf(t, sizeof(t), "Ready: START logs what is heard, and where");
        ls_tui_status_set(t, NULL);
        if (!say_on) s_say[0] = 0;
    } else {
    if (typed) {
        wd_replay_info_t ri;
        wd_replay_info(&ri);
        ls_btn_clear_hits();
        if (s_page == PG_3D && ri.on) seek_bar(sf, &a, &ri);
        else s_rp_bar = tui_rect_make(0, -1, 0, 0);
    } else if (s_page == PG_3D) {
        keys_3d(sf, &a, wide);
    } else {
        if (wide) for (int i = 1; i < 9; i++) if (i != 3) b[i].value = NULL;       /* nine on a row: a word each */
        ls_btn_bar_grid_slot(sf, tui_rect_make(a.x, a.y + a.h - bar_h, a.w, bar_h), b, 9, -1, LS_BTN_SLOT_SCREEN, bar_rows, hues);
        if (bar_h) a.h -= bar_h + 1;
    }
    if (say_on) {
        /* the answer to the last key, on the bottom row of the page */
        char t[70];
        snprintf(t, sizeof(t), " %s ", s_say);
        tui_put_str(sf, a, a.x + (a.w - (int)strlen(t)) / 2 > a.x ? a.x + (a.w - (int)strlen(t)) / 2 : a.x, a.y + a.h - 1, t,
                    TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
        a.h--;
    } else s_say[0] = 0;
    }
    if (s_page != PG_3D) wd3d_leave();
    if (s_page != PG_LIVE) deaf_row(sf, &a);
    perf_mark(3);
    draw_page(sf, a, now);
}

static void draw_page(tui_surface *sf, tui_rect a, uint32_t now)
{
    s_list_on = s_page == PG_LIST;
#if LS_TUI_HAS_COMPACT
    s_drives_on = false;
#endif
    switch (s_page) {
    case PG_3D: page_3d(sf, a, now); ls_dab_art_end(); break;
    case PG_LIST: {
        char lt[24];
        snprintf(lt, sizeof(lt), "LIST  %d", s_norder);
        const tui_rect in = ls_plate(sf, a, a, TUI_CYAN, lt, NULL, 0);
        list_page(sf, tui_rect_make(in.x - 1, in.y, in.w + 2, in.h), now);
        break;
    }
    case PG_HUNT: case PG_RADIO: case PG_ATLAS: xpage(s_page)->draw(sf, a, now); break;
    default: live_page(sf, a, now); break;
    }
}

static void draw(tui_surface *sf, tui_rect a)
{
    static uint32_t said_ms;
    memset(s_pt, 0, sizeof(s_pt));
    const int64_t t0 = esp_timer_get_time();
    hint_line(real_ms());
    draw_frame(sf, a);
    const int64_t t1 = esp_timer_get_time();
    if (t1 - t0 < WDPERF_SLOW_US || real_ms() - said_ms < 1000) return;
    said_ms = real_ms();
    ESP_LOGW("wdperf", "slow frame, page %d: %u ms (picker %u, replay %u, stats %u, chrome %u, page %u)",
             s_page, (unsigned)((t1 - t0) / 1000),
             perf_ms(t0, s_pt[0]), perf_ms(s_pt[0], s_pt[1]), perf_ms(s_pt[1], s_pt[2]),
             perf_ms(s_pt[2], s_pt[3]), perf_ms(s_pt[3], t1));
}

static void page(int p)
{
    if (p != s_page && p != PG_3D) wd3d_leave();
    const wd_page_t *old = xpage(s_page);
    if (p != s_page && old && old->leave) old->leave();
    s_page = p;
}

static bool key(ls_tk_t k, char ch)
{
    const uint32_t now = now_ms();
    if (s_sq_drives) {
        if (k == LS_TK_ESC) { s_sq_drives = false; replay_list_cancel(); }
        return true;
    }
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_key(&DAB, k, ch)) return true;    /* ls_dui_desk is true only while a frame is drawn */
#endif
    if (ls_opt_key(&CTX, ch)) return true;
    if (ch == 's' || ch == 'S') { session_toggle(); return true; }
    if (ch == '1') { page(PG_LIVE); return true; }
    if (ch == '2') { page(PG_3D); return true; }
    if (ch == '3') { page(PG_LIST); return true; }
    if (ch == '4') { page(PG_HUNT); return true; }
    if (ch == '5') { page(PG_RADIO); return true; }
    if (ch == '6') { page(PG_ATLAS); return true; }
    if (xpage(s_page) && xpage(s_page)->key(k, ch, now)) return true;
    if (ch == 'm' || ch == 'M') { open_map(); return true; }
    /* r is RADIO in every app (the shared rule): here the RADIO page, where
       each radio's job is chosen; saved drives moved to d */
    if (ch == 'r' || ch == 'R') { page(PG_RADIO); return true; }
    if (ch == 'd' || ch == 'D') { replay_pick(); return true; }
    if (wd_replay_on()) {
        const uint32_t r = real_ms();
        if (ch == ' ' || (k == LS_TK_ENTER && s_page != PG_LIST)) { replay_again(r); return true; }
        if (ch == ',' || ch == '<') { wd_replay_speed(-1, r); return true; }
        if (ch == '.' || ch == '>') { wd_replay_speed(+1, r); return true; }
        if (ch == '[' || ch == ']') {
            wd_replay_info_t ri; wd_replay_info(&ri);
            const float f = ri.len_s ? (float)ri.pos_s / ri.len_s : 0;
            wd_replay_seek(f + (ch == '[' ? -0.1f : 0.1f), r);
            return true;
        }
        if (ch == 'x' || ch == 'X') { session_toggle(); return true; }
    }
    if (ch == 'b' || ch == 'B') {
        if (s_page != PG_LIVE) { page(PG_LIVE); return true; }
        return false;
    }
    if (s_page == PG_3D) {
        if (ch == 'p' || ch == 'P') { s_perf = !s_perf; return true; }
        if (ch == 'h' || ch == 'H') { s_keys_hidden = !s_keys_hidden; return true; }
        return wd3d_key(k, ch, now);
    }
#if LS_TUI_HAS_COMPACT
    if (s_drives_on && drives_key(k)) return true;
#endif
    if (s_list_on) {
        if (k == LS_TK_UP) { sel_set(s_sel - 1); return true; }
        if (k == LS_TK_DOWN) { sel_set(s_sel + 1); return true; }
        if (k == LS_TK_PGUP) { sel_set(s_sel - s_rows_shown); return true; }
        if (k == LS_TK_PGDN) { sel_set(s_sel + s_rows_shown); return true; }
        if (k == LS_TK_LEFT || k == LS_TK_RIGHT) {
            s_filter = (s_filter + (k == LS_TK_LEFT ? F_N - 1 : 1)) % F_N;
            s_sel = s_top = 0; s_sel_dev = -1; s_order_ms = 0;
            return true;
        }
        if (ch == 'n' || ch == 'N') { s_sort = !s_sort; s_order_ms = 0; return true; }
    }
    if (k == LS_TK_ENTER && s_page == PG_LIVE) { session_toggle(); return true; }
    return false;
}

static bool touch(int x, int y)
{
    const uint32_t now = now_ms();
    if (ls_tui_is_square()) return sq_touch(x, y);
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_touch(&DAB, x, y)) return true;
#endif
    const int hit = ls_btn_hit(x, y);
    if (s_page == PG_3D) {
        if (s_keys_hidden) {
            if (hit == 0) { s_keys_hidden = false; return true; }
        } else if (hit >= 0 && hit < GRID_N) {
            const int k = GRID[hit];
            if (k == K_BACK) page(PG_LIVE);
            else if (k == K_HIDE) s_keys_hidden = true;
            else wd3d_act(k);
            return true;
        }
        if (s_show_chip.h > 0 && y == s_show_chip.y && x >= s_show_chip.x && x < s_show_chip.x + s_show_chip.w) { wd3d_act(WD3D_SHOW); return true; }
        const int rp = ls_btn_hit_slot(x, y, LS_BTN_SLOT_QUICK);
        const uint32_t r = real_ms();
        if (rp == 0) { wd_replay_speed(-1, r); return true; }
        if (rp == 1) { replay_again(r); return true; }
        if (rp == 2) { wd_replay_speed(+1, r); return true; }
        if (rp == 3) { session_toggle(); return true; }
        if (s_rp_bar.h > 0 && y == s_rp_bar.y && x >= s_rp_bar.x && x < s_rp_bar.x + s_rp_bar.w) {
            replay_bar((float)(x - s_rp_bar.x) / (float)(s_rp_bar.w > 1 ? s_rp_bar.w - 1 : 1), r);
            return true;
        }
        if (s_replay_chip.h > 0 && y == s_replay_chip.y && x >= s_replay_chip.x && x < s_replay_chip.x + s_replay_chip.w) { replay_pick(); return true; }
        return wd3d_tap(x, y, s_3d, now);
    }
    if (hit == 0) { session_toggle(); return true; }
    if (hit == 1) { page(PG_LIVE); return true; }
    if (hit == 2) { page(PG_3D); return true; }
    if (hit == 3) { page(PG_LIST); return true; }
    if (hit == 4) { page(PG_HUNT); return true; }
    if (hit == 5) { page(PG_RADIO); return true; }
    if (hit == 6) { page(PG_ATLAS); return true; }
    if (hit == 7) { open_map(); return true; }
    if (hit == 8) { ls_opt_open(&CTX); return true; }
    if (xpage(s_page) && xpage(s_page)->touch(x, y, now)) return true;
    if (s_replay_chip.h > 0 && y == s_replay_chip.y && x >= s_replay_chip.x && x < s_replay_chip.x + s_replay_chip.w) { replay_pick(); return true; }
    if (s_page == PG_3D && wd_replay_on()) {
        const uint32_t r = real_ms();
        if (s_rp_bar.h > 0 && y == s_rp_bar.y && x >= s_rp_bar.x && x < s_rp_bar.x + s_rp_bar.w) {
            replay_bar((float)(x - s_rp_bar.x) / (float)(s_rp_bar.w > 1 ? s_rp_bar.w - 1 : 1), r);
            return true;
        }
        for (int i = 0; i < 4; i++) {
            const tui_rect b = s_rp_btn[i];
            if (b.h <= 0 || y != b.y || x < b.x || x >= b.x + b.w) continue;
            if (i == 0) wd_replay_speed(-1, r);
            else if (i == 1) replay_again(r);
            else if (i == 2) wd_replay_speed(+1, r);
            else session_toggle();
            return true;
        }
    }
    if (s_page == PG_3D) return wd3d_tap(x, y, s_3d, now);
#if LS_TUI_HAS_COMPACT
    if (s_drives_on && drives_touch(x, y)) return true;
    if (s_list_on && s_page == PG_LIVE) {
        const int i = wd_route_hit(s_order, s_norder, x, y);
        if (i >= 0) { sel_set(i); return true; }
    }
#endif
    if (s_list_on) {
        for (int f = 0; f <= F_N; f++) {
            const tui_rect r = s_chip[f];
            if (y == r.y && x >= r.x && x < r.x + r.w) {
                if (f == F_N) s_sort = !s_sort;
                else { s_filter = f; s_sel = s_top = 0; s_sel_dev = -1; }
                s_order_ms = 0;
                return true;
            }
        }
        if (ls_slide_pick_tap_is_lift(&s_drag)) return true;
        /* A tap on the scroll bar pages to that part of the list. */
        if (s_bar.h > 0 && y >= s_bar.y && y < s_bar.y + s_bar.h && x >= s_bar.x) {
            sel_set((y - s_bar.y) * s_norder / s_bar.h);
            return true;
        }
        if (y >= s_list.y && y < s_list.y + s_list.h && s_top + (y - s_list.y) < s_norder) {
            sel_set(s_top + (y - s_list.y));
            return true;
        }
    }
    /* Every page draws its own controls. A tap that hit none of them stops
       here: the router turns an unanswered tap into UP / ENTER / DOWN by
       screen third, which tilted the 3D view and could start or stop a drive
       on LIVE (owner 11-27). */
    return true;
}

/* The home base's link reads and merges WARDRIVE's atlas (ls_lsx_svc.h);
   its calls come from the link's task with no wardrive lock held. */
static uint32_t lsx_seq(void *c) { (void)c; return wd_atlas_seq(); }
static size_t lsx_delta(void *c, uint32_t since, uint8_t *o, size_t n, uint32_t *next)
{
    (void)c;
    return wd_atlas_delta(since, o, n, next);
}
static int lsx_apply(void *c, const uint8_t *b, size_t n, uint32_t origin)
{
    (void)c;
    return wd_atlas_apply(b, n, origin);
}
static const ls_lsx_store_t WD_LSX = { NULL, lsx_seq, lsx_delta, lsx_apply };

/* sigs.txt is read again on each open (it may have changed on the card),
   off the screen's task: up to 169 ms on a busy card (wdperf, 11-27). The
   built-in table is there at once (wd_sig_ensure reads no file), so a drive
   started before the card's copy lands still matches. One read at a time. */
static int s_sig_busy;
static void sig_job(void)
{
    wd_sig_init();
    __atomic_store_n(&s_sig_busy, 0, __ATOMIC_RELEASE);
}
static void sig_refresh(void)
{
    wd_sig_ensure();
    if (__atomic_exchange_n(&s_sig_busy, 1, __ATOMIC_ACQ_REL)) return;   /* one is reading already */
    if (!wd_feed_run(sig_job)) sig_job();   /* no task (the simulator): here */
}

static void enter(void)
{
    s_sq_drives = false;
    ls_lsx_set_store(&WD_LSX);
    wd_hunt_attach();
    ls_location_want();
    listen_load();
    units_settle();
    sig_refresh();
    const uint32_t pa = settings_get_rec("wd_pocket", 0);
    s_pocket_auto = pa < 4 ? (int)pa : 0;
    ls_tui_pocket_auto(POCKET_MS[s_pocket_auto]);
    s_order_ms = 0;
#if LS_TUI_HAS_COMPACT
    s_dr_stale = true;
#endif
    s_card_stale = true;                /* counted again off this task (card_poll) */
    if (wd_stats()->ever) ls_rfmap_set_extra(map_layer);   /* the last drive, on MAP too */
}

/* A replay only plays while WARDRIVE draws, and its events hold up to ~4 MB
   of PSRAM that MAP needs: leaving ends it (the drive's devices and track
   stay in the session, so MAP's layer still shows them). */
static void leave(void)
{
    const wd_page_t *xp = xpage(s_page);
    if (xp && xp->leave) xp->leave();
    ls_tui_pocket_auto(0);              /* auto lock is WARDRIVE's; the lock itself stays until unlocked */
    wd3d_leave();
    s_sq_drives = false;
    if (ls_picker_is(replay_picked)) ls_picker_close();
    replay_list_cancel();
    wd_replay_close();
#if LS_TUI_HAS_COMPACT
    drives_leave();
#endif
}

const ls_tui_screen_t ls_scr_wardrive = {
    .name = "WARDRIVE",
    .hint = s_hint,
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch, .swipe = swipe,
};

/* Before the module leaves memory (ls_mod.c); false: a drive runs, or there was
   one since it was loaded, which MAP and the pages still show. */
bool ls_wardrive_release(void)
{
    if (__atomic_load_n(&s_scan, __ATOMIC_ACQUIRE) == SCAN_RUNNING) return false;
#if LS_TUI_HAS_COMPACT
    if (__atomic_load_n(&s_dr_scan, __ATOMIC_ACQUIRE) == SCAN_RUNNING) return false;
#endif
#ifdef ESP_PLATFORM
    if (wd_replay_busy()) return false;
#endif
    if (wd_stats()->running || wd_stats()->ever || (wd_busy() && !wd_atlas_empty()) || wd_feed_worker_alive() ||
        __atomic_load_n(&s_sig_busy, __ATOMIC_ACQUIRE)) return false;
    ls_lsx_set_store(NULL);
    wd_hunt_detach();
    wd_atlas_end();
    wd_feed_end();
    return true;
}
