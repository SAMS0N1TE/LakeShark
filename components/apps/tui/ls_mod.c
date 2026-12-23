/* Firmware modules: see ls_mod.h. */
#include "ls_mod.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(ESP_PLATFORM) && defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES && __has_include("ls_mod_table.inc")

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "core/ls_base64.h"
#include "core/ls_fetch.h"
#include "core/ls_nvs_safe.h"
#include "esp_attr.h"
#include "esp_elf.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lap.h"
#include "ls_psram_room.h"
#include "ls_rt_hook.h"
#include "ls_task_reap.h"
#include "ls_tui_screen.h"
#include "ls_tui_ui.h"
#include "ls_mod_config.h"
#include "mbedtls/sha256.h"

#define MOD_DIR_INTERNAL "/spiffs/apps"
#define MOD_DIR_CARD "/sdcard/apps"
#define MOD_URL "https://data.terminalbay.com/mod/"
#define MOD_MAX_BYTES (1024u * 1024u)
#define MOD_RETRY_MS 60000u

/* Critical sections of module code: a module's portMUX_TYPE statics would sit in
   PSRAM, so the prelude maps portENTER/EXIT_CRITICAL to these (one internal-RAM
   spinlock; sections are a few instructions, nesting is allowed). */
static portMUX_TYPE s_mod_crit = portMUX_INITIALIZER_UNLOCKED;
void ls_mod_crit_enter(void) { portENTER_CRITICAL(&s_mod_crit); }
void ls_mod_crit_exit(void) { portEXIT_CRITICAL(&s_mod_crit); }

typedef struct {
    const char *id;
    uint32_t size;
    uint8_t sha[32];
    uint8_t preload;    /* 1 modules.json "preload": loaded in the background after boot
                           2 "resident": loaded after boot too, but only on a board where
                             the user switched it on (MOD_DIR_INTERNAL/<id>.on) */
} ls_mod_info_t;
typedef struct {
    uint8_t mod, ordinal;
    const ls_tui_screen_t *proxy;
    char *hint;     /* a screen that rewrites its hint: the proxy's copy */
} ls_mod_screen_info_t;
#define LS_MOD_HINT_MAX 128

static void s_enter(int i);
static void s_leave(int i);
static void s_draw(int i, tui_surface *sf, tui_rect area);
static bool s_key(int i, ls_tk_t k, char ch);
static bool s_touch(int i, int col, int row);
#define LS_MOD_SCREEN(n)                                                                                \
    static void ls_mod_s##n##_enter(void) { s_enter(n); }                                               \
    static void ls_mod_s##n##_leave(void) { s_leave(n); }                                               \
    static void ls_mod_s##n##_draw(tui_surface *sf, tui_rect a) { s_draw(n, sf, a); }                   \
    static bool __attribute__((unused)) ls_mod_s##n##_key(ls_tk_t k, char c) { return s_key(n, k, c); } \
    static bool __attribute__((unused)) ls_mod_s##n##_touch(int c, int r) { return s_touch(n, c, r); }
#include "ls_mod_table.inc"

extern const uintptr_t ls_mod_exports[];
extern const char ls_mod_names[];
extern const uint32_t ls_mod_exports_count;

/* M_LINKED: read and linked off the UI task, its init not run yet. Nothing
   calls into it until load() runs the init and makes it M_LOADED. */
enum { M_UNKNOWN, M_STORED, M_ABSENT, M_LOADED, M_FAILED, M_LINKED };
static struct {
    uint8_t state;
    bool fetching, fetched_bad, bg;     /* bg: the fetch waits for a quiet moment (nobody asked) */
    bool resident;                      /* its .on file is there: load it as soon as boot has settled */
    uint8_t fails;
    int fetch_id;
    uint32_t next_try_ms;
    volatile uint8_t phase;             /* a load under way: LOAD_WAIT, LOAD_READ, LOAD_LINK */
    const ls_mod_desc_t *desc;
    esp_elf_t elf;
    char *fetch_buf;
    char why[48];
} mods[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
enum { LOAD_IDLE, LOAD_WAIT, LOAD_READ, LOAD_LINK };
/* Per screen, plain flags and a time the UI task reads and writes: in PSRAM,
   which pays for mods[] growing a 168-byte entry per module. mods[] stays in
   internal RAM: its state is compare-exchanged. */
EXT_RAM_BSS_ATTR static struct {
    bool shown, entered, asked;
    int64_t asked_us;   /* when LOADING was first shown: the open's whole wait, for the log */
} screens[LS_MOD_SCREEN_COUNT ? LS_MOD_SCREEN_COUNT : 1];
static char s_missing[48];

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static uintptr_t resolve(const char *name) {
    const char *n = ls_mod_names;
    for (uint32_t i = 0; i < ls_mod_exports_count; i++) {
        const int c = strcmp(name, n);
        if (!c)
            return ls_mod_exports[i];
        if (c < 0)
            break;
        n += strlen(n) + 1;
    }
    /* No snprintf here: this runs on the small relocation stack (COMPASS ran it dry). */
    strncpy(s_missing, name, sizeof(s_missing) - 1);
    s_missing[sizeof(s_missing) - 1] = 0;
    return 0;
}

/* ---- file work, on a stack the flash driver accepts (SPIFFS turns the cache off) */
typedef struct {
    int mod;
    uint8_t *data;      /* read: out, PSRAM; write: in */
    uint32_t size;
    uint32_t off;       /* write: where the next step starts */
    bool ok;
} file_job;
/* A write is done in steps of this much, one ls_nvs_run each, so the one
   flash worker is free between them for everybody else. */
#define MOD_WRITE_STEP 8192u
static void path_of(char *out, size_t cap, const char *dir, int m, const char *suffix) {
    snprintf(out, cap, "%s/%s.lsm%s", dir, LS_MODS[m].id, suffix);
}
static esp_err_t stat_job(void *ctx) {
    file_job *j = ctx;
    static const char *const DIRS[] = {MOD_DIR_INTERNAL, MOD_DIR_CARD};
    char path[64];
    struct stat st;
    for (unsigned d = 0; d < 2 && !j->ok; d++) {
        path_of(path, sizeof(path), DIRS[d], j->mod, "");
        j->ok = stat(path, &st) == 0 && (uint32_t)st.st_size == LS_MODS[j->mod].size;
    }
    return ESP_OK;
}
static esp_err_t read_job(void *ctx) {
    file_job *j = ctx;
    static const char *const DIRS[] = {MOD_DIR_INTERNAL, MOD_DIR_CARD};
    char path[64];
    for (unsigned d = 0; d < 2 && !j->ok; d++) {
        path_of(path, sizeof(path), DIRS[d], j->mod, "");
        const int fd = open(path, O_RDONLY);
        if (fd < 0)
            continue;
        uint32_t got = 0;
        while (got < j->size) {
            const int n = read(fd, j->data + got, j->size - got > 8192 ? 8192 : j->size - got);
            if (n <= 0)
                break;
            got += (uint32_t)n;
        }
        uint8_t extra;
        j->ok = got == j->size && read(fd, &extra, 1) <= 0;
        close(fd);
        if (j->ok) {   /* the right length is not the right file: the hash decides */
            uint8_t sha[32];
            j->ok = mbedtls_sha256(j->data, j->size, sha, 0) == 0 && !memcmp(sha, LS_MODS[j->mod].sha, 32);
        }
    }
    return ESP_OK;
}
/* One step of a write: the first (off 0) clears the old file and starts the
   part, each appends up to MOD_WRITE_STEP, the last renames it into place. */
static esp_err_t write_job(void *ctx) {
    file_job *j = ctx;
    char path[64], part[64];
    path_of(path, sizeof(path), MOD_DIR_INTERNAL, j->mod, "");
    path_of(part, sizeof(part), MOD_DIR_INTERNAL, j->mod, ".p");
    j->ok = false;
    if (!j->off) {
        unlink(path);   /* the stale one first: its room is needed */
        unlink(part);
    }
    const int fd = open(part, j->off ? O_WRONLY | O_APPEND : O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return ESP_OK;
    const uint32_t end = j->size - j->off > MOD_WRITE_STEP ? j->off + MOD_WRITE_STEP : j->size;
    uint32_t put = j->off;
    while (put < end) {
        const int n = write(fd, j->data + put, end - put > 4096 ? 4096 : end - put);
        if (n <= 0)
            break;
        put += (uint32_t)n;
    }
    if (put < end)
        ESP_LOGW("mod", "%s: write stopped at %u of %u (errno %d)", LS_MODS[j->mod].id, (unsigned)put,
                 (unsigned)j->size, errno);
    j->ok = close(fd) == 0 && put == end;
    if (j->ok)
        j->off = end;
    if (j->ok && end == j->size)
        j->ok = rename(part, path) == 0;
    if (!j->ok)
        unlink(part);
    return ESP_OK;
}
/* SPIFFS takes back deleted pages only a few blocks at a time, inside a
   write, and gives up when the storage is crammed. A board that took many
   module updates holds megabytes of deleted pages and still refuses a new
   module: a bench board had 1.4 MB of files, 2.4 MB deleted and 9 KB free,
   and the 285 KB TV module would not go in. The old copy goes first, then
   the collector runs until the new one fits with room to spare (16 KB of
   spare still let a write fail in a long run of updates, 64 KB did not),
   a few blocks a step so the flash worker stays free between steps. The
   first clean of a crammed storage takes about 30 s. */
#define MOD_ROOM_SPARE (128u * 1024u)
/* The BSP mounts the storage by its label, and the SPIFFS calls find a
   partition by the same label: NULL finds only one mounted without any. */
#ifdef CONFIG_BSP_SPIFFS_PARTITION_LABEL
#define MOD_SPIFFS_LABEL CONFIG_BSP_SPIFFS_PARTITION_LABEL
#else
#define MOD_SPIFFS_LABEL "storage"
#endif
static esp_err_t room_job(void *ctx) {
    file_job *j = ctx;
    if (!j->off) {
        char path[64];
        path_of(path, sizeof(path), MOD_DIR_INTERNAL, j->mod, "");
        unlink(path);
        path_of(path, sizeof(path), MOD_DIR_INTERNAL, j->mod, ".p");
        unlink(path);
        j->off = 1;   /* cleared; write_job starts again from 0 */
    }
    j->ok = esp_spiffs_gc(MOD_SPIFFS_LABEL, j->size) == ESP_OK;
    return ESP_OK;
}
static void make_room(int m, uint32_t want) {
    file_job j = {.mod = m, .size = want};
    const int64_t t0 = esp_timer_get_time();
    int steps = 0;
    while (steps < 200 && ls_nvs_run(room_job, &j, 0) == ESP_OK && !j.ok)
        steps++;
    if (steps)
        ESP_LOGW("mod", "%s: storage cleaned in %d steps, %d ms, %s", LS_MODS[m].id, steps,
                 (int)((esp_timer_get_time() - t0) / 1000), j.ok ? "room made" : "still short");
}
/* The whole file, step by step; once more after a deeper clean if it fails. */
static bool write_module(int m, uint8_t *data, uint32_t size) {
    for (int attempt = 0; attempt < 2; attempt++) {
        make_room(m, size + MOD_ROOM_SPARE * (attempt ? 4u : 1u));
        file_job j = {.mod = m, .data = data, .size = size};
        bool more = true;
        while (more)
            more = ls_nvs_run(write_job, &j, 0) == ESP_OK && j.ok && j.off < j.size;
        if (j.ok && j.off == j.size)
            return true;
    }
    return false;
}

/* /spiffs/apps/modules.ok names the firmware whose modules the storage was
   last checked against. While it is this firmware's, a module of the right
   length is taken as stored; after an update it is not, and each file is
   hashed once (ls_mod_poll, one a second) so a stale one is fetched again
   before anybody opens its app. */
static atomic_schar s_stamp = -1;     /* -1 not read, 0 other firmware, 1 ours */
static esp_err_t stamp_job(void *ctx) {
    const bool write_it = ctx != NULL;
    char text[sizeof(LS_MOD_STAMP)] = {0};
    const int fd = open(MOD_DIR_INTERNAL "/modules.ok", write_it ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY, 0666);
    if (fd < 0)
        return ESP_FAIL;
    const int n = write_it ? write(fd, LS_MOD_STAMP, sizeof(LS_MOD_STAMP) - 1) : read(fd, text, sizeof(text) - 1);
    close(fd);
    if (write_it)
        return n == (int)sizeof(LS_MOD_STAMP) - 1 ? ESP_OK : ESP_FAIL;
    return !strcmp(text, LS_MOD_STAMP) ? ESP_OK : ESP_FAIL;
}
static esp_err_t resident_job(void *ctx) {
    char path[64];
    snprintf(path, sizeof(path), "%s/%s.on", MOD_DIR_INTERNAL, LS_MODS[(int)(intptr_t)ctx].id);
    struct stat st;                     /* not access(): SPIFFS has none, it always says no */
    return stat(path, &st) ? ESP_FAIL : ESP_OK;
}
static void probe(int m) {
    if (s_stamp < 0)
        s_stamp = ls_nvs_run(stamp_job, NULL, 0) == ESP_OK;
    if (LS_MODS[m].preload == 2)
        mods[m].resident = ls_nvs_run(resident_job, (void *)(intptr_t)m, 0) == ESP_OK;
    file_job j = {.mod = m, .size = LS_MODS[m].size};
    if (s_stamp)
        ls_nvs_run(stat_job, &j, 0);
    else if ((j.data = heap_caps_malloc(j.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) != NULL) {
        ls_nvs_run(read_job, &j, 0);
        heap_caps_free(j.data);
    }
    /* Only an unknown one: the probe task, a screen and the console may all
       probe, and one may have loaded it meanwhile. */
    uint8_t unknown = M_UNKNOWN;
    __atomic_compare_exchange_n(&mods[m].state, &unknown, (uint8_t)(j.ok ? M_STORED : M_ABSENT), false,
                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
/* The probes run here, not on the screen: after an update (or while any module
   is missing) each one reads and hashes a 20-230 KB file off the card, and on
   the UI task that was a 150-700 ms frame every second for the first 15-20 s
   after boot (touch answered late until it ended). */
static atomic_bool s_probing;
static void stamp_when_complete(void);
static void probe_task(void *arg) {
    (void)arg;
    for (int m = 0; m < LS_MOD_COUNT; m++) {
        if (__atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE) != M_UNKNOWN)
            continue;
        probe(m);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    /* The modules.ok write can take 123 ms on SPIFFS. Finish the pass
       here, off the screen, including when only the stamp was left. */
    stamp_when_complete();
    atomic_store(&s_probing, false);
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    ls_task_retire_self();
#else
    vTaskDelete(NULL);
#endif
}
static void probe_start(void) {
    if (atomic_exchange(&s_probing, true))
        return;
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    const BaseType_t ok = xTaskCreateWithCaps(probe_task, "mod_probe", 4096, NULL, 1, NULL,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t ok = xTaskCreate(probe_task, "mod_probe", 4096, NULL, 1, NULL);
#endif
    if (ok != pdPASS)
        atomic_store(&s_probing, false);    /* tried again next second */
}
static void stamp_when_complete(void) {
    if (s_stamp != 0)
        return;
    for (int m = 0; m < LS_MOD_COUNT; m++)
        if (mods[m].state != M_STORED && mods[m].state != M_LOADED && mods[m].state != M_LINKED)
            return;
    if (ls_nvs_run(stamp_job, (void *)1, 0) == ESP_OK)
        s_stamp = 1;
}

static bool load_locked(int m, bool finish);
static int64_t s_wait_us;   /* how long the last load waited for another task's load */
/* The UI task (a screen), the console task (a verb) and the open task may
   ask at once. finish false stops at M_LINKED: the caller is not the task
   that should run the module's init. */
static bool load_ex(int m, bool finish) {
    static atomic_flag busy = ATOMIC_FLAG_INIT;
    const uint8_t st = __atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE);
    if (st == M_LOADED || (st == M_LINKED && !finish))
        return true;
    mods[m].phase = LOAD_WAIT;
    const int64_t w0 = esp_timer_get_time();
    while (atomic_flag_test_and_set(&busy))
        vTaskDelay(1);
    s_wait_us = esp_timer_get_time() - w0;
    const bool ok = load_locked(m, finish);
    mods[m].phase = LOAD_IDLE;
    atomic_flag_clear(&busy);
    return ok;
}
static bool load(int m) { return load_ex(m, true); }
/* The init, once, on the task that finishes the load. */
static void load_finish(int m) {
    const ls_mod_desc_t *d = mods[m].desc;
    const int64_t t0 = esp_timer_get_time();
    if (d->init)
        d->init();
    __atomic_store_n(&mods[m].state, (uint8_t)M_LOADED, __ATOMIC_RELEASE);
    if (d->init)
        ESP_LOGW("mod", "%s init %u ms", LS_MODS[m].id, (unsigned)((esp_timer_get_time() - t0) / 1000));
}
static bool load_locked(int m, bool finish) {
    if (mods[m].state == M_LOADED)
        return true;
    if (mods[m].state == M_LINKED) {
        if (finish)
            load_finish(m);
        return true;
    }
    /* A probe before the first ls_mod_poll pass reaches this module can hash
       the whole image (after an update), so it is timed apart from the read. */
    const int64_t tp = esp_timer_get_time();
    if (mods[m].state == M_UNKNOWN)
        probe(m);
    if (mods[m].state != M_STORED)
        return false;
    const ls_mod_info_t *info = &LS_MODS[m];
    const int64_t t0 = esp_timer_get_time();
    file_job j = {.mod = m, .size = info->size};
    j.data = heap_caps_malloc(info->size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!j.data) {
        snprintf(mods[m].why, sizeof(mods[m].why), "no memory");
        mods[m].state = M_FAILED;
        return false;
    }
    mods[m].phase = LOAD_READ;
    ls_nvs_run(read_job, &j, 0);
    mods[m].phase = LOAD_LINK;
    if (!j.ok) {   /* wrong bytes under the right name: treat as absent and fetch */
        heap_caps_free(j.data);
        mods[m].state = M_ABSENT;
        return false;
    }
    const int64_t t1 = esp_timer_get_time();
    s_missing[0] = 0;
    /* Every failure says why on the screen, in `mod` and in the log: the
       preflight names a missing symbol or a relocation the loader would skip
       (type, offset, section); the link names the loader error or a link
       memory/timeout problem. */
    char why[sizeof(mods[m].why)] = "";
    const bool linked = ls_lap_preflight_module(j.data, info->size, resolve, why, sizeof(why)) &&
                        ls_lap_link_module(&mods[m].elf, j.data, resolve, why, sizeof(why)) == 0;
    heap_caps_free(j.data);
    const ls_mod_desc_t *d = linked ? ((const ls_mod_desc_t *(*)(void))(uintptr_t)mods[m].elf.entry)() : NULL;
    if (!d || d->magic != LS_MOD_MAGIC) {
        if (linked)
            snprintf(mods[m].why, sizeof(mods[m].why), "no module descriptor (%08lx)",
                     d ? (unsigned long)d->magic : 0ul);
        else if (s_missing[0])
            snprintf(mods[m].why, sizeof(mods[m].why), "needs %s", s_missing);
        else
            snprintf(mods[m].why, sizeof(mods[m].why), "%s", why[0] ? why : "link failed (no reason given)");
        ESP_LOGE("mod", "%s: %s", info->id, mods[m].why);
        if (linked)
            esp_elf_deinit(&mods[m].elf);
        mods[m].state = M_FAILED;
        return false;
    }
    mods[m].why[0] = 0;
    mods[m].desc = d;
    const int64_t t2 = esp_timer_get_time();
    if (finish) {
        mods[m].state = M_LINKED;
        load_finish(m);
    } else
        __atomic_store_n(&mods[m].state, (uint8_t)M_LINKED, __ATOMIC_RELEASE);
    const int64_t t3 = esp_timer_get_time();
    ESP_LOGW("mod", "%s loaded: %u bytes, wait %u ms, probe %u ms, read %u ms, link %u ms, init %u ms, link stack %u B left",
             info->id, (unsigned)info->size, (unsigned)(s_wait_us / 1000), (unsigned)((t0 - tp) / 1000),
             (unsigned)((t1 - t0) / 1000), (unsigned)((t2 - t1) / 1000), (unsigned)((t3 - t2) / 1000),
             ls_lap_link_spare());
    s_wait_us = 0;
    return true;
}

static int mod_index(const char *id) {
    for (int m = 0; m < LS_MOD_COUNT; m++)
        if (id && !strcmp(id, LS_MODS[m].id))
            return m;
    return -1;
}
bool ls_mod_loaded(const char *id) {
    const int m = mod_index(id);
    return m >= 0 && __atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE) == M_LOADED;
}
void *ls_mod_sym(const char *id, const char *name, bool do_load) {
    const int m = mod_index(id);
    if (m < 0 || (mods[m].state != M_LOADED && !(do_load && load(m))))
        return NULL;
    const ls_mod_desc_t *d = mods[m].desc;
    for (uint32_t i = 0; i < d->nsyms; i++)
        if (!strcmp(name, d->syms[i].name))
            return d->syms[i].addr;
    return NULL;
}

static const ls_tui_screen_t *real(int i) {
    const ls_mod_screen_info_t *s = &LS_MOD_SCREENS[i];
    const ls_mod_desc_t *d = __atomic_load_n(&mods[s->mod].state, __ATOMIC_ACQUIRE) == M_LOADED ? mods[s->mod].desc : NULL;
    return d && s->ordinal < d->nscreens ? d->screens[s->ordinal] : NULL;
}
/* A module asks where "its" screen is registered: that is the proxy. */
int ls_mod_screen_index_of(const ls_tui_screen_t *screen);
int ls_mod_screen_index_of(const ls_tui_screen_t *screen) {
    for (int i = 0; i < LS_MOD_SCREEN_COUNT; i++)
        if (screen && real(i) == screen)
            return ls_tui_screen_index_of(LS_MOD_SCREENS[i].proxy);
    return ls_tui_screen_index_of(screen);
}

/* ---- fetching a module the storage does not hold (after a firmware update) */
static void fetch_done(int id, ls_fetch_result_t result, void *ctx) {
    const int m = (int)(intptr_t)ctx;
    (void)id;
    bool ok = false;
    if (result == LS_FETCH_CANCELLED && mods[m].bg) {
        /* a background fetch made way for an app the user opened: no failure */
        heap_caps_free(mods[m].fetch_buf);
        mods[m].fetch_buf = NULL;
        mods[m].next_try_ms = now_ms() + MOD_RETRY_MS;
        mods[m].fetching = false;
        return;
    }
    if (__atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE) != M_ABSENT) {
        /* `mod put` stored it while this ran, and its app may be open: however
           the download ended, the module on the board stays as it is. */
        heap_caps_free(mods[m].fetch_buf);
        mods[m].fetch_buf = NULL;
        mods[m].fetched_bad = false;
        mods[m].fails = 0;
        mods[m].fetching = false;
        return;
    }
    if (result == LS_FETCH_OK) {
        ok = write_module(m, (uint8_t *)mods[m].fetch_buf, LS_MODS[m].size);
        if (!ok)
            snprintf(mods[m].why, sizeof(mods[m].why), "app storage is full or unreadable");
    } else
        snprintf(mods[m].why, sizeof(mods[m].why), "%s",
                 result == LS_FETCH_NO_NET ? "no network" : result == LS_FETCH_HTTP ? "not on the server yet"
                 : result == LS_FETCH_BUSY ? "waiting for the radio or memory" : "download failed");
    heap_caps_free(mods[m].fetch_buf);
    mods[m].fetch_buf = NULL;
    mods[m].fetched_bad = !ok;
    /* one minute, then doubling to an hour: a board that cannot get it stays quiet */
    const uint32_t wait = MOD_RETRY_MS << (mods[m].fails < 6 ? mods[m].fails : 6);
    mods[m].fails = ok ? 0 : (uint8_t)(mods[m].fails + 1);
    mods[m].next_try_ms = now_ms() + (wait > 3600000u ? 3600000u : wait);
    uint8_t absent = M_ABSENT;
    if (ok)
        __atomic_compare_exchange_n(&mods[m].state, &absent, (uint8_t)M_STORED, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    mods[m].fetching = false;
}
/* user: the app was opened, so now; otherwise in the background, like the
   update check: only while no RF app is live and internal RAM is not low. */
static bool fetch(int m, bool user) {
    if (mods[m].fetching || !ls_fetch_online())
        return false;
    const ls_mod_info_t *info = &LS_MODS[m];
    char url[96];
    int n = snprintf(url, sizeof(url), "%s", MOD_URL);
    for (int i = 0; i < 16; i++)
        n += snprintf(url + n, sizeof(url) - (size_t)n, "%02x", info->sha[i]);
    snprintf(url + n, sizeof(url) - (size_t)n, ".lsm");
    mods[m].fetch_buf = heap_caps_malloc(info->size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mods[m].fetch_buf)
        return false;
    const ls_fetch_req_t q = {.url = url, .buf = mods[m].fetch_buf, .cap = info->size + 1, .bytes = info->size,
                              .max_bytes = MOD_MAX_BYTES, .sha256 = info->sha, .timeout_s = 180,
                              .flags = user ? 0 : LS_FETCH_BACKGROUND | LS_FETCH_WAIT_NET,
                              .done = fetch_done, .ctx = (void *)(intptr_t)m};
    mods[m].bg = !user;
    mods[m].fetching = true;
    mods[m].fetch_id = ls_fetch_start(&q);
    if (!mods[m].fetch_id) {
        mods[m].fetching = false;
        heap_caps_free(mods[m].fetch_buf);
        mods[m].fetch_buf = NULL;
        return false;
    }
    return true;
}

/* ---- preloading (modules.json "preload")
   Opening a module's app the first time read and linked it on the UI task:
   WARDRIVE's 205 KB took 175 ms, four frames of the open animation (wdperf,
   2026-11-27). The modules marked preload are loaded by a low task once boot
   has settled and HOME has been on screen a while. Code only: build_modules.py
   refuses preload with an init, so nothing starts. Opening the app meanwhile
   waits on load()'s flag for the one link in progress, as before.

   A "resident" module is a service the user switched on (ROUTINES). It loads
   sooner, whatever is on screen, and its init runs; without its .on file it
   is an app like any other and nothing happens at boot. */
#define RESIDENT_AFTER_MS 8000u
#define PRELOAD_AFTER_MS 20000u             /* splash, Wi-Fi join and the first probes are done */
#define PRELOAD_IDLE_MS 3000u               /* HOME on screen this long */
#define PRELOAD_PSRAM_SPARE (4u << 20)      /* left for MAP, replays and the radios */
extern const ls_tui_screen_t ls_scr_home;
static atomic_bool s_preloading;
static bool s_preload_done;

static bool on_home(void) {
    return ls_tui_screen_current() == ls_tui_screen_index_of(&ls_scr_home);
}
static bool preload_due(int m, bool quiet) {
    return mods[m].state == M_STORED && (LS_MODS[m].preload == 2 ? mods[m].resident : LS_MODS[m].preload && quiet);
}
static void preload_task(void *arg) {
    const bool quiet = arg != NULL;
    for (int m = 0; m < LS_MOD_COUNT; m++) {
        if (!preload_due(m, quiet))
            continue;
        if (LS_MODS[m].preload == 1 && !on_home())
            continue;                       /* an app was opened: the next quiet spell finishes */
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < LS_MODS[m].size + PRELOAD_PSRAM_SPARE) {
            ESP_LOGW("mod", "%s not preloaded: PSRAM is short; it loads when opened", LS_MODS[m].id);
            s_preload_done = true;          /* not again every second */
            mods[m].resident = false;
            continue;
        }
        const int64_t t0 = esp_timer_get_time();
        const bool ok = load(m);
        ESP_LOGW("mod", "%s preload %s in %u ms", LS_MODS[m].id, ok ? "done" : "failed",
                 (unsigned)((esp_timer_get_time() - t0) / 1000));
        vTaskDelay(pdMS_TO_TICKS(200));     /* let the card and the UI breathe between modules */
    }
    atomic_store(&s_preloading, false);
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    ls_task_retire_self();                  /* a PSRAM stack: no helper in internal RAM (ls_task_reap.h) */
#else
    vTaskDelete(NULL);
#endif
}
static void preload_poll(uint32_t t) {
    static int shown = -1;
    static uint32_t since;
    if (atomic_load(&s_preloading))
        return;
    const int scr = ls_tui_screen_current();
    if (scr != shown) {
        shown = scr;
        since = t;
    }
    if (t < RESIDENT_AFTER_MS)
        return;
    bool quiet = !s_preload_done && t >= PRELOAD_AFTER_MS && on_home() && t - since >= PRELOAD_IDLE_MS;
    bool wanted = false;
    for (int m = 0; m < LS_MOD_COUNT; m++)
        quiet = quiet && (LS_MODS[m].preload != 1 || mods[m].state != M_UNKNOWN);     /* not probed yet */
    for (int m = 0; m < LS_MOD_COUNT; m++)
        wanted = wanted || preload_due(m, quiet);
    if (!wanted) {          /* all loaded, failed or not on the board (a fetched one loads on open) */
        s_preload_done = s_preload_done || quiet;
        return;
    }
    atomic_store(&s_preloading, true);
    /* The read goes through ls_nvs_run and the link has its own internal
       stack (ls_lap.c), so this task's stack may be PSRAM. */
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    const BaseType_t ok = xTaskCreateWithCaps(preload_task, "mod_preload", 6144, (void *)(intptr_t)quiet, 1, NULL,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t ok = xTaskCreate(preload_task, "mod_preload", 6144, (void *)(intptr_t)quiet, 1, NULL);
#endif
    if (ok != pdPASS) {
        atomic_store(&s_preloading, false);
        s_preload_done = true;
        ESP_LOGW("mod", "no task for the preload; modules load when opened");
    }
}

void ls_mod_poll(void) {
    static uint32_t next;
    static int turn;
    const uint32_t t = now_ms();
    if (ls_rt_hook.ui)
        ls_rt_hook.ui();
    if ((int32_t)(t - next) < 0 || !LS_MOD_COUNT)
        return;
    next = t + 1000;
    preload_poll(t);
    /* One module a second: the first pass looks at what is stored, later
       passes fetch what is not, one download at a time. */
    const int m = turn++ % LS_MOD_COUNT;
    if (m == 0 && s_stamp == 0)
        probe_start();
    if (mods[m].state == M_UNKNOWN)
        probe_start();
    else if (mods[m].state == M_ABSENT && !mods[m].fetching && (int32_t)(t - mods[m].next_try_ms) >= 0) {
        for (int k = 0; k < LS_MOD_COUNT; k++)
            if (mods[k].fetching)
                return;
        fetch(m, false);
    }
}
/* The user opened an app whose module is not stored: background module
   fetches still waiting for a quiet moment step aside (they hold the one
   fetch queue), and this one goes in the foreground once they have. */
static void fetch_for_user(int m) {
    bool waiting = false;
    for (int k = 0; k < LS_MOD_COUNT; k++) {
        ls_fetch_info_t fi;
        if (!mods[k].fetching || !mods[k].bg)
            continue;
        if (ls_fetch_info(mods[k].fetch_id, &fi) && fi.state == LS_FETCH_QUEUED) {
            ls_fetch_cancel(mods[k].fetch_id);
            waiting = true;
        } else
            waiting = waiting || k == m;     /* already on the wire: let it finish */
    }
    if (!waiting && !mods[m].fetching)
        fetch(m, true);
}

/* ---- the proxy screens */
static void say(tui_surface *sf, tui_rect area, int row, const char *text, uint8_t attr) {
    const int n = (int)strlen(text);
    tui_put_str(sf, area, area.x + (area.w > n ? (area.w - n) / 2 : 0), area.y + area.h / 2 + row, text, attr);
}
#ifdef LS_MOD_HAS_TILES
static tui_rect tiles_back;
static bool tiles_unavailable(int i) {
    const unsigned m = LS_MOD_SCREENS[i].mod;
    return LS_MOD_SCREENS[i].proxy == &ls_scr_tiles &&
           (mods[m].state == M_ABSENT || mods[m].state == M_FAILED);
}
#endif
/* ---- opening an app whose module is not loaded
   The read and link ran on the UI task in the frame after LOADING: SUB-GHZ
   froze the screen 484 ms on an idle board and 6.3 s just after an update,
   its read queued on the flash worker behind the hash of every stored
   module (perf, 2026-12-16). They run on this task now; the screen keeps
   drawing LOADING with what the load is doing, and the UI task runs the
   module's init and enters it once it is linked. One open at a time. */
static atomic_int s_opening = -1;
static void open_task(void *arg) {
    const int m = (int)(intptr_t)arg;
    ls_psram_open(1000);    /* the router waits only a moment for a map to close; this task can */
    (void)load_ex(m, false);
    /* A probe that could not read leaves it unchecked: say so rather than
       start the task again every frame. */
    if (__atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE) == M_UNKNOWN) {
        snprintf(mods[m].why, sizeof(mods[m].why), "storage could not be read");
        __atomic_store_n(&mods[m].state, (uint8_t)M_FAILED, __ATOMIC_RELEASE);
    }
    atomic_store(&s_opening, -1);
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    ls_task_retire_self();
#else
    vTaskDelete(NULL);
#endif
}
/* true: loading on the task (this one or, first, another). false: no task. */
static bool open_start(int m) {
    int idle = -1;
    if (!atomic_compare_exchange_strong(&s_opening, &idle, m))
        return true;
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    const BaseType_t ok = xTaskCreateWithCaps(open_task, "mod_open", 6144, (void *)(intptr_t)m, 3, NULL,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t ok = xTaskCreate(open_task, "mod_open", 6144, (void *)(intptr_t)m, 3, NULL);
#endif
    if (ok != pdPASS) {
        atomic_store(&s_opening, -1);
        return false;
    }
    return true;
}
static void s_enter(int i) {
    screens[i].shown = true;
    screens[i].asked = false;
    /* Opening the app again tries a failed module again (once per visit:
       s_draw stops at M_FAILED), rather than until the next boot. */
    const int m = LS_MOD_SCREENS[i].mod;
    if (mods[m].state == M_FAILED)
        mods[m].state = M_STORED;
    if (mods[m].fetched_bad && mods[m].bg)
        mods[m].fetched_bad = false;   /* a background try that failed: now in the foreground */
    const ls_tui_screen_t *r = real(i);
    if (r) {
        screens[i].entered = true;
        if (r->enter)
            r->enter();
    }
}
static void s_leave(int i) {
    const ls_tui_screen_t *r = real(i);
    if (r && screens[i].entered && r->leave)
        r->leave();
    screens[i].shown = screens[i].entered = false;
}
static void s_draw(int i, tui_surface *sf, tui_rect area) {
    const int m = LS_MOD_SCREENS[i].mod;
    const ls_tui_screen_t *r = real(i);
    /* The frame that loads also enters and draws: the UI task holds all
       three, so the whole frame is logged (wdperf: WARDRIVE launch stall). */
    int64_t f0 = 0, f1 = 0, f2 = 0;
    if (!r && screens[i].asked && mods[m].state != M_FAILED && atomic_load(&s_opening) != m) {
        const uint8_t st = __atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE);
        if (st == M_LINKED) {
            /* Linked on the open task: the init and the enter are ours. */
            f0 = esp_timer_get_time();
            if (load(m))
                r = real(i);
            f1 = esp_timer_get_time();
        } else if (st == M_ABSENT) {
            if (!mods[m].fetched_bad)
                fetch_for_user(m);
        } else if (!open_start(m)) {
            /* No task: in this frame, as before. */
            f0 = esp_timer_get_time();
            if (load(m))
                r = real(i);
            else if (mods[m].state == M_ABSENT && !mods[m].fetched_bad)
                fetch_for_user(m);
            f1 = esp_timer_get_time();
        }
    }
    if (r) {
        if (!screens[i].entered) {
            screens[i].entered = true;
            if (r->enter)
                r->enter();
        }
        if (f0)
            f2 = esp_timer_get_time();
        r->draw(sf, area);
        if (f0)
            ESP_LOGW("mod", "%s first frame: open %u ms, this frame load %u ms, enter %u ms, draw %u ms",
                     LS_MOD_SCREENS[i].proxy->name,
                     (unsigned)(screens[i].asked_us ? (f0 - screens[i].asked_us) / 1000 : 0),
                     (unsigned)((f1 - f0) / 1000), (unsigned)((f2 - f1) / 1000),
                     (unsigned)((esp_timer_get_time() - f2) / 1000));
        if (LS_MOD_SCREENS[i].hint && r->hint)
            snprintf(LS_MOD_SCREENS[i].hint, LS_MOD_HINT_MAX, "%s", r->hint);
        return;
    }
    if (!screens[i].asked)
        screens[i].asked_us = esp_timer_get_time();
    screens[i].asked = true;
    const uint8_t hi = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK), lo = TUI_ATTR(TUI_WHITE, TUI_BLACK);
#ifdef LS_MOD_HAS_TILES
    if (tiles_unavailable(i)) {
        say(sf, area, -2, "TILES module missing", hi);
        say(sf, area, 0, "Install from STORE or reflash storage", lo);
        tiles_back = tui_rect_make(area.x, area.y + area.h - 3, area.w, 3);
        const ls_btn_t back = {.label = "BACK", .key = 'b'};
        ls_btn_bar_grid_slot(sf, tiles_back, &back, 1, -1, LS_BTN_SLOT_WATERFALL, 1, NULL);
        return;
    }
#endif
    char line[64];
    const char *name = LS_MOD_SCREENS[i].proxy->name;
    if (mods[m].state == M_FAILED) {
        snprintf(line, sizeof(line), "%s COULD NOT START", name);
        say(sf, area, -1, line, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        say(sf, area, 1, mods[m].why, lo);
    } else if (mods[m].state == M_ABSENT) {
        ls_fetch_info_t fi;
        snprintf(line, sizeof(line), "%s IS NOT ON THIS BOARD YET", name);
        say(sf, area, -2, line, hi);
        if (mods[m].fetching && ls_fetch_info(mods[m].fetch_id, &fi) && fi.total)
            snprintf(line, sizeof(line), "downloading  %u%%", (unsigned)(100u * fi.got / fi.total));
        else if (mods[m].fetching)
            snprintf(line, sizeof(line), "downloading");
        else if (mods[m].fetched_bad)
            snprintf(line, sizeof(line), "%s; trying again shortly", mods[m].why);
        else
            snprintf(line, sizeof(line), "it comes over Wi-Fi after an update: join a network");
        say(sf, area, 0, line, lo);
        say(sf, area, 2, "or put it in /apps on the SD card", lo);
    } else {
        snprintf(line, sizeof(line), "LOADING %s", name);
        say(sf, area, 0, line, hi);
        /* What the open task is doing, as it does it. */
        const uint8_t ph = mods[m].phase;
        if (ph == LOAD_WAIT)
            say(sf, area, 2, "waiting for storage", lo);
        else if (ph == LOAD_READ) {
            snprintf(line, sizeof(line), "reading %u KB", (unsigned)((LS_MODS[m].size + 1023u) / 1024u));
            say(sf, area, 2, line, lo);
        } else if (ph == LOAD_LINK)
            say(sf, area, 2, "linking", lo);
    }
}
static bool s_key(int i, ls_tk_t k, char ch) {
    const ls_tui_screen_t *r = real(i);
#ifdef LS_MOD_HAS_TILES
    if (tiles_unavailable(i) && (ch == 'b' || ch == 'B')) {
        ls_tui_screen_show(0);
        return true;
    }
#endif
    return r && screens[i].entered && r->key ? r->key(k, ch) : false;
}
static bool s_touch(int i, int col, int row) {
    const ls_tui_screen_t *r = real(i);
#ifdef LS_MOD_HAS_TILES
    if (tiles_unavailable(i) && tui_rect_contains(tiles_back, col, row)) {
        ls_tui_screen_show(0);
        return true;
    }
#endif
    return r && screens[i].entered && r->touch ? r->touch(col, row) : false;
}

/* `mod put <id>`, `mod data <base64>` lines, `mod end`: a module over the
   console, for a board whose firmware's modules are not on the server (a
   development build). Only the exact file this firmware lists is kept (its
   size and SHA-256), the same check a download gets. */
static struct {
    int m;
    uint8_t *buf;
    uint32_t got;
} s_put = {.m = -1};
static void put_drop(void) {
    heap_caps_free(s_put.buf);
    s_put.buf = NULL;
    s_put.m = -1;
    s_put.got = 0;
}
static int put_command(int argc, char **argv) {
    if (!strcmp(argv[1], "put")) {
        put_drop();
        const int m = argc >= 3 ? mod_index(argv[2]) : -1;
        if (m < 0) { printf("mod: put: unknown module\n"); return 1; }
        if (mods[m].fetching || mods[m].state == M_LOADED || mods[m].state == M_LINKED) {
            printf("mod: put: %s is %s; reboot first\n", argv[2], mods[m].fetching ? "downloading" : "loaded");
            return 1;
        }
        s_put.buf = heap_caps_malloc(LS_MODS[m].size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_put.buf) { printf("mod: put: out of memory\n"); return 1; }
        s_put.m = m;
        printf("mod: put %s %u bytes\n", LS_MODS[m].id, (unsigned)LS_MODS[m].size);
        return 0;
    }
    if (s_put.m < 0) { printf("mod: no put in progress\n"); return 1; }
    const uint32_t size = LS_MODS[s_put.m].size;
    if (!strcmp(argv[1], "data")) {
        size_t n = 0;
        uint8_t chunk[192];
        if (argc != 3 || !ls_base64_decode(argv[2], chunk, sizeof chunk, &n) || n > size - s_put.got) {
            printf("mod: data: bad chunk at %u, put dropped\n", (unsigned)s_put.got);
            put_drop();
            return 1;
        }
        memcpy(s_put.buf + s_put.got, chunk, n);
        s_put.got += (uint32_t)n;
        printf("mod: %u\n", (unsigned)s_put.got);
        return 0;
    }
    /* end */
    const int m = s_put.m;
    uint8_t sha[32];
    bool ok = s_put.got == size && mbedtls_sha256(s_put.buf, size, sha, 0) == 0 && !memcmp(sha, LS_MODS[m].sha, 32);
    if (!ok) {
        printf("mod: end: %s, nothing written\n", s_put.got != size ? "size differs" : "SHA-256 differs from this firmware's");
        put_drop();
        return 1;
    }
    ok = write_module(m, s_put.buf, size);
    if (ok) {
        mods[m].state = M_STORED;
        mods[m].fails = 0;
        mods[m].fetched_bad = false;
        mods[m].why[0] = 0;
        stamp_when_complete();
    }
    printf("mod: %s %s\n", LS_MODS[m].id, ok ? "stored" : "write failed");
    put_drop();
    return ok ? 0 : 1;
}

int ls_mod_command(int argc, char **argv) {
    static const char *const STATE[] = {"unchecked", "stored", "absent", "loaded", "failed", "linked"};
    if (argc >= 2 && (!strcmp(argv[1], "put") || !strcmp(argv[1], "data") || !strcmp(argv[1], "end")))
        return put_command(argc, argv);
    if (argc >= 3 && !strcmp(argv[1], "load")) {
        const int m = mod_index(argv[2]);
        if (m >= 0 && mods[m].state == M_FAILED)
            mods[m].state = M_STORED;   /* an explicit load tries again */
        printf("mod: %s %s\n", argv[2], m < 0 ? "unknown" : load(m) ? "loaded" : mods[m].why[0] ? mods[m].why : "not stored");
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "fetch")) {
        for (int m = 0; m < LS_MOD_COUNT; m++) {
            if (mods[m].state == M_UNKNOWN)
                probe(m);
            if (mods[m].state == M_ABSENT) {
                mods[m].next_try_ms = now_ms();
                mods[m].fetched_bad = false;
                mods[m].fails = 0;
            }
        }
        printf("mod: fetching what is missing when the network is up\n");
        return 0;
    }
    for (int m = 0; m < LS_MOD_COUNT; m++) {
        if (mods[m].state == M_UNKNOWN)
            probe(m);
        printf("mod: %-12s %7u bytes  %02x%02x%02x%02x  %s%s %s\n", LS_MODS[m].id, (unsigned)LS_MODS[m].size,
               LS_MODS[m].sha[0], LS_MODS[m].sha[1], LS_MODS[m].sha[2], LS_MODS[m].sha[3], STATE[mods[m].state],
               mods[m].fetching ? " (downloading)" : "", mods[m].why);
    }
    printf("mod: %u firmware symbols exported\n", (unsigned)ls_mod_exports_count);
    return 0;
}

#else

void *ls_mod_sym(const char *id, const char *name, bool load) {
    (void)id; (void)name; (void)load;
    return 0;
}
bool ls_mod_loaded(const char *id) {
    (void)id;
    return false;
}
void ls_mod_poll(void) {}
int ls_mod_command(int argc, char **argv) {
    (void)argc; (void)argv;
    return 0;
}

#endif
