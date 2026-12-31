/* Firmware modules: see ls_mod.h. */
#include "ls_mod.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(ESP_PLATFORM) && defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES && __has_include("ls_mod_table.inc")

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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
#include "esp_private/log_lock.h"
#include "esp_timer.h"
#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_app.h"
#include "ls_home_layout.h"
#include "ls_lap.h"
#include "core/ls_mem_plain.h"
#include "ls_options.h"
#include "ls_picker.h"
#include "ls_psram_room.h"
#include "ls_radio_select.h"
#include "ls_rt_hook.h"
#include "ls_task_reap.h"
#include "ls_tui_screen.h"
#include "ls_tui_ui.h"
#include "ls_mod_config.h"
#include "ls_mod_refs.h"
#include "ls_mod_unpack.h"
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
                             the user switched it on (MOD_DIR_INTERNAL/<id>.on)
                           3 "preload": "wanted": only after ls_mod_want asked for it */
    uint32_t mem;       /* what it takes once linked */
    const char *stays;  /* why it is never taken out of memory; NULL: it may be */
    uint32_t elf_size;  /* decoded ELF size, 0 if the stored file is already an ELF */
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
static bool s_swipe(int i, int dx, int dy, int col, int row);
#define LS_MOD_SCREEN(n)                                                                                \
    static void ls_mod_s##n##_enter(void) { s_enter(n); }                                               \
    static void ls_mod_s##n##_leave(void) { s_leave(n); }                                               \
    static void ls_mod_s##n##_draw(tui_surface *sf, tui_rect a) { s_draw(n, sf, a); }                   \
    static bool __attribute__((unused)) ls_mod_s##n##_key(ls_tk_t k, char c) { return s_key(n, k, c); } \
    static bool __attribute__((unused)) ls_mod_s##n##_touch(int c, int r) { return s_touch(n, c, r); }      \
    static bool __attribute__((unused)) ls_mod_s##n##_swipe(int dx, int dy, int c, int r) { return s_swipe(n, dx, dy, c, r); }
#include "ls_mod_table.inc"
#include "ls_mod_hash.h"

extern const uintptr_t ls_mod_exports[];
extern const uint32_t ls_mod_hashes[];     /* of the exported names, sorted: ls_mod_hash.h */
extern const uint32_t ls_mod_exports_count;

/* M_LINKED: read and linked off the UI task, its init not run yet. Nothing
   calls into it until load() runs the init and makes it M_LOADED.
   M_LEAVING: being taken out (unload); nothing new may call into it. */
enum { M_UNKNOWN, M_STORED, M_ABSENT, M_LOADED, M_FAILED, M_LINKED, M_LEAVING };
static struct {
    uint8_t state;
    bool fetching, fetched_bad, bg;     /* bg: the fetch waits for a quiet moment (nobody asked) */
    bool resident;                      /* its .on file is there, or ls_mod_want: load it as soon as boot has settled */
    uint8_t fails;
    int fetch_id;
    uint32_t next_try_ms;
    volatile uint8_t phase;             /* a load under way: LOAD_WAIT, LOAD_READ, LOAD_LINK */
    const ls_mod_desc_t *desc;
    esp_elf_t elf;
    char *fetch_buf;
    char why[48];
} mods[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
static atomic_uint users[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
enum { LOAD_IDLE, LOAD_WAIT, LOAD_READ, LOAD_LINK };
/* Per screen, plain flags and a time the UI task reads and writes: in PSRAM,
   which pays for mods[] growing a 168-byte entry per module. mods[] stays in
   internal RAM: its state is compare-exchanged. */
EXT_RAM_BSS_ATTR static struct {
    bool shown, entered, asked;
    int64_t asked_us;   /* when LOADING was first shown: the open's whole wait, for the log */
} screens[LS_MOD_SCREEN_COUNT ? LS_MOD_SCREEN_COUNT : 1];
/* What the trimming knows of each module (ls_mod_refs.h). Never read by the
   pointer scan: `holder` and `value` are such pointers. */
EXT_RAM_BSS_ATTR static struct {
    uint32_t used_ms;           /* last closed or loaded */
    uint32_t asked_ms;          /* last asked for by name; 0 never */
    uint32_t not_before;        /* somebody held it: not again before this */
    uint8_t held;               /* so many times in a row */
    uint32_t loads, unloads;
    uint32_t front;             /* so many bytes of its image, from the start, nothing is ever written to */
    uintptr_t holder, value;    /* who held it, the last time */
    ls_mem_t in;                /* the block that is in, and the word that led to it */
    uintptr_t by;
    const char *kept;           /* why it stayed, the last time */
} s_keep[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
static atomic_uint s_generation = 1;
unsigned ls_mod_generation(void) { return atomic_load_explicit(&s_generation, memory_order_acquire); }
static void came_or_went(void) {
    if (atomic_fetch_add(&s_generation, 1) + 1 == 0)    /* 0 is "never looked up" */
        atomic_fetch_add(&s_generation, 1);
}
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static int mod_index(const char *id);
void ls_mod_used(const char *id) {
    const int m = mod_index(id);
    if (m >= 0)
        s_keep[m].asked_ms = now_ms() | 1u;
}
static char s_missing[48];


/* For what a module asks "if there is one" (#pragma weak) and this board has not: the
   table holds 0. The loader takes 0 for an error, so it writes this instead, and
   absent_to_null() turns it into the 0 the module looks for. */
#define NOT_HERE 1u
static uintptr_t resolve(const char *name) {
    const int at = ls_mod_find(ls_mod_hashes, ls_mod_exports_count, name);
    if (at >= 0)
        return ls_mod_exports[at] ? ls_mod_exports[at] : NOT_HERE;
    /* No snprintf here: this runs on the small relocation stack (COMPASS ran it dry). */
    strncpy(s_missing, name, sizeof(s_missing) - 1);
    s_missing[sizeof(s_missing) - 1] = 0;
    return 0;
}

/* The module coming over the console (put_command). */
static struct {
    int m;
    uint8_t *buf;
    uint32_t got;
} s_put = {.m = -1};

/* ---- file work, on a stack the flash driver accepts (SPIFFS turns the cache off) */
typedef struct {
    int mod;
    uint8_t *data;      /* read: out, PSRAM; write: in */
    uint32_t size;
    uint32_t off;       /* write: where the next step starts */
    uint32_t room;      /* cleaning: the room asked for so far */
    bool ok;
} file_job;
/* A write is done in steps of this much, one ls_nvs_run each, so the one
   flash worker is free between them for everybody else. Every open and every
   write call leaves an old index page behind among the file's own pages,
   where cleaning wins nothing: 4 KB calls left 1 page in 7, 850 KB on a
   bench board. */
#define MOD_WRITE_STEP 32768u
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
        const int n = write(fd, j->data + put, end - put);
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
   a few blocks a step so the flash worker stays free between steps. */
#define MOD_ROOM_SPARE (128u * 1024u)
#define MOD_ROOM_STEP (24u * 1024u)
/* The BSP mounts the storage by its label, and the SPIFFS calls find a
   partition by the same label: NULL finds only one mounted without any. */
#ifdef CONFIG_BSP_SPIFFS_PARTITION_LABEL
#define MOD_SPIFFS_LABEL CONFIG_BSP_SPIFFS_PARTITION_LABEL
#else
#define MOD_SPIFFS_LABEL "storage"
#endif
unsigned ls_spiffs_cleaned(void);   /* cmake/ls_spiffs_gc.c: blocks cleaned since boot */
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
    /* A little more room each step: one asked for the lot cleans ten blocks,
       fails, and says so as an error in the log every time. */
    j->room = j->size - j->room > MOD_ROOM_STEP ? j->room + MOD_ROOM_STEP : j->size;
    const unsigned before = ls_spiffs_cleaned();
    j->ok = esp_spiffs_gc(MOD_SPIFFS_LABEL, j->room) == ESP_OK;
    if (!j->ok && ls_spiffs_cleaned() == before)
        return ESP_ERR_NOT_FINISHED;    /* nothing left to win */
    j->ok = j->ok && j->room == j->size;
    return ESP_OK;
}
static void make_room(int m, uint32_t want) {
    file_job j = {.mod = m, .size = want};
    const int64_t t0 = esp_timer_get_time();
    const unsigned before = ls_spiffs_cleaned();
    int steps = 0;
    while (steps < 200 && ls_nvs_run(room_job, &j, 0) == ESP_OK && !j.ok)
        steps++;
    const unsigned blocks = ls_spiffs_cleaned() - before;
    if (blocks)
        ESP_LOGW("mod", "%s: storage cleaned, %u blocks, %d ms, %s", LS_MODS[m].id, blocks,
                 (int)((esp_timer_get_time() - t0) / 1000), j.ok ? "room made" : "still short");
}
/* The card, when the storage has no room left: a load looks there too. */
static bool write_card(int m, const uint8_t *data, uint32_t size) {
    char path[64], part[64];
    path_of(path, sizeof(path), MOD_DIR_CARD, m, "");
    path_of(part, sizeof(part), MOD_DIR_CARD, m, ".p");
    mkdir(MOD_DIR_CARD, 0775);
    const int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return false;
    uint32_t put = 0;
    for (int n; put < size && (n = write(fd, data + put, size - put > 16384 ? 16384 : size - put)) > 0;)
        put += (uint32_t)n;
    bool ok = close(fd) == 0 && put == size;
    if (ok)
        unlink(path);   /* FAT does not rename over a file */
    ok = ok && rename(part, path) == 0;
    if (!ok)
        unlink(part);
    else
        ESP_LOGW("mod", "%s: no room in the storage, put on the card", LS_MODS[m].id);
    return ok;
}
static void stamp_drop(void);
/* The whole file, step by step; once more after a deeper clean if it fails. */
static bool write_module(int m, uint8_t *data, uint32_t size) {
    /* A reset during the clean-up can damage a file next to this one: without
       the stamp the next boot looks into every one, and fetches it again. */
    stamp_drop();
    for (int attempt = 0; attempt < 2; attempt++) {
        make_room(m, size + MOD_ROOM_SPARE * (attempt ? 4u : 1u));
        file_job j = {.mod = m, .data = data, .size = size};
        bool more = true;
        while (more)
            more = ls_nvs_run(write_job, &j, 0) == ESP_OK && j.ok && j.off < j.size;
        if (j.ok && j.off == j.size)
            return true;
    }
    return write_card(m, data, size);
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
static esp_err_t unstamp_job(void *ctx) {
    (void)ctx;
    unlink(MOD_DIR_INTERNAL "/modules.ok");
    return ESP_OK;
}
static void stamp_drop(void) {
    if (s_stamp == 1 && ls_nvs_run(unstamp_job, NULL, 0) == ESP_OK)
        s_stamp = 0;
}
/* Files of modules this firmware does not have (one renamed or taken out in
   an update): nobody else would ever delete them. */
static esp_err_t retire_job(void *ctx) {
    char name[40];
    for (bool more = true; more;) {     /* one at a time: a delete moves the listing */
        more = false;
        DIR *d = opendir(MOD_DIR_INTERNAL);
        for (struct dirent *e; d && !more && (e = readdir(d)) != NULL;) {
            const char *dot = strstr(e->d_name, ".lsm");
            if (!dot || (strcmp(dot, ".lsm") && strcmp(dot, ".lsm.p")) || strlen(e->d_name) >= sizeof(name))
                continue;
            bool ours = false;
            for (int m = 0; m < LS_MOD_COUNT && !ours; m++)
                ours = strlen(LS_MODS[m].id) == (size_t)(dot - e->d_name) &&
                       !strncmp(LS_MODS[m].id, e->d_name, (size_t)(dot - e->d_name));
            if (!ours) {
                strcpy(name, e->d_name);
                more = true;
            }
        }
        if (d)
            closedir(d);
        if (more) {
            char path[64];
            snprintf(path, sizeof(path), "%s/%s", MOD_DIR_INTERNAL, name);
            more = unlink(path) == 0;
        }
    }
    (void)ctx;
    return ESP_OK;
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
    else if ((j.data = ls_mem_plain(heap_caps_malloc(j.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))) != NULL) {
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
    static bool retired;
    if (s_stamp < 0)
        s_stamp = ls_nvs_run(stamp_job, NULL, 0) == ESP_OK;
    if (!s_stamp && !retired) {     /* another firmware's storage */
        retired = true;
        ls_nvs_run(retire_job, NULL, 0);
    }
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
        if (mods[m].state != M_STORED && mods[m].state != M_LOADED && mods[m].state != M_LINKED &&
            mods[m].state != M_LEAVING)
            return;
    if (ls_nvs_run(stamp_job, (void *)1, 0) == ESP_OK)
        s_stamp = 1;
}

static bool load_locked(int m, bool finish);
static int64_t s_wait_us;   /* how long the last load waited for another task's load */
/* The UI task (a screen), the console task (a verb) and the open task may
   ask at once. finish false stops at M_LINKED: the caller is not the task
   that should run the module's init. */
static atomic_flag s_busy = ATOMIC_FLAG_INIT;   /* one module comes or goes at a time */
static atomic_int s_wanted;                     /* loads waiting for that */
static bool load_ex(int m, bool finish) {
    const uint8_t st = __atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE);
    if (st == M_LOADED || (st == M_LINKED && !finish))
        return true;
    mods[m].phase = LOAD_WAIT;
    const int64_t w0 = esp_timer_get_time();
    atomic_fetch_add(&s_wanted, 1);
    while (atomic_flag_test_and_set(&s_busy))
        vTaskDelay(1);
    atomic_fetch_sub(&s_wanted, 1);
    s_wait_us = esp_timer_get_time() - w0;
    const bool ok = load_locked(m, finish);
    mods[m].phase = LOAD_IDLE;
    atomic_flag_clear(&s_busy);
    return ok;
}
static bool load(int m) { return load_ex(m, true); }
/* The init, once, on the task that finishes the load. */
static void load_finish(int m) {
    const ls_mod_desc_t *d = mods[m].desc;
    const int64_t t0 = esp_timer_get_time();
    if (d->init)
        d->init();
    s_keep[m].used_ms = now_ms();
    s_keep[m].loads++;
    came_or_went();
    __atomic_store_n(&mods[m].state, (uint8_t)M_LOADED, __ATOMIC_SEQ_CST);
    if (d->init)
        ESP_LOGW("mod", "%s init %u ms", LS_MODS[m].id, (unsigned)((esp_timer_get_time() - t0) / 1000));
}
static bool trim(size_t bytes, size_t piece, uint32_t idle_ms, int only, bool urgent, int wait_ms);
#define FREE_PSRAM() heap_caps_get_free_size(MALLOC_CAP_SPIRAM)
#define PIECE_PSRAM() heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)
/* The file and its image are in memory together, each in one piece. */
#define LOAD_SPARE (256u * 1024u)
static void room_for(int m) {
    const ls_mod_info_t *info = &LS_MODS[m];
    const size_t elf = info->elf_size ? info->elf_size : info->size;
    const size_t other = info->elf_size && info->size > info->mem ? info->size : info->mem;
    const size_t all = elf + other + LOAD_SPARE;
    const size_t piece = other > elf ? other : elf;
    if (FREE_PSRAM() < all || PIECE_PSRAM() < piece + 4096u)
        trim(all, piece + 4096u, 0, -1, true, 8000);
}
/* Where the module's code came to lie, and where its variables begin, for the search. The loader
   notes that only when it loads by section; these are loaded by segment, their section list stays behind
   in the file (its hash is checked, the loader has read the same list). */
/* The heap rounds the block of an image up, and the loader leaves what lies behind the
   image as it was. Unloading reads whole blocks: an address left there by whoever had the
   memory before held one app, and what that one pointed at held the next, nine in a row
   on a T-Display. So that rest is cleared, before anything runs in it. */
static void note_sections(esp_elf_t *elf, const uint8_t *file, uint32_t *front) {
    const elf32_hdr_t *h = (const elf32_hdr_t *)file;
    const elf32_shdr_t *s = (const elf32_shdr_t *)(file + h->shoff);
    const char *names = (const char *)file + s[h->shstrndx].offset;
    elf->sec[ELF_SEC_TEXT].addr = 0;
    uint32_t first = UINT32_MAX;
    size_t end = 0;
    for (unsigned i = 0; i < h->shnum; i++) {
        const uint32_t at = s[i].addr - (uint32_t)elf->svaddr;
        if ((s[i].flags & SHF_ALLOC) && (size_t)at + s[i].size > end)
            end = (size_t)at + s[i].size;
        if ((s[i].flags & (SHF_ALLOC | SHF_WRITE)) == (SHF_ALLOC | SHF_WRITE) && at < first)
            first = at;
        if (!strcmp(names + s[i].name, ELF_TEXT)) {
            elf->sec[ELF_SEC_TEXT].addr = (uintptr_t)elf->psegment + at;
            elf->sec[ELF_SEC_TEXT].size = s[i].size;
        }
    }
    *front = first == UINT32_MAX ? 0 : first;
    const size_t block = heap_caps_get_allocated_size(elf->psegment);
    if (end && end < block)
        memset(elf->psegment + end, 0, block - end);
}
/* False when the module cannot do without one of them. */
static bool absent_to_null(const esp_elf_t *elf, const uint8_t *file, char *why, size_t n) {
    const elf32_hdr_t *h = (const elf32_hdr_t *)file;
    const elf32_shdr_t *s = (const elf32_shdr_t *)(file + h->shoff);
    for (unsigned i = 0; i < h->shnum; i++) {
        if (s[i].type != SHT_RELA)
            continue;
        const elf32_rela_t *r = (const elf32_rela_t *)(file + s[i].offset);
        const elf32_sym_t *syms = (const elf32_sym_t *)(file + s[s[i].link].offset);
        const char *names = (const char *)file + s[s[s[i].link].link].offset;
        for (size_t k = 0; k < s[i].size / sizeof(*r); k++) {
            const elf32_sym_t *y = &syms[ELF_R_SYM(r[k].info)];
            uint32_t *at = (uint32_t *)(elf->psegment + r[k].offset - elf->svaddr);
            if (!ELF_R_SYM(r[k].info) || y->shndx != SHN_UNDEF || *at != NOT_HERE + (uint32_t)r[k].addend || resolve(names + y->name) != NOT_HERE)
                continue;
            if (ELF_ST_BIND(y->info) != STB_WEAK) {
                snprintf(why, n, "needs %.40s", names + y->name);
                return false;
            }
            *at = 0;
        }
    }
    return true;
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
    room_for(m);
    file_job j = {.mod = m, .size = info->size};
    j.data = ls_mem_plain(heap_caps_malloc(info->size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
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
    const size_t elf_size = info->elf_size ? info->elf_size : info->size;
    if (info->elf_size) {
        uint8_t *elf = ls_mem_plain(heap_caps_malloc(elf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        tinfl_decompressor *state = heap_caps_malloc(sizeof(*state), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        const bool unpacked = elf && state && ls_mod_unpack(state, j.data, j.size, elf, elf_size);
        const bool unpack_room = elf && state;
        heap_caps_free(state);
        heap_caps_free(j.data);
        if (!unpacked) {
            snprintf(mods[m].why, sizeof(mods[m].why), "%s", unpack_room ? "bad packed module" : "no memory for ELF");
            heap_caps_free(elf);
            mods[m].state = M_FAILED;
            return false;
        }
        j.data = elf;
    }
    s_missing[0] = 0;
    /* Every failure says why on the screen, in `mod` and in the log: the
       preflight names a missing symbol or a relocation the loader would skip
       (type, offset, section); the link names the loader error or a link
       memory/timeout problem. */
    char why[sizeof(mods[m].why)] = "";
    int link = -1;
    const bool placed = ls_lap_preflight_module(j.data, elf_size, resolve, why, sizeof(why)) &&
                        (link = ls_lap_link_module(&mods[m].elf, j.data, resolve, why, sizeof(why))) == 0;
    const bool linked = placed && absent_to_null(&mods[m].elf, j.data, why, sizeof(why));
    if (linked)
        note_sections(&mods[m].elf, j.data, &s_keep[m].front);
    if (link != LS_LAP_LINK_LOST) heap_caps_free(j.data);       /* a lost link still reads it */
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
        if (placed)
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
static bool hold(int m) {
    atomic_fetch_add(&users[m], 1);
    if (__atomic_load_n(&mods[m].state, __ATOMIC_SEQ_CST) == M_LOADED) return true;
    atomic_fetch_sub(&users[m], 1);
    return false;
}
bool ls_mod_hold(const char *id) {
    const int m = mod_index(id);
    return m >= 0 && hold(m);
}
void ls_mod_drop(const char *id) {
    const int m = mod_index(id);
    if (m >= 0) atomic_fetch_sub(&users[m], 1);
}
void ls_mod_task_exit(const char *id, bool psram) {
    ls_mod_drop(id);
    if (psram) ls_task_retire_self();
    vTaskDelete(NULL);
    for (;;) vTaskSuspend(NULL);
}
static void *find_sym(const ls_mod_desc_t *d, const char *name) {
    if (!d) return NULL;
    for (uint32_t i = 0; i < d->nsyms; i++)
        if (!strcmp(name, d->syms[i].name))
            return d->syms[i].addr;
    return NULL;
}
void *ls_mod_hold_sym(const char *id, const char *name, bool do_load) {
    const int m = mod_index(id);
    if (m < 0) return NULL;
    if (!hold(m) && (!do_load || !load(m) || !hold(m))) return NULL;
    void *p = find_sym(mods[m].desc, name);
    if (!p) atomic_fetch_sub(&users[m], 1);
    return p;
}
void *ls_mod_sym(const char *id, const char *name, bool do_load) {
    const int m = mod_index(id);
    if (m < 0)
        return NULL;
    if (do_load)
        s_keep[m].asked_ms = now_ms() | 1u;
    /* The descriptor first: it stays readable a while after a module began to
       leave, but only for one who saw it loaded. */
    const ls_mod_desc_t *d = mods[m].desc;
    if (__atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE) != M_LOADED) {
        if (!do_load || !load(m))
            return NULL;
        d = mods[m].desc;
    }
    return find_sym(d, name);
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

/* ---- taking modules out of memory again
   Every module opened used to stay for good: after each app had been opened
   once, a board had 1.3 of its 10.1 MB of PSRAM left. Closed ones go now when
   it runs short, the one used longest ago first.

   One goes like this. It is marked M_LEAVING, so nothing new gets into it, and
   its own release() says whether it still works on something. After a moment
   for calls that were on their way in, everything that can hold a pointer is
   read (ls_mod_refs.h). If anything still points into the module it stays and
   works on as if nothing had been. This needs no list of who might hold one. */
#define LEAVE_WAIT_MS 60u
#define HELD_AGAIN_MS 120000u   /* somebody held it: ask again then, and twice as long each time */
#define USED_BY_NAME_MS 60000u  /* a console verb, the desk or an app calls into it */
#define CLOSED_MS 3000u         /* a screen just left may be coming back */
static bool on_screen(int m) {
    for (int i = 0; i < LS_MOD_SCREEN_COUNT; i++)
        if (LS_MOD_SCREENS[i].mod == m && (__atomic_load_n(&screens[i].shown, __ATOMIC_SEQ_CST) ||
                                           __atomic_load_n(&screens[i].entered, __ATOMIC_SEQ_CST)))
            return true;
    return false;
}
typedef struct {
    size_t bytes, piece;        /* until this much is free, and this much in one piece */
    uint32_t idle_ms;
    int only;                   /* this module, whatever is free; -1: any */
    bool urgent;                /* a load waits for it: it does not stop for one */
} trim_job;
static trim_job s_trim;
static atomic_bool s_trimming;
static int s_trimmed;

/* What must not be disturbed: an install or update being received or written, a
   recording, LAKE TV. Weak: not every board has all of them. */
extern bool ls_tv_running(void) __attribute__((weak));
extern bool rec_active(void) __attribute__((weak));
extern bool ls_ota_working(void) __attribute__((weak));
extern uint32_t ls_console_quiet_ms(void) __attribute__((weak));
#define CONSOLE_QUIET_MS 3000u
static bool others_work(void) {
    if (s_put.m >= 0 || (ls_tv_running && ls_tv_running()) || (rec_active && rec_active()) ||
        (ls_ota_working && ls_ota_working()) || (ls_console_quiet_ms && ls_console_quiet_ms() < CONSOLE_QUIET_MS))
        return true;
    for (int m = 0; m < LS_MOD_COUNT; m++)
        if (mods[m].fetching)
            return true;
    return false;
}
/* The search reads what there is of memory, under a millisecond at a time
   (LS_REFS_SLICE), at the lowest priority and with a tick between. It ends at
   once for an app that wants to load, unless that app waits for its room, and
   for anything in others_work() unless somebody asked for this very module. */
static struct { uint32_t ms, kb, slices, at_ms; uint8_t apps, went, stopped; bool cut; } s_look;     /* cut: it was told to stop */
static bool scan_on(void *ctx) {
    const trim_job *job = ctx;
    s_look.slices++;
    if (job->urgent) {
        if (s_look.slices % 8 == 0)
            vTaskDelay(1);
        return true;
    }
    vTaskDelay(1);
    s_look.cut = atomic_load(&s_wanted) || (job->only < 0 && others_work());
    return !s_look.cut;
}
static ls_mem_t code_of(int m) {
    const esp_elf_sec_t *t = &mods[m].elf.sec[ELF_SEC_TEXT];
    return (ls_mem_t){t->addr, t->addr ? t->size : 0};
}
/* Where a holder is, for somebody with the firmware's map file: a static has
   its name there, a block is named by the static or the block that has it. */
static const char *held_by(int m, char *s, size_t n) {
    if (!s_keep[m].in.n)
        snprintf(s, n, "%p (a static) holds its +0x%x", (void *)s_keep[m].holder, (unsigned)s_keep[m].value);
    else
        snprintf(s, n, "%p in a block of %u B at %p (from %p) holds its +0x%x", (void *)s_keep[m].holder,
                 (unsigned)s_keep[m].in.n, (void *)s_keep[m].in.at, (void *)s_keep[m].by, (unsigned)s_keep[m].value);
    return s;
}
/* s_busy is held, by this task or by the load that waits for it, for all of these.
   leave_begin closes the module to everybody and has it stop what it does. */
static bool s_released[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
static const char NO_NEED[] = "no need", STOPPED[] = "something else runs";
static void stay(int m, const char *kept) {
    const ls_mod_desc_t *d = mods[m].desc;
    if (s_released[m] && d->init)
        d->init();              /* registers again what release took back */
    s_released[m] = false;
    s_keep[m].kept = kept;
    if (kept != NO_NEED && kept != STOPPED) {       /* those two say nothing about the app */
        s_keep[m].not_before = now_ms() + (HELD_AGAIN_MS << s_keep[m].held);
        if (s_keep[m].held < 4)
            s_keep[m].held++;
    }
    came_or_went();
    __atomic_store_n(&mods[m].state, (uint8_t)M_LOADED, __ATOMIC_SEQ_CST);
    if (kept == STOPPED) {
        s_look.stopped++;       /* one line for all of them, at the end: 21 took the console 84 ms */
        return;
    }
    char who[128];
    ESP_LOGW("mod", "%s stays: %s", LS_MODS[m].id, !strcmp(kept, "in use") ? held_by(m, who, sizeof(who)) : kept);
}
static bool leave_begin(int m) {
    uint8_t loaded = M_LOADED;
    if (!__atomic_compare_exchange_n(&mods[m].state, &loaded, (uint8_t)M_LEAVING, false, __ATOMIC_SEQ_CST,
                                     __ATOMIC_SEQ_CST))
        return false;
    s_keep[m].holder = s_keep[m].value = s_keep[m].by = 0;
    came_or_went();
    return true;
}
/* LEAVE_WAIT_MS after that: calls that were on their way in are through. */
static bool leave_released(int m) {
    const ls_mod_desc_t *d = mods[m].desc;
    if (on_screen(m)) {
        stay(m, "open");
        return false;
    }
    if (atomic_load(&users[m])) {
        stay(m, "still working");
        return false;
    }
    s_released[m] = d->release && d->release();
    if (d->release && !s_released[m]) {
        stay(m, "still working");
        return false;
    }
    ls_rsel_untrack_in(mods[m].elf.psegment, LS_MODS[m].mem);   /* asked only while its app is open; enter says it again */
    return true;
}
static ls_mem_t image_of(int m) {
    /* Up to one past its last variable and not to the end of the block, which is rounded up
       to 128 bytes: the heap leaves the address of a block's last word in the block behind
       it, and whoever gets that one and does not fill it would hold the module for ever. */
    void *const image = mods[m].elf.psegment;
    const size_t block = heap_caps_get_allocated_size(image), own = (size_t)LS_MODS[m].mem + 1;
    return (ls_mem_t){(uintptr_t)image, own < block ? own : block};
}
/* What no search reads: this file's own tables, the stack modules are linked on, and the
   loaded modules up to their first variable. In front lie the tables of the file, .plt, the
   code and the constants. The linker of position independent code puts every address it has
   to fill in behind that (build_modules.py stops if not), so there is none in there, but
   3 MB of instructions look like plenty (30 of 63 modules kept after a full tour, on a
   T-Display). One that is leaving is read: its memory may be somebody else's before this
   ends. One that is loaded can only go through here, and here is one at a time. */
#define NEVER_READ (3 + LS_MOD_COUNT)
static size_t never_read(ls_mem_t *skip) {
    const void *link;
    size_t n = 0, link_size;
    ls_lap_link_stack(&link, &link_size);
    skip[n++] = (ls_mem_t){(uintptr_t)mods, sizeof(mods)};
    skip[n++] = (ls_mem_t){(uintptr_t)s_keep, sizeof(s_keep)};
    skip[n++] = (ls_mem_t){(uintptr_t)link, link_size};
    for (int m = 0; m < LS_MOD_COUNT; m++)
        if (__atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE) == M_LOADED && s_keep[m].front)
            skip[n++] = (ls_mem_t){(uintptr_t)mods[m].elf.psegment, s_keep[m].front};
    return n;
}
/* The log keeps the address of the last 31 tags it was given, next to their level. A tag of an
   app that leaves would hold it there, and esp_log_level_set() compares the text behind each one.
   So all are dropped, under the log's own lock, and each place is written over with a tag of the
   firmware, so that the search that follows does not find them. Levels that somebody set are in a
   list of the log's own with a copy of the name; the next line of each tag looks there once.
   Right before an app is freed it is done again, for a line that came during the search. */
#if CONFIG_LOG_TAG_LEVEL_CACHE_ARRAY || CONFIG_LOG_TAG_LEVEL_CACHE_BINARY_MIN_HEAP
extern void esp_log_cache_clean(void);      /* log/src/log_level/tag_log_level/cache/log_cache.h */
extern void esp_log_cache_add(const char *tag, esp_log_level_t level);
static void log_drops_tags(void) {
    static const char none[] = "";
    esp_log_impl_lock();
    esp_log_cache_clean();
    for (int i = 0; i < CONFIG_LOG_TAG_LEVEL_IMPL_CACHE_SIZE; i++)
        esp_log_cache_add(none, ESP_LOG_NONE);
    esp_log_cache_clean();
    esp_log_impl_unlock();
}
#else
static void log_drops_tags(void) {}
#endif
static bool world(ls_world_t *w, const trim_job *job) {
    log_drops_tags();
    ls_mem_t skip[NEVER_READ];
    const bool ok = ls_mod_world_take(w, skip, never_read(skip));
    ls_mod_world_forget(skip, sizeof(skip));
    if (!ok)
        return false;
    w->go_on = scan_on;
    w->ctx = (void *)job;
    return true;
}
static void held(int m, const ls_refs_result_t *r) {
    s_keep[m].holder = r->holder;
    s_keep[m].value = r->value - (uintptr_t)mods[m].elf.psegment;   /* where in the module, for its map file */
    s_keep[m].in = r->in;
    s_keep[m].by = r->by;
}
/* A released one: nobody may point into it, then it goes. */
static bool leave_end(int m, const trim_job *job) {
    const int64_t t0 = esp_timer_get_time();
    const ls_mem_t at = image_of(m), code = code_of(m);
    ls_world_t w = {0};
    ls_refs_result_t r = {0}, late;
    const char *kept = NULL;
    if (!world(&w, job))
        kept = "no memory to look";
    else {
        w.code = &code;
        ls_refs_t got = ls_mod_refs(&w, &at, 1, &r);
        s_look.kb += (uint32_t)(r.read >> 10);
        if (got == LS_REFS_FREE && (got = ls_mod_world_since(&w, &at, 1, &late)) != LS_REFS_FREE)
            r = late;
        if (got == LS_REFS_HELD) {
            kept = "in use";
            held(m, &r);
        } else if (got == LS_REFS_STOPPED)
            kept = STOPPED;
        else if (on_screen(m))
            kept = "open";
    }
    if (kept) {
        ls_mod_world_give(&w);
        stay(m, kept);
        return false;
    }
    ls_mod_world_give(&w);
    s_released[m] = false;
    s_keep[m].held = 0;
    s_keep[m].kept = NULL;
    mods[m].desc = NULL;
    log_drops_tags();
    esp_elf_deinit(&mods[m].elf);
    s_keep[m].unloads++;
    if (LS_MODS[m].preload != 2)
        mods[m].resident = false;       /* it comes back when it is opened */
    __atomic_store_n(&mods[m].state, (uint8_t)M_STORED, __ATOMIC_SEQ_CST);
    ESP_LOGW("mod", "%s unloaded: %u KB, %u ms; %u KB free, %u KB in one piece",
             LS_MODS[m].id, (unsigned)(at.n >> 10),
             (unsigned)((esp_timer_get_time() - t0) / 1000), (unsigned)(FREE_PSRAM() >> 10),
             (unsigned)(PIECE_PSRAM() >> 10));
    return true;
}
/* One reading of memory for all that might go: those somebody points into stay
   and need no reading of their own. What is left is looked at once more, alone. */
typedef struct {
    const trim_job *job;
    int n, open;                /* how many, and how many nobody was seen to hold */
    int8_t m[LS_MOD_COUNT ? LS_MOD_COUNT : 1];      /* by rising address */
    bool is_held[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
    ls_mem_t image[LS_MOD_COUNT ? LS_MOD_COUNT : 1], code[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
    ls_world_t w;
} sift_t;
static bool sift_on(void *ctx) { return scan_on((void *)((sift_t *)ctx)->job); }
static bool sift_hit(void *ctx, uintptr_t holder, uintptr_t value, size_t block) {
    sift_t *s = ctx;
    int k = 0;
    while (k < s->n - 1 && value >= s->image[k + 1].at)
        k++;
    if (!s->is_held[k]) {
        s->is_held[k] = true;
        const ls_refs_result_t r = {.holder = holder, .value = value,
                                    .in = block == SIZE_MAX ? (ls_mem_t){0} : s->w.block[block],
                                    .by = block == SIZE_MAX ? 0 : s->w.by[block]};
        held(s->m[k], &r);
        s->open--;
    }
    return s->open > 0;
}
static void sift(sift_t *s) {
    ls_refs_result_t r = {0};
    ls_refs_t got = LS_REFS_FREE;
    if (s->n < 2 || !world(&s->w, s->job))
        return;                 /* one alone, or no memory: each has its own search anyway */
    s->w.go_on = sift_on;
    s->w.hit = sift_hit;
    s->w.ctx = s;
    s->w.code = s->code;
    s->open = s->n;
    got = ls_mod_refs(&s->w, s->image, (size_t)s->n, &r);
    s_look.kb += (uint32_t)(r.read >> 10);
    ls_mod_world_give(&s->w);
    if (got == LS_REFS_STOPPED)
        for (int k = 0; k < s->n; k++)
            if (!s->is_held[k]) {
                stay(s->m[k], STOPPED);
                s->m[k] = -1;
            }
    for (int k = 0; k < s->n; k++)
        if (s->is_held[k]) {
            stay(s->m[k], "in use");
            s->m[k] = -1;
        }
}
/* The closed module used longest ago, -1 when none may go. */
static int unload_next(const trim_job *job, const bool *tried) {
    const uint32_t t = now_ms();
    int best = -1;
    for (int m = 0; m < LS_MOD_COUNT; m++) {
        const uint32_t idle = t - s_keep[m].used_ms;
        if (tried[m] || LS_MODS[m].stays || atomic_load(&users[m]) || __atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE) != M_LOADED ||
            on_screen(m) || (job->only >= 0 && job->only != m))
            continue;
        if (job->only < 0 && (idle < job->idle_ms || idle < CLOSED_MS ||
                              (s_keep[m].asked_ms && t - s_keep[m].asked_ms < USED_BY_NAME_MS) ||
                              (!job->urgent && (int32_t)(t - s_keep[m].not_before) < 0)))
            continue;
        if (best < 0 || idle > t - s_keep[best].used_ms)
            best = m;
    }
    return best;
}
static bool enough(const trim_job *job) {
    return job->only < 0 && FREE_PSRAM() >= job->bytes && PIECE_PSRAM() >= job->piece;
}
static void trim_task(void *arg) {
    (void)arg;
    const trim_job job = s_trim;
    bool tried[LS_MOD_COUNT ? LS_MOD_COUNT : 1] = {false};
    /* The load that waits for an urgent one holds s_busy. Any other one does not
       wait for a load: that load may itself be about to ask for room here. */
    const bool mine = !job.urgent && !atomic_flag_test_and_set(&s_busy);
    int n = 0;
    /* It holds the address of each: the search must not take it for a holder. */
    sift_t *s = ls_mem_plain(heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    const uint32_t t0 = now_ms();
    s_look.kb = s_look.slices = 0;
    s_look.apps = s_look.stopped = 0;
    s_look.cut = false;
    /* A handful at a time when memory has to be found now: the oldest may do. */
    const int most = job.urgent ? 6 : LS_MOD_COUNT;
    while (s && (job.urgent || (mine && !atomic_load(&s_wanted))) && !enough(&job)) {
        memset(s, 0, sizeof(*s));
        s->job = &job;
        for (int m; s->n < most && (m = unload_next(&job, tried)) >= 0;) {
            tried[m] = true;
            if (leave_begin(m))
                s->m[s->n++] = (int8_t)m;
        }
        if (!s->n)
            break;
        s_look.apps += (uint8_t)s->n;
        vTaskDelay(pdMS_TO_TICKS(LEAVE_WAIT_MS));
        int left = 0;
        for (int k = 0; k < s->n; k++)
            if (leave_released(s->m[k]))
                s->m[left++] = s->m[k];
        s->n = left;
        int8_t oldest[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
        memcpy(oldest, s->m, sizeof(oldest));
        for (int a = 0; a < s->n; a++)              /* by address, for the search */
            for (int b = a + 1; b < s->n; b++)
                if (mods[s->m[b]].elf.psegment < mods[s->m[a]].elf.psegment) {
                    const int8_t t = s->m[a];
                    s->m[a] = s->m[b];
                    s->m[b] = t;
                }
        for (int k = 0; k < s->n; k++) {
            s->image[k] = image_of(s->m[k]);
            s->code[k] = code_of(s->m[k]);
        }
        sift(s);
        for (int k = 0; k < left; k++) {
            const int m = oldest[k];
            if (__atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE) != M_LEAVING)
                continue;       /* it stayed */
            if (enough(&job))
                stay(m, NO_NEED);
            else
                n += leave_end(m, &job);
        }
    }
    if (s)
        ls_mod_world_forget(s, sizeof(*s));
    heap_caps_free(s);
    if (s_look.stopped)
        ESP_LOGW("mod", "%u apps stay: %s", s_look.stopped, STOPPED);
    s_look.ms = now_ms() - t0;
    s_look.at_ms = now_ms();
    s_look.went = (uint8_t)n;
    s_trimmed = n;
    if (mine)
        atomic_flag_clear(&s_busy);
    atomic_store(&s_trimming, false);
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    ls_task_retire_self();
#else
    vTaskDelete(NULL);
#endif
}
/* On a task of its own: the scan must not find what it looks for on the stack
   it runs on, and it takes a third of a second for each module. */
static bool s_unload_off;               /* `mod unload off`: to tell a fault of this from another */
static bool trim(size_t bytes, size_t piece, uint32_t idle_ms, int only, bool urgent, int wait_ms) {
    if (s_unload_off) {
        s_trimmed = 0;
        return true;
    }
    const uint32_t t0 = now_ms();
    while (atomic_exchange(&s_trimming, true)) {
        if ((int)(now_ms() - t0) >= wait_ms)
            return false;
        vTaskDelay(1);
    }
    s_trim = (trim_job){.bytes = bytes, .piece = piece, .idle_ms = idle_ms, .only = only, .urgent = urgent};
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    const BaseType_t ok = xTaskCreateWithCaps(trim_task, "mod_trim", 6144, NULL, urgent ? 3 : 1, NULL,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t ok = xTaskCreate(trim_task, "mod_trim", 6144, NULL, urgent ? 3 : 1, NULL);
#endif
    if (ok != pdPASS) {
        atomic_store(&s_trimming, false);
        return false;
    }
    /* An urgent one is waited for to its end: it works under this task's hold of s_busy. */
    while (atomic_load(&s_trimming) && (urgent || (int)(now_ms() - t0) < wait_ms))
        vTaskDelay(1);
    return !atomic_load(&s_trimming);
}
bool ls_mod_give_back(size_t bytes, int wait_ms) {
    const trim_job job = {.bytes = bytes, .only = -1};
    static const bool none[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
    if (atomic_load(&s_trimming) || others_work() || unload_next(&job, none) < 0)      /* the search would stop at once */
        return !atomic_load(&s_trimming);
    return trim(bytes, 0, 0, -1, false, wait_ms);
}
/* Every five seconds. Below what an app is opened with (LS_PSRAM_OPEN), or with the
   free memory in small pieces, what nobody used for a minute goes; with little
   left (LS_PSRAM_LAST) what was closed a moment ago too. After a look that brought
   nothing the next one waits until an app was closed, or for a quarter of an hour. */
#define TRIM_PIECE (2u << 20)
#define LOOK_AGAIN_MS 900000u
static bool s_closed = true;            /* an app was closed since the last look */
static void trim_poll(uint32_t t) {
    static uint32_t next;
    if ((int32_t)(t - next) < 0 || atomic_load(&s_trimming))
        return;
    next = t + 5000;
    if (!s_closed && !s_look.went && !s_look.cut && t - s_look.at_ms < LOOK_AGAIN_MS)
        return;
    const size_t free_now = FREE_PSRAM();
    if (free_now >= LS_PSRAM_OPEN && PIECE_PSRAM() >= TRIM_PIECE)
        return;
    const uint32_t idle = free_now < LS_PSRAM_LAST ? 0 : LS_KEEP_MS;
    const trim_job job = {.idle_ms = idle, .only = -1};
    static const bool none[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
    if (others_work() || unload_next(&job, none) < 0)
        return;
    s_closed = false;
    for (int m = 0; m < LS_MOD_COUNT; m++)          /* closed too short a time ago for this look */
        if (mods[m].state == M_LOADED && !LS_MODS[m].stays && t - s_keep[m].used_ms < idle)
            s_closed = true;
    trim(LS_PSRAM_OPEN + (1u << 20), TRIM_PIECE, idle, -1, false, 0);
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
            snprintf(mods[m].why, sizeof(mods[m].why), "app storage is full: put an SD card in");
    } else
        snprintf(mods[m].why, sizeof(mods[m].why), "%s",
                 result == LS_FETCH_NO_NET ? "no network" : result == LS_FETCH_HTTP ? "not on the server yet"
                 : result == LS_FETCH_BUSY ? "waiting for the radio or memory" : "download failed");
    heap_caps_free(mods[m].fetch_buf);
    mods[m].fetch_buf = NULL;
    mods[m].fetched_bad = !ok;
    /* one minute, then doubling to an hour: a board that cannot get it stays
       quiet. A busy radio or a lost network is no failure of the server. */
    const bool later = result == LS_FETCH_BUSY || result == LS_FETCH_NO_NET;
    const uint32_t wait = MOD_RETRY_MS << (later ? 0 : mods[m].fails < 6 ? mods[m].fails : 6);
    mods[m].fails = ok ? 0 : (uint8_t)(mods[m].fails + !later);
    mods[m].next_try_ms = now_ms() + (wait > 3600000u ? 3600000u : wait);
    uint8_t absent = M_ABSENT;
    if (ok)
        __atomic_compare_exchange_n(&mods[m].state, &absent, (uint8_t)M_STORED, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    mods[m].fetching = false;
}
/* user: the app was opened, so now; otherwise in the background, like the
   update check: only while no RF app is live and internal RAM is not low. */
static bool fetch(int m, bool user) {
    if (mods[m].fetching || s_put.m == m || !ls_fetch_online())
        return false;
    const ls_mod_info_t *info = &LS_MODS[m];
    char url[96];
    int n = snprintf(url, sizeof(url), "%s", MOD_URL);
    for (int i = 0; i < 16; i++)
        n += snprintf(url + n, sizeof(url) - (size_t)n, "%02x", info->sha[i]);
    snprintf(url + n, sizeof(url) - (size_t)n, ".lsm");
    mods[m].fetch_buf = ls_mem_plain(heap_caps_malloc(info->size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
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
    return mods[m].state == M_STORED && (LS_MODS[m].preload >= 2 ? mods[m].resident : LS_MODS[m].preload && (quiet || mods[m].resident));
}
static void preload_task(void *arg) {
    const bool quiet = arg != NULL;
    for (int m = 0; m < LS_MOD_COUNT; m++) {
        if (!preload_due(m, quiet))
            continue;
        if (LS_MODS[m].preload == 1 && !mods[m].resident && !on_home())
            continue;                       /* an app was opened: the next quiet spell finishes */
        const ls_mod_info_t *info = &LS_MODS[m];
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < info->size + info->elf_size + PRELOAD_PSRAM_SPARE) {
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
/* An app that is opening works with a preloaded module: load it now, still
   from the preload task, rather than at the next quiet spell on HOME. */
void ls_mod_want(const char *id) {
    const int m = mod_index(id);
    if (m >= 0 && LS_MODS[m].preload && LS_MODS[m].preload != 2)
        mods[m].resident = true;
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

/* After an update every module is missing for some minutes, so they come in the
   order HOME shows their apps. One that no app opens itself comes last. */
static int home_place(int m) {
    int first = INT_MAX;
    for (int i = 0; i < LS_MOD_SCREEN_COUNT; i++)
        for (int a = 0; LS_MOD_SCREENS[i].mod == m && a < ls_app_count(); a++) {
            const ls_app_t *app = ls_app_at(a);
            char line[40];
            if (!app || app->screen != LS_MOD_SCREENS[i].proxy)
                continue;
            snprintf(line, sizeof(line), " %s\n", app->id);
            const char *at = strstr(LS_HL_DEFAULT_TEXT, line);
            if (at && at - LS_HL_DEFAULT_TEXT < first)
                first = (int)(at - LS_HL_DEFAULT_TEXT);
        }
    return first;
}
static int fetch_next(uint32_t t) {
    int next = -1, best = 0;
    for (int m = 0; m < LS_MOD_COUNT; m++) {
        if (mods[m].state != M_ABSENT || mods[m].fetching || (int32_t)(t - mods[m].next_try_ms) < 0)
            continue;
        const int at = home_place(m);
        if (next < 0 || at < best) {
            next = m;
            best = at;
        }
    }
    return next;
}

void ls_mod_poll(void) {
    static uint32_t next;
    static unsigned turn;
    const uint32_t t = now_ms();
    if (ls_rt_hook.ui)
        ls_rt_hook.ui();
    if ((int32_t)(t - next) < 0 || !LS_MOD_COUNT)
        return;
    next = t + 1000;
    preload_poll(t);
    ls_picker_forget();     /* a closed list pins the module that had it open */
    ls_opt_forget();
    ls_rsel_let_go();
    trim_poll(t);
    /* First look at what is stored, then fetch what is not, one at a time. */
    if (turn++ % 32 == 0 && s_stamp == 0)
        probe_start();
    for (int m = 0; m < LS_MOD_COUNT; m++) {
        if (mods[m].state == M_UNKNOWN) {
            probe_start();
            return;
        }
        if (mods[m].fetching)
            return;
    }
    const int m = fetch_next(t);
    if (m >= 0 && !fetch(m, false) && ls_fetch_online())
        mods[m].next_try_ms = t + MOD_RETRY_MS;     /* no memory for it now: the next one may fit */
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
    __atomic_store_n(&screens[i].shown, true, __ATOMIC_SEQ_CST);    /* before the module is looked at: see unload */
    screens[i].asked = false;
    /* Opening the app again tries a failed module again (once per visit:
       s_draw stops at M_FAILED), rather than until the next boot. */
    const int m = LS_MOD_SCREENS[i].mod;
    if (mods[m].state == M_FAILED)
        mods[m].state = M_STORED;
    if (!mods[m].fetching)
        mods[m].fetched_bad = false;   /* and so is a failed download, not an hour later */
    const ls_tui_screen_t *r = real(i);
    if (r) {
        __atomic_store_n(&screens[i].entered, true, __ATOMIC_SEQ_CST);
        if (r->enter)
            r->enter();
    }
}
static void s_leave(int i) {
    const ls_tui_screen_t *r = real(i);
    if (r && screens[i].entered && r->leave)
        r->leave();
    s_keep[LS_MOD_SCREENS[i].mod].used_ms = now_ms();
    s_keep[LS_MOD_SCREENS[i].mod].not_before = now_ms();
    s_keep[LS_MOD_SCREENS[i].mod].held = 0;
    s_closed = true;
    __atomic_store_n(&screens[i].entered, false, __ATOMIC_SEQ_CST);
    __atomic_store_n(&screens[i].shown, false, __ATOMIC_SEQ_CST);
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
            __atomic_store_n(&screens[i].entered, true, __ATOMIC_SEQ_CST);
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
    tui_fill(sf, area, ' ', lo);        /* a desktop window is grey underneath */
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
        else if (ls_fetch_online())
            snprintf(line, sizeof(line), "waiting for another download or for memory");
        else
            snprintf(line, sizeof(line), "it needs Wi-Fi once: join a network in LINK");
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
static bool s_swipe(int i, int dx, int dy, int col, int row) {
    const ls_tui_screen_t *r = real(i);
    return r && screens[i].entered && r->swipe ? r->swipe(dx, dy, col, row) : false;
}

/* `mod put <id>`, `mod data <base64>` lines, `mod end`: a module over the
   console, for a board whose firmware's modules are not on the server (a
   development build). Only the exact file this firmware lists is kept (its
   size and SHA-256), the same check a download gets. */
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
        if (mods[m].fetching && mods[m].bg) {   /* nobody waits for that one, and it may wait for hours */
            ls_fetch_cancel(mods[m].fetch_id);
            for (int i = 0; i < 50 && mods[m].fetching; i++) vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (mods[m].fetching || mods[m].state == M_LOADED || mods[m].state == M_LINKED ||
            mods[m].state == M_LEAVING) {
            printf("mod: put: %s is %s; reboot first\n", argv[2], mods[m].fetching ? "downloading" : "loaded");
            return 1;
        }
        s_put.buf = ls_mem_plain(heap_caps_malloc(LS_MODS[m].size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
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

/* `mod why <id>|all`: every block a pointer into these modules was seen in, the
   one with most of them first, and what it starts with. Nothing is unloaded. */
typedef struct { size_t block; uintptr_t holder, value; uint32_t n; } why_t;
typedef struct { why_t row[40]; int n; uint32_t hits; } why_list;
static bool why_hit(void *ctx, uintptr_t holder, uintptr_t value, size_t block) {
    why_list *l = ctx;
    l->hits++;
    for (int i = 0; i < l->n; i++)
        if (l->row[i].block == block && (block != SIZE_MAX || holder - l->row[i].holder < 4096u)) {
            l->row[i].n++;
            return true;
        }
    if (l->n < (int)(sizeof(l->row) / sizeof(l->row[0])))
        l->row[l->n++] = (why_t){block, holder, value, 1};
    return true;
}
static bool why_pause(void *ctx) {
    (void)ctx;
    vTaskDelay(1);
    return true;
}
static int why_command(const char *what) {
    const bool all = !strcmp(what, "all");
    const int one = mod_index(what);
    why_list *l = ls_mem_plain(heap_caps_calloc(1, sizeof(*l), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));   /* its own notes */
    ls_mem_t image[LS_MOD_COUNT ? LS_MOD_COUNT : 1], code[LS_MOD_COUNT ? LS_MOD_COUNT : 1];
    size_t images = 0;
    ls_world_t w = {0};
    ls_refs_result_t r;
    while (atomic_flag_test_and_set(&s_busy))
        vTaskDelay(1);
    for (int m = 0; m < LS_MOD_COUNT; m++) {
        if (mods[m].state != M_LOADED || !(all ? !LS_MODS[m].stays : m == one))
            continue;
        const ls_mem_t it = image_of(m);
        size_t at = images++;
        for (; at && image[at - 1].at > it.at; at--) {
            image[at] = image[at - 1];
            code[at] = code[at - 1];
        }
        image[at] = it;
        code[at] = code_of(m);
    }
    ls_mem_t skip[NEVER_READ];
    if (l && images && ls_mod_world_take(&w, skip, never_read(skip))) {
        w.hit = why_hit;
        w.go_on = why_pause;
        w.ctx = l;
        w.code = code;
        ls_mod_refs(&w, image, images, &r);
        size_t plain = 0, plain_bytes = 0, bytes = 0;
        for (size_t i = 0; i < w.blocks; i++) {
            bytes += w.block[i].n;
            if (w.plain[i]) { plain++; plain_bytes += w.block[i].n; }
        }
        printf("mod: why: %u pointers; %u blocks of %u KB, %u of them (%u KB) hold none by their owner's word (room for %u), %u not taken down\n",
               (unsigned)l->hits, (unsigned)w.blocks, (unsigned)(bytes >> 10), (unsigned)plain, (unsigned)(plain_bytes >> 10),
               LS_MEM_PLAIN_ROOM, ls_mem_plain_missed());
        for (int k = 0; k < l->n; k++) {
            int best = -1;
            for (int i = 0; i < l->n; i++)
                if (l->row[i].n && (best < 0 || l->row[i].n > l->row[best].n))
                    best = i;
            const why_t *h = &l->row[best];
            if (h->block == SIZE_MAX)
                printf("mod: why: %5u  static %p", (unsigned)h->n, (void *)h->holder);
            else {
                const ls_mem_t b = w.block[h->block];
                const uint32_t *d = (const uint32_t *)b.at;
                printf("mod: why: %5u  block %p %7u B from %p, starts %08x %08x %08x %08x, first at %p", (unsigned)h->n,
                       (void *)b.at, (unsigned)b.n, (void *)w.by[h->block], (unsigned)d[0], (unsigned)(b.n > 4 ? d[1] : 0),
                       (unsigned)(b.n > 8 ? d[2] : 0), (unsigned)(b.n > 12 ? d[3] : 0), (void *)h->holder);
            }
            printf(" = %p\n", (void *)h->value);
            l->row[best].n = 0;
        }
        /* Large ones nobody called plain: of 32 KB of samples or text some five words look
           like an address in the modules, enough to keep them. Each is to be named with
           ls_mem_plain() where it is allocated, or has real pointers in it. */
        for (size_t i = 0; i < w.blocks; i++) {
            const ls_mem_t b = w.block[i];
            bool module = false;
            for (int m = 0; m < LS_MOD_COUNT; m++)
                module |= __atomic_load_n(&mods[m].state, __ATOMIC_ACQUIRE) == M_LOADED && b.at == (uintptr_t)mods[m].elf.psegment;
            if (b.n < 32u << 10 || w.plain[i] || module)
                continue;
            const uint32_t *d = (const uint32_t *)b.at;
            printf("mod: read: %7u B at %p from %p, starts %08x %08x %08x %08x\n", (unsigned)b.n, (void *)b.at,
                   (void *)w.by[i], (unsigned)d[0], (unsigned)d[1], (unsigned)d[2], (unsigned)d[3]);
        }
        ls_mod_world_give(&w);
    } else
        printf("mod: why: %s\n", !images ? "not loaded" : "no memory to look");
    ls_mod_world_forget(image, sizeof(image));
    ls_mod_world_forget(code, sizeof(code));
    ls_mod_world_forget(skip, sizeof(skip));
    if (l)
        ls_mod_world_forget(l, sizeof(*l));
    atomic_flag_clear(&s_busy);
    heap_caps_free(l);
    return 0;
}

int ls_mod_command(int argc, char **argv) {
    static const char *const STATE[] = {"unchecked", "stored", "absent", "loaded", "failed", "linked", "leaving"};
    if (argc >= 2 && (!strcmp(argv[1], "put") || !strcmp(argv[1], "data") || !strcmp(argv[1], "end")))
        return put_command(argc, argv);
    if (argc >= 3 && !strcmp(argv[1], "load")) {
        const int m = mod_index(argv[2]);
        if (m >= 0 && mods[m].state == M_FAILED)
            mods[m].state = M_STORED;   /* an explicit load tries again */
        printf("mod: %s %s\n", argv[2], m < 0 ? "unknown" : load(m) ? "loaded" : mods[m].why[0] ? mods[m].why : "not stored");
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "why"))
        return why_command(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "unload")) {
        if (!strcmp(argv[2], "off") || !strcmp(argv[2], "on")) {
            s_unload_off = argv[2][1] == 'f';
            printf("mod: unloading is %s until the restart\n", argv[2]);
            return 0;
        }
        const bool all = !strcmp(argv[2], "all");
        const int one = mod_index(argv[2]);
        if (!all && one < 0) { printf("mod: unload: unknown module\n"); return 1; }
        const size_t before = FREE_PSRAM();
        for (int m = all ? 0 : one; m < (all ? LS_MOD_COUNT : one + 1); m++) {
            if (mods[m].state != M_LOADED)
                continue;
            if (LS_MODS[m].stays) {
                printf("mod: %-12s stays: %s\n", LS_MODS[m].id, LS_MODS[m].stays);
                continue;
            }
            if (on_screen(m)) {
                printf("mod: %-12s stays: open\n", LS_MODS[m].id);
                continue;
            }
            s_trimmed = 0;
            const bool done = trim(0, 0, 0, m, false, 10000);
            if (done && s_trimmed)
                printf("mod: %-12s unloaded\n", LS_MODS[m].id);
            else if (s_keep[m].holder) {
                char who[112];
                printf("mod: %-12s stays: %s\n", LS_MODS[m].id, held_by(m, who, sizeof(who)));
            }
            else
                printf("mod: %-12s stays: %s\n", LS_MODS[m].id, !done ? "still looking" : s_keep[m].kept ? s_keep[m].kept : "busy");
        }
        printf("mod: PSRAM %u KB free, was %u, %u KB in one piece\n", (unsigned)(FREE_PSRAM() >> 10),
               (unsigned)(before >> 10), (unsigned)(PIECE_PSRAM() >> 10));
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
        if (mods[m].state == M_LOADED)
            printf("mod:   %u KB in memory, %s%s, loaded %u times\n", (unsigned)(LS_MODS[m].mem >> 10),
                   LS_MODS[m].stays ? "stays: " : "may go", LS_MODS[m].stays ? LS_MODS[m].stays : "",
                   (unsigned)s_keep[m].loads);
    }
    if (s_look.at_ms)
        printf("mod: last look for apps to put away: %u s ago, %u ms, %u apps, %u went, %u KB read in %u slices\n",
               (unsigned)((now_ms() - s_look.at_ms) / 1000), (unsigned)s_look.ms, s_look.apps, s_look.went,
               (unsigned)s_look.kb, (unsigned)s_look.slices);
    printf("mod: PSRAM %u KB free, %u KB in one piece\n", (unsigned)(FREE_PSRAM() >> 10), (unsigned)(PIECE_PSRAM() >> 10));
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
void ls_mod_want(const char *id) { (void)id; }
unsigned ls_mod_generation(void) { return 1; }
void ls_mod_used(const char *id) { (void)id; }
bool ls_mod_give_back(size_t bytes, int wait_ms) { (void)bytes; (void)wait_ms; return true; }
void ls_mod_poll(void) {}
int ls_mod_command(int argc, char **argv) {
    (void)argc; (void)argv;
    return 0;
}

#endif
