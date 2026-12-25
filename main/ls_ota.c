/* Updates over WiFi.

   The board fetches a small signed manifest from the update server, checks
   the signature against the key it was built with, and offers the release
   only when it is later than the one running. Installing streams the image
   into the other app slot, hashes it on the way, and switches slots only
   when the hash is the manifest's and IDF accepts the image. The new build
   must run for VALID_AFTER_S and have drawn 50 screens before it marks
   itself good; until both are true it keeps checking. A crash, a reset or a
   power cut sooner and the bootloader goes back to the build before it.

   The manifest must name the channel its URL asks for (stable.txt is
   "stable"), and any one of the keys in ls_ota_key.h may have signed it. A
   download has a total time limit and a stall limit, and any failure aborts
   the slot.

   The download runs on a PSRAM stack, and every step that touches flash is
   handed to ls_nvs_run's worker, whose stack is DRAM: the P4 asserts on a
   flash write from a PSRAM or TCM stack, and it has no DRAM to spare for a
   stack big enough for TLS.

   An erase or a write turns the flash cache off on both cores, and the
   screen's code and framebuffer are behind that cache: a 4 KB sector erase
   alone is tens of milliseconds with every task stopped. Back to back they
   would leave the page frozen for most of the install, so each piece of the
   image waits for the screen's next frame before it is written: the stall
   lands right after a frame and the animation keeps an even beat.

   When the image is in, the board waits to be restarted: a button, or
   RESTART_WAIT_S seconds. The screen is put out before the reset so the
   glass is black through it, not blue.

   The board also looks, quietly, on its own: one background check a few
   minutes after WiFi first connects and one a day after that (the timing is
   ls_ota_bg_* in ls_ota_core, the setting is Settings > DEVICE > Check for
   updates). It reads only the manifest, never the image, never installs, and
   a failure of any kind is silent. It does nothing while an RF app is
   receiving, a job is under way or the heap is low, and tries again ten
   minutes later. A newer verified build lights a dot on HOME and raises one
   UPDATE pop-up per build; installing stays a tap on the UPDATE page. */

#include "sdkconfig.h"
#include "ls_ota.h"
#include "core/ls_signature.h"
#include "ls_p25_packs.h"
#include "ls_c6_update.h"
#include "ls_ota_key.h"
#include "ls_ota_core.h"
#include "ls_wifi.h"
#include "tui/ls_value.h"
#include "tui/ls_action.h"
#include "tui/ls_tui.h"
#include "tui/ls_app.h"
#include "tui/ls_notify.h"
#include "ls_build_notes.h"
#include "tui/ls_tui_screen.h"
#include "ls_nvs_safe.h"
#include "ls_task_reap.h"
#include "settings.h"
#include "ls_panel.h"
#include "ls_board.h"

#include "esp_app_desc.h"
#include "esp_timer.h"
#include "esp_console.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "nvs.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ls_textpack.h"

static const char *TAG = "ota";

/* LakeShark LR, the TFT panel build and the NET build have their own manifests and board
   names, so no edition is ever offered another's image: the panel driver is
   chosen at build time, and an AMOLED image on a TFT board drives the wrong
   panel. A URL saved by another edition is moved to this edition's folder,
   channel kept (url_load, ls_ota_url_to_edition). */
#if CONFIG_LS_LR2021_ONLY
#define OTA_DIR       "/tdp4lr/"
#define BOARD_NAME    "T-Display-P4-LR"
#elif CONFIG_LS_TDP4_UNIVERSAL
/* The universal image: every T-Display-P4 reads this one folder. While it
   holds nothing for the channel, the check goes on to the folder of the
   edition this hardware used to run (legacy_check), so a board is never left
   without updates between the two schemes. */
#define OTA_DIR       "/tdp4u/"
#define BOARD_NAME    "T-Display-P4-U"
#define OTA_LEGACY_FALLBACK 1
#elif CONFIG_LS_TDP4_PANEL_HI8561
#define OTA_DIR       "/tdp4tft/"
#define BOARD_NAME    "T-Display-P4-TFT"
#elif CONFIG_LS_EDITION_NET
#define OTA_DIR       "/tdp4net/"
#define BOARD_NAME    "T-Display-P4-NET"
#elif defined(LS_BOARD_OTA_DIR)
/* A board with its own folder (the ESP32-P4-NANO, desktop and headless
   builds; ls_board.h). A saved /tdp4/ URL moves here (url_load). */
#define OTA_DIR       LS_BOARD_OTA_DIR
#define BOARD_NAME    LS_BOARD_OTA_NAME
#else
#define OTA_DIR       "/tdp4/"
#define BOARD_NAME    "T-Display-P4"
#endif
#define DEFAULT_URL   "https://" LS_OTA_HOST_PRIMARY OTA_DIR "stable.txt"
#define DEV_URL       "https://" LS_OTA_HOST_PRIMARY OTA_DIR "dev.txt"
/* The default until 2026-10: a board that saved it keeps the default, not the URL. */
#define OLD_DEFAULT_URL "https://" LS_OTA_HOST_FALLBACK OTA_DIR "stable.txt"
#define VALID_AFTER_S 20
#define RECHECK_S     3         /* how often a trial that is not healthy yet looks again */
#define DOWNLOAD_MAX_S 900      /* the whole image, 15 min */
#define STALL_S       30        /* no bytes for this long ends the download */
#define WIFI_WAIT_MS  20000
#define CHUNK         4096
#define FRAME_WAIT_MS 120       /* most a write waits for the screen's next frame */
#define RESTART_WAIT_S 10       /* the written build waits this long for a tap */
#define BLANK_FADE_MS  240
#define TASK_STACK    12288     /* PSRAM: TLS and the HTTP client */

enum { JOB_CHECK, JOB_INSTALL, JOB_FORCE, JOB_BG, JOB_PARK, JOB_HOME };

static volatile ls_ota_stage_t s_state = LS_OTA_ST_IDLE;
static volatile int     s_percent;
static volatile uint32_t s_got;              /* bytes of the image so far */
static int64_t          s_trial_end_us;    /* earliest health check for this boot */
static volatile int     s_trial_state = LS_OTA_TRIAL_VALID;
static unsigned         s_valid_attempts;
static int64_t          s_trial_next_us;
static volatile bool    s_busy;
static volatile bool    s_restart_now;     /* a tap or ENTER: restart without waiting */
static volatile int64_t s_restart_at_us;   /* when the wait ends, 0 once it has */
static char             s_reason[48];
static ls_ota_manifest_t s_man;            /* from the last good check */
static ls_ota_verdict_t s_verdict;
static bool             s_nothing;         /* the last check found no manifest on the server */
static char             s_url[200] = DEFAULT_URL;
/* CHANNEL on the UPDATE page: the next check and install read the public
   stable channel once, and may go to an older build. The saved URL stays. */
static volatile bool    s_stable_once;
static char             s_failed[32];      /* the build that last rolled back, or "" */
static unsigned         s_stack_left;      /* the last job's unused stack, for sizing */
static volatile bool    s_bg;              /* a background check is running: silent, state untouched */
static volatile bool    s_notify;          /* a newer verified build is known: the HOME dot */
static char             s_announced[48];   /* the last build raised as a pop-up, kept in NVS */
static char             s_note[LS_NOTIFY_BODY]; /* the pop-up waiting for the UI */
static volatile bool    s_note_pending;
static const char      *s_note_title = "UPDATE";  /* "UPDATED": the notes after an install */
static ls_ota_bg_t      s_sched = { true, -1, -1, -1, 0 };
static unsigned         s_bg_blockers;     /* what last stopped a due check */
static char             s_guest[16];       /* the native app the install asks about */
static uint8_t          s_broken[32];      /* the one found to fail its own image check */
static bool             s_broken_set, s_guest_bad;     /* one was found; the app asked about is it */
static uint8_t          s_parked[32];      /* the ELF hash of the one whose SD copy is verified */
static bool             s_ask_force;       /* the install that asked was a forced one */
static volatile unsigned s_saved;          /* how much of that copy is made, 0..100 */
static int              s_bg_runs;

static const char *running_build(void) { return esp_app_get_description()->version; }

/* "2.9.0-g0123456789ab" -> "2.9.0" */
static const char *short_version(const char *build)
{
    static char v[24];
    snprintf(v, sizeof(v), "%s", build);
    char *g = strstr(v, "-g");
    if (g) *g = 0;
    return v;
}

static void fail(const char *why)
{
    /* A background check says nothing: the page keeps what it showed. */
    if (s_bg) { ESP_LOGI(TAG, "background check: %s", why); return; }
    snprintf(s_reason, sizeof(s_reason), "%s", why);
    s_state = LS_OTA_ST_FAILED;
    ESP_LOGW(TAG, "%s", why);
}

/* ---------------------------------------------------------------- the URL */

enum { STABLE_MOVE_PENDING = 1, STABLE_MOVE_DONE };
#define STABLE_MOVE_KEY "stable351"

static bool url_load(void)
{
    nvs_handle_t h;
    if (nvs_open("ls_ota", NVS_READWRITE, &h) != ESP_OK) return false;
    char buf[sizeof(s_url)];
    size_t n = sizeof(buf);
    const bool saved = nvs_get_str(h, "url", buf, &n) == ESP_OK && !strncmp(buf, "https://", 8);
    if (saved) {
        char moved[sizeof(s_url)];
        if (ls_ota_url_to_edition(buf, OTA_DIR, moved, sizeof(moved)))
            snprintf(buf, sizeof(buf), "%s", moved);
        if (strcmp(buf, OLD_DEFAULT_URL)) snprintf(s_url, sizeof(s_url), "%s", buf);
    }
    n = sizeof(s_announced);
    if (nvs_get_str(h, "seen", s_announced, &n) != ESP_OK) s_announced[0] = 0;

    uint8_t state = 0;
    esp_err_t e = nvs_get_u8(h, STABLE_MOVE_KEY, &state);
    const char *stable = ls_ota_stable_migration(saved ? buf : NULL, state == STABLE_MOVE_DONE, DEFAULT_URL);
    bool moved = false;
    if ((e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND)
            && (stable || (state == STABLE_MOVE_PENDING && saved && !strcmp(buf, DEFAULT_URL)))) {
        /* A reboot between the URL and flag writes can finish the move. */
        e = nvs_set_u8(h, STABLE_MOVE_KEY, STABLE_MOVE_PENDING);
        if (e == ESP_OK && stable) e = nvs_set_str(h, "url", stable);
        if (e == ESP_OK) e = nvs_set_u8(h, STABLE_MOVE_KEY, STABLE_MOVE_DONE);
        if (e == ESP_OK) e = nvs_commit(h);
        moved = e == ESP_OK;
        if (moved) snprintf(s_url, sizeof(s_url), "%s", DEFAULT_URL);
    }
    nvs_close(h);
    return moved;
}

/* The build last raised as a pop-up, so a reboot does not raise it again. */
static esp_err_t seen_save(void *ctx)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open("ls_ota", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_str(h, "seen", (const char *)ctx);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

/* The notes of the build just written, for its first boot: "nbuild" names it,
   so a rollback or a USB flash of something else never shows them. */
static esp_err_t notes_save(void *ctx)
{
    const ls_ota_manifest_t *m = ctx;
    nvs_handle_t h;
    esp_err_t e = nvs_open("ls_ota", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_str(h, "nbuild", m->build);
    if (e == ESP_OK) e = nvs_set_str(h, "nnotes", m->notes);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

/* On boot: the notes saved for this very build become the pop-up, once.
   stayed: a move to slot 1 did not start there, so this is no arrival. */
static void notes_take(bool stayed)
{
    nvs_handle_t h;
    if (nvs_open("ls_ota", NVS_READWRITE, &h) != ESP_OK) return;
    char build[sizeof(((ls_ota_manifest_t *)0)->build)], notes[sizeof(((ls_ota_manifest_t *)0)->notes)];
    size_t nb = sizeof(build), nn = sizeof(notes);
    if (nvs_get_str(h, "nbuild", build, &nb) == ESP_OK) {
        if (!strcmp(build, running_build()) && nvs_get_str(h, "nnotes", notes, &nn) == ESP_OK && notes[0]) {
            snprintf(s_note, sizeof(s_note), "%s", stayed ? "Slot 1 did not start. LakeShark is still in slot 2." : notes);
            s_note_title = stayed ? "MODULES" : "UPDATED";
            __atomic_store_n(&s_note_pending, true, __ATOMIC_RELEASE);
        }
        nvs_erase_key(h, "nbuild");
        nvs_erase_key(h, "nnotes");
        nvs_commit(h);
    }
    nvs_close(h);
}

/* NULL puts the default back. */
static esp_err_t url_save(void *ctx)
{
    const char *u = ctx;
    nvs_handle_t h;
    esp_err_t e = nvs_open("ls_ota", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    /* An explicit channel choice on this firmware supersedes the boot move. */
    e = nvs_set_u8(h, STABLE_MOVE_KEY, STABLE_MOVE_DONE);
    if (e == ESP_OK) {
        e = u ? nvs_set_str(h, "url", u) : nvs_erase_key(h, "url");
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    }
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

/* --------------------------------------------------------------- the wire */

static bool wifi_up(void)
{
    char ip[20];
    ls_wifi_sta_ip(ip, sizeof(ip));
    return ls_wifi_sta_connected() && ip[0];
}

static bool wifi_ready(void)
{
    char ip[20];
    ls_wifi_sta_ip(ip, sizeof(ip));
    if (ls_wifi_sta_connected() && ip[0]) return true;
    s_state = LS_OTA_ST_WIFI;
    if (!ls_wifi_sta_running() || ls_wifi_sta_gave_up()) {
        const esp_err_t e = ls_wifi_sta_ensure();
        if (e == ESP_ERR_NOT_FOUND) { fail("join WiFi first"); return false; }
        if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { fail("WiFi would not start"); return false; }
    }
    for (int waited = 0; waited < WIFI_WAIT_MS; waited += 250) {
        ls_wifi_sta_ip(ip, sizeof(ip));
        if (ls_wifi_sta_connected() && ip[0]) return true;
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    fail("WiFi did not connect");
    return false;
}

/* Opened and past the headers, following up to three redirects, every one
   of them to https. *status is -1 when the server could not be reached and
   -2 for a redirect that leaves https, -3 for the total deadline; all return NULL. */
static esp_http_client_handle_t open_url(const char *url, int timeout_ms, int64_t deadline, int64_t *length, int *status, const char *token, uint32_t from)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = timeout_ms,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
    };
    int bad = -1;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) { *status = bad; return NULL; }
    if (token && *token) esp_http_client_set_header(c, "X-LakeShark-Token", token);
    if (from) {
        /* ls_fetch resuming a part file: the rest of the body only */
        char range[32];
        snprintf(range, sizeof(range), "bytes=%u-", (unsigned)from);
        esp_http_client_set_header(c, "Range", range);
    }
    for (int hop = 0; hop < 4; hop++) {
        if (deadline) {
            const int wait = ls_ota_check_wait_ms(deadline, esp_timer_get_time());
            if (!wait) { bad = -3; break; }
            esp_http_client_set_timeout_ms(c, wait);
        }
        if (esp_http_client_open(c, 0) != ESP_OK) break;
        *length = esp_http_client_fetch_headers(c);
        *status = esp_http_client_get_status_code(c);
        if (deadline && !ls_ota_check_wait_ms(deadline, esp_timer_get_time())) { bad = -3; break; }
        if (*status < 300 || *status >= 400) return c;
        if (hop == 3 || esp_http_client_set_redirection(c) != ESP_OK) break;
        /* GitHub's release assets end on a signed URL several hundred bytes long. */
        char next[1024];
        if (esp_http_client_get_url(c, next, sizeof(next)) != ESP_OK || strncmp(next, "https://", 8)) {
            bad = -2;
            break;
        }
        if (token && *token) { bad = -2; break; }
        esp_http_client_close(c);
    }
    *status = bad;
    esp_http_client_cleanup(c);
    return NULL;
}

/* Where a URL on the update hosts can be fetched, in order: itself, the
   other host, the newest GitHub release (ls_ota_github_url). A URL on no
   update host is only itself. Returns how many. */
#define SOURCES 3
static int sources(const char *url, char out[SOURCES][256])
{
    snprintf(out[0], sizeof(out[0]), "%s", url);
    if (!ls_ota_other_host(url, out[1], sizeof(out[1]))) return 1;
    return ls_ota_github_url(url, out[2], sizeof(out[2])) ? 3 : 2;
}

/* open_url on each source in turn until one answers 200: for a URL on the
   update hosts, the other host and then GitHub when the first cannot be
   reached or does not answer 200. A redirect off https, a token (data
   catalogs are not on GitHub) and the deadline are final. When all fail
   the first's *status is reported with a NULL handle, so the caller can
   tell unreachable (< 0) from a plain 404. *via (may be NULL) is the
   source that answered: 0 the URL, 1 the other host, 2 GitHub. */
static esp_http_client_handle_t open_url_fallback(const char *url, int timeout_ms, int64_t deadline, int64_t *length, int *status, const char *token, int *via, uint32_t from)
{
    char (*alt)[256] = malloc(SOURCES * 256);
    if (!alt) { *status = -1; return NULL; }
    const int n = sources(url, alt);
    const int last = token && *token && n > 2 ? 2 : n;
    int first = 0;
    esp_http_client_handle_t c = NULL;
    for (int i = 0; i < last; i++) {
        int64_t len = 0;
        int st = 0;
        if (i) ESP_LOGW(TAG, "%s failed (%d), trying %s", alt[i - 1], i == 1 ? first : *status, alt[i]);
        c = open_url(alt[i], timeout_ms, deadline, &len, &st, token, from);
        if (!i) first = st;
        *status = st;
        if (c && (st == 200 || (from && st == 206))) {
            *length = len;
            if (via) *via = i;
            break;
        }
        if (c) { esp_http_client_close(c); esp_http_client_cleanup(c); c = NULL; }
        if (st == -2 || st == -3) break;
    }
    free(alt);
    if (!c && *status != -3 && *status != -2) *status = first;
    return c;
}

static void shut(esp_http_client_handle_t c)
{
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
}

/* -------------------------------------------------------------- the check */

typedef struct {
    const uint8_t *hash;
    const ls_ota_manifest_t *m;
} sig_ctx_t;

static bool key_accepts(size_t key, void *ctx)
{
    const sig_ctx_t *c = ctx;
    return ls_signature_verify(LS_OTA_PUBLIC_KEYS[key], c->hash, c->m->sig, c->m->sig_len);
}

bool ls_ota_hash_signed_by_us(const uint8_t hash[32], const ls_ota_manifest_t *m)
{
    sig_ctx_t c = { hash, m };
    return ls_ota_verify_any(LS_OTA_PUBLIC_KEY_COUNT, key_accepts, &c);
}

bool ls_ota_signed_by_us(const char *text, const ls_ota_manifest_t *m)
{
    uint8_t hash[32];
    if (mbedtls_sha256((const unsigned char *)text, m->signed_len, hash, 0) != 0) return false;
    return ls_ota_hash_signed_by_us(hash, m);
}

/* No manifest for the channel is not a failure: nothing newer exists, so the
   board is up to date. Ends the check the way "not newer" does. */
static bool nothing_published(void)
{
    s_notify = false;
    /* A background check leaves the page alone, unless it was offering a
       build the server no longer has. */
    if (s_bg && s_state != LS_OTA_ST_AVAILABLE && s_state != LS_OTA_ST_ASK) {
        ESP_LOGI(TAG, "background check: nothing published");
        return true;
    }
    memset(&s_man, 0, sizeof(s_man));
    s_verdict = LS_OTA_CURRENT;
    s_nothing = true;
    s_state = LS_OTA_ST_CURRENT;
    ESP_LOGI(TAG, "nothing published yet, running %s", running_build());
    return true;
}

/* A newer verified build is known. `post` raises the one pop-up for it; either
   way the build is remembered as announced, so a manual check that found it
   first does not leave it to be announced later. */
static void notice_found(const ls_ota_manifest_t *m, bool post)
{
    s_notify = true;
    if (!ls_ota_notice_new(m->build, s_announced)) return;
    char b[sizeof(s_announced)];
    snprintf(b, sizeof(b), "%s", m->build);
    if (ls_nvs_run(seen_save, b, 3072) != ESP_OK) return;      /* not kept: try again next check */
    snprintf(s_announced, sizeof(s_announced), "%s", b);
    if (post && ls_ota_toast_text(m->version, s_note, sizeof(s_note)))
        __atomic_store_n(&s_note_pending, true, __ATOMIC_RELEASE);
}

static const char *job_url(void) { return s_stable_once && !s_bg ? DEFAULT_URL : s_url; }

/* Set for the second look of a check: the old edition folder's manifest and
   the board name it carries. NULL for the ordinary look. */
static const char *s_alt_url, *s_alt_board;
static char s_read_dir[12];        /* the folder the last manifest came from */

static bool do_check(void);

#ifdef OTA_LEGACY_FALLBACK
#include "ls_profile.h"
/* Nothing in /tdp4u/ for this channel: read the same channel from the folder
   of the edition this hardware ran before. That folder's image is built for
   exactly this radio and panel, so it is safe here; its manifest names the
   old board, which is accepted for this one look only. Not while the panel
   or radio went unfound, or the hardware was found to be another edition
   last boot (ls_profile_legacy_dir): the wrong image would be offered. */
static bool legacy_check(bool *result)
{
    if (s_alt_url) return false;                    /* already the second look */
    static char url[sizeof(s_url)];
    const char *board = NULL, *dir = ls_profile_legacy_dir(&board);
    if (!dir) { ESP_LOGI(TAG, "nothing in " OTA_DIR "; old folder not sure this boot"); return false; }
    if (!ls_ota_url_to_edition(job_url(), dir, url, sizeof(url))) return false;
    ESP_LOGI(TAG, "nothing in " OTA_DIR ", reading %s", dir);
    s_alt_url = url;
    s_alt_board = board;
    *result = do_check();
    s_alt_url = s_alt_board = NULL;
    return true;
}
#else
static bool legacy_check(bool *result) { (void)result; return false; }
#endif

/* "Nothing published", unless the hardware's old folder has something. */
static bool none_found(void)
{
    bool r = false;
    return legacy_check(&r) ? r : nothing_published();
}

static void note_dir(const char *url)
{
    static const char *const DIRS[] = LS_OTA_DIRS;
    s_read_dir[0] = 0;
    for (size_t i = 0; i < sizeof(DIRS) / sizeof(DIRS[0]); i++)
        if (strstr(url, DIRS[i])) snprintf(s_read_dir, sizeof(s_read_dir), "%s", DIRS[i]);
}

static bool do_check(void)
{
    if (s_bg ? !wifi_up() : !wifi_ready()) return false;
    if (!s_bg) {
        s_state = LS_OTA_ST_CHECKING;
        s_nothing = false;
    }

    int64_t length = 0;
    int status = 0;
    const int64_t deadline = esp_timer_get_time() + (int64_t)LS_OTA_CHECK_MAX_MS * 1000;
    int via = 0;
    const char *url = s_alt_url ? s_alt_url : job_url();
    const char *board = s_alt_board ? s_alt_board : BOARD_NAME;
    esp_http_client_handle_t c = open_url_fallback(url, LS_OTA_CHECK_READ_MS, deadline, &length, &status, NULL, &via, 0);
    const int response = ls_ota_manifest_status(status);
    if (!c || response != 1) {
        if (c) shut(c);
        if (response == 0) return none_found();
        char w[32];
        snprintf(w, sizeof(w), "update server answered %d", status);
        fail(status == -3 ? "manifest timed out: retry" : status == -2 ? "redirect not on https" : status < 0 ? "can't reach the update server" : w);
        return false;
    }
    char *text = malloc(LS_OTA_MAX_TEXT + 1);
    if (!text) { shut(c); fail("no memory"); return false; }
    size_t n = 0;
    int r = 0;
    bool timed_out = false;
    while (n < LS_OTA_MAX_TEXT) {
        const int wait = ls_ota_check_wait_ms(deadline, esp_timer_get_time());
        if (!wait) { timed_out = true; break; }
        esp_http_client_set_timeout_ms(c, wait);
        /* IDF fills the requested count before returning. One byte keeps a
           trickling peer from hiding inside a single read past the deadline. */
        r = esp_http_client_read(c, text + n, 1);
        if (!ls_ota_check_wait_ms(deadline, esp_timer_get_time())) { timed_out = true; break; }
        if (r <= 0) break;
        n += (size_t)r;
    }
    /* The image's relative URL is beside the manifest as it was finally
       served, which a redirect may have moved. From GitHub it is beside the
       host's copy instead, so the image is looked for on the hosts first
       and then as its own GitHub asset. */
    char base[sizeof(s_url)];
    if (via == 2 || esp_http_client_get_url(c, base, sizeof(base)) != ESP_OK) snprintf(base, sizeof(base), "%s", url);
    if (via) ESP_LOGW(TAG, "manifest from %s", via == 2 ? "GitHub" : "the other update host");
    shut(c);
    text[n] = 0;

    ls_ota_manifest_t m;
    ls_ota_err_t e = LS_OTA_ERR_MAGIC;
    bool ok = false, none = false;
    if (timed_out)                              fail("manifest timed out: retry");
    else if (r < 0)                              fail("can't reach the update server");
    else if ((e = ls_ota_parse(text, n, base, &m)) != LS_OTA_OK) {
        /* The site's own page where a manifest should be is no manifest. */
        char w[48];
        snprintf(w, sizeof(w), "manifest: %s", ls_ota_err_text(e));
        if (e == LS_OTA_ERR_MAGIC) none = true;
        else fail(w);
    }
    else if (!ls_ota_signed_by_us(text, &m))            fail("manifest not signed by LakeShark");
    else if (strcmp(m.board, board))             fail("manifest is for another board");
    else if (!ls_ota_channel_ok(&m, url))        fail("manifest is for another channel");
    else                                         ok = true;
    free(text);
    if (none) return none_found();
    if (!ok) return false;
    note_dir(url);

    const ls_ota_verdict_t found = ls_ota_judge(running_build(), &m);
    /* A build that already failed to start here is offered, never announced. */
    const bool news = found == LS_OTA_NEWER && strcmp(m.build, s_failed);
    if (s_bg) {
        if (found == LS_OTA_NEWER) {
            s_man = m;
            s_verdict = found;
            s_nothing = false;
            if (s_state != LS_OTA_ST_ASK) s_state = LS_OTA_ST_AVAILABLE;
        } else if (s_state == LS_OTA_ST_AVAILABLE || s_state == LS_OTA_ST_ASK) {    /* no longer offered */
            s_man = m;
            s_verdict = found;
            s_state = LS_OTA_ST_CURRENT;
        }
        s_notify = false;
        if (news) notice_found(&m, true);
        ESP_LOGI(TAG, "background check: server has %s (%s)", m.build, found == LS_OTA_NEWER ? "newer" : "not newer");
        return true;
    }
    s_man = m;
    s_verdict = found;
    s_state = s_verdict == LS_OTA_NEWER || (s_stable_once && s_verdict != LS_OTA_CURRENT)
              ? LS_OTA_ST_AVAILABLE : LS_OTA_ST_CURRENT;
    s_notify = false;
    if (news && !s_stable_once) notice_found(&m, false);
    ESP_LOGI(TAG, "server has %s (%s), running %s", m.build, s_verdict == LS_OTA_NEWER ? "newer" : "not newer",
             running_build());
    return true;
}

/* ------------------------------------------------------------ the install */

/* The slot is written from ls_nvs_run's worker, whose stack is DRAM: the
   download runs on a PSRAM stack, and a flash write from there asserts. Each
   piece is copied onto that stack first, because IDF writes a buffer outside
   DRAM 32 bytes at a time. */
typedef struct {
    const esp_partition_t *part;
    esp_ota_handle_t       h;
    const uint8_t         *buf;
    size_t                 len;
} slot_job_t;

/* Native guests get a trial boot. The module contract requires them to
   leave the trial unconfirmed so reset returns to LakeShark. */
static bool native_guest(const esp_app_desc_t *d)
{
    if (!strncmp(d->project_name, "lakeshark_hl_tdp4", sizeof(d->project_name))) return true;
    if (strncmp(d->project_name, "lsmod_", 6)) return false;
    size_t n = strnlen(d->project_name, sizeof(d->project_name));
    if (n < 7 || n > 21) return false;
    for (size_t i = 6; i < n; i++) {
        char c = d->project_name[i];
        if ((c < 'a' || c > 'z') && (c < '0' || c > '9') && c != '_') return false;
    }
    return true;
}

#if LS_HAS_NATIVE_GUESTS
/* What a native app is called on screen: HALF-LIFE, or its project's own
   name after lsmod_ in capitals. */
static void guest_name(const esp_app_desc_t *d, char out[16])
{
    if (!strncmp(d->project_name, "lakeshark_hl_tdp4", sizeof(d->project_name))) {
        strcpy(out, "HALF-LIFE");
        return;
    }
    size_t i = 0;
    for (; i < 15 && d->project_name[6 + i]; ++i) {
        const char c = d->project_name[6 + i];
        out[i] = c == '_' ? ' ' : (c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    out[i] = 0;
}

/* Two 0x5c0000 slots: the only table MODULES manages. On the original table
   a Wi-Fi update replaces whatever is in slot 2, as it always has. */
static bool slots_expanded(void)
{
    const esp_partition_t *a = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    const esp_partition_t *b = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    return a && b && a->address == 0x10000 && a->size == 0x5c0000 &&
           b->address == 0x5d0000 && b->size == 0x5c0000;
}

/* A slot holds an app once its first byte is the image magic and it carries
   an app description. The module writer programs that byte last, so a cut
   install reads as an empty slot, and bytes an older layout left behind are
   no app either. A flash read error is returned, never read as empty. */
static esp_err_t slot_app(const esp_partition_t *p, esp_app_desc_t *d, bool *app)
{
    uint8_t magic = 0xff;
    *app = false;
    esp_err_t e = esp_partition_read(p, 0, &magic, 1);
    if (e != ESP_OK || magic != 0xe9) return e;
    e = esp_ota_get_partition_description(p, d);
    if (e == ESP_ERR_NOT_FOUND) return ESP_OK;
    *app = e == ESP_OK;
    return e;
}

static bool slot_guest(const esp_partition_t *p, esp_app_desc_t *d)
{
    bool app;
    return slot_app(p, d, &app) == ESP_OK && app && native_guest(d);
}

/* Home is settled when its boot record says VALID, or when there is no
   record at all: a fresh install boots ota_0 by default, on no trial. */
static bool home_settled(const esp_partition_t *home)
{
    esp_ota_img_states_t state;
    const esp_err_t e = esp_ota_get_state_partition(home, &state);
    return e == ESP_OK ? state == ESP_OTA_IMG_VALID : e == ESP_ERR_NOT_FOUND;
}
#endif

static esp_err_t slot_begin(void *ctx)
{
    slot_job_t *j = ctx;
    j->part = esp_ota_get_next_update_partition(NULL);
    if (!j->part) return ESP_ERR_NOT_FOUND;
    if (s_man.size > j->part->size) return ESP_ERR_INVALID_SIZE;
#if LS_HAS_NATIVE_GUESTS
    /* The launcher and the updater share ota_1. Never erase the user's
       engine as a side effect of a Wi-Fi firmware update: only the one whose
       SD copy this install has just verified gives way. */
    esp_app_desc_t next;
    bool app;
    if (slots_expanded()) {
        const esp_err_t e = slot_app(j->part, &next, &app);
        if (e != ESP_OK) return e;
        if (app && native_guest(&next) && memcmp(next.app_elf_sha256, s_parked, sizeof(s_parked)))
            return ESP_ERR_NOT_ALLOWED;
    }
#endif
    return esp_ota_begin(j->part, OTA_WITH_SEQUENTIAL_WRITES, &j->h);
}

static esp_err_t slot_write(void *ctx)
{
    slot_job_t *j = ctx;
    uint8_t page[512];
    for (size_t at = 0; at < j->len; at += sizeof(page)) {
        const size_t n = j->len - at < sizeof(page) ? j->len - at : sizeof(page);
        memcpy(page, j->buf + at, n);
        const esp_err_t e = esp_ota_write(j->h, page, n);
        if (e != ESP_OK) return e;
    }
    return ESP_OK;
}

static esp_err_t slot_abort(void *ctx) { return esp_ota_abort(((slot_job_t *)ctx)->h); }
static esp_err_t slot_end(void *ctx)   { return esp_ota_end(((slot_job_t *)ctx)->h); }
static esp_err_t slot_boot(void *ctx)  { return esp_ota_set_boot_partition(((slot_job_t *)ctx)->part); }

/* One attempt at the image from one source into a fresh slot. NULL when the
   slot holds the whole image with the right hash, else why not; *network
   says the source let it down (unreachable, stalled, cut short, another
   file) rather than the board, so the next source is worth a try. Every
   failure gives the slot back. */
static const char *download(const char *url, slot_job_t *out, bool *network)
{
    *network = true;
    int64_t length = 0;
    int status = 0;
    esp_http_client_handle_t c = open_url(url, 8000, 0, &length, &status, NULL, 0);
    if (!c || status != 200) {
        if (c) shut(c);
        return status == -2 ? "redirect not on https" : status < 0 ? "can't reach the update server"
                                                                  : "image not on the server";
    }
    /* No length (chunked, or IDF's 0 for unknown) is not a wrong length: the
       byte count and the hash below still decide. */
    if (length > 0 && length != (int64_t)s_man.size) { shut(c); return "image size differs"; }
    uint8_t *buf = malloc(CHUNK);
    if (!buf) { shut(c); *network = false; return "no memory"; }

    slot_job_t j = { 0 };
    esp_err_t e = ls_nvs_run(slot_begin, &j, 0);
    if (e != ESP_OK) {
        free(buf);
        shut(c);
        *network = false;
        return e == ESP_ERR_NOT_FOUND ? "no update slot: install once by USB"
             : e == ESP_ERR_NOT_ALLOWED ? "Slot 2 changed: check again"
             : e == ESP_ERR_INVALID_SIZE ? "image too big for the slot"
             : "could not open the slot";
    }

    s_percent = 0;
    s_got = 0;
    s_state = LS_OTA_ST_DOWNLOADING;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    uint32_t got = 0, seen = ls_tui_present_count();
    bool longer = false;
    const char *why = NULL;                 /* set by the first thing that goes wrong */
    const int64_t t0 = esp_timer_get_time();
    int64_t last_data = t0;
    while (got < s_man.size) {
        const int64_t now = esp_timer_get_time();
        if (now - t0 > (int64_t)DOWNLOAD_MAX_S * 1000000) { why = "download took too long"; break; }
        if (now - last_data > (int64_t)STALL_S * 1000000) { why = "download stalled"; break; }
        const int r = esp_http_client_read(c, (char *)buf, CHUNK);
        if (r == -ESP_ERR_HTTP_EAGAIN) continue;    /* nothing yet: the stall limit decides */
        if (r <= 0) break;
        if (got + (uint32_t)r > s_man.size) { longer = true; break; }
        mbedtls_sha256_update(&sha, buf, (size_t)r);
        j.buf = buf;
        j.len = (size_t)r;
        /* Start each erase right after a frame went out, so the stall lands
           in the render loop's sleep and the frames keep an even beat. */
        for (int waited = 0; ls_tui_present_count() == seen && waited < FRAME_WAIT_MS; waited++)
            vTaskDelay(1);
        if ((e = ls_nvs_run(slot_write, &j, 0)) != ESP_OK) break;
        seen = ls_tui_present_count();
        got += (uint32_t)r;
        s_percent = (int)((uint64_t)got * 100u / s_man.size);
        s_got = got;
        last_data = esp_timer_get_time();   /* a slow flash write is not a stalled server */
    }
    shut(c);
    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    free(buf);

    if (!why && e != ESP_OK)                        { why = "flash write failed"; *network = false; }
    else if (!why && (longer || got != s_man.size)) why = "download cut short";
    if (!why) {
        s_state = LS_OTA_ST_VERIFYING;
        if (memcmp(digest, s_man.sha256, sizeof(digest))) why = "image hash wrong";
    }
    if (why) {
        ls_nvs_run(slot_abort, &j, 0);
        return why;
    }
    *out = j;
    return NULL;
}

#if LS_HAS_NATIVE_GUESTS
static bool guest_waits(void);
static const char *guest_save(bool clear);
static void go_home(void);
#endif

/* The panel goes dark first, so the restart is not seen as a glitch. */
static void restart_now(void)
{
    vTaskDelay(pdMS_TO_TICKS(150));
    ls_panel_blank(BLANK_FADE_MS);
    vTaskDelay(pdMS_TO_TICKS(80));      /* a frame or two with the panel off */
    esp_restart();
}

/* `park`: the owner said yes to moving the native app in the slot to the SD
   card. Without it the install stops at the question and touches nothing. */
static void do_install(bool force, bool park)
{
#if LS_HAS_NATIVE_GUESTS
    const bool clear = park && s_state == LS_OTA_ST_ASK && s_guest_bad;
    /* Asked at once when the check is already done. */
    if (!park && s_state == LS_OTA_ST_AVAILABLE && guest_waits()) {
        s_ask_force = force;
        s_state = LS_OTA_ST_ASK;
        return;
    }
#endif
    if (!do_check()) return;
    if (s_nothing || (s_state != LS_OTA_ST_AVAILABLE && !force)) return;
#if LS_HAS_NATIVE_GUESTS
    if (guest_waits()) {
        if (!park) {
            s_ask_force = force;
            s_state = LS_OTA_ST_ASK;
            return;
        }
        /* The slot itself is only given up once the image is on its way. */
        s_saved = 0;
        s_state = LS_OTA_ST_PARKING;
        const char *bad = guest_save(clear);
        if (s_guest_bad && bad) {
            s_ask_force = force;
            s_state = LS_OTA_ST_ASK;
            return;
        }
        if (bad) { fail(bad); return; }
    }
#endif

    /* The image's own URL, then the other update host, then GitHub: a
       source that cannot be reached, stalls or serves another file hands
       over to the next. The hash decides on every one of them. */
    char (*src)[256] = malloc(SOURCES * 256);
    if (!src) { fail("no memory"); return; }
    const int n = sources(s_man.url, src);
    slot_job_t j = { 0 };
    const char *why = "can't reach the update server";
    for (int i = 0; i < n; i++) {
        if (i) ESP_LOGW(TAG, "image from %s failed (%s), trying %s", src[i - 1], why, src[i]);
        bool network = true;
        why = download(src[i], &j, &network);
        if (!why || !network) break;
    }
    free(src);
    if (why) { fail(why); return; }
    esp_err_t e;
    if ((e = ls_nvs_run(slot_end, &j, 0)) != ESP_OK) {
        fail(e == ESP_ERR_OTA_VALIDATE_FAILED ? "image rejected" : "could not finish the slot");
        return;
    }
    if (ls_nvs_run(slot_boot, &j, 0) != ESP_OK) { fail("could not switch slots"); return; }
    (void)ls_nvs_run(notes_save, &s_man, 3072);     /* the new build shows them once it is up */
    ESP_LOGI(TAG, "%s written to %s; restart in %d s", s_man.build, j.part->label, RESTART_WAIT_S);
    s_restart_now = false;
    s_restart_at_us = esp_timer_get_time() + (int64_t)RESTART_WAIT_S * 1000000;
    s_state = LS_OTA_ST_RESTARTING;
    while (!s_restart_now && esp_timer_get_time() < s_restart_at_us)
        vTaskDelay(pdMS_TO_TICKS(50));
    /* From here the page says it is restarting, then the glass goes dark. */
    s_restart_at_us = 0;
    restart_now();
}

/* ------------------------------------------------------------- the worker */

static void ota_worker(void *arg)
{
    const int job = (int)(intptr_t)arg;
    if (job == JOB_CHECK)   do_check();
    else if (job == JOB_BG) {
        s_bg = true;
        do_check();
        s_bg = false;
    }
#if LS_HAS_NATIVE_GUESTS
    else if (job == JOB_HOME) go_home();
#endif
    else                    do_install(job == JOB_FORCE || (job == JOB_PARK && s_ask_force), job == JOB_PARK);
    s_stack_left = uxTaskGetStackHighWaterMark(NULL);
    __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
    ls_task_retire_self();
}

typedef enum { JOB_STARTED, JOB_BUSY, JOB_NO_MEMORY } start_t;

int ls_ota_c6_acquire(void)
{
    if (__atomic_load_n(&s_trial_state, __ATOMIC_ACQUIRE) != LS_OTA_TRIAL_VALID) return 0;
    return !__atomic_exchange_n(&s_busy, true, __ATOMIC_ACQ_REL);
}

bool ls_ota_working(void) { return __atomic_load_n(&s_busy, __ATOMIC_ACQUIRE); }
void ls_ota_c6_release(void) { __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE); }

/* One job at a time, claimed in one step: the Settings row and the console
   can ask at the same moment. The worker's stack is PSRAM: WiFi, TLS and
   hashing never touch flash, and the board has no 8 KB of DMA-capable DRAM
   to spare (the radios' buffers live there). Its flash work goes through
   ls_nvs_run. */
static start_t start_job(int job)
{
    if (__atomic_load_n(&s_trial_state, __ATOMIC_ACQUIRE) != LS_OTA_TRIAL_VALID) return JOB_BUSY;
    if (__atomic_exchange_n(&s_busy, true, __ATOMIC_ACQ_REL)) return JOB_BUSY;
    if (xTaskCreatePinnedToCoreWithCaps(ota_worker, "ota", TASK_STACK, (void *)(intptr_t)job, 3, NULL,
                                        tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
        if (job != JOB_BG) fail("no memory for the update task");
        return JOB_NO_MEMORY;
    }
    return JOB_STARTED;
}

/* ------------------------------------------------ the background check */

/* An RF app is streaming or receiving when the receiver is claimed (P25, FM,
   ADS-B, REC, an SDR or LR2021 job) or when any app's directory lamp is lit:
   the same `live` the HOME tiles use, which covers EXPERIMENTS and SUB-GHZ
   watch. MESH and GPS are lit whenever their stack is up, so they say nothing
   about a streaming receiver and are left out. */
#ifdef ESP_PLATFORM
extern bool ls_music_live(void);
#endif
static bool rf_busy(void)
{
    if (ls_tui_radio_claimed()) return true;
#ifdef ESP_PLATFORM
    /* A track playing: TLS, hashing and card writes of a background download
       would stall the decoder, so they wait until it stops. */
    if (ls_music_live()) return true;
#endif
    for (int i = 0; i < ls_app_count(); i++) {
        const ls_app_t *a = ls_app_at(i);
        if (!a || !a->live || !a->id) continue;
        /* SWEEP listens to Bluetooth for days on end; with it counted, neither an
           update check nor a module ever came in the background. */
        if (!strcmp(a->id, "mesh") || !strcmp(a->id, "gps") || !strcmp(a->id, "sweep")) continue;
        if (a->live()) return true;
    }
    return false;
}

/* Every BG_TICK_S, on the esp_timer task: cheap unless a check is due, and
   it only ever starts the ordinary check job. */
#define BG_TICK_S 15

static void valid_timer(void *arg);

static void bg_tick(void *arg)
{
    (void)arg;
    valid_timer(NULL);
    s_sched.enabled = settings_get_update_check();
    if (!s_sched.enabled) return;                       /* off: nothing at all */
    const int64_t now_s = esp_timer_get_time() / 1000000;
    const bool up = wifi_up();
    if (s_sched.wifi_up_s < 0) {
        if (up) s_sched.wifi_up_s = now_s;              /* the first check is a few minutes on */
        return;
    }
    if (ls_ota_bg_next_s(&s_sched) > now_s) return;
    s_bg_blockers = ls_ota_bg_blockers(__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE), rf_busy(), up,
                                       heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                                       heap_caps_get_free_size(MALLOC_CAP_DMA));
    if (ls_ota_bg_act(&s_sched, now_s, s_bg_blockers) != LS_OTA_BG_RUN) {
        s_sched.last_defer_s = now_s;
        return;
    }
    if (start_job(JOB_BG) != JOB_STARTED) {
        s_bg_blockers |= LS_OTA_BG_BUSY_JOB;
        s_sched.last_defer_s = now_s;
        return;
    }
    s_sched.last_run_s = now_s;
    s_sched.last_defer_s = -1;
    s_bg_runs++;
}

/* The pop-up, raised once per build from the UI's own frame poll: tapping it
   opens UPDATE. A system notice, so it is drawn in its own colour. */
static bool ota_notice(ls_notice_t *out)
{
    /* Held until the screen is in use: a six-second banner raised behind the
       lock screen or under another banner ran out unseen (rc8 on the road). */
    if (!__atomic_load_n(&s_note_pending, __ATOMIC_ACQUIRE)) return false;
    if (ls_tui_locked() || ls_tui_pocket_locked() || ls_notify_showing()) return false;
    if (!__atomic_exchange_n(&s_note_pending, false, __ATOMIC_ACQ_REL)) return false;
    snprintf(out->title, sizeof(out->title), "%s", s_note_title);
    s_note_title = "UPDATE";
    snprintf(out->body, sizeof(out->body), "%s", s_note);
    out->hue = TUI_MAGENTA;
    out->accent = TUI_MAGENTA;
    const ls_app_t *a = ls_app_by_id("update");
    out->screen = a && a->screen ? ls_tui_screen_index_of(a->screen) : -1;
    if (strcmp(out->title, "UPDATED")) return true;
    /* The notes of the build just installed stay up a minute. */
    out->steady = true;
    ls_notify_post_hold(out, 60);
    return false;
}

static esp_err_t mark_valid(void *ctx)
{
    (void)ctx;
    /* IDF keeps the selected boot record, not the running one. Once a game
       is chosen for the next boot, confirming here would keep the game. */
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    if (!run || !boot || run->address != boot->address) return ESP_ERR_INVALID_STATE;
    return esp_ota_mark_app_valid_cancel_rollback();
}

/* A build on its first boot after an update proves itself by running: it is
   marked good only when VALID_AFTER_S has passed and the screen has drawn
   50 frames since boot. A build that is up but not drawing is looked at
   again every RECHECK_S, never kept on time alone. ls_nvs_call's worker has
   its own DRAM stack, so keeping it needs no stack of its own. */
static esp_timer_handle_t s_valid_timer;

static void valid_timer(void *arg)
{
    (void)arg;
    if (__atomic_load_n(&s_trial_state, __ATOMIC_ACQUIRE) == LS_OTA_TRIAL_VALID
        || s_valid_attempts >= LS_OTA_VALID_TRIES || esp_timer_get_time() < s_trial_next_us) return;
    if (ls_ota_trial_ready(s_trial_end_us, esp_timer_get_time(), ls_tui_present_count(), s_valid_attempts)) {
        s_valid_attempts++;
        const esp_err_t e = ls_nvs_call(mark_valid, NULL, 3072);
        __atomic_store_n(&s_trial_state, e == ESP_OK ? LS_OTA_TRIAL_VALID : LS_OTA_TRIAL_FAILED, __ATOMIC_RELEASE);
        if (e == ESP_OK) {
            ESP_LOGI(TAG, "%s: kept", running_build());
            return;
        }
        ESP_LOGW(TAG, "validation failed (%s), attempt %u", esp_err_to_name(e), s_valid_attempts);
    }
    s_trial_next_us = esp_timer_get_time() + (int64_t)RECHECK_S * 1000000;
    /* The background poll also retries if this timer cannot be armed. */
    if (s_valid_timer && s_valid_attempts < LS_OTA_VALID_TRIES)
        esp_timer_start_once(s_valid_timer, (uint64_t)RECHECK_S * 1000000u);
}

static esp_err_t boot_state(void *ctx)
{
    const bool moved = url_load();
    /* The slot the bootloader last gave up on. The very build that is running
       is there after a move between the slots that did not come up, and this
       build did start. */
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    const bool known = bad && esp_ota_get_partition_description(bad, &d) == ESP_OK;
    const bool same = known && !memcmp(d.app_elf_sha256, esp_app_get_description()->app_elf_sha256, sizeof(d.app_elf_sha256));
    notes_take(same);
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    *(bool *)ctx = run && esp_ota_get_state_partition(run, &st) == ESP_OK
                   && st == ESP_OTA_IMG_PENDING_VERIFY;
    if (moved || (*(bool *)ctx && !s_note_pending && LS_BUILD_NOTES[0])) {
        snprintf(s_note, sizeof(s_note), "%s",
                 moved ? "Now on stable. To go back, run ota url dev in the USB console." : LS_BUILD_NOTES);
        s_note_title = "UPDATED";
        __atomic_store_n(&s_note_pending, true, __ATOMIC_RELEASE);
    }
    /* A check says that build did not start instead of offering it as if it
       were new. Exiting a game deliberately rolls back its trial. Keep this
       out of the failed firmware update notice. */
    if (known && !same && !native_guest(&d))
        snprintf(s_failed, sizeof(s_failed), "%s", d.version);
    return ESP_OK;
}

/* ------------------------------------------------- value, action, console */

/* Whole seconds before the written build restarts, 0 once it has begun to. */
static long restart_left(void)
{
    const int64_t at = s_restart_at_us, left = at - esp_timer_get_time();
    return s_state == LS_OTA_ST_RESTARTING && at && left > 0 ? (long)((left + 999999) / 1000000) : 0;
}

static bool v_state(ls_val_t *out)
{
    static char text[64];
    const char *run = short_version(running_build());
    switch (s_state) {
    case LS_OTA_ST_IDLE:        snprintf(text, sizeof(text), "%s: tap CHECK", run); break;
    case LS_OTA_ST_WIFI:        snprintf(text, sizeof(text), "joining WiFi"); break;
    case LS_OTA_ST_CHECKING:    snprintf(text, sizeof(text), "checking"); break;
    case LS_OTA_ST_CURRENT:     snprintf(text, sizeof(text), s_nothing ? "%s is the latest, nothing published yet"
                                  : s_verdict == LS_OTA_OLDER ? "%s, newer than the server" : "%s is the latest", run); break;
    case LS_OTA_ST_AVAILABLE:   snprintf(text, sizeof(text), strcmp(s_man.build, s_failed)
                                  ? "%s ready: tap INSTALL" : "%s did not start: tap INSTALL to retry",
                                  s_man.version); break;
    case LS_OTA_ST_DOWNLOADING: snprintf(text, sizeof(text), "downloading %d%%", s_percent); break;
    case LS_OTA_ST_ASK:         snprintf(text, sizeof(text), s_guest_bad ? "%s fails its check: clear it?" : "%s is in slot 2: park it?", s_guest); break;
    case LS_OTA_ST_PARKING:     snprintf(text, sizeof(text), "saving %s to SD %u%%", s_guest, s_saved); break;
    case LS_OTA_ST_VERIFYING:   snprintf(text, sizeof(text), "checking the image"); break;
    case LS_OTA_ST_RESTARTING: {
        const long left = restart_left();
        if (left > 0) snprintf(text, sizeof(text), "restart in %ld s: tap RESTART", left);
        else          snprintf(text, sizeof(text), "restarting");
        break;
    }
    case LS_OTA_ST_FAILED:      snprintf(text, sizeof(text), "%s", s_reason); break;
    case LS_OTA_ST_UPDATED:     snprintf(text, sizeof(text), "updated to %s", run); break;
    }
    out->kind = LS_VAL_TEXT;
    out->s = text;
    return true;
}

/* What the update screen draws from, beside ota.state's one line. */
static bool v_stage(ls_val_t *o) { o->kind = LS_VAL_INT; o->i = s_state; return true; }
static bool v_got(ls_val_t *o)   { o->kind = LS_VAL_INT; o->i = (long)s_got; return true; }
static bool v_size(ls_val_t *o)  { o->kind = LS_VAL_INT; o->i = (long)s_man.size; return true; }
static bool v_build(ls_val_t *o) { o->kind = LS_VAL_TEXT; o->s = s_man.build; return true; }
static bool v_notes(ls_val_t *o) { o->kind = LS_VAL_TEXT; o->s = s_man.notes; return true; }
static bool v_notify(ls_val_t *o) { o->kind = LS_VAL_INT; o->i = s_notify ? 1 : 0; return true; }
static bool v_running(ls_val_t *o) { o->kind = LS_VAL_TEXT; o->s = running_build(); return true; }
static bool v_failed(ls_val_t *o)  { o->kind = LS_VAL_TEXT; o->s = s_failed; return true; }
static bool v_guest(ls_val_t *o)   { o->kind = LS_VAL_TEXT; o->s = s_guest; return true; }
static bool v_guest_bad(ls_val_t *o) { o->kind = LS_VAL_INT; o->i = s_guest_bad; return true; }
static bool v_saved(ls_val_t *o)   { o->kind = LS_VAL_INT; o->i = (long)s_saved; return true; }
/* Which manifest the next check reads: DEV, STABLE (once) or CUSTOM. */
static bool v_channel(ls_val_t *o)
{
    o->kind = LS_VAL_TEXT;
    o->s = s_stable_once ? "STABLE" : !strcmp(s_url, DEV_URL) ? "DEV"
         : !strcmp(s_url, DEFAULT_URL) ? "STABLE" : "CUSTOM";
    return true;
}
static ls_act_status_t a_channel(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    (void)out;
    if (__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE) || s_state == LS_OTA_ST_RESTARTING) return LS_ACT_BUSY;
    s_stable_once = !s_stable_once && strcmp(s_url, DEFAULT_URL);
    memset(&s_man, 0, sizeof(s_man));
    s_state = LS_OTA_ST_IDLE;
    return LS_ACT_OK;
}
static bool v_restart(ls_val_t *o) { o->kind = LS_VAL_INT; o->i = restart_left(); return true; }
static bool v_trial(ls_val_t *o)
{
    o->kind = LS_VAL_INT;
    o->i = ls_ota_trial_left(__atomic_load_n(&s_trial_state, __ATOMIC_ACQUIRE),
                             s_trial_end_us, esp_timer_get_time());
    return true;
}

/* The UPDATE button: check, or install what the check found. */
static ls_act_status_t a_step(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    (void)out;
    if (s_state == LS_OTA_ST_RESTARTING) {
        /* The new build is written and waiting: this is RESTART. */
        if (!restart_left()) return LS_ACT_BUSY;
        s_restart_now = true;
        return LS_ACT_OK;
    }
    if (__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE)) return LS_ACT_BUSY;
    /* A question is answered with ota.park, never by another step. */
    if (s_state == LS_OTA_ST_ASK) return LS_ACT_BUSY;
    switch (start_job(s_state == LS_OTA_ST_AVAILABLE ? (s_stable_once ? JOB_FORCE : JOB_INSTALL) : JOB_CHECK)) {
    case JOB_STARTED: return LS_ACT_OK;
    case JOB_BUSY:    return LS_ACT_BUSY;
    default:          return LS_ACT_FAILED;
    }
}

#if LS_HAS_NATIVE_GUESTS
/* The answer to "park it?": yes saves the app and installs, no goes back to
   the build on offer with nothing changed. */
static ls_act_status_t a_park(const ls_args_t *in, ls_val_t *out)
{
    (void)out;
    if (__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE) || s_state != LS_OTA_ST_ASK) return LS_ACT_BUSY;
    if (!in->v[0].i) {
        s_state = LS_OTA_ST_AVAILABLE;
        return LS_ACT_OK;
    }
    switch (start_job(JOB_PARK)) {
    case JOB_STARTED: return LS_ACT_OK;
    case JOB_BUSY:    return LS_ACT_BUSY;
    default:          return LS_ACT_FAILED;
    }
}

#include "tui/ls_icons.h"
#include "esp_rom_sys.h"
#include <sys/stat.h>
#include "ls_module_store.inc"

static tui_rect game_play, game_back, game_manager;
static bool is_hl, game_ready, slots_new;
static char guest_title[16];
static const char *game_note = "Quit to return to LakeShark";

static esp_err_t game_slot(void *start)
{
    const esp_partition_t *home = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *game = esp_ota_get_next_update_partition(NULL);
    esp_app_desc_t desc;
    if (!home || !game || !boot || home->address != boot->address ||
        home->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0 || home->address != 0x10000 ||
        game->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_1 || home->size != game->size ||
        game->address != home->address + home->size ||
        (home->size != 0x480000 && home->size != 0x5c0000) ||
        !slot_guest(game, &desc))
        return ESP_ERR_NOT_FOUND;
    if (!start) {
        is_hl = !strncmp(desc.project_name, "lakeshark_hl_tdp4", sizeof(desc.project_name));
        guest_name(&desc, guest_title);
        return ESP_OK;
    }
    if (!home_settled(home)) return ESP_ERR_INVALID_STATE;
    return esp_ota_set_boot_partition(game);
}

static void game_start(void)
{
    if (!ls_ota_c6_acquire()) {
        game_note = "Update busy or still on trial";
        return;
    }
    struct stat file;
    if (is_hl && (stat("/sdcard/valve/maps/c0a0.bsp", &file) != 0 ||
        stat("/sdcard/valve/halflife.wad", &file) != 0)) {
        game_note = "Check the valve folder on SD";
    } else if (ls_nvs_run(game_slot, &game_play, 0) != ESP_OK) {
        game_note = "Game slot unavailable";
    } else {
        ls_panel_blank(BLANK_FADE_MS);
        vTaskDelay(pdMS_TO_TICKS(80));
        // Reset both SDMMC slots including the hosted C6 link. A CPU-only
        // restart can leave the card timing out on its first data request.
        esp_rom_software_reset_system();
    }
    ls_ota_c6_release();
}

static void game_enter(void)
{
    /* MODULES may have parked or swapped the guest since boot. */
    game_ready = !mod_working() && ls_nvs_run(game_slot,NULL,0)==ESP_OK;
    if (!game_ready) {
        game_note = slots_new ? "Open MODULES to load a guest" : "Slot 2 is empty";
    } else game_note = is_hl ? "Quit to return to LakeShark" : "Reset to return to LakeShark";
    game_play = game_back = game_manager = tui_rect_make(0,0,0,0);
}

static bool game_hit(tui_rect b, int x, int y);
#include "ls_module_ui.inc"

static void game_draw(tui_surface *sf, tui_rect a)
{
    const int mid = a.x + a.w/2, y = a.y + a.h/2;
    const uint8_t ink = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    tui_fill(sf, a, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    if (a.w < 34 || a.h < 13) {
        game_play = game_back = game_manager = tui_rect_make(0,0,0,0);
        tui_put_str(sf, a, a.x, a.y, "Open full screen", ink);
        return;
    }
    tui_put_str(sf, a, mid-(int)strlen(guest_title)/2, y-4, guest_title, ink);
    tui_put_str(sf, a, mid-11, y-2, "Native module   Slot 2", TUI_ATTR(TUI_WHITE,TUI_BLACK));
    tui_put_str(sf, a, mid-(int)strlen(game_note)/2, y-1, game_note, ink);
    /* No PLAY over an empty slot, no MODULES where the table has no room. */
    game_play = game_ready ? tui_rect_make(mid-16,y+1,10,3) : tui_rect_make(0,0,0,0);
    game_back = tui_rect_make(mid+6,y+1,10,3);
    game_manager = slots_new ? tui_rect_make(mid-5,y+1,10,3) : tui_rect_make(0,0,0,0);
    tui_rect keys[]={game_play,game_manager,game_back};
    const char *names[]={is_hl?"PLAY":"OPEN","MODULES","BACK"};
    for (int i=0;i<3;i++) {
        if (!keys[i].w) continue;
        ls_fill_dither(sf,keys[i],LS_DITHER_LIGHT,TUI_CYAN);
        tui_box(sf,keys[i],NULL,i==0 ? MC_TITLE : MC_EDGE);
        tui_put_str(sf,keys[i],keys[i].x+(10-(int)strlen(names[i]))/2,y+2,names[i],MC_LIT);
    }
    mod_water(sf,tui_rect_make(mid-16,y+5,32,a.y+a.h-y-6),(unsigned)(esp_timer_get_time()/85000));
}

static bool game_hit(tui_rect b, int x, int y)
{
    return x >= b.x && x < b.x+b.w && y >= b.y && y < b.y+b.h;
}

static bool game_touch(int x, int y)
{
    if (game_hit(game_manager,x,y)) ls_app_open_id("modules");
    else if (game_hit(game_play,x,y)) game_start();
    else if (game_hit(game_back,x,y)) {
        const ls_app_t *home = ls_app_by_id("home");
        ls_tui_screen_show(home ? ls_tui_screen_index_of(home->screen) : 0);
    }
    return true;
}


static esp_err_t layout_job(void *out)
{
    *(bool *)out = slots_expanded();
    return ESP_OK;
}

void ls_ota_register_game(void)
{
    ls_panel_fb_t fb;
    if (!ls_panel_fb(&fb) || fb.width != 568 || fb.height != 1232) return;
    /* Boards updated over Wi-Fi keep the original table, where MODULES can
       do nothing; a guest installed there by USB still gets its tile. */
    ls_nvs_run(layout_job, &slots_new, 0);
    if (slots_new) mod_register();
    if (ls_nvs_run(game_slot, NULL, 0) != ESP_OK) return;
    static const ls_app_doc_t doc = {
        .purpose = "Restart into the installed native module.",
        .records = LS_APP_RECORDS_AUTOMATIC,
        .record_note = "A reset returns to LakeShark.",
        .gps = LS_APP_GPS_UNUSED
    };
    static const ls_tui_screen_t screen = {
        .name = guest_title, .hint = "OPEN  restart into module",
        .enter = game_enter, .draw = game_draw, .touch = game_touch
    };
    const ls_app_t app = {
        .id = is_hl ? "halflife" : "native_slot", .name = guest_title, .sub = is_hl ? "Xash3D" : "Slot 2",
        .hue = TUI_CYAN, .cat = LS_APP_EXTRA, .icon = LS_ICON_CHIP,
        .screen = &screen, .doc = &doc
    };
    int rc = ls_app_register(&app);
    if (rc < 0) ESP_LOGW(TAG, "Native slot: %s", ls_app_register_why(rc));
}
#endif

void ls_ota_publish(void)
{
    static bool done;
    if (done) return;
    done = true;
    ls_p25_packs_publish();
    ls_c6_publish();
    ls_wifi_publish();
    ls_value_publish("ota.state", NULL, v_state);
    ls_value_publish("ota.stage", NULL, v_stage);
    ls_value_publish("ota.got", "B", v_got);
    ls_value_publish("ota.size", "B", v_size);
    ls_value_publish("ota.build", NULL, v_build);
    ls_value_publish("ota.notes", NULL, v_notes);
    ls_value_publish("ota.notify", NULL, v_notify);
    ls_value_publish("ota.running", NULL, v_running);
    ls_value_publish("ota.failed", NULL, v_failed);
    ls_value_publish("ota.trial", "s", v_trial);
    ls_value_publish("ota.restart", "s", v_restart);
    ls_value_publish("ota.channel", NULL, v_channel);
    ls_value_publish("ota.guest", NULL, v_guest);
    ls_value_publish("ota.guest_bad", NULL, v_guest_bad);
    ls_value_publish("ota.saved", "%", v_saved);
    ls_action_register("ota.channel", "", LS_CAP_STORE, a_channel,
                       "the next check reads the public stable channel once, or this board's own again");
    ls_action_register("ota.step", "", LS_CAP_STORE | LS_CAP_POWER, a_step,
                       "check for an update, install the one found, or restart into it");
#if LS_HAS_NATIVE_GUESTS
    ls_action_register("ota.park", "i", LS_CAP_STORE | LS_CAP_POWER, a_park,
                       "1 parks the app in slot 2 on the SD card and installs, 0 keeps it");
#endif
    bool trial = false;
    ls_nvs_run(boot_state, &trial, 3072);
    ls_notify_add_probe(ota_notice);
    s_sched.seed = esp_random();
    static esp_timer_handle_t bg_timer;
    const esp_timer_create_args_t bg_args = { .callback = bg_tick, .name = "ota_bg" };
    if (esp_timer_create(&bg_args, &bg_timer) == ESP_OK)
        esp_timer_start_periodic(bg_timer, (uint64_t)BG_TICK_S * 1000000u);
    if (!trial) return;
    s_state = LS_OTA_ST_UPDATED;
    s_trial_end_us = esp_timer_get_time() + (int64_t)VALID_AFTER_S * 1000000;
    s_trial_next_us = s_trial_end_us;
    __atomic_store_n(&s_trial_state, LS_OTA_TRIAL_PENDING, __ATOMIC_RELEASE);
    const esp_timer_create_args_t args = { .callback = valid_timer, .name = "ota_valid" };
    if (esp_timer_create(&args, &s_valid_timer) != ESP_OK
        || esp_timer_start_once(s_valid_timer, (uint64_t)VALID_AFTER_S * 1000000u) != ESP_OK) {
        /* Keep rollback protection; the existing background timer polls health. */
        ESP_LOGW(TAG, "trial timer unavailable: still on trial");
    }
}

typedef struct {
    const esp_partition_t *run, *boot, *next;
    esp_ota_img_states_t   st;
    bool                   have_st;
} slots_t;

static esp_err_t read_slots(void *ctx)
{
    slots_t *s = ctx;
    s->run = esp_ota_get_running_partition();
    s->boot = esp_ota_get_boot_partition();
    s->next = esp_ota_get_next_update_partition(NULL);
    s->have_st = s->run && esp_ota_get_state_partition(s->run, &s->st) == ESP_OK;
    return ESP_OK;
}

static const char *st_name(esp_ota_img_states_t st)
{
    switch (st) {
    case ESP_OTA_IMG_NEW:            return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "on trial";
    case ESP_OTA_IMG_VALID:          return "kept";
    case ESP_OTA_IMG_INVALID:        return "invalid";
    case ESP_OTA_IMG_ABORTED:        return "rolled back";
    default:                         return "no record";
    }
}

static void print_state(void)
{
    ls_val_t v;
    v_state(&v);
    printf("ota: %s\n", v.s);
}

/* A span of seconds for the console: "45 s", "7 m", "23 h 57 m". */
static void span_text(char *out, size_t cap, int64_t secs)
{
    if (secs < 120)       snprintf(out, cap, "%lld s", (long long)secs);
    else if (secs < 3600) snprintf(out, cap, "%lld m", (long long)(secs / 60));
    else                  snprintf(out, cap, "%lld h %lld m", (long long)(secs / 3600), (long long)((secs / 60) % 60));
}

static int ota_cmd(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "";
    if (!strcmp(sub, "notes")) {
        /* The pop-up a first boot after an install shows, queued now. */
        snprintf(s_note, sizeof(s_note), "%s", LS_BUILD_NOTES);
        s_note_title = "UPDATED";
        __atomic_store_n(&s_note_pending, true, __ATOMIC_RELEASE);
        printf("ota: notes queued: %s\n", s_note);
        return 0;
    }
    if (!strcmp(sub, "check") || !strcmp(sub, "install")) {
        const bool install = !strcmp(sub, "install");
        const bool force = install && argc > 2 && !strcmp(argv[2], "force");
        const bool park = install && argc > 2 && !strcmp(argv[2], "park");
        if (park && s_state != LS_OTA_ST_ASK) s_ask_force = false;
        const start_t started = start_job(park ? JOB_PARK : install ? (force ? JOB_FORCE : JOB_INSTALL) : JOB_CHECK);
        if (started != JOB_STARTED) {
            printf("ota: %s\n", started == JOB_BUSY ? "busy" : s_reason);
            return 1;
        }
        if (install) {
            printf("ota: installing; `ota` shows progress\n");
            return 0;
        }
        for (int i = 0; i < 900 && __atomic_load_n(&s_busy, __ATOMIC_ACQUIRE); i++)
            vTaskDelay(pdMS_TO_TICKS(100));
        if (__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE)) {
            LS_FPUTS(msg_ls_ota_ota_still_checking_after, "ota: still checking after 90 s; `ota` shows the result\n", stdout);
            return 1;
        }
        print_state();
        if (s_state == LS_OTA_ST_AVAILABLE || (s_state == LS_OTA_ST_CURRENT && !s_nothing))
            printf("ota: server %s, %lu bytes, %s\n", s_man.build, (unsigned long)s_man.size, s_man.url);
        return s_state == LS_OTA_ST_FAILED;
    }
    if (!strcmp(sub, "url")) {
        if (argc > 2) {
            if (__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE)) {
                LS_FPUTS(msg_ls_ota_ota_busy_change_the, "ota: busy; change the manifest when the job is done\n", stdout);
                return 1;
            }
            const char *url = !strcmp(argv[2], "dev") ? DEV_URL : argv[2];
            const bool def = !strcmp(url, "default") || !strcmp(url, OLD_DEFAULT_URL);
            if (!def && strncmp(url, "https://", 8)) {
                printf("ota: the manifest must be on https\n");
                return 1;
            }
            if (ls_nvs_run(url_save, def ? NULL : (void *)url, 3072) != ESP_OK) {
                printf("ota: could not save\n");
                return 1;
            }
            snprintf(s_url, sizeof(s_url), "%s", def ? DEFAULT_URL : url);
            s_stable_once = false;
            s_state = LS_OTA_ST_IDLE;
        }
        printf("ota: manifest %s\n", s_url);
        if (s_read_dir[0]) printf("ota: last read from %s (board %s)\n", s_read_dir, BOARD_NAME);
        return 0;
    }
    if (!strcmp(sub, "stable")) {          /* the CHANNEL key: stable once, or back */
        a_channel(NULL, NULL);
        printf("ota: next check reads %s\n", job_url());
        return 0;
    }
    if (!strcmp(sub, "restart")) {
        if (!restart_left()) { LS_FPUTS(msg_ls_ota_ota_nothing_written_is, "ota: nothing written is waiting to restart\n", stdout); return 1; }
        s_restart_now = true;
        printf("ota: restarting\n");
        return 0;
    }
    if (!strcmp(sub, "valid")) {
        const esp_err_t e = ls_nvs_run(mark_valid, NULL, 3072);
        if (e == ESP_OK) __atomic_store_n(&s_trial_state, LS_OTA_TRIAL_VALID, __ATOMIC_RELEASE);
        printf("ota: mark valid: %s\n", esp_err_to_name(e));
        return e != ESP_OK;
    }
    if (*sub) {
        LS_FPUTS(msg_ls_ota_usage_ota_check_install, "usage: ota [check | install [force|park] | restart | url [URL|default] | valid]\n", stdout);
        return 1;
    }
    slots_t s = { 0 };
    ls_nvs_run(read_slots, &s, 3072);
    char ip[20];
    ls_wifi_sta_ip(ip, sizeof(ip));
    LS_PRINTF(fmt_ls_ota_ota_running_from_boots, "ota: running %s from %s (%s); boots %s; next %s\n", running_build(),
           s.run ? s.run->label : "?", s.have_st ? st_name(s.st) : "no record",
           s.boot ? s.boot->label : "?", s.next ? s.next->label : "none");
    printf("ota: manifest %s%s\n", s_url, s_stable_once ? " (next check: stable, once)" : "");
    if (s_failed[0]) printf("ota: last build that did not start: %s\n", s_failed);
    LS_PRINTF(fmt_ls_ota_ota_wifi_task_stack, "ota: wifi %s %s; task stack left %u; internal free %u\n",
           ls_wifi_sta_connected() ? "up" : "down", ip, s_stack_left,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    print_state();
    const int64_t now_s = esp_timer_get_time() / 1000000;
    s_sched.enabled = settings_get_update_check();
    const int64_t next = ls_ota_bg_next_s(&s_sched);
    printf("ota: background check %s", s_sched.enabled ? "Daily" : "Off");
    if (!s_sched.enabled)    printf(", no background traffic\n");
    else if (next < 0)       printf(", waits for WiFi to connect\n");
    else if (next > now_s) {
        char in[24], at[24], up[24];
        span_text(in, sizeof(in), next - now_s);
        span_text(at, sizeof(at), next);
        span_text(up, sizeof(up), now_s);
        printf(", next in %s (at uptime %s), uptime now %s\n", in, at, up);
    }
    else                     printf(", due now, waiting for a clear moment\n");
    LS_PRINTF(fmt_ls_ota_ota_background_runs_last, "ota: background runs %d, last stopped by%s%s%s%s%s; newer build %s; announced %s\n", s_bg_runs,
           s_bg_blockers & LS_OTA_BG_BUSY_JOB ? " job" : "", s_bg_blockers & LS_OTA_BG_BUSY_RF ? " rf" : "",
           s_bg_blockers & LS_OTA_BG_LOW_HEAP ? " heap" : "", s_bg_blockers & LS_OTA_BG_NO_WIFI ? " wifi" : "",
           s_bg_blockers ? "" : " nothing", s_notify ? "known" : "none", s_announced[0] ? s_announced : "none");
    return 0;
}

void ls_ota_console_register(void)
{
    static const esp_console_cmd_t c = {
        .command = "ota",
        .help = LS_TXT(con_ls_ota_ota_help, "Updates over WiFi: 'ota' states, 'ota check', 'ota install [force|park]', "
                "'ota restart', 'ota url [URL|default|dev]', 'ota valid'"),
        .hint = LS_TXT(con_ls_ota_ota_hint, "[check|install [force|park]|restart|url [URL|default|dev]|valid]"),
        .func = ota_cmd,
        .argtable = NULL,
    };
    esp_console_cmd_register(&c);
}

/* Data consumers share OTA's TLS trust, bounded waits and host fallback. */
esp_http_client_handle_t ls_ota_open_data(const char *url, const char *token,
                                        int64_t deadline, int64_t *length, int *status)
{
    char other[256];
    if (!ls_ota_other_host(url, other, sizeof(other))) { *status = -2; return NULL; }
    return open_url_fallback(url, 2000, deadline, length, status, token, NULL, 0);
}

/* ls_fetch: any https URL, `from` bytes in (0: the whole body). Update-host
   URLs get the same other-host and GitHub fallback as a manifest. */
esp_http_client_handle_t ls_ota_open_from(const char *url, const char *token, uint32_t from,
                                        int64_t deadline, int64_t *length, int *status)
{
    if (strncmp(url, "https://", 8)) { *status = -2; return NULL; }
    return open_url_fallback(url, 8000, deadline, length, status, token, NULL, from);
}
bool ls_ota_rf_busy(void) { return rf_busy(); }
