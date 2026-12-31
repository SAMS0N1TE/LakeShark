/* Diagnostics: the numbers you want when something is wrong. */

#include "../../../../lakeshark/core/ls_mem_plain.h"
#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "ls_vitals.h"
#include "ls_sdcard.h"
#include "ls_crash.h"
#include <time.h>
#include "ls_tz.h"
#include "ls_errlog.h"
#include "ls_version.h"
#include "ls_safe_mode.h"
#include "../../ls_tui_touch.h"
#include "../../ls_deskui.h"
#include "../../ls_input_ev.h"
#include "../../ls_hills.h"
#include "../../ls_tui_ui.h"
#include "../../ls_key_face.h"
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
#include "../../ls_slide.h"
#include "scr_sq_kit.h"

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
        ? ls_tui_is_square() ? SQ_BRIGHT(TUI_WHITE) : ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, (uint8_t)(va & 0x0F)))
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
    D_P25,          /* a page of its own only on a square screen */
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
LS_PLAIN_STATIC(s_err_rec);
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
    snprintf(s_hint, sizeof(s_hint), "%s", ls_report_sheet_active() ? LS_REPORT_SHEET_HINT :
             ls_tui_is_square() ? "L errors  P report" : DIAG_HINT);   /* the blocks are tapped there */
}

static void on_enter(void)
{
    s_detail_us = 0;
    dk_enter();
    hint_follow();
    if (!s_sd_asked && ls_sdcard_mounted()) check_sd();      /* a card in use needs no question */
}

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
    "", "ENDPOINT", "MEMORY", "ALERTS", "RADIOS AND SENSORS", "ERROR LOG", "RECEIVER TRIAL", "P25 CHAIN",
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
    if (ls_tui_is_square()) return y + 1;       /* the trial is a key under the page */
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
    y += text_rows(sf,a,y,ls_tui_is_square()?4:2,LS_TEXT(t_scr_diag_save_baseline_wait_then, "Save baseline, wait, then compare. Receipt retains this pair until reset or a new baseline."),dim,false);
    if (ls_tui_is_square()) return;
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

static void sq_memory(tui_surface *sf, tui_rect a);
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
    if (ls_tui_is_square()) { sq_memory(sf, a); return; }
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
    if (!ls_tui_is_square()) row(sf, a, 12, "note", LS_TEXT(t_scr_diag_below_20_ms_the, "below 20 ms the LRA never starts"), dim);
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
                 gz.volts_only ? "%.2f V" : "%.2f V  %d mA", gz.millivolts / 1000.0, (int)gz.milliamps);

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

    if ((s_clear_armed && !ls_tui_is_square()) || s_clear_failed) {
        row(sf, a, last, "clear", s_clear_armed ? LS_KEYS("C again confirms; ESC cancels", "CLEAR again confirms")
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

/* ------------------------------------------------------ a square face -- */

/* The board part by part, two rows each: the mark and the word in its colour
   say how it does, and a tap opens what is known about it. */
static tui_rect s_sq_key[3], s_sq_parts;
static char s_sq_do[3];
static void sq_foot(tui_surface *sf, tui_rect a, int i, int count, char what, const char *label, const char *value, uint8_t hue)
{
    s_sq_do[i] = what;
    s_sq_key[i] = sq_footer_key(sf, a, i, count, label, value, hue, false);
}
/* A pool's last minutes, each sample a stem in the window's own scale. */
static void sq_trend(tui_surface *sf, tui_rect g, const ls_trend_t *t, uint8_t hue)
{
    const int n = ls_trend_len(t), w = g.w * 2, shown = n < w ? n : w, h = g.h * 4 - 1;
    if (n < 2) return;
    const int lo = ls_trend_min(t, shown), hi = ls_trend_max(t, shown);
    for (int i = 0; i < shown; i++) {
        const int y = hi > lo ? h - (ls_trend_at(t, i) - lo) * h / (hi - lo) : h / 2, was = i ? hi > lo ? h - (ls_trend_at(t, i - 1) - lo) * h / (hi - lo) : h / 2 : y;
        sq_stem(sf, g, w - 1 - i, y, was, SQ_BRIGHT(hue));
    }
}
static void sq_memory(tui_surface *sf, tui_rect a)
{
    static const struct { const char *name; const ls_trend_t *(*get)(void); uint8_t hue; uint16_t unit; } G[] = {
        {"INTERNAL", ls_vitals_internal, TUI_GREEN, 64}, {"LARGEST BLOCK", ls_vitals_largest, TUI_YELLOW, 64},
        {"DMA", ls_vitals_dma, TUI_CYAN, 64}, {"PSRAM", ls_vitals_psram, TUI_MAGENTA, 1024}};
    const int w = a.w - 4, each = (a.h - 6) / 4;
    for (int i = 0; i < 4 && each >= 3; i++) {
        const ls_trend_t *t = G[i].get();
        const int y = a.y + 6 + i * each, shown = ls_trend_len(t) < w * 2 ? ls_trend_len(t) : w * 2;
        char lo[24], hi[24], note[56] = "nothing sampled yet";
        if (shown > 1) {
            human_bytes(lo, sizeof(lo), (uint64_t)ls_trend_min(t, shown) * G[i].unit);
            human_bytes(hi, sizeof(hi), (uint64_t)ls_trend_max(t, shown) * G[i].unit);
            snprintf(note, sizeof(note), "%s to %s", lo, hi);
        }
        const tui_rect r = tui_rect_make(a.x + 2, y, w, each);
        sq_rule(sf, r, y, G[i].name, note, G[i].hue);
        sq_trend(sf, tui_rect_make(r.x, y + 1, w, each - 1), t, G[i].hue);
    }
}
static const char *sq_alerts(void)
{
    const bool ring = ls_notify_ring(), buzz = ls_notify_vibe() && ls_haptic_enabled();
    return ring && buzz ? "sound and buzz" : ring ? "sound only" : buzz ? "buzz only" : "all off";
}
static bool sq_detail_keys(tui_surface *sf, tui_rect a)
{
    char t[24];
    const int n = ls_errlog_count();
    memset(s_sq_key, 0, sizeof(s_sq_key));
    switch (s_detail) {
    case D_ERRORS:
        if (s_err_page < n) snprintf(t, sizeof(t), "%d of %d", s_err_page + 1, n); else snprintf(t, sizeof(t), "this run");
        sq_foot(sf, a, 0, 3, 'n', "NEXT", t, TUI_CYAN);
        snprintf(t, sizeof(t), "all %d", n);
        sq_foot(sf, a, 1, 3, 'c', "CLEAR", s_clear_armed ? "sure?" : t, s_clear_armed ? TUI_RED : TUI_YELLOW);
        sq_foot(sf, a, 2, 3, 'p', "REPORT", "to the team", TUI_MAGENTA);
        return true;
    case D_ENDPOINT: sq_foot(sf, a, 0, 1, 'T', "TRIAL", "before and after a change", TUI_CYAN); return true;
    case D_ALERTS:   sq_foot(sf, a, 0, 1, 't', "TEST ALERT", sq_alerts(), TUI_YELLOW); return true;
    case D_TRIAL:
        sq_foot(sf, a, 0, 3, 'b', "BEFORE", "keep now", TUI_GREEN);
        sq_foot(sf, a, 1, 3, 'c', "COMPARE", "with now", TUI_CYAN);
        sq_foot(sf, a, 2, 3, 'x', "RESET", "start over", TUI_YELLOW);
        return true;
    default: return false;
    }
}

/* The P25 chain, a row for each stage. */
static void p25_rows(tui_surface *sf, tui_rect right, uint8_t val, uint8_t good, uint8_t bad, uint8_t dim)
{
    char buf[48], b2[24];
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

    const bool square = ls_tui_is_square();
    if (square) sq_rule(sf, tui_rect_make(a.x + 1, a.y, a.w - 2, 1), a.y, DETAIL_TITLE[s_detail], NULL, TUI_CYAN);
    else tui_box(sf, a, DETAIL_TITLE[s_detail], frame);

    /* The page is drawn into the frame's interior, less the room BACK takes
       at the bottom, so a page can never reach under its own way out. */
    tui_rect body = tui_rect_make(a.x, a.y, a.w, a.h - 4);
    if (body.h < 6) body = a;
    if (square) body = tui_rect_make(a.x, a.y, a.w, a.h - (sq_detail_keys(sf, a) ? 4 : 1));

    switch (s_detail) {
    case D_ENDPOINT: detail_endpoint(sf, body, val, good, bad, dim); break;
    case D_MEMORY:   detail_memory(sf, body, val, good, bad, dim);   break;
    case D_ALERTS:   detail_alerts(sf, body, val, good, bad, dim);   break;
    case D_SENSORS:  detail_sensors(sf, body, val, good, bad, dim);  break;
    case D_ERRORS:   detail_errors(sf, body, val, good, bad, dim);   break;
    case D_TRIAL:    detail_trial(sf,body,val,dim); break;
    case D_P25:      p25_rows(sf, body, val, good, bad, dim); break;
    default: break;
    }

    if (square) return;
    int w = a.w - 4 < 24 ? a.w - 4 : 24;
    if (s_detail == D_ERRORS && (a.w - 8) / 3 < w) w = (a.w - 8) / 3;  /* NEXT goes beside it */
    tui_rect b = tui_rect_make(a.x + 2, a.y + a.h - 4, w, 3);
    if (w > 8 && b.y > a.y + 1) {
        ls_panel_box(sf, b, NULL, TUI_CYAN | TUI_BRIGHT);
        ls_fill_dither(sf, tui_rect_make(b.x + 1, b.y + 1, b.w - 2, b.h - 2),
                       LS_DITHER_LIGHT, TUI_CYAN);
        const char *label = LS_KEYS("ESC  BACK", "BACK");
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
        const char *label = LS_KEYS("N  NEXT", "NEXT");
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
        const char *label = s_clear_armed ? LS_KEYS("C CONFIRM", "CONFIRM") : LS_KEYS("C  CLEAR", "CLEAR");
        tui_put_str(sf, cb, cb.x + (cb.w - (int)strlen(label)) / 2, cb.y + 1, label,
                    s_clear_armed ? val : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        s_clear_hit = cb;
    }
}

#define SQ_PARTS 11
static const char SQ_OPENS[SQ_PARTS + 1] = "mePrrrrsaqj";
static void sq_part(tui_surface *sf, tui_rect r, int i, const char *name, const char *value, uint8_t hue, const char *more)
{
    const int y = r.y + i * 2;
    for (int k = 0; k < 2; k++) tui_put_char(sf, r, r.x, y + k, '|', hue ? SQ_BRIGHT(hue) : LS_ATTR_FAINT);
    tui_put_str(sf, r, r.x + 2, y, name, SQ_INK(TUI_CYAN));
    tui_put_str(sf, r, r.x + 12, y, value, hue ? SQ_BRIGHT(hue) : LS_ATTR_DIM);
    tui_put_str(sf, r, r.x + 12, y + 1, more, LS_ATTR_DIM);
}
static void sq_overview(tui_surface *sf, tui_rect a)
{
    enum { OK = TUI_GREEN, WARN = TUI_YELLOW, BAD = TUI_RED };
    char v[64], m[64], b[24];
    int i = 0;
    const tui_rect r = s_sq_parts = tui_rect_make(a.x + 1, a.y, a.w - 2, SQ_PARTS * 2);

    const size_t heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    human_bytes(b, sizeof(b), heap);
    snprintf(v, sizeof(v), "%s free", b);
    human_bytes(b, sizeof(b), ls_vitals_internal_low());
    snprintf(m, sizeof(m), "lowest %s", b);
    sq_part(sf, r, i++, "MEMORY", v, heap < 32 * 1024 ? BAD : heap < 64 * 1024 ? WARN : OK, m);
    sq_trend(sf, tui_rect_make(r.x + 30, r.y, r.w - 31, 2), ls_vitals_internal(), TUI_GREEN);

    EXT_RAM_BSS_ATTR static radio_health_snapshot_t rh;
    memset(&rh, 0, sizeof(rh));
    const char *who = ls_tui_radio_claimed();
    snprintf(m, sizeof(m), "%.30s", who && *who ? who : "no app is using it");
    if (diag_radio_health(&rh)) {
        const bool bad = rh.state == RH_FAILED || rh.state == RH_STALLED;
        const char *state = radio_health_state_name(rh.state);
        human_bytes(b, sizeof(b), rh.bytes_per_second);
        snprintf(v, sizeof(v), "%.12s, %s a second", state ? state : "?", b);
        snprintf(m, sizeof(m), "%.14s, %u recoveries", rh.endpoint_id, (unsigned)rh.recoveries);
        sq_part(sf, r, i++, "RECEIVER", v, bad ? BAD : rh.state == RH_OK ? OK : WARN, m);
    } else {
        bool present = false;
        for (size_t k = 0; k < ls_radio_endpoint_count() && !present; k++)
            present = ls_radio_endpoint_info(k, &s_endpoint) == LS_RADIO_OK && s_endpoint.present;
        sq_part(sf, r, i++, "RECEIVER", present ? "plugged in, resting" : "none plugged in", present ? WARN : 0, m);
    }

    EXT_RAM_BSS_ATTR static p25_health_snapshot_t ph;
    memset(&ph, 0, sizeof(ph));
    m[0] = 0;
    if (p25_health_read(&ph)) {
        const bool live = p25_health_running() && (uint32_t)(esp_timer_get_time() / 1000) - ph.captured_ms < 3000;
        snprintf(m, sizeof(m), "%u frames good, %u bad", (unsigned)ph.nid_valid, (unsigned)ph.nid_invalid);
        sq_part(sf, r, i++, "P25", live ? "running" : p25_health_running() ? "stalled" : "stopped", live ? OK : p25_health_running() ? BAD : 0, m);
    } else sq_part(sf, r, i++, "P25", p25_health_running() ? "starting" : "not running", p25_health_running() ? WARN : 0, m);

    ls_mesh_stats_t ms;
    memset(&ms, 0, sizeof(ms));
    ls_mesh_get_stats(&ms);
    const bool lora = ls_lora_present();
    if (ms.running) snprintf(m, sizeof(m), "%lu heard, %lu bad, %lu sent", (unsigned long)ms.rx_packets, (unsigned long)ms.rx_bad, (unsigned long)ms.tx_packets);
    else snprintf(m, sizeof(m), "%.28s", lora ? ls_rsel_name(LS_RSEL_LORA) : "");
    sq_part(sf, r, i++, "LORA", !lora ? "not fitted" : ls_mesh_radio_wanted() || ls_mesh_radio_bg() ? "an app has it" : ms.running ? "mesh is on" : "resting",
            lora ? OK : 0, m);

    EXT_RAM_BSS_ATTR static ls_gps_state_t g;
    ls_gps_get(&g);
    snprintf(v, sizeof(v), "%s, %u of %u satellites", g.fix ? "fix" : g.alive ? "searching" : "silent", (unsigned)g.sats_used, (unsigned)g.sats_visible);
    snprintf(m, sizeof(m), "%lu lines good, %lu bad", (unsigned long)g.sentences, (unsigned long)g.checksum_errors);
    if (ls_gps_running()) sq_part(sf, r, i++, "GPS", v, g.fix ? OK : g.alive ? WARN : BAD, m);
    else sq_part(sf, r, i++, "GPS", "not reading", 0, "");

    static const char *const POSE[] = {"lying flat", "held upright", "held upside down", "on its side", "on its other side"};
    const ls_imu_pose_t pose = ls_imu_pose();
    const bool imu = ls_imu_present();
    ls_imu_sample_t is;
    v[0] = 0;                      /* "flat" reaches a long way: say how far off it is */
    if (imu && pose == LS_IMU_FLAT && ls_imu_read(&is)) {
        const float tilt = atan2f(hypotf(is.ax, is.ay), fabsf(is.az)) * 57.29578f;
        if (tilt > 5) snprintf(v, sizeof(v), "tilted %.0f degrees", tilt);
    }
    sq_part(sf, r, i++, "MOTION", imu ? "answering" : "not fitted", imu ? OK : 0, v[0] ? v : imu && (unsigned)pose < 5 ? POSE[pose] : "");

    ls_gauge_t gz;
    if (!ls_gauge_get(&gz) || !gz.millivolts) sq_part(sf, r, i++, "BATTERY", "no gauge", 0, "");
    else {
        snprintf(v, sizeof(v), "%u%%, %.2f V", (unsigned)gz.percent, gz.millivolts / 1000.0);
        if (gz.volts_only && gz.milliamps) snprintf(m, sizeof(m), "%s", gz.milliamps < 0 ? "running from it" : "charging");
        else if (gz.milliamps) snprintf(m, sizeof(m), "%d mA", (int)gz.milliamps); else snprintf(m, sizeof(m), "running from USB");
        sq_part(sf, r, i++, "BATTERY", v, gz.millivolts < 3400 ? BAD : gz.millivolts < 3700 ? WARN : OK, m);
    }

    m[0] = 0;
    if (__atomic_load_n(&s_sd_busy, __ATOMIC_ACQUIRE)) sq_part(sf, r, i++, "SD CARD", "checking", WARN, m);
    else if (!s_sd_asked) sq_part(sf, r, i++, "SD CARD", ls_sdcard_mounted() ? "in" : "none in", ls_sdcard_mounted() ? OK : 0, ls_sdcard_mounted() ? "not checked yet" : "");
    else if (s_sd_answer == ESP_OK) {
        human_bytes(b, sizeof(b), s_sd_free);
        snprintf(v, sizeof(v), "good, %s free", b);
        human_bytes(b, sizeof(b), s_sd_total);
        snprintf(m, sizeof(m), "of %s, checked %lu s ago", b, (unsigned long)((esp_timer_get_time() - s_sd_us) / 1000000));
        sq_part(sf, r, i++, "SD CARD", v, s_sd_total && s_sd_free * 20 < s_sd_total ? WARN : OK, m);
    } else {
        snprintf(m, sizeof(m), "%.30s", esp_err_to_name(s_sd_answer));
        sq_part(sf, r, i++, "SD CARD", s_sd_answer == ESP_ERR_NOT_SUPPORTED ? "no slot" : s_sd_answer == ESP_FAIL && s_sd_from_mount ? "not FAT32 or exFAT" : "did not answer", BAD, m);
    }

    const char *al = sq_alerts();
    sq_part(sf, r, i++, "ALERTS", al, strcmp(al, "all off") ? OK : 0, ls_haptic_present() ? "motor fitted" : "no motor");

    uint32_t us = 0, reads = 0, taps = 0;
    int cells = 0, tc = -1, tr = -1;
    ls_tui_last_cost(&us, &cells);
    ls_tui_touch_stats(&reads, &taps, &tc, &tr);
    snprintf(v, sizeof(v), "%d cells in %.1f ms", cells, us / 1000.0);
    snprintf(m, sizeof(m), "%lu taps, last at %d,%d", (unsigned long)taps, tc, tr);
    sq_part(sf, r, i++, "SCREEN", v, us > 8000 ? BAD : us > 4000 ? WARN : OK, m);

    const ls_safe_boot_t *sb = ls_safe_boot_result();
    ls_version_info_t ver;
    ls_version_get(&ver);
    snprintf(v, sizeof(v), "%.22s%s", sb ? ls_safe_reset_name(sb->reset) : "started", sb && sb->safe ? ", SAFE MODE" : "");
    snprintf(m, sizeof(m), "%.29s", ver.version ? ver.version : "?");
    sq_part(sf, r, i++, "THIS BOOT", v, !sb ? 0 : sb->safe || sb->reset_class == LS_SAFE_CLASS_FAULT ? BAD : sb->reset_class == LS_SAFE_CLASS_POWER ? WARN : OK, m);

    const int n = ls_errlog_count();
    const ls_errlog_rec_t *last = ls_errlog_newest();
    const bool crash = ls_report_offer_pending();
    memset(s_sq_key, 0, sizeof(s_sq_key));
    snprintf(v, sizeof(v), n ? "%d: %.17s" : "none saved", n, last ? last->reason : "?");
    sq_foot(sf, a, 0, 2, 'l', "ERRORS", v, n ? TUI_RED : TUI_GREEN);
    sq_foot(sf, a, 1, 2, 'p', "SEND REPORT", crash ? "after a crash" : "to the team", crash ? TUI_YELLOW : TUI_MAGENTA);
}
static bool diag_nav(char ch);
static bool sq_touch(int col, int row)
{
    char what = 0;
    for (int i = 0; i < 3 && !what; i++) if (hit(s_sq_key[i], col, row)) what = s_sq_do[i];
    if (!what && s_detail == D_NONE && hit(s_sq_parts, col, row)) what = SQ_OPENS[(row - s_sq_parts.y) / 2];
    if (what == 'P' || what == 'T') { s_detail = what == 'P' ? D_P25 : D_TRIAL; s_detail_us = 0; }
    else if (what == 'j') diag_nav('j');
    else if (what == 'c' && s_detail == D_ERRORS) err_clear();
    else if (what && what != 'q') page_key(LS_TK_CHAR, what);
    return true;
}
/* Sideways: the next part's page, the next saved error, or the boot log. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!dx || ls_report_sheet_active()) return false;
    if (s_boot_log) return ls_scr_bootlog.swipe(dx, dy, col, row);
    if (s_detail == D_NONE) return dx < 0 && diag_nav('j');
    if (s_detail == D_ERRORS) { err_step(dx < 0 ? 1 : -1); return true; }
    static const uint8_t RING[] = {D_MEMORY, D_ENDPOINT, D_P25, D_SENSORS, D_ALERTS};
    int at = 0;
    for (int i = 0; i < 5; i++) if (RING[i] == s_detail || (s_detail == D_TRIAL && RING[i] == D_ENDPOINT)) at = i;
    s_detail = (diag_detail_t)RING[(at + (dx < 0 ? 1 : 4)) % 5];
    s_detail_us = 0;
    return true;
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
            const char *label = LS_KEYS("T  TEST ALERT", "TEST ALERT");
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
            const char *label = LS_KEYS("S  CHECK SD", "CHECK SD");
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
                         gz.volts_only ? "%.2f V" : "%.2f V  %d mA", gz.millivolts / 1000.0, (int)gz.milliamps);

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
            tui_put_str(sf, entry, entry.x + 2, entry.y + 1, LS_KEYS("R  SENSORS", "SENSORS"), val);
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

    p25_rows(sf, right, val, good, bad, dim);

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
            row(sf, right, desk ? 23 : ry + 1, desk ? "report" : "P REPORT", crash ? "send the restart report" : desk ? "send this to the team..." : "send this to the team", crash ? bad : val);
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

/* -------------------------------------------------- the board, drawn -- */

/* The handheld's page is a drawing of the board: the processor with its
   memory in the middle, a box for each part wired to it in the colour of how
   that part is doing. A tap on a part opens its page under (or beside) the
   drawing, which stays. Below it: free memory over time, what is receiving,
   the restarts on record, this screen. */
typedef struct {
    const char *name;
    char    a[20], b[20];
    uint8_t hue;                 /* 0: not there, or not running */
    uint8_t opens;               /* the page a tap opens         */
    int8_t  level;               /* 0..100 as a bar for line b, -1 none */
} part_t;
enum { P_LORA, P_GPS, P_MOTION, P_MOTOR, P_BATTERY, P_USB, P_CARD, P_SCREEN, P__COUNT };
static EXT_RAM_BSS_ATTR part_t s_part[P__COUNT];
static EXT_RAM_BSS_ATTR tui_rect s_part_hit[P__COUNT];
static tui_rect s_mem_hit;

static part_t *part(int i, const char *name, uint8_t hue, uint8_t opens)
{
    part_t *p = &s_part[i];
    *p = (part_t){ .name = name, .hue = hue, .opens = opens, .level = -1 };
    return p;
}
static void parts_read(void)
{
    part_t *p = part(P_LORA, "LORA", ls_lora_present() ? TUI_GREEN : 0, D_SENSORS);
    if (p->hue) {
        snprintf(p->a, sizeof(p->a), "%s", ls_rsel_name(LS_RSEL_LORA));
        snprintf(p->b, sizeof(p->b), "%s", ls_mesh_radio_wanted() || ls_mesh_radio_bg() ? "in use" : ls_mesh_running() ? "mesh" : "idle");
    } else snprintf(p->a, sizeof(p->a), "not fitted");

    EXT_RAM_BSS_ATTR static ls_gps_state_t g;
    ls_gps_get(&g);
    const bool gps = ls_gps_running();
    p = part(P_GPS, "GPS", !gps ? 0 : g.fix ? TUI_GREEN : g.alive ? TUI_YELLOW : TUI_RED, D_SENSORS);
    snprintf(p->a, sizeof(p->a), "%s", !gps ? "off" : g.fix ? "fix" : g.alive ? "searching" : "silent");
    if (gps) snprintf(p->b, sizeof(p->b), "%u of %u sats", (unsigned)g.sats_used, (unsigned)g.sats_visible);

    static const char *const POSE[] = { "flat", "upright", "upside down", "sideways", "sideways" };
    const ls_imu_pose_t pose = ls_imu_pose();
    p = part(P_MOTION, "MOTION", ls_imu_present() ? TUI_GREEN : 0, D_SENSORS);
    snprintf(p->a, sizeof(p->a), "%s", !p->hue ? "not fitted" : pose <= LS_IMU_RIGHT ? POSE[pose] : "?");

    const bool vibe = ls_notify_vibe() && ls_haptic_enabled();
    p = part(P_MOTOR, "ALERTS", ls_notify_ring() || vibe ? TUI_GREEN : 0, D_ALERTS);
    snprintf(p->a, sizeof(p->a), "sound %s", ls_notify_ring() ? "on" : "off");
    snprintf(p->b, sizeof(p->b), "%s", !ls_haptic_present() ? "no motor" : vibe ? "vibrate on" : "vibrate off");
    if (ls_haptic_present() && s_hw_read && s_hw.lra_ohms < 1.0f) { p->hue = TUI_RED; snprintf(p->b, sizeof(p->b), "motor fault"); }

    ls_gauge_t z = {0};
    const bool gauge = ls_gauge_get(&z) && z.millivolts;
    p = part(P_BATTERY, "BATTERY", !gauge ? 0 : z.millivolts < 3400 ? TUI_RED : z.millivolts < 3700 ? TUI_YELLOW : TUI_GREEN, D_SENSORS);
    if (gauge) {
        snprintf(p->a, sizeof(p->a), !z.milliamps ? "%.2fV on USB" : z.volts_only ? "%.2fV" : "%.2fV %dmA", z.millivolts / 1000.0, (int)z.milliamps);
        p->level = (int8_t)z.percent;
    } else snprintf(p->a, sizeof(p->a), "no reading");

    const bool hackrf = strcmp(sdr_endpoint(), LS_RADIO_ENDPOINT_HACKRF_USB) == 0;
    const ls_usba_row_t u = ls_usba_row(!ls_profile_usb_host || ls_profile_usb_host(), z.millivolts, z.milliamps, s_endpoint.present, hackrf);
    p = part(P_USB, "USB-A", s_endpoint.present ? TUI_GREEN : u.tone == LS_USBA_BAD ? TUI_YELLOW : 0, D_ENDPOINT);
    snprintf(p->a, sizeof(p->a), "%s", s_endpoint.present ? hackrf ? "HackRF" : "RTL-SDR" : "empty");
    snprintf(p->b, sizeof(p->b), "%s", u.tone == LS_USBA_BAD ? "needs USB-C" : ls_profile_usb_host && !ls_profile_usb_host() ? "port off" : "5 V");

    p = part(P_CARD, "CARD", 0, 0);
    char n[24];
    if (__atomic_load_n(&s_sd_busy, __ATOMIC_ACQUIRE)) { p->hue = TUI_YELLOW; snprintf(p->a, sizeof(p->a), "reading"); }
    else if (!s_sd_asked) snprintf(p->a, sizeof(p->a), "%s", ls_sdcard_mounted() ? "in" : "none in");
    else if (s_sd_answer == ESP_OK) {
        human_bytes(n, sizeof(n), s_sd_free);
        p->hue = s_sd_total && s_sd_free * 20 < s_sd_total ? TUI_YELLOW : TUI_GREEN;
        snprintf(p->a, sizeof(p->a), "%.9s free", n);
        if (s_sd_total) p->level = (int8_t)(100 - s_sd_free * 100 / s_sd_total);
    } else {
        p->hue = s_sd_answer == ESP_ERR_NOT_SUPPORTED ? 0 : TUI_RED;
        snprintf(p->a, sizeof(p->a), "%s", p->hue ? "not readable" : "no slot");
        if (p->hue) snprintf(p->b, sizeof(p->b), "%.18s", s_sd_answer == ESP_FAIL && s_sd_from_mount ? "not FAT/exFAT" : esp_err_to_name(s_sd_answer));
    }

    uint32_t us = 0, reads = 0, taps = 0;
    int cells = 0, tc, tr;
    ls_tui_last_cost(&us, &cells);
    ls_tui_touch_stats(&reads, &taps, &tc, &tr);
    p = part(P_SCREEN, "SCREEN", us > 8000 ? TUI_RED : us > 4000 ? TUI_YELLOW : TUI_GREEN, 0);
    snprintf(p->a, sizeof(p->a), "%.1f ms", us / 1000.0);
    snprintf(p->b, sizeof(p->b), "%lu taps", (unsigned long)taps);
}

static void meter(tui_surface *sf, tui_rect in, int x, int y, int w, int pct, uint8_t hue)
{
    for (int i = 0; i < w; i++)
        tui_put_char(sf, in, x + i, y, i * 100 < pct * w ? '=' : '.', i * 100 < pct * w ? ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)) : LS_ATTR_FAINT);
}

static void draw_parts(tui_surface *sf, tui_rect a)
{
    static const uint8_t SIDE[2][4] = { { P_LORA, P_GPS, P_MOTION, P_MOTOR }, { P_BATTERY, P_USB, P_CARD, P_SCREEN } };
    char t[40], n[24];
    for (int i = 0; i < P__COUNT; i++) s_part_hit[i].h = 0;
    s_mem_hit.h = 0;
    int off = 0;
    for (int i = 0; i < P__COUNT; i++) off += s_part[i].hue == TUI_RED;
    const size_t in_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), in_big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    const uint8_t mem = in_free < 32 * 1024 || in_big < 16 * 1024 ? TUI_RED : in_free < 64 * 1024 ? TUI_YELLOW : TUI_GREEN;
    off += mem == TUI_RED;
    ls_panel_box(sf, a, "BOARD", TUI_CYAN);
    snprintf(t, sizeof(t), off ? " %d in trouble " : " all well ", off);
    tui_put_str(sf, a, a.x + a.w - 2 - (int)strlen(t), a.y, t, ls_ink_hue(TUI_ATTR((off ? TUI_RED : TUI_GREEN) | TUI_BRIGHT, TUI_BLACK)));

    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    const bool middle = in.w >= 42;
    const int cw = middle ? (in.w >= 54 ? 18 : 14) : (in.w - 1) / 2, rows = in.h / 4 < 4 ? in.h / 4 : 4;
    for (int side = 0; side < 2; side++) for (int k = 0; k < rows; k++) {
        const int i = SIDE[side][k];
        const part_t *p = &s_part[i];
        const uint8_t ink = p->hue ? ls_ink_hue(TUI_ATTR(p->hue | TUI_BRIGHT, TUI_BLACK)) : LS_ATTR_FAINT;
        const tui_rect c = tui_rect_make(side ? in.x + in.w - cw : in.x, in.y + k * 4, cw, 4), ci = tui_rect_make(c.x + 1, c.y + 1, cw - 2, 2);
        tui_box(sf, c, NULL, p->hue ? TUI_ATTR(p->hue, TUI_BLACK) : LS_ATTR_FAINT);
        tui_put_str(sf, c, c.x + 1, c.y, p->name, ink);
        if (i == P_CARD && cw >= 13 && s_sd_asked && !__atomic_load_n(&s_sd_busy, __ATOMIC_ACQUIRE)) {   /* an answer from then, not from now */
            const unsigned long s = (unsigned long)((esp_timer_get_time() - s_sd_us) / 1000000);
            snprintf(t, sizeof(t), "%lu%c ago", s < 100 ? s : s < 6000 ? s / 60 : s / 3600, s < 100 ? 's' : s < 6000 ? 'm' : 'h');
            tui_put_str(sf, c, c.x + cw - 1 - (int)strlen(t), c.y, t, LS_ATTR_DIM);
        }
        tui_put_str(sf, ci, ci.x, ci.y, p->a, p->hue ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
        if (p->level >= 0) meter(sf, ci, ci.x, ci.y + 1, ci.w, p->level, p->hue);
        else tui_put_str(sf, ci, ci.x, ci.y + 1, p->b, LS_ATTR_DIM);
        if (middle) for (int x = 0; x < 2; x++)
            tui_put_char(sf, in, side ? c.x - 1 - x : c.x + cw + x, c.y + 1, p->hue ? '=' : '.', ink);
        s_part_hit[i] = c;
    }
    if (!middle) return;
    const tui_rect m = tui_rect_make(in.x + cw + 2, in.y, in.w - 2 * cw - 4, rows * 4), mi = tui_rect_make(m.x + 1, m.y + 1, m.w - 2, m.h - 2);
    tui_box(sf, m, NULL, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    tui_put_str(sf, m, m.x + 1, m.y, "ESP32-P4", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    const uint32_t up = (uint32_t)(esp_timer_get_time() / 60000000);
    int y = mi.y;
    snprintf(t, sizeof(t), up >= 60 ? "up %lu h %lu m" : "up %lu%.0lu min", (unsigned long)(up >= 60 ? up / 60 : up), (unsigned long)(up >= 60 ? up % 60 : 0));
    tui_put_str(sf, mi, mi.x, y, t, LS_ATTR_DIM);
    const struct { const char *name; size_t have, all; uint8_t hue; } M[] = {
        { "INTERNAL", in_free, heap_caps_get_total_size(MALLOC_CAP_INTERNAL), mem },
        { "LARGEST", in_big, in_free, in_big < 16 * 1024 ? TUI_RED : TUI_GREEN },
        { "OUTSIDE", heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_total_size(MALLOC_CAP_SPIRAM), TUI_GREEN },
    };
    y += rows > 3 ? 2 : 1;
    for (unsigned i = 0; i < 3 && y + 2 < mi.y + mi.h; i++, y += rows > 3 ? 4 : 3) {
        human_bytes(n, sizeof(n) - 5, M[i].have);
        if (i != 1) strcat(n, " free");
        tui_put_str(sf, mi, mi.x, y, M[i].name, TUI_ATTR(TUI_CYAN, TUI_BLACK));
        tui_put_str(sf, mi, mi.x, y + 1, n, ls_ink_hue(TUI_ATTR(M[i].hue | TUI_BRIGHT, TUI_BLACK)));
        meter(sf, mi, mi.x, y + 2, mi.w, M[i].all ? (int)((uint64_t)M[i].have * 100 / M[i].all) : 0, M[i].hue);
    }
    s_mem_hit = m;
}

/* Free memory over the time watched, newest at the right, from nothing up. */
static void draw_free(tui_surface *sf, tui_rect a)
{
    EXT_RAM_BSS_ATTR static float v[LS_TREND_MAX];
    const ls_trend_t *t = ls_vitals_internal();
    const int n = ls_trend_len(t);
    char low[24], s[64];
    float top = 1;
    for (int i = 0; i < n; i++) { v[i] = ls_trend_at(t, n - 1 - i); if (v[i] > top) top = v[i]; }
    ls_panel_box(sf, a, "FREE MEMORY", TUI_GREEN);
    const uint32_t watched = ls_vitals_watched_s(), least = ls_vitals_internal_low();
    human_bytes(low, sizeof(low), least);
    if (least) {
        snprintf(s, sizeof(s), " least %s ", low);
        tui_put_str(sf, a, a.x + a.w - 2 - (int)strlen(s), a.y, s, ls_ink_hue(TUI_ATTR((least < 16 * 1024 ? TUI_RED : TUI_WHITE) | TUI_BRIGHT, TUI_BLACK)));
    }
    const tui_rect in = tui_rect_make(a.x + 2, a.y + 1, a.w - 4, a.h - 2);
    ls_hills(sf, in, v, NULL, n, 0, top * 1.1f, ls_ink_hue(TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
    if (n > 1) {
        snprintf(s, sizeof(s), watched < 120 ? " %lu s " : " %lu min ", (unsigned long)(watched < 120 ? watched : watched / 60));
        tui_put_str(sf, a, a.x + 2, a.y + a.h - 1, s, LS_ATTR_DIM);
    }
    s_band[D_MEMORY] = a;
}

/* What brought the board down before, newest first, and how it came up now. */
static void draw_restarts(tui_surface *sf, tui_rect a)
{
    const int n = ls_errlog_count();
    char t[80];
    ls_panel_box(sf, a, "RESTARTS", n ? TUI_RED : TUI_GREEN);
    const tui_rect in = tui_rect_make(a.x + 2, a.y + 1, a.w - 4, a.h - 2);
    const ls_safe_boot_t *sb = ls_safe_boot_result();
    int y = in.y;
    if (sb) {
        const char *why = ls_safe_reset_name(sb->reset);
        const uint8_t hue = sb->safe || sb->reset_class == LS_SAFE_CLASS_FAULT ? TUI_RED : sb->reset_class == LS_SAFE_CLASS_POWER ? TUI_YELLOW : TUI_GREEN;
        tui_put_str(sf, in, in.x, y, "this time", LS_ATTR_DIM);
        snprintf(t, sizeof(t), "%s%s", why ? why : "?", sb->safe ? "  IN SAFE MODE" : "");
        tui_put_str(sf, in, in.x + 13, y++, t, ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)));
    }
    EXT_RAM_BSS_ATTR static ls_errlog_rec_t rec;
    LS_PLAIN_STATIC(rec);
    for (int i = 0; i < n && y < in.y + in.h; i++, y++) {
        if (!ls_errlog_get(i, &rec)) break;
        char when[32];
        struct tm at;
        if (rec.wall > 0 && ls_tz_local((time_t)rec.wall, &at))
            strftime(when, sizeof(when), "%m-%d %H:%M", &at);        /* the zone the clock shows */
        else
            ls_errlog_when(&rec, when, sizeof(when));
        tui_put_str(sf, in, in.x, y, when, LS_ATTR_DIM);
        tui_put_str(sf, in, in.x + 13, y, rec.reason, ls_ink_hue(TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
    }
    if (!n) tui_put_str(sf, in, in.x, y, "nothing on record", LS_ATTR_DIM);
    s_err_hit = a;
}

/* What each step of the start took from internal memory, as it was measured. */
static int start_steps(void) { const int n = ls_vitals_mark_count(); return n > 1 ? n - 1 : 0; }
static void draw_start(tui_surface *sf, tui_rect a)
{
    const int n = ls_vitals_mark_count();
    ls_vitals_mark_t was, is;
    uint32_t top = 1;
    char b[24];
    for (int i = 1; i < n; i++)
        if (ls_vitals_mark_at(i - 1, &was) && ls_vitals_mark_at(i, &is) && was.internal > is.internal + top) top = was.internal - is.internal;
    ls_panel_box(sf, a, "TAKEN AT START", TUI_BLUE);
    const tui_rect in = tui_rect_make(a.x + 2, a.y + 1, a.w - 4, a.h - 2);
    for (int i = 1; i < n && i <= in.h; i++) {
        if (!ls_vitals_mark_at(i - 1, &was) || !ls_vitals_mark_at(i, &is)) break;
        const bool took = was.internal > is.internal;
        const uint32_t d = took ? was.internal - is.internal : is.internal - was.internal;
        const uint8_t hue = !took ? TUI_GREEN : d * 2 > top ? TUI_YELLOW : TUI_CYAN;
        const int room = in.w - 24, len = (int)((uint64_t)d * room / top);
        human_bytes(b, sizeof(b), d);
        tui_put_str(sf, in, in.x, in.y + i - 1, is.name, LS_ATTR_DIM);
        if (d) tui_hline(sf, in, in.x + 14, in.y + i - 1, len < 1 ? 1 : len > room ? room : len, '=', ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)));
        tui_put_str(sf, in, in.x + in.w - (int)strlen(b), in.y + i - 1, b, ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)));
    }
}

/* The P25 decoder's last report. Only a report under 3 s old of a decoder that
   runs is in the colours of how it does; a stalled or stopped one keeps its
   figures, dim, with their age. */
typedef struct { bool run, have; p25_health_snapshot_t h; } p25_seen_t;
static bool p25_seen(p25_seen_t *p)
{
    memset(p, 0, sizeof(*p));
    p->run = p25_health_running();
    p->have = p25_health_read(&p->h);
    return p->run || p->have;
}
static int ph_rows(const p25_seen_t *p) { return !p->have ? 1 : p->h.cpu_valid ? 6 : 5; }

static void draw_receiver(tui_surface *sf, tui_rect a, const radio_health_snapshot_t *rh, const p25_seen_t *p)
{
    const uint8_t good = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)), bad = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    char b[24];
    ls_panel_box(sf, a, !p ? "RECEIVER" : rh ? "RECEIVER AND P25" : "P25", TUI_MAGENTA);
    int y = 1;
    if (rh) y = radio_health_rows(sf, a, y, rh, !p);
    if (!p) return;
    if (!p->have) { row(sf, a, y, "decoder", "running, nothing in yet", LS_ATTR_DIM); return; }
    const p25_health_snapshot_t *ph = &p->h;
    const uint32_t age = (uint32_t)(esp_timer_get_time() / 1000) - ph->captured_ms;
    const bool live = p->run && age < 3000;
#define P25_INK(x) (live ? (x) : LS_ATTR_DIM)
    rowf(sf, a, y++, "decoder", live ? good : p->run ? bad : LS_ATTR_DIM, "%s, %lu s ago", live ? "running" : p->run ? "stalled" : "stopped", (unsigned long)(age / 1000));
    rowf(sf, a, y++, "frames", P25_INK(ph->nid_invalid > ph->nid_valid ? bad : good), "%u ok  %u bad  %s", (unsigned)(ph->nid_valid + ph->tsbk_valid), (unsigned)(ph->nid_invalid + ph->tsbk_invalid), ph->effective_demod);
    rowf(sf, a, y++, "buffer", P25_INK(ph->ring_size && ph->ring_fill * 4 > ph->ring_size * 3 ? bad : good), "%u of %u", (unsigned)ph->ring_fill, (unsigned)ph->ring_size);
    human_bytes(b, sizeof(b), ph->usb_dropped_bytes);
    if (y < a.h - 1) rowf(sf, a, y++, "lost", P25_INK(count_attr(ph->usb_read_errors + (uint32_t)ph->usb_dropped_bytes)), "%s  %u read errors", b, (unsigned)ph->usb_read_errors);
    if (y < a.h - 1) rowf(sf, a, y++, "audio", P25_INK(count_attr(ph->audio_drops + ph->audio_underruns)), "%u drop  %u under", (unsigned)ph->audio_drops, (unsigned)ph->audio_underruns);
    if (ph->cpu_valid && y < a.h - 1) rowf(sf, a, y++, "cores", P25_INK(ph->cpu_core0_pct > 90 || ph->cpu_core1_pct > 90 ? bad : good), "%u %%  %u %%", (unsigned)ph->cpu_core0_pct, (unsigned)ph->cpu_core1_pct);
#undef P25_INK
}

static void draw_about(tui_surface *sf, tui_rect a)
{
    const uint8_t val = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)), good = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    ls_version_info_t v;
    ls_version_get(&v);
    ls_panel_box(sf, a, v.board ? v.board : "FIRMWARE", TUI_BLUE);
    rowf(sf, a, 1, "firmware", ls_version_is_dirty(v.version) ? val : good, "%s", v.version ? v.version : "?");
    uint32_t us = 0, reads = 0, taps = 0;
    int cells = 0, tc = -1, tr = -1;
    ls_tui_last_cost(&us, &cells);
    ls_tui_touch_stats(&reads, &taps, &tc, &tr);
    rowf(sf, a, 2, "last frame", us > 4000 ? val : good, "%u cells  %u us", (unsigned)cells, (unsigned)us);
    rowf(sf, a, 3, "rebuild", ls_tui_rebuild_ms() > 200 ? val : good, "%u turns  last %u ms", (unsigned)ls_tui_rebuild_count(), (unsigned)ls_tui_rebuild_ms());
    rowf(sf, a, 4, "touch", taps ? good : val, taps ? "%lu reads  %lu taps  last %d,%d" : "%lu reads  no taps yet", (unsigned long)reads, (unsigned long)taps, tc, tr);
}

static void draw_board(tui_surface *sf, tui_rect area)
{
    for (int i = 0; i < D__COUNT; i++) s_band[i].h = 0;
    s_test_hit.h = s_sd_hit.h = s_err_hit.h = s_rep_hit.h = s_back_hit.h = 0;
    parts_read();
    const bool beside = area.w >= 76;
    const int room = beside && s_detail == D_NONE && area.h >= 12 ? area.h - 4 : area.h;
    const int art = room >= 18 ? 18 : room;
    tui_rect rest;
    if (beside) {
        const int w = (area.w - 1) / 2;
        draw_parts(sf, tui_rect_make(area.x, area.y, w, art));
        rest = tui_rect_make(area.x + w + 1, area.y, area.w - w - 1, area.h);
    } else {
        draw_parts(sf, tui_rect_make(area.x, area.y, area.w, art));
        rest = tui_rect_make(area.x, area.y + art, area.w, area.h - art);
    }
    EXT_RAM_BSS_ATTR static radio_health_snapshot_t rh;
    EXT_RAM_BSS_ATTR static p25_seen_t ph;
    const bool have_ph = p25_seen(&ph);
    if (s_detail != D_NONE) {
        /* P25 stays readable next to an open page: under the drawing, or at
           the foot when the page keeps the 33 rows it needs. */
        const int h = have_ph ? ph_rows(&ph) + 2 : 0, under = area.h - art;
        if (h && beside && under >= (h < 5 ? h : 5)) draw_receiver(sf, tui_rect_make(area.x, area.y + art, (area.w - 1) / 2, h < under ? h : under), NULL, &ph);
        else if (h && !beside && rest.h >= 33 + h) {
            rest.h -= h;
            draw_receiver(sf, tui_rect_make(rest.x, rest.y + rest.h, rest.w, h), NULL, &ph);
        }
        draw_detail(sf, rest, esp_timer_get_time());
        return;
    }
    memset(&rh, 0, sizeof(rh));
    const bool have_rh = diag_radio_health(&rh);
    const int recv = have_ph ? (have_rh ? 3 : 0) + ph_rows(&ph) + 2 : have_rh ? 8 : 0;

    /* The keys at the foot, then the panels: each as tall as what it holds,
       the graph takes what is left. */
    const bool crash = ls_report_offer_pending();
    const ls_btn_t keys[] = {
        { .label = "TEST", .value = "ALERT", .key = 't' }, { .label = "CHECK", .value = "CARD", .key = 's' },
        { .label = "ERROR", .value = "LOG", .key = 'l' }, { .label = "SEND", .value = "REPORT", .key = 'p', .on = crash },
    };
    tui_rect bar = tui_rect_make(rest.x, rest.y + rest.h - (rest.h >= 30 ? 6 : 4), rest.w, rest.h >= 30 ? 6 : 4);
    if (beside) bar = tui_rect_make(area.x, area.y + area.h - 4, area.w, 4);
    rest.h -= bar.h;
    if (bar.y < area.y) bar.h = 0;                               /* no room for keys */
    if (bar.h && !ls_tui_compact() && !ls_tui_keyboard_mode())
        ls_btn_bar_grid_slot(sf,bar,keys,4,-1,LS_BTN_SLOT_SCREEN,1,NULL);
    else ls_btn_bar_raised_slot(sf,bar,keys,4,-1,LS_BTN_SLOT_SCREEN);
    int y = rest.y, left = rest.h;
    const int n = ls_errlog_count(), logs = 3 + (n < 1 ? 1 : n > 4 ? 4 : n);
    /* The graph takes what is left, up to a third of the glass; then what
       each step of the start took has the room under it. */
    int graph = left - (left >= logs + 6 ? logs : 0) - (left >= logs + 6 + 6 ? 6 : 0) - (left >= logs + 12 + recv ? recv : 0);
    const int steps = start_steps() ? start_steps() + 2 : 0;
    const int took = steps && graph >= steps + 8 ? steps : 0;
    graph -= took;
    if (graph >= 3) { draw_free(sf, tui_rect_make(rest.x, y, rest.w, graph)); y += graph; left -= graph; }
    if (took) { draw_start(sf, tui_rect_make(rest.x, y, rest.w, took)); y += took; left -= took; }
    if (recv && left >= recv + logs + 6) { draw_receiver(sf, tui_rect_make(rest.x, y, rest.w, recv), have_rh ? &rh : NULL, have_ph ? &ph : NULL); s_band[D_ENDPOINT] = tui_rect_make(rest.x, y, rest.w, recv); y += recv; left -= recv; }
    if (left >= logs) { draw_restarts(sf, tui_rect_make(rest.x, y, rest.w, logs)); y += logs; left -= logs; }
    if (left >= 6) draw_about(sf, tui_rect_make(rest.x, y, rest.w, 6));
}

static bool board_touch(int col, int row)
{
    const int k = s_detail == D_NONE ? ls_btn_hit(col, row) : -1;
    if (k >= 0 && k < 4) return page_key(LS_TK_CHAR, "tslp"[k]);
    for (int i = 0; i < P__COUNT; i++) if (hit(s_part_hit[i], col, row)) {
        if (i == P_CARD) { check_sd(); return true; }
        if (!s_part[i].opens) return true;
        s_detail = s_detail == (diag_detail_t)s_part[i].opens ? D_NONE : (diag_detail_t)s_part[i].opens;
        s_detail_us = 0;
        return true;
    }
    if (hit(s_mem_hit, col, row)) { s_detail = s_detail == D_MEMORY ? D_NONE : D_MEMORY; return true; }
    return page_touch(col, row);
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


/* The list is what the page has no key for: on the overview every one of
   these is a key, but for two of them on the square glass. */
static const struct { char key; uint8_t kind; const char *name; } DIAG_OPT[] = {
    { 't', LS_PICK_DO, "TEST ALERT" }, { 's', LS_PICK_DO, "CHECK SD" },
    { 'l', LS_PICK_OPEN, "ERROR LOG" }, { 'p', LS_PICK_OPEN, "SEND REPORT" },
};
static bool diag_opt(int k)
{
    return !ls_btn_key_visible(DIAG_OPT[k].key) && !(ls_tui_is_square() && s_detail == D_NONE && k > 1);
}
static int diag_opts(void) { int n = 0; for (int k = 0; k < 4; k++) n += diag_opt(k); return n; }
static uint8_t s_opt_at[4];
static bool s_opts_left;                 /* by the keys the last frame drew */

static void diag_options_done(int i)
{
    if (i >= 0 && i < 4) page_key(LS_TK_CHAR, DIAG_OPT[s_opt_at[i]].key);
}

static void diag_options_open(void)
{
    if (s_boot_log) { ls_scr_bootlog.key(LS_TK_CHAR, 'o'); return; }
    if (!diag_opts()) return;
    ls_picker_open("OPTIONS", diag_options_done);
    for (int k = 0, n = 0; k < 4; k++) if (diag_opt(k)) {
        s_opt_at[n++] = (uint8_t)k;
        ls_picker_add(DIAG_OPT[k].name, NULL); ls_picker_as(DIAG_OPT[k].kind);
    }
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
        {.label = s_boot_log || s_opts_left ? "OPTIONS" : NULL, .key = 'k'},
    };
    s_page_nav = s_boot_log || s_detail == D_NONE;
    if (ls_tui_is_square() && !s_boot_log) {
        if (s_page_nav) ls_btn_page_bar(sf, area, pages);
        if (s_detail == D_NONE) sq_overview(sf, area); else draw_detail(sf, area, esp_timer_get_time());
        s_opts_left = diag_opts() > 0;
        return;
    }
    s_page_nav |= !ls_tui_compact();
#if LS_TUI_HAS_COMPACT
    s_dk_on = !s_boot_log && ls_tui_compact() && area.w >= 78 && area.h >= 20;
    if (s_dk_on) s_page_nav = false;
#endif
    if (s_page_nav) area = ls_btn_page_bar(sf, ls_key_clear_camera(area), pages);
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
    if (ls_tui_compact()) draw_page(sf, area);
    else draw_board(sf, area);
    s_opts_left = diag_opts() > 0;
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
    if (ls_tui_is_square()) return sq_touch(col, row);
#if LS_TUI_HAS_COMPACT
    if (s_dk_on && dk_touch(col, row)) return true;
#endif
    return ls_tui_compact() ? page_touch(col, row) : board_touch(col, row);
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
    .swipe = swipe,
    .wheel = true,
};
