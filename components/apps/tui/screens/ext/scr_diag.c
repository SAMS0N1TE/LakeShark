/* Diagnostics: the numbers you want when something is wrong. */

#include "../../ls_tui_screen.h"
#include "ls_vitals.h"
#include "ls_sdcard.h"
#include "ls_crash.h"
#include "ls_errlog.h"
#include "ls_version.h"
#include "ls_safe_mode.h"
#include "../../ls_tui_touch.h"
#include "../../ls_deskui.h"
#include "../../ls_input_ev.h"
#include "../../ls_tui_ui.h"
#include "../../ls_radio_panel.h"
#include "../../ls_radio_select.h"
#include "../../ls_usba_port.h"
#include "esp_attr.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "esp_timer.h"

#include "esp_heap_caps.h"

#include "apps/p25/p25_health.h"
#include "board/ls_haptic.h"
#include "../../ls_motion.h"
#include "../../ls_notify.h"
#include "core/perf.h"
#include "radio/radio_endpoint.h"
#include "radio/radio_health.h"
#include "lakeshark_backend.h"
#include "board/ls_lora.h"
#include "board/ls_lora_lr20xx.h"
#include "board/ls_gps.h"
#include "board/ls_imu.h"
#include "board/ls_imu_heading_math.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board/ls_gauge.h"
#include "ls_mesh.h"
#include "ls_textpack.h"
#include "../../ls_app.h"
#include "../../ls_picker.h"
#include "../../ls_netui.h"
#include "ls_hub.h"

/* Board profile: absent from the host bench, where the port reads as on. */
bool ls_profile_usb_host(void) __attribute__((weak));

/* Which number just moved, as opposed to which has ever moved. */

#define DIAG_ROW_KEYS 128
#define DIAG_FLASH_MS 900
/* PSRAM: only the draw path reads it, and the startup code zeroes it. */
static EXT_RAM_BSS_ATTR ls_fresh_t s_row_fresh[DIAG_ROW_KEYS];
/* Which row owns each slot: its label and the panel's corner. */
static EXT_RAM_BSS_ATTR const char *s_row_owner[DIAG_ROW_KEYS];
static EXT_RAM_BSS_ATTR int16_t s_row_ox[DIAG_ROW_KEYS], s_row_oy[DIAG_ROW_KEYS];
static EXT_RAM_BSS_ATTR ls_radio_endpoint_info_t s_endpoint;
static EXT_RAM_BSS_ATTR ls_receiver_diag_t s_receiver;
static bool s_receiver_ok;
static EXT_RAM_BSS_ATTR ls_receiver_trial_t s_trial;
static tui_rect s_trial_hit[3];
static tui_rect s_trial_open_hit;
static const char *const s_trial_action[] = {"baseline", "compare", "reset"};
static bool s_trial_action_failed;

static void trial_action(int action)
{
    s_trial_action_failed = !lakeshark_receiver_trial_action(s_trial_action[action]);
}

static uint32_t text_token(const char *t)
{
    uint32_t h = 2166136261u;
    for (; t && *t; t++) { h ^= (uint8_t)*t; h *= 16777619u; }
    return h;
}

static void row(tui_surface *sf, tui_rect a, int y, const char *label,
                const char *value, uint8_t va)
{
    tui_rect labels = tui_rect_make(a.x + 1, a.y + 1, a.w - 2 < 13 ? a.w - 2 : 13, a.h - 2);
    tui_put_str(sf, labels, a.x + 2, a.y + y, label,
                TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));

    /* By the row's own label and panel, not by its position alone. Keyed on
       a.x > 0 for the column, two panels side by side in a pane that does
       not start at column 0 (landscape, a desktop window) shared one slot
       per line, so "endpoint" and "decoder" each read the other's value as a
       change and both flashed on every frame. */
    unsigned h = 5381u + (unsigned)a.x * 131u + (unsigned)a.y * 7u;
    for (const char *c = label; *c; c++) h = h * 33u + (unsigned char)*c;
    int key = (int)(h % DIAG_ROW_KEYS);
    for (int probe = 0; probe < DIAG_ROW_KEYS; probe++, key = (key + 1) % DIAG_ROW_KEYS) {
        if (!s_row_owner[key]) {
            s_row_owner[key] = label; s_row_ox[key] = (int16_t)a.x; s_row_oy[key] = (int16_t)a.y;
            break;
        }
        if (s_row_ox[key] == a.x && s_row_oy[key] == a.y && !strcmp(s_row_owner[key], label)) break;
    }
    const uint8_t level = ls_fresh(&s_row_fresh[key], text_token(value),
                                   DIAG_FLASH_MS);
    /* Inverse of whatever the row already was, so the highlight does not
       throw away what the colour was telling you. */
    const uint8_t attr = (level >= 128)
        ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, (uint8_t)(va & 0x0F)))
        : va;

    tui_rect inside = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    /* A value wider than the panel loses whole fields (they are set apart by
       two spaces), not the last digits of one. */
    char cut[96];
    const int room = a.w - 16;
    if (room > 0 && (int)strlen(value) > room) {
        snprintf(cut, sizeof(cut), "%s", value);
        if (room < (int)sizeof(cut)) cut[room] = 0;
        char *gap = NULL;
        for (char *p = strstr(cut, "  "); p; p = strstr(p + 1, "  ")) gap = p;
        if (gap) *gap = 0;
        value = cut;
    }
    tui_put_str(sf, inside, a.x + 15, a.y + y, value, attr);
}

__attribute__((format(printf, 6, 7)))
static void rowf(tui_surface *sf, tui_rect area, int y, const char *label,
                 uint8_t attr, const char *format, ...)
{
    char value[48];
    va_list args;
    va_start(args, format);
    vsnprintf(value, sizeof(value), format, args);
    va_end(args);
    row(sf, area, y, label, value, attr);
}

/* A count is green at zero and red once it moves. Nothing in this file is a
   rate: these are all "has this ever gone wrong", and the answer wants to be
   visible from across a bench. */
static uint8_t count_attr(uint32_t n)
{
    return n ? ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK))
             : ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
}

static int radio_health_rows(tui_surface *sf, tui_rect area, int y,
                             const radio_health_snapshot_t *rh, bool full)
{
    const uint8_t val = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const uint8_t good = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    const uint8_t bad = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const uint8_t dim = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const char *state = radio_health_state_name(rh->state);
    row(sf, area, y++, "endpoint", rh->endpoint_id[0] ? rh->endpoint_id : "?", val);
    row(sf, area, y++, "state", state ? state : "?", rh->state == RH_OK ? good :
        (rh->state == RH_FAILED || rh->state == RH_STALLED) ? bad : val);
    rowf(sf, area, y++, "throughput", rh->bytes_per_second ? good : dim,
         "%u B/s", (unsigned)rh->bytes_per_second);
    if (full) {
        rowf(sf, area, y++, "stalled", rh->stall_s ? bad : good, "%d s", rh->stall_s);
        rowf(sf, area, y++, "recoveries", count_attr(rh->recoveries), "%u", (unsigned)rh->recoveries);
        rowf(sf, area, y++, "attach", dim, "%u up / %u down", (unsigned)rh->attaches, (unsigned)rh->detaches);
    }
    return y;
}

/* A row's own history, drawn to the right of its number. */

static void trend_row(tui_surface *sf, tui_rect a, int y, const ls_trend_t *t,
                      int x0, int x1)
{
    const int n = ls_trend_len(t);
    const int w = x1 - x0;
    if (n <= 1 || w < 8) return;

    /* Scaled to the window that is DRAWN, not to the whole ring - see
       ls_trend.h. Measured on the board: every visible sample identical to
       the eye, none of them equal, because one higher reading ninety seconds
       off the left-hand edge owned the top of the scale. */
    const int shown = n < w ? n : w;
    const uint16_t lo = ls_trend_min(t, shown);
    const uint16_t hi = ls_trend_max(t, shown);
    /* On the desk the trace is a little graph on its own black glass, in its
       own inks: the scheme does not recolour it. */
    const bool glass = ls_dui_desk();
#if LS_TUI_HAS_COMPACT
    if (glass) ls_dui_art_ground(sf, tui_rect_intersect(a, tui_rect_make(x0, a.y + y, w, 1)));
#endif

    /* Newest on the right, which is the direction every chart of time is read
       in, and is also where the eye already is after the value. */
    for (int i = 0; i < w && i < n; i++) {
        const int lvl = ls_trend_level(ls_trend_at(t, i), lo, hi);
        if (lvl < 1) continue;
        /* The colour says where in its own window this sample sits, which is
           the only comparison a trace scaled to itself can honestly make. */
        const uint8_t hue = lvl >= 4 ? (TUI_GREEN | TUI_BRIGHT)
                                     : (TUI_YELLOW | TUI_BRIGHT);
        tui_put_char(sf, a, x1 - 1 - i, a.y + y, LS_TUI_TRACE(lvl),
                     glass ? TUI_ATTR(hue, TUI_BLACK) : ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    }
}

/* Gigabytes, because a card is measured in them.

   This stopped at megabytes, which was right while everything it formatted
   was a heap. The first thing larger to reach it was the free space on the
   card and it came out as "29718.6 MB" - a true figure that a reader has to
   count digits in, on a row whose whole purpose is to be read at a glance. */
static void human_bytes(char *buf, size_t len, uint64_t n)
{
    if (n >= 1024ull * 1024u * 1024u)
        snprintf(buf, len, "%.1f GB", (double)n / (1024.0 * 1024 * 1024));
    else if (n >= 1024u * 1024u)
        snprintf(buf, len, "%.1f MB", (double)n / (1024 * 1024));
    else if (n >= 1024u)
        snprintf(buf, len, "%.1f kB", (double)n / 1024);
    else
        snprintf(buf, len, "%u B", (unsigned)n);
}

/* The one control on this page, and why a read-only screen grew one. */

static ls_haptic_diag_t s_hw;
static bool             s_hw_read;
static bool             s_hw_busy;
static int64_t          s_hw_us;
static tui_rect         s_test_hit = { 0, -1, 0, 0 };
static tui_rect         s_sd_hit   = { 0, -1, 0, 0 };

typedef enum {
    D_NONE = 0,
    D_ENDPOINT,
    D_MEMORY,
    D_ALERTS,
    D_SENSORS,
    D_ERRORS,
    D_TRIAL,
    D__COUNT,
} diag_detail_t;

static diag_detail_t s_detail;
static tui_rect      s_band[D__COUNT];
static tui_rect      s_back_hit = { 0, -1, 0, 0 };
static tui_rect      s_next_hit = { 0, -1, 0, 0 };
static tui_rect      s_err_hit  = { 0, -1, 0, 0 };
static tui_rect      s_rep_hit  = { 0, -1, 0, 0 };   /* SEND REPORT, under the error log */

/* The error log page: the saved records newest first, then this run's own
   errors and warnings so far. A record is read from flash when its page is
   opened, never in draw. */
EXT_RAM_BSS_ATTR static ls_errlog_rec_t s_err_rec;
EXT_RAM_BSS_ATTR static char            s_err_live[LS_ERRLOG_TAIL_BYTES];
static int                              s_err_page;
static bool                             s_err_ok;
static bool                             s_clear_armed;
static bool                             s_clear_failed;
static tui_rect                         s_clear_hit;

static void err_load(void);

static void err_clear(void)
{
    if (!s_clear_armed) { s_clear_armed = true; return; }
    s_clear_armed = false;
    s_clear_failed = !ls_errlog_clear();
    s_err_page = 0;
    err_load();
}

static void err_load(void)
{
    const int n = ls_errlog_count();
    if (s_err_page < 0 || s_err_page > n) s_err_page = 0;
    s_err_ok = s_err_page < n && ls_errlog_get(s_err_page, &s_err_rec);
}

static void err_open(void)
{
    s_detail = D_ERRORS;
    s_clear_armed = s_clear_failed = false;
    s_err_page = 0;
    err_load();
}

static void err_step(int by)
{
    s_clear_armed = false;
    const int pages = ls_errlog_count() + 1;
    s_err_page = ((s_err_page + by) % pages + pages) % pages;
    err_load();
}

/* The one read on this screen that is NOT draw-path safe, cached. */

static ls_imu_sample_t s_imu;
static bool            s_imu_ok;
static int64_t         s_detail_us;
static int64_t         s_imu_us;

static void hw_refresh(void)
{
    /* Only ALERTS and an explicit test request measure the idle motor. */
    s_hw_busy = ls_haptic_busy();
    if (s_hw_busy) return;
    ls_haptic_diag_t measured;
    if (ls_haptic_diag(&measured)) {
        s_hw = measured;
        s_hw_read = true;
        s_hw_us = esp_timer_get_time();
    } else {
        s_hw_busy = ls_haptic_busy();
        if (!s_hw_busy) s_hw_read = false;
    }
}

static void detail_tick(int64_t now_us)
{
    if (s_detail_us && now_us >= s_detail_us && now_us - s_detail_us < 1000000)
        return;
    s_detail_us = now_us;
    if (s_detail == D_SENSORS) {
        ls_imu_sample_t sample;
        if (!ls_imu_present()) s_imu_ok = false;
        else if (ls_imu_read(&sample)) {
            s_imu = sample;
            s_imu_ok = true;
            s_imu_us = now_us;
        }
    } else if (s_detail == D_ALERTS) {
        hw_refresh();
    } else if (s_detail == D_ENDPOINT) {
        /* One bounded metadata copy per second, never a radio request. An
           unavailable refresh replaces old known flags instead of silently
           presenting the last receiver's counters as current evidence. */
        memset(&s_receiver, 0, sizeof(s_receiver));
        s_receiver_ok = lakeshark_receiver_snapshot(&s_receiver);
    }
}

static void self_test(void)
{
    hw_refresh();

    ls_notice_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.title, sizeof(n.title), "SELF TEST");
    LS_SNPUTS(t_scr_diag_if_the_alerts_are, n.body, sizeof(n.body), "if the alerts are on, this rings and buzzes");
    n.hue = TUI_CYAN;
    /* A system notice: kept out of the unread count, so the test can neither
       clear real messages nor leave a MSG badge behind. */
    n.accent = TUI_CYAN;

    n.screen = -1;
    ls_notify_post(&n);
}

static esp_err_t s_sd_answer;
static bool      s_sd_asked;
static bool      s_sd_busy;
static uint64_t  s_sd_total, s_sd_free;
static int64_t   s_sd_us;
static bool      s_sd_from_mount;   /* the answer is the mount's, not the check's */

static void sd_worker(void *arg)
{
    (void)arg;
    s_sd_from_mount = !ls_sdcard_mounted();
    s_sd_answer = s_sd_from_mount ? ls_sdcard_mount() : ESP_OK;
    if (s_sd_answer == ESP_OK) s_sd_from_mount = false;
    if (s_sd_answer == ESP_OK) s_sd_answer = ls_sdcard_check(&s_sd_total, &s_sd_free);
    s_sd_us = esp_timer_get_time();
    __atomic_store_n(&s_sd_busy, false, __ATOMIC_RELEASE);
    vTaskDelete(NULL);
}

static void check_sd(void)
{
    bool expected = false;
    if (!__atomic_compare_exchange_n(&s_sd_busy, &expected, true, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    s_sd_asked = true;
    if (xTaskCreatePinnedToCore(sd_worker, "diag_sd", 3072, NULL, 2, NULL, tskNO_AFFINITY) != pdPASS) {
        s_sd_answer = ESP_ERR_NO_MEM;
        s_sd_us = esp_timer_get_time();
        __atomic_store_n(&s_sd_busy, false, __ATOMIC_RELEASE);
    }
}

extern const ls_tui_screen_t ls_scr_bootlog;
static bool s_boot_log, s_page_nav;
static void dk_enter(void);

static void boot_log_set(bool on)
{
    if (s_boot_log == on) return;
    if (on) ls_scr_bootlog.enter();
    else ls_scr_bootlog.leave();
    s_boot_log = on;
}

static void diag_leave(void) { boot_log_set(false); }
/* The hint row: DIAG's keys, or the report sheet's while it is up. */
#define DIAG_HINT "TAP A BLOCK for detail  E M A R  L errors  P report  J boot log  K options"
EXT_RAM_BSS_ATTR static char s_hint[96];
static void hint_follow(void)
{
    snprintf(s_hint, sizeof(s_hint), "%s", ls_report_sheet_active() ? LS_REPORT_SHEET_HINT : DIAG_HINT);
}

static void on_enter(void) { s_detail_us = 0; dk_enter(); hint_follow(); }

static bool page_key(ls_tk_t key, char ch)
{

    if (key == LS_TK_ESC || key == LS_TK_BACKSPACE) {
        if (s_clear_armed) { s_clear_armed = false; return true; }
        if (s_detail != D_NONE) { s_detail = D_NONE; return true; }
        return false;
    }

    if (ch == 't' || ch == 'T') { self_test(); return true; }
    if (ch == 's' || ch == 'S') { check_sd(); return true; }
    if (s_detail == D_ENDPOINT || s_detail == D_TRIAL) {
        if (ch == 'b' || ch == 'B') { trial_action(0); s_detail=D_TRIAL; return true; }
        if (ch == 'c' || ch == 'C') { trial_action(1); s_detail=D_TRIAL; return true; }
        if (ch == 'x' || ch == 'X') { trial_action(2); s_detail=D_TRIAL; return true; }
    }

    switch (ch) {
    case 'e': case 'E': s_detail = D_ENDPOINT; s_detail_us = 0; return true;
    case 'm': case 'M': s_detail = D_MEMORY;   s_detail_us = 0; return true;
    case 'a': case 'A': s_detail = D_ALERTS;   s_detail_us = 0; return true;
    case 'r': case 'R': s_detail = D_SENSORS;  s_detail_us = 0; return true;
    case 'l': case 'L': err_open(); return true;
    case 'p': case 'P': ls_report_sheet_open(); return true;
    default: break;
    }
    if (s_detail == D_ERRORS) {
        if (ch == 'c' || ch == 'C') { err_clear(); return true; }
        if (key == LS_TK_RIGHT || key == LS_TK_DOWN || ch == 'n' || ch == 'N') { err_step(1); return true; }
        if (key == LS_TK_LEFT || key == LS_TK_UP) { err_step(-1); return true; }
    }
    return false;
}

static bool hit(tui_rect r, int col, int row)
{
    return r.h > 0 && row >= r.y && row < r.y + r.h &&
           col >= r.x && col < r.x + r.w;
}

static bool page_touch(int col, int row)
{
    /* BACK first, and while a detail is open nothing else is live -
       the buttons and bands underneath were drawn by the list, which is not
       on the screen, and a stale rect that still fired would be a control
       acting from behind a page. */
    if (s_detail != D_NONE) {
        if (hit(s_back_hit, col, row)) { s_clear_armed = false; s_detail = D_NONE; return true; }
        if (s_detail == D_ERRORS && hit(s_clear_hit, col, row)) { err_clear(); return true; }
        if (s_detail == D_ERRORS && hit(s_next_hit, col, row)) { err_step(1); return true; }
        if (s_detail == D_ENDPOINT && hit(s_trial_open_hit,col,row)) { s_detail=D_TRIAL; return true; }
        if (s_detail == D_TRIAL)
            for (int i=0;i<3;i++) if (hit(s_trial_hit[i],col,row)) {
                trial_action(i); return true;
            }
        return true;                    /* see the note below */
    }

    if (hit(s_test_hit, col, row)) { self_test(); return true; }
    if (hit(s_sd_hit, col, row))   { check_sd();  return true; }
    if (hit(s_err_hit, col, row))  { err_open();  return true; }
    if (hit(s_rep_hit, col, row))  { ls_report_sheet_open(); return true; }

    /* The blocks, last, so a button sitting inside one still wins. */
    for (int i = 1; i < D__COUNT; i++)
        if (hit(s_band[i], col, row)) {
            s_detail = (diag_detail_t)i;
            s_detail_us = 0;
            return true;
        }

    /* EVERY TAP IN THE PANE IS CLAIMED, including the gaps. */

    return true;
}

/* --------------------------------------------------- detail -- */

static const char *const DETAIL_TITLE[D__COUNT] = {
    "", "ENDPOINT", "MEMORY", "ALERTS", "RADIOS AND SENSORS", "ERROR LOG", "RECEIVER TRIAL",
};

static void group(tui_surface *sf, tui_rect a, int y, const char *t)
{
    tui_put_str(sf, a, a.x + 2, a.y + y, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
}

/* "LORA SX1262", or "lora lr2021" for a row: the socket and the chip that
   answered in it, by the name every app uses. Just the socket when none did. */
static const char *lora_name(bool upper)
{
    EXT_RAM_BSS_ATTR static char name[32];
    if (!ls_lora_present()) { snprintf(name, sizeof(name), "%s", upper ? "LORA" : "lora"); return name; }
    snprintf(name, sizeof(name), "%s %s", upper ? "LORA" : "lora", ls_rsel_name(LS_RSEL_LORA));
    for (char *c = name; *c; c++)
        if (upper ? (*c >= 'a' && *c <= 'z') : (*c >= 'A' && *c <= 'Z')) *c ^= 0x20;
    return name;
}

/* The SDR that is plugged in: the RTL-SDR, else the HackRF. Health records
   are kept per endpoint, so asking without one finds nothing. */
static const char *sdr_endpoint(void)
{
    if (ls_radio_endpoint_get(LS_RADIO_ENDPOINT_RTL_USB, &s_endpoint) == LS_RADIO_OK && s_endpoint.present)
        return LS_RADIO_ENDPOINT_RTL_USB;
    if (ls_radio_endpoint_get(LS_RADIO_ENDPOINT_HACKRF_USB, &s_endpoint) == LS_RADIO_OK && s_endpoint.present)
        return LS_RADIO_ENDPOINT_HACKRF_USB;
    return LS_RADIO_ENDPOINT_RTL_USB;
}

static bool diag_radio_health(radio_health_snapshot_t *out)
{
    if (ls_radio_endpoint_get(sdr_endpoint(), &s_endpoint) != LS_RADIO_OK) return false;
    return radio_health_get_for_endpoint(&s_endpoint, out);
}

static int text_rows(tui_surface *sf, tui_rect a, int y, int rows,
                     const char *text, uint8_t attr, bool from_end);

static int reception_check(tui_surface *sf, tui_rect a, uint8_t val,
                           uint8_t bad, uint8_t dim)
{
    char buf[96];
    const ls_receiver_diag_t *s = &s_receiver;
    ls_receiver_check_t check = ls_receiver_diag_assess(s_receiver_ok ? s : NULL);
    const uint8_t attr = check.level == LS_RECEIVER_CHECK_ATTENTION ? bad
                       : check.level == LS_RECEIVER_CHECK_UNKNOWN ? dim : val;
    int y = 1;
    group(sf, a, y++, "RECEPTION CHECK");
    snprintf(buf, sizeof(buf), "%s / %s", s->app_known && s->app[0] ? s->app : "?",
             s->demod[0] ? s->demod : "?");
    row(sf, a, y++, "app / mode", buf, val);
    row(sf, a, y++, "state", check.title, attr);
    y += text_rows(sf, a, y, 2, check.reason, dim, false);
    snprintf(buf, sizeof(buf), "NEXT: %s", check.next);
    y += text_rows(sf, a, y, 2, buf, val, false);
    if (s->requested_frequency_known)
        snprintf(buf, sizeof(buf), "%.6f MHz", (double)s->requested_frequency_hz / 1e6);
    else strcpy(buf, "unavailable");
    row(sf, a, y++, "requested", buf, s->requested_frequency_known ? val : dim);
    if (s->effective_frequency_known)
        snprintf(buf, sizeof(buf), "%.6f MHz", (double)s->effective_frequency_hz / 1e6);
    else strcpy(buf, "unavailable");
    row(sf, a, y++, "applied", buf, s->effective_frequency_known ? val : dim);
    if (s->iq_rate_known)
        snprintf(buf, sizeof(buf), "%lu B/s", (unsigned long)s->iq_bytes_per_second);
    else strcpy(buf, "unavailable");
    row(sf, a, y++, "IQ to app", buf, s->iq_rate_known ? val : dim);
    if (s->valid_count_known)
        snprintf(buf, sizeof(buf), "%lu", (unsigned long)s->valid_count);
    else strcpy(buf, "unavailable");
    row(sf, a, y++, "valid total", buf, s->valid_count_known ? val : dim);
    y += text_rows(sf, a, y, 2, LS_TEXT(t_scr_diag_totals_are_history_not, "Totals are history, not RF validation."), dim, false);
    s_trial_open_hit=tui_rect_make(0,-1,0,0);
    if (a.w>4 && y<a.h-1) {
        s_trial_open_hit=tui_rect_make(a.x+2,a.y+y,a.w-4,1);
        tui_put_str(sf,s_trial_open_hit,a.x+2,a.y+y,
                    LS_TEXT(t_scr_diag_b_c_x_before, "B/C/X BEFORE / AFTER TRIAL"),val);
        y++;
    }
    return y + 1;
}

static void detail_trial(tui_surface *sf,tui_rect a,uint8_t val,uint8_t dim)
{
    char buf[96];
    int y=1;
    group(sf,a,y++,LS_TEXT(t_scr_diag_manual_before_after, "MANUAL BEFORE / AFTER"));
    memset(&s_trial,0,sizeof(s_trial));
    const bool have_trial = lakeshark_receiver_trial_snapshot(&s_trial);
    row(sf,a,y++,"trial",s_trial_action_failed ? "unavailable; retry action" :
        have_trial ? ls_receiver_trial_state(&s_trial) : "busy; retry",val);
    if (have_trial && s_trial.compared)
        LS_SNPRINTF(t_scr_diag_changed_lu_unknown_lu, buf,sizeof(buf),"changed %lu / unknown %lu",
            (unsigned long)s_trial.changed,(unsigned long)s_trial.unknown);
    else strcpy(buf,"unavailable until compared");
    row(sf,a,y++,"key masks",buf,dim);
    if (have_trial && (s_trial.delta_known & LS_TRIAL_IQ))
        LS_SNPRINTF(t_scr_diag_llu_bytes_endpoint, buf,sizeof(buf),"%llu bytes (endpoint)",(unsigned long long)s_trial.iq_delta);
    else strcpy(buf,"unavailable");
    row(sf,a,y++,"IQ delta",buf,val);
    if (have_trial && (s_trial.delta_known & LS_TRIAL_VALID))
        snprintf(buf,sizeof(buf),"%lu (counter only)",(unsigned long)s_trial.valid_delta);
    else strcpy(buf,"epoch/count unavailable");
    row(sf,a,y++,"valid delta",buf,dim);
    char before[24],after[24];
    strcpy(before,"?"); strcpy(after,"?");
    if (have_trial && s_trial.baseline_set && s_trial.before.sample_rate_known)
        snprintf(before,sizeof(before),"%lu",(unsigned long)s_trial.before.sample_rate_hz);
    if (have_trial && s_trial.compared && s_trial.after.sample_rate_known)
        snprintf(after,sizeof(after),"%lu",(unsigned long)s_trial.after.sample_rate_hz);
    snprintf(buf,sizeof(buf),"%s / %s",before,after);
    row(sf,a,y++,"rate B / A",buf,dim);
    strcpy(before,"?"); strcpy(after,"?");
    if (have_trial && s_trial.baseline_set && s_trial.before.captured_known)
        snprintf(before,sizeof(before),"%llu",(unsigned long long)s_trial.before.captured_us);
    if (have_trial && s_trial.compared && s_trial.after.captured_known)
        snprintf(after,sizeof(after),"%llu",(unsigned long long)s_trial.after.captured_us);
    snprintf(buf,sizeof(buf),"%s / %s",before,after);
    row(sf,a,y++,"uptime us",buf,dim);
    y += text_rows(sf,a,y,2,LS_TEXT(t_scr_diag_save_baseline_wait_then, "Save baseline, wait, then compare. Receipt retains this pair until reset or a new baseline."),dim,false);
    static const char *const label[] = {"B SAVE","C COMP","X RESET"};
    const int w=(a.w-4)/3;
    for (int i=0;i<3;i++) {
        s_trial_hit[i]=tui_rect_make(0,-1,0,0);
        if (w<10 || y+3>=a.h) continue;
        tui_rect button=tui_rect_make(a.x+2+i*w,a.y+y,w,3);
        ls_panel_box(sf,button,NULL,TUI_CYAN);
        tui_put_str(sf,button,button.x+1,button.y+1,label[i],val);
        s_trial_hit[i]=button;
    }
    if (w>=10 && y+3<a.h) y+=3;
    y += text_rows(sf,a,y,2,LS_TEXT(t_scr_diag_change_settings_yourself_rebaseline, "Change settings yourself; rebaseline after changes. No RF proof."),dim,false);
}

/* Everything the endpoint registry and the health record know. */

static void detail_endpoint(tui_surface *sf, tui_rect a, uint8_t val,
                            uint8_t good, uint8_t bad, uint8_t dim)
{
    char buf[64];

    EXT_RAM_BSS_ATTR static radio_health_snapshot_t rh;
    memset(&rh, 0, sizeof(rh));
    const bool have = diag_radio_health(&rh);

    int y = reception_check(sf, a, val, bad, dim);

    group(sf, a, y++, "HEALTH RECORD");
    if (!have) {
        /* A missing health sample does not establish physical absence or
           prove that this endpoint has never been driven. */
        row(sf, a, y++, "record", "unavailable", dim);
        row(sf, a, y++, "meaning", LS_TEXT(t_scr_diag_health_has_not_been, "health has not been sampled"), dim);
    } else {
        y = radio_health_rows(sf, a, y, &rh, a.h >= 36);
    }

    /* Who has it. A parked receiver and a receiver another app is using look
       identical from the health record, and only one of them is a problem. */
    y++;
    const char *who = ls_tui_radio_claimed();
    row(sf, a, y++, "claimed by", who && *who ? who : "nobody",
        who ? val : dim);

    y++;
    group(sf, a, y++, "DECLARED ENDPOINTS");
    const size_t n = ls_radio_endpoint_count();
    if (!n) {
        row(sf, a, y, "none", LS_TEXT(t_scr_diag_this_build_declares_no, "this build declares no receiver"), dim);
        return;
    }
    for (size_t i = 0; i < n && y < a.h - 2; i++) {
        if (ls_radio_endpoint_info(i, &s_endpoint) != LS_RADIO_OK) continue;

        /* Plugged in, leased and streaming are three different
           states and the list above collapses all of them to one word. A
           dongle that is present and leased but not streaming is a receiver
           somebody stopped; one present and unleased is idle; one absent is
           a cable. Those want different actions. */
        char what[48];
        if (!s_endpoint.present) {
            snprintf(what, sizeof(what), "not plugged in");
        } else if (s_endpoint.streaming) {
            snprintf(what, sizeof(what), "streaming to %.24s",
                     s_endpoint.owner[0] ? s_endpoint.owner : "?");
        } else if (s_endpoint.leased) {
            LS_SNPRINTF(t_scr_diag_held_by_24s_stopped, what, sizeof(what), "held by %.24s, stopped",
                     s_endpoint.owner[0] ? s_endpoint.owner : "?");
        } else {
            snprintf(what, sizeof(what), "plugged in, idle");
        }
        row(sf, a, y++, s_endpoint.endpoint_id[0] ? s_endpoint.endpoint_id : "?", what,
            s_endpoint.present ? (s_endpoint.streaming ? good : val) : dim);

        /* What it has actually moved since boot, which is the one figure
           that cannot be argued with about whether the path works. */
        if (s_endpoint.present && y < a.h - 2) {
            char seen[48];
            human_bytes(buf, sizeof(buf), s_endpoint.bytes_read);
            LS_SNPRINTF(t_scr_diag_16s_in_llu_packets, seen, sizeof(seen), "%.16s in %llu packets", buf,
                     (unsigned long long)s_endpoint.packets_read);
            row(sf, a, y++, "  read", seen, s_endpoint.bytes_read ? good : dim);
        }
    }
}

static void detail_memory(tui_surface *sf, tui_rect a, uint8_t val,
                          uint8_t good, uint8_t bad, uint8_t dim)
{
    char buf[64], b2[24], b3[24];

    static const struct { const char *name; unsigned caps; } POOL[] = {
        { "internal", MALLOC_CAP_INTERNAL },
        { "dma",      MALLOC_CAP_DMA },
        { "psram",    MALLOC_CAP_SPIRAM },
    };

    group(sf, a, 1, LS_TEXT(t_scr_diag_free_largest_block_lowest, "FREE / LARGEST BLOCK / LOWEST EVER"));
    for (int i = 0; i < 3; i++) {
        multi_heap_info_t hi;
        heap_caps_get_info(&hi, POOL[i].caps);
        human_bytes(buf, sizeof(buf), hi.total_free_bytes);
        human_bytes(b2, sizeof(b2), hi.largest_free_block);
        human_bytes(b3, sizeof(b3), hi.minimum_free_bytes);
        /* Padded, because three numbers under one heading are a table and a
           table that does not line up has to be read a row at a time. */
        char line[64];
        LS_SNPRINTF(t_scr_diag_9_9s_9_9s, line, sizeof(line), "%-9.9s %-9.9s %-9.9s", buf, b2, b3);
        /* A largest block far under the free total is fragmentation, and it
           is what actually refuses a big allocation. */
        const bool tight = hi.minimum_free_bytes &&
                           hi.minimum_free_bytes < 16u * 1024u &&
                           POOL[i].caps != MALLOC_CAP_SPIRAM;
        row(sf, a, 2 + i, POOL[i].name, line, tight ? bad : good);
    }

    /* And which way each of them has been going, which is the
       question a single reading cannot answer and the reason this page was
       worth adding the DMA pool to. */
    group(sf, a, 6, LS_TEXT(t_scr_diag_what_the_traces_cover, "WHAT THE TRACES COVER"));
    const int held = ls_trend_len(ls_vitals_internal());
    if (held > 1) {
        const uint32_t watched = ls_vitals_watched_s();
        LS_SNPRINTF(t_scr_diag_d_samples_over_lu, buf, sizeof(buf), "%d samples over %lu s",
                 held, (unsigned long)watched);
        row(sf, a, 7, "window", buf, dim);

        static const struct {
            const char *name;
            const ls_trend_t *(*get)(void);
        } SPAN[] = {
            { "internal", ls_vitals_internal },
            { "dma",      ls_vitals_dma },
        };
        for (int i = 0; i < 2; i++) {
            const ls_trend_t *t = SPAN[i].get();
            const uint16_t lo = ls_trend_min(t, 0);
            const uint16_t hi2 = ls_trend_max(t, 0);
            human_bytes(buf, sizeof(buf), (uint64_t)lo * 64u);
            human_bytes(b2, sizeof(b2), (uint64_t)hi2 * 64u);
            char line[64];
            snprintf(line, sizeof(line), "%.20s to %.20s", buf, b2);
            /* Both ends of the window, not just the low one: a pool that has
               never moved and one that has fallen and come back read the
               same from a minimum alone. */
            row(sf, a, 8 + i, SPAN[i].name, line,
                lo == hi2 ? dim : val);
        }
    } else {
        row(sf, a, 7, "window", "nothing sampled yet", dim);
    }

    group(sf, a, 11, "WHY IT MATTERS HERE");
    row(sf, a, 12, "psram", LS_TEXT(t_scr_diag_flash_calls_need_a, "flash calls need a safe stack"), dim);
    row(sf, a, 13, "dma", LS_TEXT(t_scr_diag_driver_buffers_need_dma, "driver buffers need DMA capable RAM"), dim);
}

/* The motor's own report, in full, and what it is being asked for.

   The list has room for the coil and the tracked resonance. This adds the
   header figure they are being compared AGAINST, which is what turns a
   reading into a verdict - records that the header number is a guess
   and that this measurement is what can correct it - and the latched faults,
   which are the difference between a driver that refused and a motor that is
   not there. */
static void detail_alerts(tui_surface *sf, tui_rect a, uint8_t val,
                          uint8_t good, uint8_t bad, uint8_t dim)
{
    char buf[64];

    group(sf, a, 1, "AW86224");
    if (!s_hw_read) {
        row(sf, a, 2, "driver", s_hw_busy ? "busy; not measured" : "no answer on the bus", dim);
    } else {
        rowf(sf, a, 2, "coil", s_hw.lra_ohms < 1.0f ? bad : s_hw.lra_ohms > 60.0f ? val : good,
             "%.2f ohms", (double)s_hw.lra_ohms);
        /* The two ends of the same question, on adjacent rows on purpose. */
        snprintf(buf, sizeof(buf), "%.1f Hz", (double)s_hw.f0_hz);
        row(sf, a, 3, "tracked", s_hw.f0_hz > 0.0f ? buf : "nothing yet",
            s_hw.f0_hz > 0.0f ? val : dim);
#ifdef LS_BOARD_HAPTIC_F0_HZ
        rowf(sf, a, 4, "header says", dim, "%d Hz", LS_BOARD_HAPTIC_F0_HZ);
#endif
        rowf(sf, a, 5, "supply", val, "%.2f V", (double)s_hw.vdd_v);

        if (s_hw.over_current || s_hw.over_temp || s_hw.under_voltage) {
            rowf(sf, a, 6, "fault", bad,
                 "%s%s%s", s_hw.over_current ? "over-current " : "", s_hw.over_temp ? "over-temp " : "", s_hw.under_voltage ? "under-volt" : "");
        } else {
            row(sf, a, 6, "fault", "none latched", good);
        }
    }

    if (s_hw_read) {
        rowf(sf, a, 7, "measured", dim,
             "%lu s ago%s", (unsigned long) ((esp_timer_get_time() - s_hw_us) / 1000000), s_hw_busy ? " (busy)" : "");
    }
    group(sf, a, 8, "WHAT AN ALERT DOES");
    row(sf, a, 9, "sound", ls_notify_ring() ? "on" : "off",
        ls_notify_ring() ? good : dim);
    row(sf, a, 10, "vibrate", (ls_notify_vibe() && ls_haptic_enabled()) ? "on" : "off",
        (ls_notify_vibe() && ls_haptic_enabled()) ? good : dim);
    /* The measured reason the pulse length matters, on the page where
       somebody is asking why they cannot feel it. */
    row(sf, a, 12, "note", LS_TEXT(t_scr_diag_below_20_ms_the, "below 20 ms the LRA never starts"), dim);
}

static void detail_sensors(tui_surface *sf, tui_rect a, uint8_t val,
                           uint8_t good, uint8_t bad, uint8_t dim)
{
    char buf[64];

    group(sf, a, 1, "IMU ICM20948");
    if (!s_imu_ok) {
        row(sf, a, 2, "sensor", ls_imu_present() ? "sample unavailable"
                                                 : "not fitted",
            dim);
    } else {
        const float g = sqrtf(s_imu.ax * s_imu.ax + s_imu.ay * s_imu.ay +
                              s_imu.az * s_imu.az);
        /* Screen axes, named, because the mounting has been got wrong
           twice and both times the argument was conducted in the dark. */
        LS_SNPRINTF(t_scr_diag_2f_2f_2f_a, buf, sizeof(buf), "%+.2f %+.2f %+.2f  |a| %.2f",
                 (double)s_imu.ax, (double)s_imu.ay, (double)s_imu.az,
                 (double)g);
        /* At rest the magnitude is gravity whichever way it is held, so a
           number far from 1.00 is a scale factor wrong and not a board being
           moved - the cheapest health check this part has. */
        row(sf, a, 2, "accel g", buf,
            (g > 0.85f && g < 1.15f) ? good : val);

        rowf(sf, a, 3, "gyro dps", val,
             "%+.1f %+.1f %+.1f", (double)s_imu.gx, (double)s_imu.gy, (double)s_imu.gz);

        if (s_imu.mag_valid) {
            const float m = sqrtf(s_imu.mx * s_imu.mx + s_imu.my * s_imu.my +
                                  s_imu.mz * s_imu.mz);
            LS_SNPRINTF(t_scr_diag_0f_0f_0f_m, buf, sizeof(buf), "%+.0f %+.0f %+.0f  |m| %.0f",
                     (double)s_imu.mx, (double)s_imu.my, (double)s_imu.mz,
                     (double)m);
            /* 25 to 65 uT is the earth's field; far outside it means
               something ferrous is close, or the part wants calibrating. */
            row(sf, a, 4, "mag uT", buf,
                (m > 20.0f && m < 80.0f) ? good : val);
            const float heading = ls_imu_magnetic_heading(s_imu.mx, s_imu.my);
            if (isfinite(heading)) {
                rowf(sf, a, 5, "heading", val,
                     "%.0f deg   %.1f C", (double)heading, (double)s_imu.temp_c);
            } else row(sf, a, 5, "heading", "unavailable", dim);
        } else {
            row(sf, a, 4, "mag uT", LS_TEXT(t_scr_diag_the_magnetometer_did_not, "the magnetometer did not answer"), bad);
        }
    }

    if (s_imu_ok) {
        rowf(sf, a, 6, "sample", dim,
             "%lu s ago", (unsigned long) ((esp_timer_get_time() - s_imu_us) / 1000000));
    }
    group(sf, a, 7, "GPS L76K");
    {
        /* Static: the snapshot carries both satellite tables. */
        EXT_RAM_BSS_ATTR static ls_gps_state_t gp;
        ls_gps_get(&gp);
        if (!ls_gps_running()) {
            row(sf, a, 8, "state", "not reading", dim);
        } else {
            LS_SNPRINTF(t_scr_diag_s_u_used_u, buf, sizeof(buf), "%s  %u used / %u seen",
                     gp.fix ? "fix" : gp.alive ? "searching" : "silent",
                     (unsigned)gp.sats_used, (unsigned)gp.sats_visible);
            row(sf, a, 8, "state", buf,
                gp.fix ? good : gp.alive ? val : bad);
        }
        /*'s own note, and the reason these three are worth a row:
           bytes climbing with sentences flat means the baud rate is wrong,
           and both climbing with no fix means the antenna is the suspect. */
        LS_SNPRINTF(t_scr_diag_lu_b_lu_ok, buf, sizeof(buf), "%lu B  %lu ok  %lu bad",
                 (unsigned long)gp.bytes, (unsigned long)gp.sentences,
                 (unsigned long)gp.checksum_errors);
        row(sf, a, 9, "wire", buf,
            gp.checksum_errors ? val : gp.bytes ? good : dim);
    }

    char lora_group[48];
    snprintf(lora_group, sizeof(lora_group), "%s / MESHCORE", lora_name(true));
    group(sf, a, 11, lora_group);
    if (!ls_lora_present()) {
        row(sf, a, 12, "radio", "not fitted", dim);
    } else {
        ls_mesh_stats_t ms;
        memset(&ms, 0, sizeof(ms));
        ls_mesh_get_stats(&ms);

        const char *owner = ls_mesh_radio_wanted() ? "foreground session"
            : ls_mesh_radio_bg() ? "background session"
            : ms.running ? "mesh" : "idle";
        /* An LR2021 reports its own temperature and supply (read in standby
           during a setup); a hot or sagging part shows here first. */
        lr20xx_health_t ch;
        if (lr20xx_chip_health(&ch)) {
            rowf(sf, a, 12, "owner", val,
                 "%s  chip %.1f C %.2f V", owner, ch.temp_c10 / 10.0, ch.vbat_mv / 1000.0);
        } else {
            row(sf, a, 12, "owner", owner, val);
        }
        if (!ms.running || ls_mesh_radio_wanted() || ls_mesh_radio_bg()) {
            row(sf, a, 13, "mesh", ms.running ? "paused" : "stopped", dim);
            row(sf, a, 14, "airtime", "unavailable", dim);
        } else {
            LS_SNPRINTF(t_scr_diag_lu_rx_lu_bad, buf, sizeof(buf), "%lu rx  %lu bad  %lu tx",
                     (unsigned long)ms.rx_packets, (unsigned long)ms.rx_bad,
                     (unsigned long)ms.tx_packets);
            row(sf, a, 13, "packets", buf, ms.rx_bad ? val : good);

            /*'s trap, and this is the page where it is worth naming: a
               spreading factor mismatch gives zero packets AND zero CRC errors,
               which is byte for byte what an empty room gives. */
            if (!ms.rx_packets && !ms.rx_bad)
                row(sf, a, 15, "note", LS_TEXT(t_scr_diag_silent_is_also_what, "silent is also what a wrong SF gives"),
                    dim);
            else {
                rowf(sf, a, 15, "last heard", val,
                     "%.0f dBm  %.1f dB", (double)ms.last_rssi, (double)ms.last_snr);
            }

            LS_SNPRINTF(t_scr_diag_lu_ms_used_lu, buf, sizeof(buf), "%lu ms used  %lu ms left",
                     (unsigned long)ms.airtime_ms,
                     (unsigned long)ms.tx_budget_ms);
            row(sf, a, 14, "airtime", buf, ms.tx_budget_ms ? good : bad);
            row(sf, a, 16, "our id", ms.self_id[0] ? ms.self_id : "-", dim);
        }
    }

    group(sf, a, 17, "BATTERY");
    {
        ls_gauge_t gz;
        if (!ls_gauge_get(&gz) || !gz.millivolts) {
            row(sf, a, 18, "gauge", "no reading", dim);
        } else {
            rowf(sf, a, 18, "pack", gz.milliamps ? val : dim,
                 "%.2f V  %d mA", gz.millivolts / 1000.0, (int)gz.milliamps);

            LS_SNPRINTF(t_scr_diag_u_gauge_u_1f, buf, sizeof(buf), "%u %%  (gauge %u %%)  %.1f C",
                     (unsigned)gz.percent, (unsigned)gz.learned_percent,
                     gz.temp_c10 / 10.0);
            row(sf, a, 19, "charge", buf, dim);
            if (gz.milliamps == 0)
                row(sf, a, 20, "note", LS_TEXT(t_scr_diag_not_sourcing_this_is, "not sourcing - this is the charger"),
                    dim);
        }
    }
}

/* How much of s (len bytes left of one line) goes on a row w wide: all of
   it if it fits, else up to the last space in the row's second half, else w. */
static int wrap_take(const char *s, int len, int w)
{
    if (len <= w) return len;
    for (int sp = w; sp > w / 2; sp--)
        if (s[sp] == ' ') return sp;
    return w;
}

/* text from row y, in at most `rows` rows: each line wrapped to the width,
   and only printable ASCII (a byte above 0x7E is a graphics code on this
   grid). With from_end the newest rows are the ones kept when it does not
   all fit. Returns the rows used. */
static int text_rows(tui_surface *sf, tui_rect a, int y, int rows, const char *text,
                     uint8_t attr, bool from_end)
{
    const int w = a.w - 4 < 8 ? 8 : (a.w - 4 > 120 ? 120 : a.w - 4);
    if (!text || rows <= 0) return 0;
    int skip = 0;
    for (int pass = from_end ? 0 : 1; pass < 2; pass++) {
        int total = 0, used = 0;
        char line[121];
        for (const char *p = text; *p;) {
            const char *e = strchr(p, '\n');
            const int len = e ? (int)(e - p) : (int)strlen(p);
            int off = 0;
            do {
                const int take = wrap_take(p + off, len - off, w);
                if (pass == 1 && total >= skip && used < rows) {
                    for (int i = 0; i < take; i++) {
                        const unsigned char c = (unsigned char)p[off + i];
                        line[i] = (c >= 0x20 && c <= 0x7E) ? (char)c : '.';
                    }
                    line[take] = '\0';
                    tui_put_str(sf, a, a.x + 2, a.y + y + used, line, attr);
                    used++;
                }
                total++;
                off += take;
                while (off < len && p[off] == ' ') off++;   /* no row starts blank */
            } while (off < len);
            p += len + (e ? 1 : 0);
        }
        if (pass == 0) skip = total > rows ? total - rows : 0;
        else return used;
    }
    return 0;
}

static void detail_errors(tui_surface *sf, tui_rect a, uint8_t val,
                          uint8_t good, uint8_t bad, uint8_t dim)
{
    char buf[64];
    const int n = ls_errlog_count();
    const int last = a.h - 2;                 /* the last row inside the frame */

    if (s_clear_armed || s_clear_failed) {
        row(sf, a, last, "clear", s_clear_armed ? "C again confirms; ESC cancels"
                                              : "clear incomplete; retry", bad);
    }
    if (s_err_page >= n) {
        group(sf, a, 1, "THIS RUN SO FAR");
        if (n) {
            LS_SNPRINTF(t_scr_diag_d_saved_n_to, buf, sizeof(buf), "%d saved  (N to see them)", n);
            row(sf, a, 2, "saved", buf, bad);
        } else {
            row(sf, a, 2, "saved", LS_TEXT(t_scr_diag_none_since_the_last, "none since the last clear"), good);
        }
        row(sf, a, 3, "coredump", ls_crash_present() ? "stored, 'crash' reads it" : "none",
            ls_crash_present() ? val : dim);
        group(sf, a, 5, "ERRORS AND WARNINGS");
        ls_errlog_live(s_err_live, sizeof(s_err_live));
        if (!s_err_live[0]) row(sf, a, 6, "log", "nothing yet", good);
        else text_rows(sf, a, 6, last - 6, s_err_live, val, true);
        return;
    }

    LS_SNPRINTF(t_scr_diag_saved_error_d_of, buf, sizeof(buf), "SAVED ERROR %d OF %d", s_err_page + 1, n);
    group(sf, a, 1, buf);
    if (!s_err_ok) {
        row(sf, a, 2, "record", LS_TEXT(t_scr_diag_unreadable_another_build_s, "unreadable (another build's?)"), bad);
        return;
    }
    rowf(sf, a, 2, "number", val, "#%lu", (unsigned long)s_err_rec.seq);
    ls_errlog_when(&s_err_rec, buf, sizeof(buf));
    row(sf, a, 3, "when", buf, s_err_rec.wall > 0 ? val : dim);
    row(sf, a, 4, "why", s_err_rec.reason, bad);
    row(sf, a, 5, "firmware", s_err_rec.fw, dim);
    int y = 6;
    if (s_err_rec.dump[0]) row(sf, a, y++, "coredump", s_err_rec.dump, val);
    if (s_err_rec.crumb[0] || s_err_rec.trail[0]) {
        group(sf, a, ++y, "WHERE IT STOPPED");
        y++;
        y += text_rows(sf, a, y, last - y - 2, s_err_rec.crumb, val, false);
        if (s_err_rec.trail[0] && y < last - 2) {
            snprintf(buf, sizeof(buf), "trail: %.56s", s_err_rec.trail);
            y += text_rows(sf, a, y, 2, buf, dim, false);
        }
    }
    if (y < last - 1) {
        group(sf, a, ++y, "LAST WORDS");
        y++;
        if (!s_err_rec.tail[0]) row(sf, a, y, "log", "none kept", dim);
        else text_rows(sf, a, y, last - y, s_err_rec.tail, dim, true);
    }
}

static void draw_detail(tui_surface *sf, tui_rect a, int64_t now_us)
{
    const uint8_t frame = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    const uint8_t val   = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const uint8_t good  = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    const uint8_t bad   = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const uint8_t dim   = TUI_ATTR(TUI_WHITE, TUI_BLACK);

    if (s_detail == D_SENSORS || s_detail == D_ALERTS || s_detail == D_ENDPOINT)
        detail_tick(now_us);

    tui_box(sf, a, DETAIL_TITLE[s_detail], frame);

    /* The page is drawn into the frame's interior, less the room BACK takes
       at the bottom, so a page can never reach under its own way out. */
    tui_rect body = tui_rect_make(a.x, a.y, a.w, a.h - 4);
    if (body.h < 6) body = a;

    switch (s_detail) {
    case D_ENDPOINT: detail_endpoint(sf, body, val, good, bad, dim); break;
    case D_MEMORY:   detail_memory(sf, body, val, good, bad, dim);   break;
    case D_ALERTS:   detail_alerts(sf, body, val, good, bad, dim);   break;
    case D_SENSORS:  detail_sensors(sf, body, val, good, bad, dim);  break;
    case D_ERRORS:   detail_errors(sf, body, val, good, bad, dim);   break;
    case D_TRIAL:    detail_trial(sf,body,val,dim); break;
    default: break;
    }

    int w = a.w - 4 < 24 ? a.w - 4 : 24;
    if (s_detail == D_ERRORS && (a.w - 8) / 3 < w) w = (a.w - 8) / 3;  /* NEXT goes beside it */
    tui_rect b = tui_rect_make(a.x + 2, a.y + a.h - 4, w, 3);
    if (w > 8 && b.y > a.y + 1) {
        ls_panel_box(sf, b, NULL, TUI_CYAN | TUI_BRIGHT);
        ls_fill_dither(sf, tui_rect_make(b.x + 1, b.y + 1, b.w - 2, b.h - 2),
                       LS_DITHER_LIGHT, TUI_CYAN);
        const char *label = "ESC  BACK";
        const int at = b.x + (b.w - (int)strlen(label)) / 2;
        tui_put_str(sf, b, at, b.y + 1, label,
                    TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        s_back_hit = b;
    } else {
        s_back_hit = tui_rect_make(0, -1, 0, 0);
    }

    /* NEXT beside BACK on the error log: the records, then this run. */
    s_next_hit = tui_rect_make(0, -1, 0, 0);
    tui_rect nb = tui_rect_make(b.x + w + 2, b.y, w, 3);
    if (s_detail == D_ERRORS && s_back_hit.h > 0 && nb.x + nb.w <= a.x + a.w - 2) {
        ls_panel_box(sf, nb, NULL, TUI_CYAN | TUI_BRIGHT);
        ls_fill_dither(sf, tui_rect_make(nb.x + 1, nb.y + 1, nb.w - 2, nb.h - 2),
                       LS_DITHER_LIGHT, TUI_CYAN);
        const char *label = "N  NEXT";
        tui_put_str(sf, nb, nb.x + (nb.w - (int)strlen(label)) / 2, nb.y + 1, label,
                    TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        s_next_hit = nb;
    }
    s_clear_hit = tui_rect_make(0, -1, 0, 0);
    tui_rect cb = tui_rect_make(nb.x + w + 2, b.y, w, 3);
    if (s_detail == D_ERRORS && s_next_hit.h > 0 && cb.x + cb.w <= a.x + a.w - 2) {
        /* The same key face as BACK and NEXT beside it; armed, it turns
           yellow so the second tap reads as the one that clears. */
        const uint8_t hue = s_clear_armed ? TUI_YELLOW : TUI_CYAN;
        ls_panel_box(sf, cb, NULL, hue | TUI_BRIGHT);
        ls_fill_dither(sf, tui_rect_make(cb.x + 1, cb.y + 1, cb.w - 2, cb.h - 2),
                       LS_DITHER_LIGHT, hue);
        const char *label = s_clear_armed ? "C CONFIRM" : "C  CLEAR";
        tui_put_str(sf, cb, cb.x + (cb.w - (int)strlen(label)) / 2, cb.y + 1, label,
                    s_clear_armed ? val : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        s_clear_hit = cb;
    }
}

/* The left half, as its own function.

   It was inline in draw() and had to come out when the detail pages arrived:
   the two are alternatives for the same rectangle, and expressing that with
   the list still inline meant either a goto over its declarations or wrapping
   three hundred lines in an else. A name is cheaper than both and says what
   the rectangle holds. Nothing inside moved. */
static void draw_list(tui_surface *sf, tui_rect left)
{
    const uint8_t frame = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    const uint8_t val   = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const uint8_t good  = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    const uint8_t bad   = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const uint8_t dim   = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    char buf[48], b2[24];

    /* ---- radio endpoint ------------------------------------------------ */
    /* A desk window: the four bands are etched group boxes, one under the
       other, each band's heading its caption (the rows inside do not move). */
    const bool desk = ls_tui_compact();
    if (desk) {
        const bool sensors = left.y + 23 + 5 <= left.y + left.h - 1;
        ls_dui_group(sf, tui_rect_make(left.x, left.y, left.w, 9), "Radio");
        if (left.h >= 12) ls_dui_group(sf, tui_rect_make(left.x, left.y + 9, left.w, left.h >= 14 ? 5 : left.h - 9), "Memory");
        if (left.h >= 18) ls_dui_group(sf, tui_rect_make(left.x, left.y + 14, left.w, sensors ? 9 : left.h - 14), "Alerts");
        if (sensors) ls_dui_group(sf, tui_rect_make(left.x, left.y + 23, left.w, left.h - 23), "Radios and sensors");
    } else
    tui_box(sf, left, "RADIO", frame);

    EXT_RAM_BSS_ATTR static radio_health_snapshot_t rh;
    memset(&rh, 0, sizeof(rh));
    bool have_rh = diag_radio_health(&rh);

    if (!have_rh) {
        /* "none attached" is not the same as "not streaming", and this page said the first when it meant the second. */

        const size_t n = ls_radio_endpoint_count();
        bool present = false;
        for (size_t i = 0; i < n; i++)
            if (ls_radio_endpoint_info(i, &s_endpoint) == LS_RADIO_OK && s_endpoint.present) {
                present = true;
                break;
            }
        if (present)
            row(sf, left, 2, "endpoint", "attached, parked", val);
        else if (n)
            row(sf, left, 2, "endpoint", LS_TEXT(t_scr_diag_declared_not_plugged_in, "declared, not plugged in"), dim);
        else
            row(sf, left, 2, "endpoint", "none attached", dim);
    } else {
        radio_health_rows(sf, left, 2, &rh, true);
    }

    /* ---- memory --------------------------------------------------------
       Largest free block, not just total: fragmentation is what actually
       kills a large allocation, and the two diverge long before free hits
       zero. */
    size_t heap_int  = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t heap_big  = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    size_t heap_ps   = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    /* A rail of chips on the frame's first row: the radio, the memory and
       the alerts in one glance, before the figures under them say why. */
    {
        const tui_rect in = tui_rect_make(left.x + 1, left.y, left.w - 2, left.h);
        const bool rbad = have_rh && (rh.state == RH_FAILED || rh.state == RH_STALLED);
        int cx = left.x + 2;
        const int cy = left.y + 1;
        cx = ls_radio_chip(sf, in, cx, cy, !have_rh ? "NO STREAM" : rh.state == RH_OK ? "RADIO OK" : rbad ? "RADIO STALLED" : "RADIO BUSY",
                           have_rh, rbad ? TUI_RED : TUI_GREEN) + 1;
        human_bytes(b2, sizeof(b2), heap_int);
        snprintf(buf, sizeof(buf), "INT %s", b2);
        cx = ls_radio_chip(sf, in, cx, cy, buf, true, heap_int < 32 * 1024 ? TUI_RED : heap_int < 64 * 1024 ? TUI_YELLOW : TUI_CYAN) + 1;
        const bool alerts = ls_notify_ring() || (ls_notify_vibe() && ls_haptic_enabled());
        cx = ls_radio_chip(sf, in, cx, cy, alerts ? "ALERTS ON" : "ALERTS OFF", alerts, TUI_YELLOW) + 1;
        (void)cx;
    }

    if (!desk)
    tui_put_str(sf, left, left.x + 2, left.y + 9, "MEMORY",
                TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));

    /* The all-time low goes on the heading row, and it is the number
       that actually decides whether this board is about to fail.

       It is not sampled: heap_caps_get_info maintains minimum_free_bytes from
       every allocation, including the ones between two samples of the traces
       below. A watermark taken by polling can miss the spike that mattered;
       this one cannot, and it survives every screen change. */
    const int tx0 = left.x + 26;
    const int tx1 = left.x + left.w - 2;

    const uint32_t low_int = ls_vitals_internal_low();
    if (low_int) {
        human_bytes(b2, sizeof(b2), low_int);
        snprintf(buf, sizeof(buf), "low %s", b2);
        tui_put_str(sf, left, left.x + 15, left.y + 9, buf,
                    low_int < 16 * 1024 ? bad : dim);
    }

    /* And how much the traces actually cover, on the same row.

       Not uptime, and saying so matters: the sampler runs in the shell's
       frame loop, so it stops while the TUI is off and across the teardown a
       rotation costs. "4 min" under a line with a gap in it would be a claim
       about a record that was not kept. */
    {
        const uint32_t watched = ls_vitals_watched_s();
        if (ls_trend_len(ls_vitals_internal()) > 1) {
            if (watched < 120) snprintf(buf, sizeof(buf), "%lu s watched",
                                        (unsigned long)watched);
            else               snprintf(buf, sizeof(buf), "%lu min watched",
                                        (unsigned long)(watched / 60));
        } else {
            snprintf(buf, sizeof(buf), "no history yet");
        }
        const int x = tx1 - (int)strlen(buf);
        if (x > left.x + 27)
            tui_put_str(sf, left, x, left.y + 9, buf, dim);
    }

    human_bytes(buf, sizeof(buf), heap_int);
    row(sf, left, 10, "internal", buf,
        heap_int < 32 * 1024 ? bad : heap_int < 64 * 1024 ? val : good);
    trend_row(sf, left, 10, ls_vitals_internal(), tx0, tx1);

    human_bytes(buf, sizeof(buf), heap_big);
    row(sf, left, 11, "largest blk", buf,
        heap_big < 16 * 1024 ? bad : good);
    trend_row(sf, left, 11, ls_vitals_largest(), tx0, tx1);

    human_bytes(buf, sizeof(buf), heap_ps);
    row(sf, left, 12, "psram", buf, heap_ps ? good : dim);
    trend_row(sf, left, 12, ls_vitals_psram(), tx0, tx1);

    if (!desk)
    tui_put_str(sf, left, left.x + 2, left.y + 14, "ALERTS",
                TUI_ATTR(TUI_CYAN, TUI_BLACK));

    if (!ls_haptic_present()) {
        row(sf, left, 15, "haptic", "no driver", dim);
    } else if (!s_hw_read) {
        row(sf, left, 15, "haptic", "up, not measured", val);
    } else {
        rowf(sf, left, 15, "haptic", s_hw.lra_ohms < 1.0f ? bad : good,
             "%.1f ohm coil", (double)s_hw.lra_ohms);

        if (s_hw.f0_hz > 0.0f)
            snprintf(buf, sizeof(buf), "%.1f Hz  %.2f V",
                     (double)s_hw.f0_hz, (double)s_hw.vdd_v);
        else
            snprintf(buf, sizeof(buf), "not run yet  %.2f V", (double)s_hw.vdd_v);
        row(sf, left, 16, "motor", buf, val);

        if (s_hw.over_current || s_hw.over_temp || s_hw.under_voltage) {
            rowf(sf, left, 17, "fault", bad,
                 "%s%s%s", s_hw.over_current  ? "over-current " : "", s_hw.over_temp     ? "over-temp " : "", s_hw.under_voltage ? "under-volt" : "");
        }
    }

    LS_SNPRINTF(t_scr_diag_sound_s_vibrate_s, buf, sizeof(buf), "sound %s   vibrate %s",
             ls_notify_ring() ? "on" : "off",
             (ls_notify_vibe() && ls_haptic_enabled()) ? "on" : "off");
    row(sf, left, 18, "set to", buf,
        (ls_notify_ring() || (ls_notify_vibe() && ls_haptic_enabled())) ? good : dim);

    /* A box you press, sized from its rect - the treatment SETTINGS
       and RADIOS use, because a one-cell row is 1.3 mm on this panel. */
    {
        const int room = left.w - 4;

        const int pair = (room - 2) / 2;
        const bool side_by_side = pair >= 14;
        const int w = side_by_side ? (pair > 24 ? 24 : pair)
                                   : (room < 24 ? room : 24);

        tui_rect b = tui_rect_make(left.x + 2, left.y + 20, w, 3);
        if (!desk && left.h < 27) {
            s_test_hit.h = s_sd_hit.h = 0;    /* both actions are in OPTIONS */
        } else if (ls_tui_compact() && left.y + 22 <= left.y + left.h) {
            /* Desk: two one-row keys on the middle row of the same band. */
            const ls_btn_t t = { .label = "TEST ALERT", .key = 't' }, sd = { .label = "CHECK SD", .key = 's' };
            const int y = left.y + 21;
            const int tw = ls_key1_draw(sf, left, left.x + 2, y, &t, false);
            s_test_hit = tui_rect_make(left.x + 2, y, tw, 1);
            const int sw = ls_key1_draw(sf, left, left.x + 3 + tw, y, &sd, false);
            s_sd_hit = tui_rect_make(left.x + 3 + tw, y, sw, 1);
        } else if (b.y + b.h <= left.y + left.h && w > 8) {
            ls_panel_box(sf, b, NULL, TUI_CYAN | TUI_BRIGHT);
            ls_fill_dither(sf, tui_rect_make(b.x + 1, b.y + 1, b.w - 2, b.h - 2),
                           LS_DITHER_LIGHT, TUI_CYAN);
            const char *label = "T  TEST ALERT";
            const int at = b.x + (b.w - (int)strlen(label)) / 2;
            tui_put_str(sf, b, at, b.y + 1, label,
                        TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
            s_test_hit = b;
        } else {
            s_test_hit = tui_rect_make(0, -1, 0, 0);
        }

        if (ls_tui_compact()) {
            /* drawn above */
        } else if (side_by_side && s_test_hit.h > 0) {
            tui_rect c = tui_rect_make(b.x + w + 2, b.y, w, 3);
            ls_panel_box(sf, c, NULL, TUI_CYAN | TUI_BRIGHT);
            ls_fill_dither(sf, tui_rect_make(c.x + 1, c.y + 1, c.w - 2, c.h - 2),
                           LS_DITHER_LIGHT, TUI_CYAN);
            const char *label = "S  CHECK SD";
            const int at = c.x + (c.w - (int)strlen(label)) / 2;
            tui_put_str(sf, c, at, c.y + 1, label,
                        TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
            s_sd_hit = c;
        } else {
            s_sd_hit = tui_rect_make(0, -1, 0, 0);
        }
    }

    /* The rest of the board. */

    {
        /* One row higher, and asking for what it actually needs. */

        const int y0 = left.y + 23;
        if (y0 + 5 <= left.y + left.h - 1) {
            if (!desk)
            tui_put_str(sf, left, left.x + 2, y0, "RADIOS AND SENSORS",
                        TUI_ATTR(TUI_CYAN, TUI_BLACK));

            /* Fitted or not is a board fact and never changes; what it is
               DOING is the part worth a colour. */
            row(sf, left, 24, lora_name(false),
                ls_lora_present()
                    ? (ls_mesh_radio_wanted() ? "foreground session"
                       : ls_mesh_radio_bg() ? "background session"
                       : ls_mesh_running() ? "mesh running" : "idle, mesh stopped")
                    : "not fitted",
                ls_lora_present() ? good : dim);

            {
                EXT_RAM_BSS_ATTR static ls_gps_state_t g;   /* as above */
                ls_gps_get(&g);
                if (!ls_gps_running()) {
                    row(sf, left, 25, "gps l76k", "not reading", dim);
                } else {
                    /* Three states and not two, the same distinction
                       ls_gps.h was built around: silent, talking, fixed. */
                    rowf(sf, left, 25, "gps l76k", g.fix ? good : g.alive ? val : bad,
                         "%s  %u/%u sats", g.fix ? "fix" : g.alive ? "searching" : "silent", (unsigned)g.sats_used, (unsigned)g.sats_visible);
                }
            }

            {
                const ls_imu_pose_t pose = ls_imu_pose();

                static const char *const POSE[] = {
                    "flat", "portrait", "portrait flip",
                    "landscape", "landscape flip",
                };
                row(sf, left, 26, "imu icm20948",
                    ls_imu_present()
                        ? (pose <= LS_IMU_RIGHT ? POSE[pose] : "?")
                        : "not fitted",
                    ls_imu_present() ? good : dim);
            }

            {
                ls_gauge_t gz;
                if (!ls_gauge_get(&gz) || !gz.millivolts) {
                    row(sf, left, 27, "battery", "no gauge reading", dim);
                } else if (gz.milliamps == 0) {

                    LS_SNPRINTF(t_scr_diag_2f_v_not_sourcing, buf, sizeof(buf), "%.2f V, not sourcing (USB)",
                             gz.millivolts / 1000.0);
                    row(sf, left, 27, "battery", buf, dim);
                } else {
                    rowf(sf, left, 27, "battery", gz.millivolts < 3400 ? bad : gz.millivolts < 3700 ? val : good,
                         "%.2f V  %d mA", gz.millivolts / 1000.0, (int)gz.milliamps);

                    const int pct = gz.percent;
                    /* The bar is the block's sixth row and only
                       exists while the pack is sourcing, so it is asked for
                       on its own - a landscape half stops one row short of
                       it and the four figures above matter more. */
                    const int bw = left.w - 18;
                    if (bw > 4 && left.y + 28 < left.y + left.h - 1) {
                        const int fill = bw * pct / 100;
                        for (int i = 0; i < bw; i++)
                            tui_put_char(sf, left, left.x + 15 + i,
                                         left.y + 28,
                                         i < fill ? LS_TUI_BLOCK_FULL
                                                  : LS_TUI_TRACE(1),
                                         i < fill
                                            ? ls_ink_hue(TUI_ATTR(pct < 20 ? TUI_RED
                                                     : pct < 50 ? TUI_YELLOW
                                                                : TUI_GREEN,
                                                       TUI_BLACK))
                                            : LS_ATTR_FAINT);
                    }
                }

                /* The USB-A port's 5 V comes off the USB-C input: the board
                   has no boost, so on the battery alone a dongle sees
                   nothing. Said here so a dead port is not taken for a bad
                   RTL-SDR. Charging current means USB-C is in (ls_usba_port.h). */
                if (left.y + 29 < left.y + left.h - 1) {
                    const bool host = !ls_profile_usb_host || ls_profile_usb_host();
                    const ls_usba_row_t u = ls_usba_row(
                        host, gz.millivolts, gz.milliamps, s_endpoint.present,
                        strcmp(sdr_endpoint(), LS_RADIO_ENDPOINT_HACKRF_USB) == 0);
                    row(sf, left, 29, "usb-a port", u.text,
                        u.tone == LS_USBA_BAD ? bad : u.tone == LS_USBA_GOOD ? good : dim);
                }
            }
        } else if (left.h >= 23) {
            const int y = left.h - 4;
            tui_rect entry = tui_rect_make(left.x + 2, left.y + y, left.w - 4, 3);
            ls_panel_box(sf, entry, NULL, TUI_CYAN | TUI_BRIGHT);
            tui_put_str(sf, entry, entry.x + 2, entry.y + 1, "R  SENSORS", val);
            s_band[D_SENSORS] = entry;
            if (y == 19) s_band[D_ALERTS].h = 5;
        }
    }

}

static void draw_page(tui_surface *sf, tui_rect area)
{
    const uint8_t frame = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    const uint8_t val   = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const uint8_t good  = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    const uint8_t bad   = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const uint8_t dim   = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    char buf[48], b2[24];

    tui_rect left, right;
    ls_tui_split(area, &left, &right);

    /* The left half is either the list or one page of detail, never
       both. The right half is drawn below either way, so the decode chain and
       the card stay on the screen while a block is open. */
    if (s_detail != D_NONE) {
        /* The list is not on the screen, so neither are its controls. A rect
           left behind would be a button acting from under a page. */
        for (int i = 0; i < D__COUNT; i++)
            s_band[i] = tui_rect_make(0, -1, 0, 0);
        s_test_hit = tui_rect_make(0, -1, 0, 0);
        s_sd_hit   = tui_rect_make(0, -1, 0, 0);
        s_err_hit  = tui_rect_make(0, -1, 0, 0);
        draw_detail(sf, left, esp_timer_get_time());
    } else {
        s_back_hit = tui_rect_make(0, -1, 0, 0);

        s_band[D_ENDPOINT] = tui_rect_make(left.x + 1, left.y + 1,
                                           left.w - 2, 8);
        s_band[D_MEMORY]   = tui_rect_make(left.x + 1, left.y + 9,
                                           left.w - 2, 5);
        s_band[D_ALERTS]   = tui_rect_make(left.x + 1, left.y + 14,
                                           left.w - 2, 6);
        s_band[D_SENSORS]  = tui_rect_make(left.x + 1, left.y + 23,
                                           left.w - 2, 5);
        s_band[D_ERRORS]   = tui_rect_make(0, -1, 0, 0);  /* the row on the right */
        s_band[D_TRIAL]    = tui_rect_make(0, -1, 0, 0);
        s_err_hit          = tui_rect_make(0, -1, 0, 0);  /* until it is drawn */
        s_rep_hit          = tui_rect_make(0, -1, 0, 0);  /* and SEND REPORT, gone on a short pane */
        /* A band that does not fit the pane is not offered: the rows it
           would open on are not being drawn either. */
        for (int i = 1; i < D__COUNT; i++)
            if (s_band[i].y + s_band[i].h > left.y + left.h - 1)
                s_band[i] = tui_rect_make(0, -1, 0, 0);

        draw_list(sf, left);
    }

    /* ---- p25 decode chain ---------------------------------------------- */
    /* On the desk the column is three etched group boxes (the chain, storage
       and firmware, this screen) and the log and report rows take a click
       as they are, with no box drawn round them. */
    const bool desk = ls_dui_desk();
    /* A pane two rows short of the full layout (default landscape, 28 rows)
       still offers SEND REPORT: its box goes straight under "this boot" and
       the three counters at the foot drop one row, unless the boot's
       "counted" row needs that line. The keyboard's P alone is no way in
       for a hand on the glass. */
    const ls_safe_boot_t *boot0 = ls_safe_boot_result();
    const bool short_pane = !desk && right.h >= 28 && right.h < 30 &&
                            !(boot0 && (boot0->faults || boot0->power_events));
    /* In 24 rows the log ends where the counters would otherwise start. */
    const int foot = short_pane || (!desk && right.h == 24) ? 1 : 0;
    const bool report = s_detail == D_NONE && (desk ? right.h >= 31 : short_pane || 25 <= right.h - 5);
    if (desk) {
        ls_dui_group(sf, tui_rect_make(right.x, right.y, right.w, 13), "P25 chain");
        if (right.h >= 24) {
            int bot = report ? 24 : 22;
            if (bot > right.h - 7) bot = right.h - 7;
            ls_dui_group(sf, tui_rect_make(right.x, right.y + 13, right.w, bot - 13 + 1), "Storage and firmware");
        }
        ls_dui_group(sf, tui_rect_make(right.x, right.y + right.h - 6, right.w, 5), "This screen");
    } else
    tui_box(sf, right, "P25 CHAIN", frame);

    EXT_RAM_BSS_ATTR static p25_health_snapshot_t ph;
    memset(&ph, 0, sizeof(ph));
    if (!p25_health_read(&ph)) {
        row(sf, right, 2, "decoder", p25_health_running() ? "running; awaiting sample" : "not running", dim);
    } else {
        const uint32_t age = (uint32_t)(esp_timer_get_time() / 1000) - ph.captured_ms;
        const bool running = p25_health_running();
        const bool live = running && age < 3000;
        const uint8_t pv = live ? val : dim;
        const uint8_t pg = live ? good : dim;
        const uint8_t pb = live ? bad : dim;
        rowf(sf, right, 1, "capture", live ? good : running ? bad : dim,
             "%s, %lu s ago", running ? (live ? "running" : "stalled") : "stopped", (unsigned long)(age / 1000));
        row(sf, right, 2, "demod",
            ph.effective_demod[0] ? ph.effective_demod : "?", pv);

        rowf(sf, right, 3, "nid", ph.nid_invalid ? pv : pg,
             "%u ok / %u bad", (unsigned)ph.nid_valid, (unsigned)ph.nid_invalid);

        rowf(sf, right, 4, "tsbk", ph.tsbk_invalid ? pv : pg,
             "%u ok / %u bad", (unsigned)ph.tsbk_valid, (unsigned)ph.tsbk_invalid);

        snprintf(buf, sizeof(buf), "%u / %u", (unsigned)ph.ring_fill,
                 (unsigned)ph.ring_size);
        /* A ring that is nearly full is about to drop, which shows up later
           as audio damage with no obvious cause. Flag it before it does. */
        row(sf, right, 5, "ring", buf,
            (ph.ring_size && ph.ring_fill * 4 > ph.ring_size * 3) ? pb : pg);

        rowf(sf, right, 6, "usb errors", live ? count_attr(ph.usb_read_errors) : dim,
             "%u", (unsigned)ph.usb_read_errors);

        human_bytes(b2, sizeof(b2), ph.usb_dropped_bytes);
        row(sf, right, 7, "usb dropped", b2,
            live ? count_attr((uint32_t)ph.usb_dropped_bytes) : dim);

        rowf(sf, right, 8, "audio", live ? count_attr(ph.audio_drops + ph.audio_underruns) : dim,
             "%u drop / %u under", (unsigned)ph.audio_drops, (unsigned)ph.audio_underruns);

        if (ph.rf_level_permille) {
            rowf(sf, right, 9, "rf level", pv,
                 "%u.%u %%", (unsigned)(ph.rf_level_permille / 10), (unsigned)(ph.rf_level_permille % 10));
        }

        if (ph.cpu_valid) {
            rowf(sf, right, 10, "cpu 0/1", (ph.cpu_core0_pct > 90 || ph.cpu_core1_pct > 90) ? pb : pg,
                 "%u %% / %u %%", (unsigned)ph.cpu_core0_pct, (unsigned)ph.cpu_core1_pct);
        }

        if (ph.unhandled_total) {
            rowf(sf, right, 11, "unhandled", pv,
                 "%u in %u kinds", (unsigned)ph.unhandled_total, (unsigned)ph.unhandled_distinct);
        }
    }

    /* STORAGE AND FIRMWARE, in the seventeen rows this panel has been leaving empty in both postures. */

    if (right.h >= 24) {
        if (!desk) tui_put_str(sf, right, right.x + 2, right.y + 13,
                    LS_TEXT(t_scr_diag_storage_and_firmware, "STORAGE AND FIRMWARE"), TUI_ATTR(TUI_CYAN, TUI_BLACK));

        const bool checking = __atomic_load_n(&s_sd_busy, __ATOMIC_ACQUIRE);
        if (checking) {
            row(sf, right, 14, "sd card", "checking", val);
        } else if (s_sd_asked) {
            const unsigned long age = (unsigned long)((esp_timer_get_time() - s_sd_us) / 1000000);
            if (s_sd_answer == ESP_OK) {
                human_bytes(b2, sizeof(b2), s_sd_free);
                LS_SNPRINTF(t_scr_diag_ok_lu_s_ago, buf, sizeof(buf), "ok %lu s ago, %s free", age, b2);
                row(sf, right, 14, "sd card", buf,
                    s_sd_total && s_sd_free * 20 < s_sd_total ? val : good);
            } else {
                if (s_sd_answer == ESP_ERR_NOT_SUPPORTED)
                    snprintf(buf, sizeof(buf), "no slot, %lu s ago", age);
                else if (s_sd_answer == ESP_FAIL && s_sd_from_mount)
                    /* The card answered; FatFs found no FAT32 or exFAT on it.
                       A mounted card whose check fails is a read fault,
                       which the line below names. */
                    snprintf(buf, sizeof(buf), "card not FAT32/exFAT, %lu s ago", age);
                else
                    LS_SNPRINTF(t_scr_diag_failed_lu_s_ago, buf, sizeof(buf), "failed %lu s ago: %s", age,
                             esp_err_to_name(s_sd_answer));
                row(sf, right, 14, "sd card", buf, bad);
            }
        } else row(sf, right, 14, "sd card", "unchecked (S)", dim);

        {
            ls_version_info_t v;
            ls_version_get(&v);
            rowf(sf, right, 15, "firmware", ls_version_is_dirty(v.version) ? val : good,
                 "%s%s", v.version ? v.version : "?", ls_version_is_dirty(v.version) ? "  DIRTY" : "");
            row(sf, right, 16, "board", v.board ? v.board : "?", dim);
        }

        /* What the error log holds: a crash, watchdog or brownout is
           saved at the boot after it. Tap it (or L) for the records. */
        {
            const int n = ls_errlog_count();
            const ls_errlog_rec_t *last = ls_errlog_newest();
            if (!n) {
                snprintf(buf, sizeof(buf), "none saved");
            } else {
                char when[32];
                ls_errlog_when(last, when, sizeof(when));
                snprintf(buf, sizeof(buf), "%d: %.18s %.11s", n,
                         last ? last->reason : "?", last && last->wall > 0 ? when + 5 : "");
            }
            tui_rect log = tui_rect_make(right.x + 1, right.y + 17, right.w - 2, 3);
            if (desk) log = tui_rect_make(right.x + 1, right.y + 18, right.w - 2, 1);
            else ls_panel_box(sf, log, NULL, TUI_CYAN | TUI_BRIGHT);
            row(sf, right, 18, desk ? "error log" : "L LOG", buf, n ? bad : good);
            s_err_hit = s_detail == D_NONE ? log : tui_rect_make(0, -1, 0, 0);
        }

        /* WHAT KIND OF BOOT THIS IS, which is the question the row above cannot answer and the one that actually matters. */

        if (right.h >= 26) {
            const ls_safe_boot_t *sb = ls_safe_boot_result();
            if (sb) {
                const char *why = ls_safe_reset_name(sb->reset);
                snprintf(buf, sizeof(buf), "%s%s", why ? why : "?",
                         sb->safe ? "   IN SAFE MODE" : "");
                row(sf, right, 20, "this boot", buf,
                    sb->safe ? bad
                    : sb->reset_class == LS_SAFE_CLASS_FAULT ? bad
                    : sb->reset_class == LS_SAFE_CLASS_POWER ? val
                    : good);

                /* Only when it is not zero. A counter reading nought on a
                   healthy unit is a row that never says anything, and this
                   panel has better uses for a line. */
                if (sb->faults || sb->power_events) {
                    LS_SNPRINTF(t_scr_diag_lu_failed_start_s, buf, sizeof(buf), "%lu failed start%s  %lu power",
                             (unsigned long)sb->faults,
                             sb->faults == 1 ? "" : "s",
                             (unsigned long)sb->power_events);
                    row(sf, right, 21, "counted", buf, val);
                }
            }
        }
        /* SEND REPORT: the log above, the board's state, a note, to the team. */
        if (report) {
            const int ry = short_pane ? 21 : 22;
            const tui_rect rep = desk ? tui_rect_make(right.x + 1, right.y + 23, right.w - 2, 1)
                                      : tui_rect_make(right.x + 1, right.y + ry, right.w - 2, 3);
            const bool crash = ls_report_offer_pending();
            if (!desk) ls_panel_box(sf, rep, NULL, crash ? TUI_YELLOW | TUI_BRIGHT : TUI_MAGENTA | TUI_BRIGHT);
            row(sf, right, desk ? 23 : ry + 1, desk ? "report" : "P REPORT", crash ? "a crash is waiting: send it" : desk ? "send this to the team..." : "send this to the team", crash ? bad : val);
            s_rep_hit = rep;
        } else s_rep_hit = tui_rect_make(0, -1, 0, 0);
    }

    uint32_t us = 0; int cells = 0;
    ls_tui_last_cost(&us, &cells);
    rowf(sf, right, right.h - 4 + foot, "last frame", us > 8000 ? bad : us > 4000 ? val : good,
         "%u cells  %u us", (unsigned)cells, (unsigned)us);

    /* Rotations, and what the last rebuild cost. A number that grows with
       every turn says the teardown is leaving something behind; one that
       stays flat says to look at the receiver instead. */
    LS_SNPRINTF(t_scr_diag_u_turns_last_u, buf, sizeof(buf), "%u turns  last %u ms",
             (unsigned)ls_tui_rebuild_count(), (unsigned)ls_tui_rebuild_ms());
    row(sf, right, right.h - 5 + foot, "rebuild", buf,
        ls_tui_rebuild_ms() > 400 ? bad : ls_tui_rebuild_ms() > 200 ? val : good);

    /* Touch, because a tap that does nothing looks exactly like a tap that
       missed. Reads climbing with taps flat means the controller answers and
       the gesture is being rejected; both flat means nothing is arriving. */
    uint32_t reads = 0, taps = 0;
    int tc = -1, tr = -1;
    ls_tui_touch_stats(&reads, &taps, &tc, &tr);
    if (taps)
        LS_SNPRINTF(t_scr_diag_lu_reads_lu_taps, buf, sizeof(buf), "%lu reads  %lu taps  last %d,%d",
                 (unsigned long)reads, (unsigned long)taps, tc, tr);
    else
        LS_SNPRINTF(t_scr_diag_lu_reads_no_taps, buf, sizeof(buf), "%lu reads  no taps yet",
                 (unsigned long)reads);
    row(sf, right, right.h - 3 + foot, "touch", buf,
        taps ? good : reads ? val : dim);
}

/* ------------------------------------------------- the desk's layout -- */

/* In a desk window DIAG is a program a mouse drives: a menu bar (Tools,
   View, then the desk's own titles), its sections listed down the left with
   the one that is open on the selection bar, and a menu under the right
   button. The page itself is the handheld's, drawn in what those leave, so
   every number and every block is the same code on both. Only a build with
   the desk carries any of it. */
#if LS_TUI_HAS_COMPACT
#define DK_HUE   TUI_CYAN
#define DK_NAV_W 26
#define DK_NMENUS 2
enum { DC_TEST = 1, DC_SD, DC_ERR_NEXT, DC_ERR_CLEAR, DC_REPORT, DC_BOOT_LOG, DC_SECTION = 16 };
static const char *const DK_MENUS[DK_NMENUS] = {"Tools", "View"};
static const struct { uint8_t d; char key; const char *name; } DK_SECTION[] = {
    {D_NONE, 'O', "Overview"},          {D_ENDPOINT, 'E', "Endpoint"},
    {D_MEMORY, 'M', "Memory"},          {D_ALERTS, 'A', "Alerts"},
    {D_SENSORS, 'R', "Radios and sensors"}, {D_ERRORS, 'L', "Error log"},
    {D_TRIAL, 0, "Receiver trial"},
};
#define DK_NSECTION ((int)(sizeof(DK_SECTION) / sizeof(DK_SECTION[0])))
static EXT_RAM_BSS_ATTR ls_dui_menu_t s_dk_menu;
static EXT_RAM_BSS_ATTR int16_t s_dk_bar_x[DK_NMENUS + 1];
static EXT_RAM_BSS_ATTR tui_rect s_dk_bar, s_dk_nav, s_dk_item[DK_NSECTION];
static bool s_dk_on;                    /* the last frame was the desk's layout */

static void dk_enter(void) { s_dk_menu.pop.open = false; s_dk_on = false; }

static int dk_section(void)
{
    for (int i = 0; i < DK_NSECTION; i++) if (DK_SECTION[i].d == (uint8_t)s_detail) return i;
    return 0;
}

static void dk_go(int i)
{
    if (i < 0) i = 0;
    if (i >= DK_NSECTION) i = DK_NSECTION - 1;
    s_clear_armed = false;
    if (DK_SECTION[i].d == D_ERRORS) { if (s_detail != D_ERRORS) err_open(); return; }
    s_detail = (diag_detail_t)DK_SECTION[i].d;
    s_detail_us = 0;
}

static void dk_sections(void)
{
    for (int i = 0; i < DK_NSECTION; i++) {
        const char key[2] = {DK_SECTION[i].key, 0};
        ls_dui_menu_item(&s_dk_menu, DK_SECTION[i].name, key[0] ? key : NULL, DC_SECTION + i,
                         i == dk_section() ? LS_DUI_CHECK : 0);
    }
}

static void dk_tools(void)
{
    const int log = s_detail == D_ERRORS ? 0 : LS_DUI_OFF;
    ls_dui_menu_item(&s_dk_menu, "Test alert", "T", DC_TEST, 0);
    ls_dui_menu_item(&s_dk_menu, "Check the SD card", "S", DC_SD, 0);
    ls_dui_menu_item(&s_dk_menu, "Send a report...", "P", DC_REPORT, 0);
    ls_dui_menu_item(&s_dk_menu, "Boot log", "J", DC_BOOT_LOG, 0);
    ls_dui_menu_rule(&s_dk_menu);
    ls_dui_menu_item(&s_dk_menu, "Next error record", "N", DC_ERR_NEXT, log);
    ls_dui_menu_item(&s_dk_menu, s_clear_armed ? "Clear the error log: confirm" : "Clear the error log...", "C",
                     DC_ERR_CLEAR, log);
}

static void dk_open(int which)
{
    if (which < 0) which = DK_NMENUS - 1;
    if (which >= DK_NMENUS) which = 0;
    ls_dui_menu_begin(&s_dk_menu);
    if (which == 0) dk_tools();
    else dk_sections();
    ls_dui_menu_open(&s_dk_menu, s_dk_bar_x[which], s_dk_bar.y + 1, which, DK_HUE);
}

/* The right button, anywhere in the window: where to go, then what to run. */
static bool dk_context(int col, int row)
{
    ls_dui_menu_begin(&s_dk_menu);
    ls_dui_menu_item(&s_dk_menu, "DIAG", NULL, -1, LS_DUI_HEAD);
    dk_sections();
    ls_dui_menu_rule(&s_dk_menu);
    dk_tools();
    ls_dui_menu_open(&s_dk_menu, col, row, -1, DK_HUE);
    return true;
}

static void dk_result(int r)
{
    if (r == LS_DUI_PREV) dk_open(s_dk_menu.pop.bar - 1);
    else if (r == LS_DUI_NEXT) dk_open(s_dk_menu.pop.bar + 1);
    else if (r == DC_TEST) self_test();
    else if (r == DC_SD) check_sd();
    else if (r == DC_REPORT) ls_report_sheet_open();
    else if (r == DC_ERR_NEXT) err_step(1);
    else if (r == DC_ERR_CLEAR) err_clear();
    else if (r == DC_BOOT_LOG) boot_log_set(true);
    else if (r >= DC_SECTION) dk_go(r - DC_SECTION);
}

static bool dk_key(ls_tk_t key, char ch)
{
    if (s_dk_menu.pop.open) { dk_result(ls_dui_popup_key(&s_dk_menu.pop, key, ch)); return true; }
    const char low = ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : ch;
    if (key == LS_TK_CHAR && (ls_tui_input_mods() & LS_IMOD_ALT)) {
        if (low == 't') dk_open(0);
        else if (low == 'v') dk_open(1);
        else return false;
        return true;
    }
    if (key == LS_TK_UP) { dk_go(dk_section() - 1); return true; }
    if (key == LS_TK_DOWN) { dk_go(dk_section() + 1); return true; }
    if (key == LS_TK_HOME || (key == LS_TK_CHAR && low == 'o')) { dk_go(0); return true; }
    if (key == LS_TK_END) { dk_go(DK_NSECTION - 1); return true; }
    return false;
}

static bool dk_touch(int col, int row)
{
    if (s_dk_menu.pop.open) {
        const int bar = s_dk_menu.pop.bar;
        const int r = ls_dui_popup_tap(&s_dk_menu.pop, col, row);
        if (r == LS_DUI_CLOSED && row == s_dk_bar.y) {
            const int i = ls_dui_bar_hit(s_dk_bar_x, DK_NMENUS, col);
            if (i >= 0 && i != bar) dk_open(i);
        } else dk_result(r);
        return true;
    }
    if (row == s_dk_bar.y) {
        const int i = ls_dui_bar_hit(s_dk_bar_x, DK_NMENUS, col);
        if (i >= 0) dk_open(i);
        return true;
    }
    for (int i = 0; i < DK_NSECTION; i++)
        if (tui_rect_contains(s_dk_item[i], col, row)) { dk_go(i); return true; }
    return tui_rect_contains(s_dk_nav, col, row);
}

/* The bar and the list; answers the room the page has. */
static tui_rect dk_draw(tui_surface *sf, tui_rect area)
{
    s_dk_bar = tui_rect_make(area.x, area.y, area.w, 1);
    ls_dui_bar_draw(sf, s_dk_bar, DK_MENUS, DK_NMENUS, s_dk_menu.pop.open ? s_dk_menu.pop.bar : -1, DK_HUE, s_dk_bar_x);
    s_dk_nav = tui_rect_make(area.x, area.y + 1, DK_NAV_W, area.h - 1);
    char note[48];
    const int sel = dk_section();
    /* The sections are a list: a white well with the list's header on the
       button face; where the keyboard is goes to the status bar. */
    const tui_rect well = ls_dui_well(sf, s_dk_nav, NULL);
    const uint8_t head = ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_WHITE));
    tui_fill(sf, tui_rect_make(well.x, well.y, well.w, 1), ' ', head);
    tui_put_str(sf, well, well.x + 1, well.y, "Section", head);
    snprintf(note, sizeof(note), "%d of %d", sel + 1, DK_NSECTION);
    tui_put_str(sf, well, well.x + well.w - (int)strlen(note) - 1, well.y, note, head);
    const tui_rect in = tui_rect_make(well.x, well.y + 1, well.w, well.h - 1);
    snprintf(note, sizeof(note), "Diagnostics: %s", DK_SECTION[sel].name);
    ls_tui_status_set(note, NULL);
    for (int i = 0; i < DK_NSECTION; i++) {
        const tui_rect line = tui_rect_make(in.x, in.y + i, in.w, i < in.h ? 1 : 0);
        s_dk_item[i] = line;
        if (!line.h) continue;
        const uint8_t band = ls_dui_line(sf, line, i == sel, true);
        tui_put_char(sf, line, in.x, line.y, i == sel ? '>' : ' ',
                     band ? band : TUI_ATTR(DK_HUE | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, line, in.x + 2, line.y, DK_SECTION[i].name,
                    band ? band : ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK)));
        if (DK_SECTION[i].key)
            tui_put_char(sf, line, in.x + in.w - 2, line.y, DK_SECTION[i].key,
                         band ? band : ls_ink(LS_INK_ACCEL, TUI_ATTR(DK_HUE | TUI_BRIGHT, TUI_BLACK)));
    }
    /* Under the list: what the keys do here, and the probe that is DIAG's own mark. */
    static const char *const HOW[] = {"Up/Down  section", "Alt+T    tools", "Alt+V    view", "Esc      overview"};
    int y = in.y + DK_NSECTION + 1;
    if (y + 5 < in.y + in.h && !ls_tui_compact()) {   /* the keys are under Help > Keys on the desk */
        for (int x = in.x; x < in.x + in.w; x++)
            tui_put_char(sf, in, x, y, '-', ls_ink(LS_INK_RULE, LS_ATTR_FAINT));
        y++;
        for (unsigned i = 0; i < sizeof(HOW) / sizeof(HOW[0]); i++)
            tui_put_str(sf, in, in.x + 1, y++, HOW[i], ls_ink(LS_INK_DIM, LS_ATTR_DIM));
    }
    static const char *const PROBE[] = {
        "   .---.         ",
        "  ( o o )--.     ",
        "   '---'   |  /\\ ",
        "     |     '-/  \\",
        "    =+=    probe ",
    };
    const int art = (int)(sizeof(PROBE) / sizeof(PROBE[0]));
    /* The probe on its own black glass in the list's corner: it keeps its
       inks in every scheme. */
    if (in.y + in.h - art - 2 > y + 1) {
        const tui_rect g = ls_dui_art(sf, tui_rect_make(in.x + 2, in.y + in.h - art - 1, 18, art));
        for (int i = 0; i < art; i++)
            tui_put_str(sf, g, g.x, g.y + i, PROBE[i],
                        TUI_ATTR(i < 2 ? (DK_HUE | TUI_BRIGHT) : i < 4 ? TUI_MAGENTA : TUI_WHITE, TUI_BLACK));
    }
    return tui_rect_make(area.x + DK_NAV_W, area.y + 1, area.w - DK_NAV_W, area.h - 1);
}
#else
static void dk_enter(void) {}
#endif

static void diag_options_open(void);

static void diag_options_done(int i)
{
    if (i < 4) {
        boot_log_set(false);
        page_key(LS_TK_CHAR, "tslp"[i]);
        return;
    }
    if (!s_boot_log) { boot_log_set(true); return; }
    if (ls_scr_bootlog.key(LS_TK_CHAR, 'o')) ls_picker_back(diag_options_open);
}

static void diag_options_open(void)
{
    ls_picker_open("OPTIONS", diag_options_done);
    ls_picker_add("TEST ALERT", NULL);
    ls_picker_add("CHECK SD", NULL);
    ls_picker_add("ERROR LOG", NULL);
    ls_picker_add("SEND REPORT", NULL);
    ls_picker_add("BOOT LOG", s_boot_log ? "Choose boot or save" : "Open page");
    if (s_boot_log) ls_picker_select(4);
}

static bool diag_nav(char ch)
{
    if (ch == 'j' || ch == 'J') { boot_log_set(!s_boot_log); return true; }
    if (ch != 'k' && ch != 'K') return false;
    diag_options_open();
    return true;
}

static void draw(tui_surface *sf, tui_rect area)
{
    hint_follow();
    if (ls_app_take_page(LS_APP_PAGE_BOOT_LOG)) boot_log_set(true);
    if (ls_report_sheet_active()) { ls_report_sheet_draw(sf, area); return; }
    const ls_btn_t pages[] = {
        {s_boot_log ? "DIAG" : "BOOT LOG", NULL, 'j', false, false},
        {.label = "OPTIONS", .key = 'k'},
    };
    s_page_nav = s_boot_log || s_detail == D_NONE;
#if LS_TUI_HAS_COMPACT
    s_dk_on = !s_boot_log && ls_tui_compact() && area.w >= 78 && area.h >= 20;
    if (s_dk_on) s_page_nav = false;
#endif
    if (s_page_nav) area = ls_btn_page_bar(sf, area, pages);
    if (s_boot_log) {
        snprintf(s_hint, sizeof(s_hint), "J diagnostics  K options  T choose boot  E next warning");
        ls_scr_bootlog.draw(sf, area);
        return;
    }
#if LS_TUI_HAS_COMPACT
    if (s_dk_on) {
        ls_dui_context_claim(dk_context);
        draw_page(sf, dk_draw(sf, area));
        ls_dui_popup_draw(sf, area, &s_dk_menu.pop);
        return;
    }
    s_dk_menu.pop.open = false;
#endif
    draw_page(sf, area);
}

static bool on_key(ls_tk_t key, char ch)
{
    if (ls_report_sheet_active()) return ls_report_sheet_key(key, ch);
    if (key == LS_TK_CHAR && !(ls_tui_input_mods() & (LS_IMOD_CTRL | LS_IMOD_ALT)) &&
        diag_nav(ch)) return true;
    if (s_boot_log) {
        if (key == LS_TK_ESC || key == LS_TK_BACKSPACE) { boot_log_set(false); return true; }
        return ls_scr_bootlog.key(key, ch);
    }
#if LS_TUI_HAS_COMPACT
    if (s_dk_on && dk_key(key, ch)) return true;
#endif
    return page_key(key, ch);
}

static bool on_touch(int col, int row)
{
    if (ls_report_sheet_active()) return ls_report_sheet_touch(col, row);
    if (s_page_nav) {
        const int hit = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
        if (hit >= 0) return diag_nav(hit == 0 ? 'j' : 'k');
    }
    if (s_boot_log) { ls_scr_bootlog.touch(col, row); return true; }
#if LS_TUI_HAS_COMPACT
    if (s_dk_on && dk_touch(col, row)) return true;
#endif
    return page_touch(col, row);
}

const ls_tui_screen_t ls_scr_diag = {
    .name = "DIAG",
    /* What the colours mean, said accurately. "RED is moving" read
       as "red while it is moving", and these counters are cumulative - red
       means it moved at some point, which is a different and more useful
       claim. The highlight is the one that means now. */
    .hint = s_hint,
    .enter = on_enter,
    .leave = diag_leave,
    .draw = draw,
    .key = on_key,
    .touch = on_touch,
    .wheel = true,
};
