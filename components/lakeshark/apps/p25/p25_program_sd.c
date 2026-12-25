/* the device half of the PROGRAM session - SD, PSRAM and the worker. */

#include "../../core/ls_mem_plain.h"
#include "p25_program.h"
#include "p25_sites.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "p25_controls.h"
#include "ls_gps.h"
#include "p25_state.h"
#include "scan_ctrl.h"
#include "ls_textpack.h"

static const char *TAG = "p25prog";

/* The worker only reads a FAT volume and copies memory.  It never touches
 * flash, so its stack has no cache-disabled requirement () and the
 * profile path is fixed to the SD mount so it cannot be pointed at SPIFFS,
 * where a read would.  4 KiB covers fopen/fread on esp_vfs_fat. */
#define P25_PROGRAM_WORKER_STACK_BYTES 4096
#define P25_PROGRAM_WORKER_PRIORITY    4

static p25_program_t *s_program;
static portMUX_TYPE   s_program_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool  s_worker_live;
static p25_program_t *s_pending;
static unsigned s_generation, s_worker_generation, s_pending_generation;


static const ls_radio_range_t s_tune_ranges[] = {
    { P25_CONTROL_TUNER_MIN_HZ, P25_CONTROL_TUNER_MAX_HZ },
};
static const p25_profile_parse_config_t s_parse_config = {
    s_tune_ranges, sizeof(s_tune_ranges) / sizeof(s_tune_ranges[0]),
};

/* ------------------------------------------------------------- session --- */

static void on_roster_switched(p25_scan_ctrl_t *sc);

/* Allocate outside the critical section and discard the loser, because
 * heap_caps_malloc cannot be called with interrupts off.  Two tasks can reach
 * here first: the UI pressing RELOAD and p25_on_enter re-applying. */
static p25_program_t *program_session(void)
{
    if (s_program) return s_program;

    p25_program_t *fresh = heap_caps_malloc(sizeof(*fresh), MALLOC_CAP_SPIRAM);
    if (!fresh) {
        ESP_LOGE(TAG, "no PSRAM for the %u-byte PROGRAM session",
                 (unsigned)sizeof(*fresh));
        return NULL;
    }
    p25_program_init(fresh);

    p25_program_t *loser = NULL;
    portENTER_CRITICAL(&s_program_lock);
    if (s_program) loser = fresh;
    else           s_program = fresh;
    portEXIT_CRITICAL(&s_program_lock);

    if (loser) heap_caps_free(loser);
    p25_scan_set_roster_switched(on_roster_switched);
    return s_program;
}

const p25_program_t *p25_program_session(void) { return s_program; }

/* ------------------------------------------------------------------ SD --- */

static p25_program_result_t sd_read(void *ctx, const char *path, char *dst,
                                    size_t cap, size_t *out_len)
{
    (void)ctx;

    struct stat st;
    if (stat(path, &st) != 0) return P25_PROGRAM_ERR_NOT_FOUND;
    if (!S_ISREG(st.st_mode)) return P25_PROGRAM_ERR_NOT_FOUND;
    if (st.st_size < 0) return P25_PROGRAM_ERR_READ;

    if ((size_t)st.st_size > cap) return P25_PROGRAM_ERR_TOO_LARGE;

    FILE *fp = fopen(path, "rb");
    if (!fp) return P25_PROGRAM_ERR_READ;
    size_t want = (size_t)st.st_size;
    size_t got = want ? fread(dst, 1, want, fp) : 0;
    int bad = ferror(fp);
    fclose(fp);
    if (bad || got != want) return P25_PROGRAM_ERR_READ;

    *out_len = got;
    return P25_PROGRAM_OK;
}

/* ------------------------------------------------------------------ ops --- */

static void op_release(void *user)
{
    (void)user;
    p25_return_to_control();
}

/* A profile's auto_follow= belongs to its system, like its roster: kept
 * here and stored with the roster in op_roster. It never sets the global
 * switch, which a profile used to turn off for every system, on every P25
 * entry (apply_profile calls this on a restore too). */
static bool s_profile_auto_follow = true;

static void op_auto_follow(void *user, bool enabled)
{
    (void)user;
    s_profile_auto_follow = enabled;
}

static void op_phase2_follow(void *user, bool enabled)
{
    (void)user;
    p25_set_phase2_follow(enabled);
}

static void op_encrypted_policy(void *user, bool skip_enabled, uint32_t skip_ms)
{
    (void)user;
    (void)p25_set_leave_on_encrypted(skip_enabled);
    (void)p25_set_encrypted_skip_ms(skip_ms);
}

static void op_demod_preference(void *user, int preference)
{
    (void)user;
    p25_demod_set_preference(preference);
}

/* The profile's system, from set_roster_system, for the roster ops that
 * follow it in the same apply. */
static uint32_t s_profile_wacn;
static uint16_t s_profile_sysid;

static void op_roster_system(void *user, uint32_t wacn, uint16_t sysid)
{
    (void)user;
    s_profile_wacn = wacn;
    s_profile_sysid = sysid;
}

static void op_roster(void *user, const p25_profile_talkgroup_t *talkgroups,
                      size_t count)
{
    (void)user;
    p25_scan_ctrl_t *sc = &g_p25_scan;
    p25_program_apply_roster(sc, talkgroups, count);
    sc->roster_follow_off = !s_profile_auto_follow;
    /* Scope it: to the system the profile names, else to the system on the
     * air now, else unscoped until one is named. */
    if (s_profile_sysid)
        p25_scan_roster_bind(sc, s_profile_wacn, s_profile_sysid);
    else if (sc->current_sys.valid)
        p25_scan_roster_bind(sc, sc->current_sys.wacn, sc->current_sys.sysid);
    else
        p25_scan_roster_bind(sc, 0, 0);
    /* The allow list and hold are persisted state; the profile has just
     * replaced them, so write through like every other roster mutation. */
    p25_scan_persist_save_now();
    /* A profile for another system is stored for it; the radio keeps the
     * roster of the system it is on. */
    (void)p25_scan_roster_resync(sc);
}

static void op_cqpsk_loops(void *user, const p25_cqpsk_config_t *config)
{
    (void)user;
    (void)p25_set_cqpsk_config(config);
}

static void op_restore_roster(void *user,
                              const p25_profile_talkgroup_t *talkgroups,
                              size_t count)
{
    (void)user;
    /* Ranks belong to the profile's system: not onto another's roster. */
    if (s_profile_sysid && g_p25_scan.roster_sys.valid &&
        (g_p25_scan.roster_sys.sysid != s_profile_sysid ||
         (s_profile_wacn && g_p25_scan.roster_sys.wacn &&
          g_p25_scan.roster_sys.wacn != s_profile_wacn))) return;
    p25_program_restore_roster(&g_p25_scan, talkgroups, count);
}

static void op_set_control(void *user, uint64_t control_hz)
{
    (void)user;
    p25_set_control_channel(control_hz);
}

static const p25_program_ops_t s_ops = {
    .release              = op_release,
    .set_auto_follow      = op_auto_follow,
    .set_phase2_follow    = op_phase2_follow,
    .set_encrypted_policy = op_encrypted_policy,
    .set_cqpsk_loops      = op_cqpsk_loops,
    .set_demod_preference = op_demod_preference,
    .set_roster_system    = op_roster_system,
    .set_roster           = op_roster,
    .restore_roster       = op_restore_roster,
    .set_control          = op_set_control,
    .user                 = NULL,
};

/* A newly named system's stored roster has no priorities: put the active
 * profile's back when the system is the one it names. */
static void on_roster_switched(p25_scan_ctrl_t *sc)
{
    if (sc != &g_p25_scan) return;
    (void)p25_program_roster_switched(s_program, &sc->roster_sys, &s_ops);
}

/* ---------------------------------------------------------- last profile --- */
/* /sdcard/p25_last.txt remembers the last profile that loaded, so P25
 * can load it again after a reset (issue 36). One line: '1' (load it when P25
 * opens, the default) or '0', then the path. Written by the PROGRAM worker
 * (priority 4), never by the decoder task; read once at P25 entry. */
#define P25_LAST_FILE "/sdcard/p25_last.txt"

/* Returns the auto-load flag; path is "" when nothing is remembered. */
static bool last_read(char *path, size_t cap)
{
    int on = '1';
    path[0] = '\0';
    FILE *f = fopen(P25_LAST_FILE, "rb");
    if (f) {
        on = fgetc(f);
        if (!fgets(path, (int)cap, f)) path[0] = '\0';
        fclose(f);
    }
    path[strcspn(path, "\r\n")] = '\0';
    return on != '0';
}

static bool last_write(bool on, const char *path)
{
    FILE *f = fopen(P25_LAST_FILE, "wb");
    if (!f) return false;
    bool ok = fprintf(f, "%c%s\n", on ? '1' : '0', path) > 0;
    return fclose(f) == 0 && ok;
}

/* The sites pack picks its own profile, so it is not one to come back to. */
static void last_remember(const char *path)
{
    char old[P25_PROGRAM_PATH_MAX];
    bool on = last_read(old, sizeof(old));
    if (strcmp(old, path) && strcmp(path, "/sdcard/p25/sites")) (void)last_write(on, path);
}

int p25_program_last_auto(int set)
{
    char path[P25_PROGRAM_PATH_MAX];
    bool on = last_read(path, sizeof(path));
    if (set < 0) return on;
    return last_write(set, path) ? set : -1;
}

/* --------------------------------------------------------------- worker --- */

static void p25_program_worker(void *arg)
{
    p25_program_t *program = (p25_program_t *)arg;

    p25_program_staging_t *staging =
        ls_mem_plain(heap_caps_malloc(sizeof(*staging), MALLOC_CAP_SPIRAM));
    if (!staging) {
        ESP_LOGE(TAG, "no PSRAM for %u bytes of staging - reload refused",
                 (unsigned)sizeof(*staging));
        (void)p25_program_abandon(program, P25_PROGRAM_ERR_NO_MEMORY);
    } else {
        p25_program_result_t result =
            p25_program_reload(program, sd_read, NULL, staging,
                               &s_parse_config, &(p25_program_ops_t){0});
        heap_caps_free(staging);

        if (result == P25_PROGRAM_OK) {
            sys_log(1, "Profile: %s / %s  %u control",
                    program->active.system_name, program->active.site_name,
                    (unsigned)program->active.control_count);
            last_remember(program->active_path);
        } else {
            char reason[96];
            p25_program_format_status(program, reason, sizeof(reason));
            sys_log(4, "Profile load failed: %s", reason);
        }
    }

    portENTER_CRITICAL(&s_program_lock);
    bool keep = s_worker_generation == s_generation;
    if (keep) { s_pending = program; s_pending_generation = s_worker_generation; }
    s_worker_live = false;
    portEXIT_CRITICAL(&s_program_lock);
    if (!keep) heap_caps_free(program);
    else p25_owner_wake();
    vTaskDelete(NULL);
}

/* The mount the worker is allowed to read, with its trailing separator, so
 * "/sdcardX/..." cannot pass a prefix test that "/sdcard" alone would. */
#define P25_PROGRAM_CARD_PREFIX "/sdcard/"

static bool profile_path_on_card(const char *path)
{
    if (!path) return false;
    if (strncmp(path, P25_PROGRAM_CARD_PREFIX,
                sizeof(P25_PROGRAM_CARD_PREFIX) - 1) != 0) return false;
    /* One ".." anywhere is enough to leave the mount, and refusing the whole
     * path is cheaper than normalising it. */
    return strstr(path, "..") == NULL;
}

static char s_requested_path[P25_PROGRAM_PATH_MAX];
static bool s_request_pending;
static bool request_reload_path(const char *path)
{
    if (!p25_owner_current()) {
        if (!p25_owner_active()) return false;
        portENTER_CRITICAL(&s_program_lock);
        bool ok = !s_request_pending && !s_worker_live && !s_pending &&
                  path && strlen(path) < sizeof(s_requested_path);
        if (ok) {
            strcpy(s_requested_path, path);
            s_request_pending = true;
        }
        portEXIT_CRITICAL(&s_program_lock);
        if (ok) p25_owner_wake();
        return ok;
    }
    p25_program_t *program = program_session();
    if (!program) return false;
    if (s_worker_live) return false;
    if (s_pending || !p25_owner_current()) return false;
    (void)p25_program_survey_cancel(program,
                                    P25_SURVEY_CANCEL_PROFILE_CHANGE, &s_ops);
    p25_program_t *copy = heap_caps_malloc(sizeof(*copy), MALLOC_CAP_SPIRAM);
    if (!copy) return false;
    if (!p25_program_claim(program, path)) { heap_caps_free(copy); return false; }
    *copy = *program;
    s_worker_generation = s_generation;

    s_worker_live = true;
    if (xTaskCreate(p25_program_worker, "p25_prog",
                    P25_PROGRAM_WORKER_STACK_BYTES, copy,
                    P25_PROGRAM_WORKER_PRIORITY, NULL) != pdPASS) {
        s_worker_live = false;
        heap_caps_free(copy);
        (void)p25_program_abandon(program, P25_PROGRAM_ERR_NO_MEMORY);
        ESP_LOGE(TAG, "PROGRAM worker task could not be created");
        return false;
    }
    return true;
}

void p25_program_service_now(void)
{
    portENTER_CRITICAL(&s_program_lock);
    p25_program_t *pending = s_pending;
    s_pending = NULL;
    unsigned generation = s_generation, pending_generation = s_pending_generation;
    bool requested = s_request_pending;
    char path[P25_PROGRAM_PATH_MAX];
    if (requested) strcpy(path, s_requested_path);
    s_request_pending = false;
    portEXIT_CRITICAL(&s_program_lock);
    if (pending) {
        (void)p25_program_commit_staged(s_program, pending, pending_generation,
                                        generation, &s_ops);
        heap_caps_free(pending);
    }
    if (requested) (void)request_reload_path(path);
}

void p25_program_exit_now(void)
{
    portENTER_CRITICAL(&s_program_lock);
    s_generation++;
    s_request_pending = false;
    p25_program_t *pending = s_pending;
    s_pending = NULL;
    portEXIT_CRITICAL(&s_program_lock);
    if (pending) heap_caps_free(pending);
    if (s_program) {
        /* Exit never issues a tune into the next app's scan session. */
        (void)p25_program_survey_cancel(s_program, P25_SURVEY_CANCEL_APP_EXIT,
                                        &(p25_program_ops_t){0});
        (void)p25_program_abandon(s_program, P25_PROGRAM_ERR_BUSY);
    }
}

bool p25_program_request_reload(void)
{
    return request_reload_path(P25_PROGRAM_DEFAULT_PATH);
}

bool p25_program_request_reload_path(const char *path)
{
    if (!profile_path_on_card(path)) {
        ESP_LOGE(TAG, "refusing a profile path off the card: %s",
                 path ? path : "(null)");
        return false;
    }
    return request_reload_path(path);
}

/* P25 entry: with nothing loaded this boot, load the remembered profile.
 * A GPS sites pack picks its own profile, so it wins. A file that is gone
 * fails like any reload: LAST LOAD says why and nothing changes. */
bool p25_program_load_last_on_entry(void)
{
    const p25_program_t *p = s_program;
    if (p && (p->active_valid || p->state == P25_PROGRAM_BUSY)) return false;
    p25_sites_status_t sites;
    p25_sites_status(&sites);
    if (sites.enabled && sites.packs) return false;
    char path[P25_PROGRAM_PATH_MAX];
    return last_read(path, sizeof(path)) && path[0] && p25_program_request_reload_path(path);
}

static void program_step(uint32_t arg) { (void)p25_program_step_control_now((int32_t)arg); }
bool p25_program_step_control_now(int delta)
{
    if (!p25_owner_current()) return p25_owner_post(program_step, (uint32_t)delta);
    if (!s_program) return false;
    return p25_program_step_control(s_program, delta, &s_ops);
}

static void program_reapply(uint32_t arg);
bool p25_program_reapply_now(void)
{
    if (!p25_owner_current()) return p25_owner_post(program_reapply, 0);
    if (!s_program) return false;
    return p25_program_reapply(s_program, &s_ops);
}

static void program_reapply(uint32_t arg) { (void)arg; (void)p25_program_reapply_now(); }

static void program_survey(uint32_t arg) { (void)arg; (void)p25_program_survey_start_now(); }
bool p25_program_survey_start_now(void)
{
    if (!p25_owner_current()) return p25_owner_post(program_survey, 0);
    if (!s_program) return false;
    return p25_program_survey_start(
        s_program, (uint32_t)(esp_timer_get_time() / 1000LL),
        (uint32_t)P25.dsd_bch_ok_count, P25.p25_tsbk_ok_count, &s_ops);
}

bool p25_program_survey_poll_now(uint32_t now_ms, uint32_t valid_nids,
                                 uint32_t valid_tsbks)
{
    if (!s_program) return false;
    return p25_program_survey_poll(s_program, now_ms, valid_nids, valid_tsbks,
                                   &s_ops);
}

static void program_cancel(uint32_t arg) { (void)p25_program_survey_cancel_now((p25_survey_cancel_t)arg); }
bool p25_program_survey_cancel_now(p25_survey_cancel_t reason)
{
    if (!p25_owner_current()) return p25_owner_post(program_cancel, reason);
    if (!s_program) return false;
    return p25_program_survey_cancel(s_program, reason, &s_ops);
}

bool p25_program_survey_active_now(void)
{
    return p25_program_survey_active(s_program);
}

bool p25_program_site_now(const p25_profile_t *profile, unsigned control)
{
    if (!p25_owner_current() || !profile || control >= profile->control_count) return false;
    p25_program_t *p = program_session();
    if (!p || p->state == P25_PROGRAM_BUSY || p->geo_paused) return false;
    p->active = *profile; p->active_valid = true;
    p->selected_control = (uint8_t)control;
    p->state = P25_PROGRAM_LOADED;
    snprintf(p->active_path, sizeof(p->active_path), "/sdcard/p25/sites");
    return p25_program_reapply(p, &s_ops);
}
void p25_program_geo_resume_now(void)
{
    if (s_program) {
        s_program->geo_paused = false;
        memset(&s_program->geo, 0, sizeof(s_program->geo));
        s_program->geo.chosen = -1;
    }
}
int p25_program_geo_poll_now(bool may_tune)
{
    int packed = p25_sites_poll(may_tune);
    p25_sites_status_t sites;
    p25_sites_status(&sites);
    if (sites.packs || !sites.enabled ||
        (s_program && !strcmp(s_program->active_path, "/sdcard/p25/sites"))) return packed;
    if (!s_program || !s_program->active_valid || s_program->geo_paused ||
        !p25_geo_profile_has_sites(&s_program->active) || !ls_gps_running())
        return -1;
    static EXT_RAM_BSS_ATTR ls_gps_state_t gps;   /* decoder task only */
    ls_gps_get(&gps);
    const int index = p25_program_geo_poll(s_program, gps.fix, gps.lat_deg,
                                           gps.lon_deg, gps.last_fix_us,
                                           esp_timer_get_time(), may_tune,
                                           &s_ops);
    if (index >= 0)
        ESP_LOGI(TAG, "GEO: site %d, %.1f km away", index + 1,
                 s_program->geo.distance_m / 1000.0);
    return index;
}

void p25_program_format_geo_now(char *out, size_t out_size)
{
    p25_sites_status_t sites; p25_sites_status(&sites);
    if (!sites.enabled) { snprintf(out, out_size, "GPS sites OFF"); return; }
    if (sites.packs) {
        if (sites.distance_km >= 0)
            LS_SNPRINTF(t_p25_program_sd_gps_sites_s_s, out, out_size, "GPS sites %s: %s / %s, %.1f km", sites.state,
                     sites.system, sites.site, (double)sites.distance_km);
        else snprintf(out, out_size, "GPS sites %s", sites.state);
        return;
    }
    if (s_program && s_program->active_valid && !s_program->geo_paused &&
        p25_geo_profile_has_sites(&s_program->active) && !ls_gps_running()) {
        LS_SNPUTS(t_p25_program_sd_geo_waiting_gps_is, out, out_size, "GEO waiting: GPS is off - open GPS to start it");
        return;
    }
    p25_program_format_geo(s_program, esp_timer_get_time(), out, out_size);
}

/* Short, space-free form of p25_program_format_geo_now for the head link. */
void p25_program_geo_code_now(char *out, size_t out_size)
{
    p25_sites_status_t sites; p25_sites_status(&sites);
    if (!sites.enabled) { snprintf(out, out_size, "off"); return; }
    if (sites.packs) {
        snprintf(out, out_size, "%s", !strcmp(sites.state, "no fix") ? "nofix" : sites.state);
        return;
    }
    const p25_program_t *p = s_program;
    if (!p || !p->active_valid || !p25_geo_profile_has_sites(&p->active))
        snprintf(out, out_size, "off");
    else if (p->geo_paused)
        snprintf(out, out_size, "paused");
    else if (!ls_gps_running())
        snprintf(out, out_size, "gpsoff");
    else if (!p25_geo_ready(&p->geo, esp_timer_get_time()))
        snprintf(out, out_size, "nofix");
    else
        snprintf(out, out_size, "site%u/%u",
                 (unsigned)p->selected_control + 1u,
                 (unsigned)p->active.control_count);
}

/* ------------------------------------------------------- card listing --- */

#define P25_CARD_DIR  "/sdcard"
#define P25_CARD_MAX  48

static EXT_RAM_BSS_ATTR char s_card[P25_CARD_MAX][P25_PROGRAM_PATH_MAX];

static int card_order(const void *a, const void *b)
{
    return strcasecmp((const char *)a, (const char *)b);
}

bool p25_program_is_profile_name(const char *name)
{
    const size_t n = name ? strlen(name) : 0;
    return n >= 15 && !strncasecmp(name, "p25_profile", 11) &&
           !strcasecmp(name + n - 4, ".txt") && !strchr(name, '/') &&
           sizeof(P25_CARD_DIR "/") + n <= P25_PROGRAM_PATH_MAX;
}

/* The system= line, read from the head of the file. */
static void card_system(const char *path, char *out, size_t cap)
{
    static EXT_RAM_BSS_ATTR char head[2048];
    snprintf(out, cap, "-");
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t n = fread(head, 1, sizeof(head) - 1, f);
    fclose(f);
    head[n] = '\0';
    for (char *line = head; line && *line; ) {
        char *end = strchr(line, '\n');
        if (end) *end = '\0';
        while (*line == ' ' || *line == '\t') line++;
        if (!strncmp(line, "system=", 7)) {
            const char *v = line + 7;
            size_t len = strlen(v);
            while (len && (v[len - 1] == '\r' || v[len - 1] == ' ')) len--;
            if (len) snprintf(out, cap, "%.*s", (int)len, v);
            return;
        }
        line = end ? end + 1 : NULL;
    }
}

int p25_program_card_profile(int index, char *name, size_t name_cap,
                             char *system, size_t system_cap)
{
    int total = 0;
    DIR *d = opendir(P25_CARD_DIR);
    if (d) {
        const struct dirent *e;
        while ((e = readdir(d)) != NULL && total < P25_CARD_MAX) {
            if (!p25_program_is_profile_name(e->d_name)) continue;
            snprintf(s_card[total++], sizeof(s_card[0]), "%s", e->d_name);
        }
        closedir(d);
    }
    qsort(s_card, (size_t)total, sizeof(s_card[0]), card_order);
    if (index < 0 || index >= total) return total;
    if (name) snprintf(name, name_cap, "%s", s_card[index]);
    if (system) {
        char path[P25_PROGRAM_PATH_MAX + 8];
        snprintf(path, sizeof(path), P25_CARD_DIR "/%s", s_card[index]);
        card_system(path, system, system_cap);
    }
    return total;
}

bool p25_program_request_card_profile(const char *name)
{
    if (!p25_program_is_profile_name(name)) return false;
    char path[P25_PROGRAM_PATH_MAX];
    snprintf(path, sizeof(path), P25_CARD_DIR "/%s", name);
    return p25_program_request_reload_path(path);
}

const char *p25_program_active_name(void)
{
    const p25_program_t *p = s_program;
    if (!p || !p->active_valid) return NULL;
    const char *slash = strrchr(p->active_path, '/');
    return slash ? slash + 1 : p->active_path;
}
