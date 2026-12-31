#include "ls_lap.h"
#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_lap_api.h"
#include "ls_slide.h"
#include "ls_lap_signature.h"
#include "ls_lap_sys.h"
#include "ls_lap_net.h"
#include "ls_lap_net_audio.h"
#include "ls_lap_radio.h"
#include "ls_lap_radio_io.h"
#include "ls_lap_grants.h"
#include "ls_lap_service.h"
#include "ls_lap_system.h"
#include "ls_lap_kit.h"
#include "ls_lap_menu.h"
#include "ls_lap_cell.h"
#include "ls_lap_pins.h"
#include "ls_notify.h"
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"
#ifdef ESP_PLATFORM
#include "core/ls_trail.h"
#include "core/ls_static_task.h"
#include "esp_attr.h"
#include "esp_elf.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_app.h"
#include "ls_icons.h"
#include "ls_lap_ui.h"
#include "ls_tui_ui.h"                 /* ls_tui_compact: in a desk window */
#include "mbedtls/sha256.h"
#include "sdkconfig.h"
#include <errno.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include "core/ls_nvs_safe.h"
#ifndef LS_LAP_DATA_ROOT
#define LS_LAP_DATA_ROOT "/sdcard/apps_data"
#endif

#if !CONFIG_ELF_LOADER_LOAD_PSRAM || CONFIG_ELF_LOADER_BUS_ADDRESS_MIRROR
#error "Native apps require PSRAM segment loading (P4)"
#endif
enum { IO_IDLE, IO_LOAD, IO_READY, IO_CLOSE_FRAME, IO_CLOSE, IO_CLEAN, IO_CLEANED };
/* load() found the file on the card is not the one scanned (replaced by hand or by a copy tool):
   the UI task rescans that file and opens it again, once. */
#define LS_LAP_FILE_CHANGED "app file changed on the card"
EXT_RAM_BSS_ATTR static struct {
    char error[128], work_error[128], crash[64];
    ls_lap_status_t status;
    esp_elf_t elf;
    const lap_app_t *app;
    uint32_t generation, opened_ms;
    int active, desired;
    int rescanned;              /* catalog slot + 1 rescanned after LS_LAP_FILE_CHANGED, 0 none */
    bool visible, entered, radio_requested, speech_tap;
    atomic_uint stack_unused;
    unsigned callbacks;
    struct {
        uintptr_t start, end;
    } exec[16];
    unsigned nexec;
    uint8_t work_hash[32];
    bool work_signed;
    size_t image_size;
    tui_rect area;
} residents[LS_LAP_CONTEXTS];
EXT_RAM_BSS_ATTR static struct { ls_lap_info_t apps[LS_LAP_MAX_APPS]; int count; } catalog;
LS_PLAIN_STATIC(catalog);       /* text and numbers of each app's file: ls_lap_manifest_read() leaves its functions out */
/* load() (worker): the app's LAP_PINS roles the pin map does not have, for
   the notice the UI task posts once the app is on screen. */
static char s_pins_note[112];
#define lap_state residents[ls_lap_context_index()]
static unsigned foreground_slot;
static atomic_int operations[LS_LAP_CONTEXTS];
#define operation operations[ls_lap_context_index()]
static void bind_slot(unsigned i) { ls_lap_instance_bind(ls_lap_instance_at(i)); }

static atomic_int gate; /* 0 free, 1 active, 2 maintenance, 3 both (different ids) */
static atomic_bool pending;
static atomic_int open_slots[LS_LAP_CONTEXTS];
#define open_slot open_slots[ls_lap_context_index()]
EXT_RAM_BSS_ATTR static ls_lap_info_t update;
static void ls_lap_select(const char *id);
extern const ls_tui_screen_t ls_lap_screen;
static TaskHandle_t worker;
static StaticTask_t worker_tcb;
/* 12 KB: it also runs app radio sessions, and the LR2021 setup path for a
   frequency above 915 MHz overflowed 6 KB (MESHTASTIC at 926.125 MHz). */
EXT_RAM_BSS_ATTR static StackType_t worker_stack[12288 / sizeof(StackType_t)];
static const ls_app_doc_t doc = {
    .purpose = "A native app installed on the SD card. Its author supplies its behavior.",
    .records = LS_APP_RECORDS_MANUAL,
    .record_note = "May keep files in its private app data folder.",
    .gps = LS_APP_GPS_STAMPS,
    .gps_note = "Can read published values, including position."};
static bool file_read(void *ctx, size_t offset, void *out, size_t n) {
    return fseek(ctx, (long)offset, SEEK_SET) == 0 && fread(out, 1, n, ctx) == n;
}
/* Opening the catalog reads the same ELF section tables and names for
   several fields. Keep nearby reads on the same open file in PSRAM. The
   buffer dies with this inspection, before any install or launch check. */
typedef struct {
    FILE *file;
    size_t size, next;
    struct { size_t offset, length; uint8_t bytes[2048]; } page[4];
} scan_reader_t;

static bool scan_read(void *ctx, size_t offset, void *out, size_t n)
{
    scan_reader_t *r = ctx;
    if (offset > r->size || n > r->size - offset) return false;
    uint8_t *dst = out;
    while (n) {
        const size_t block = sizeof(r->page[0].bytes);
        const size_t start = offset - offset % block;
        size_t i = 0;
        while (i < 4 && (!r->page[i].length || r->page[i].offset != start)) ++i;
        if (i == 4) {
            i = r->next++ % 4;
            size_t len = r->size - start;
            if (len > block) len = block;
            r->page[i].length = 0;
            if (!file_read(r->file, start, r->page[i].bytes, len)) return false;
            r->page[i].offset = start;
            r->page[i].length = len;
        }
        size_t take = r->page[i].length - (offset - start);
        if (take > n) take = n;
        memcpy(dst, r->page[i].bytes + (offset - start), take);
        dst += take;
        offset += take;
        n -= take;
    }
    return true;
}

static bool memory_read(void *ctx, size_t offset, void *out, size_t n) {
    memcpy(out, (const uint8_t *)ctx + offset, n);
    return true;
}
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static unsigned le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static bool digest(ls_lap_reader_t *r, uint8_t hash[32]) {
    uint8_t *buf = heap_caps_malloc(1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf)
        return false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool ok = mbedtls_sha256_starts(&sha, 0) == 0;
    for (size_t off = 0; ok && off < r->size;) {
        size_t n = r->size - off;
        if (n > 1024)
            n = 1024;
        ok = r->read(r->ctx, off, buf, n) && mbedtls_sha256_update(&sha, buf, n) == 0;
        off += n;
    }
    ok = ok && mbedtls_sha256_finish(&sha, hash) == 0;
    mbedtls_sha256_free(&sha);
    heap_caps_free(buf);
    return ok;
}
static void crash_boot(void) {
    const char *id = ls_trail_last_native();
    if (id && !lap_state.crash[0])
        LS_SNPRINTF(t_ls_lap_31s_stopped_the_board, lap_state.crash, sizeof(lap_state.crash), "%.31s stopped the board", id);
}
static int register_info(const ls_lap_info_t *a) {
    int slot = -1;
    bool exists = false;
    for (int i = 0; i < catalog.count; i++)
        if (!strcmp(catalog.apps[i].manifest.id, a->manifest.id)) {
            slot = i;
            exists = catalog.apps[i].installed;
            break;
        }
    if (slot < 0)
        for (int i = 0; i < catalog.count; i++)
            if (!catalog.apps[i].installed) {
                slot = i;
                break;
            }
    if (slot < 0)
        slot = catalog.count;
    if (slot >= LS_LAP_MAX_APPS) {
        LS_SNPUTS(t_ls_lap_native_directory_full_at, lap_state.error, sizeof(lap_state.error), "native directory full at 96 apps");
        return -1;
    }
    if (!exists && ls_app_by_id(a->manifest.id)) {
        LS_SNPRINTF(t_ls_lap_duplicate_app_id_31s, lap_state.error, sizeof(lap_state.error), "duplicate app id %.31s", a->manifest.id);
        return -1;
    }
    if (!a->installed) {
        ls_app_unregister(a->manifest.id);
        catalog.apps[slot].installed = false;
        return 1;
    }
    catalog.apps[slot] = *a;
    ls_lap_info_t *info = &catalog.apps[slot];
    const int builtin = info->manifest.icon > 0 && info->manifest.icon < LS_ICON__COUNT
                            ? info->manifest.icon : LS_ICON_STAR;
    ls_app_t app = {.id = info->manifest.id,
                    .name = info->manifest.name,
                    .sub = info->manifest.sub,
                    .icon = info->has_icon_px
                                ? ls_icon_px(slot, info->icon_px, builtin)
                                : ls_icon_art(slot, (const char (*)[LS_ICON_COLS + 1])info->manifest.icon_art, builtin),
                    .hue = info->manifest.color,
                    .cat = LS_APP_USER,
                    .screen = &ls_lap_screen,
                    .doc = &doc,
                    .select = ls_lap_select,
                    /* Its HOME tab: what it declared, else by what it may use. */
                    .group = info->group ? info->group
                             : info->manifest.flags & (LAP_CAP_RADIO_RX | LAP_CAP_RADIO_TX) ? LS_APP_GROUP_RADIO
                             : info->manifest.flags & LAP_CAP_NETWORK ? LS_APP_GROUP_SYSTEM
                                                                       : LS_APP_GROUP_USER};
    int rc = exists ? (ls_app_update(&app) ? 1 : -1) : ls_app_register(&app);
    if (rc < 0) {
        snprintf(lap_state.error, sizeof(lap_state.error), "%s", ls_app_register_why(rc));
        info->installed = false;
        return -1;
    }
    if (slot == catalog.count)
        catalog.count++;
    return 1;
}
bool ls_lap_maintenance_begin(const char *id) {
    int held = atomic_load_explicit(&gate, memory_order_acquire);
    for (;;) {
        if (held >= 2)
            return false;
        int next = held ? 3 : 2;
        if (atomic_compare_exchange_weak(&gate, &held, next))
            break;
    }
    if ((!id && atomic_load(&gate) == 3) || (id && ls_lap_is_open(id))) {
        ls_lap_maintenance_end();
        return false;
    }
    return true;
}
void ls_lap_maintenance_end(void) {
    int held = atomic_load_explicit(&gate, memory_order_acquire);
    while (held >= 2 && !atomic_compare_exchange_weak(&gate, &held, held == 3 ? 1 : 0)) {
    }
}
static void release_active(void) {
    for(unsigned i=0;i<LS_LAP_CONTEXTS;i++) {
        int op=atomic_load(&operations[i]);
        if(op!=IO_IDLE && op!=IO_CLEANED) return;
    }
    int held=atomic_load(&gate);
    while ((held==1||held==3) && !atomic_compare_exchange_weak(&gate,&held,held==3?2:0)) {}
}

bool ls_lap_publish(const ls_lap_info_t *info) {
    if (atomic_load(&gate) < 2 || atomic_load(&pending))
        return false;
    update = *info;
    atomic_store_explicit(&pending, true, memory_order_release);
    return true;
}
/* Internal app storage (/spiffs/apps) is SPIFFS on the main flash: reading it
   turns the cache off, which a PSRAM stack (lap_io, the fetch task) may not
   be on. So an internal file is read whole into PSRAM by the flash-safe
   worker and parsed from memory; card files are read as before. */
static bool internal_path(const char *path) { return path && !strncmp(path, "/spiffs/", 8); }
typedef struct {
    const char *path;
    uint8_t *data;
    size_t size;
} slurp_job;
static esp_err_t slurp_run(void *ctx) {
    slurp_job *j = ctx;
    struct stat st;
    if (stat(j->path, &st) || st.st_size < 52 || (uint64_t)st.st_size > LS_LAP_MAX_BYTES)
        return ESP_FAIL;
    uint8_t *data = ls_mem_plain(heap_caps_malloc((size_t)st.st_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    const int fd = data ? open(j->path, O_RDONLY) : -1;
    size_t got = 0;
    while (fd >= 0 && got < (size_t)st.st_size) {
        const int n = read(fd, data + got, (size_t)st.st_size - got > 8192 ? 8192 : (size_t)st.st_size - got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    if (fd >= 0)
        close(fd);
    if (got != (size_t)st.st_size) {
        heap_caps_free(data);
        return ESP_FAIL;
    }
    j->data = data;
    j->size = got;
    return ESP_OK;
}
static uint8_t *slurp_internal(const char *path, size_t *size) {
    slurp_job j = {path, NULL, 0};
    ls_nvs_run(slurp_run, &j, 0);
    *size = j.size;
    return j.data;
}
/* Dotted versions, numerically: 1.10 is newer than 1.9. */
static int version_cmp(const char *a, const char *b) {
    while (*a || *b) {
        unsigned long x = 0, y = 0;
        while (*a >= '0' && *a <= '9') x = x * 10 + (unsigned long)(*a++ - '0');
        while (*b >= '0' && *b <= '9') y = y * 10 + (unsigned long)(*b++ - '0');
        if (x != y)
            return x < y ? -1 : 1;
        while (*a && (*a < '0' || *a > '9')) a++;
        while (*b && (*b < '0' || *b > '9')) b++;
    }
    return 0;
}
static bool read_info(const char *path, ls_lap_info_t *a, bool verify, char *why, size_t cap) {
    struct stat st;
    FILE *f = NULL;
    uint8_t *mem = NULL;
    bool ok = false;
    if (internal_path(path) && strlen(path) < sizeof(a->path)) {
        size_t n = 0;
        if (!(mem = slurp_internal(path, &n))) {
            LS_SNPUTS(t_ls_lap_invalid_size_path_or, why, cap, "invalid size/path or unreadable app");
            return false;
        }
        st.st_size = (off_t)n;
    } else if (!path || strlen(path) >= sizeof(a->path) || stat(path, &st) || st.st_size < 52 ||
               (uint64_t)st.st_size > LS_LAP_MAX_BYTES || !(f = fopen(path, "rb"))) {
        LS_SNPUTS(t_ls_lap_invalid_size_path_or, why, cap, "invalid size/path or unreadable app");
        return false;
    }
    memset(a, 0, sizeof(*a));
    ls_lap_reader_t r = {file_read, f, (size_t)st.st_size};
    if (mem)
        r = (ls_lap_reader_t){memory_read, mem, (size_t)st.st_size};
    scan_reader_t *scan = NULL;
    if (f && !verify) {
        scan = heap_caps_calloc(1, sizeof(*scan), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (scan) {
            scan->file = f;
            scan->size = r.size;
            r = (ls_lap_reader_t){scan_read, scan, r.size};
        }
    }
    size_t elf_size;
    bool present;
    if (verify) {
        if (!ls_lap_signature(&r, ls_lap_verify_release, NULL, &elf_size, &present, why, cap) ||
            !digest(&r, a->sha256))
            goto done;
    } else if (!ls_lap_signature_layout(&r, &elf_size, &present, why, cap))
        goto done;
    ls_lap_reader_t er = r;
    er.size = elf_size;
    if (!ls_lap_manifest_read(&er, &a->manifest, why, cap))
        goto done;
    a->has_icon_px = ls_lap_icon_read(&er, a->icon_px);
    a->group = ls_lap_group_read(&er);
    a->saver = ls_lap_saver_read(&er);
    a->size = r.size;
    a->signature_present = present;
    a->signature_checked = verify;
    a->is_signed = verify && present;
    a->installed = true;
    snprintf(a->path, sizeof(a->path), "%s", path);
    ok = true;
done:
    if (f)
        fclose(f);
    heap_caps_free(scan);
    heap_caps_free(mem);
    return ok;
}
static bool crashed_last(const ls_lap_info_t *a) {
    const char *crashed = ls_trail_last_native();
    return crashed && !strcmp(crashed, a->manifest.id);
}
/* Ask before opening: it stopped the board last time, or it has no LakeShark
   signature and OPEN ANYWAY was never given for this install (id, version
   and size, kept with the radio grants). */
static bool must_confirm(const ls_lap_info_t *a) {
    return crashed_last(a) || (!a->signature_present && !ls_lap_grant_has(a, LS_LAP_GRANT_UNSIGNED));
}
bool ls_lap_inspect_file(const char *path, ls_lap_info_t *out, char *why, size_t cap) {
    return out && read_info(path, out, true, why, cap);
}
int ls_lap_scan_file(const char *path) {
    crash_boot();
    ls_lap_grants_load(LS_LAP_GRANTS_PATH);   /* the boot scan already reads the card */
    int rc = -1;
    ls_lap_info_t *a = heap_caps_calloc(1, sizeof(*a), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!a) {
        LS_SNPUTS(t_ls_lap_no_psram_for_app, lap_state.error, sizeof(lap_state.error), "no PSRAM for app metadata");
        return -1;
    }
    if (!read_info(path, a, false, lap_state.error, sizeof(lap_state.error)))
        goto done;
    a->needs_confirmation = must_confirm(a);
    if (a->needs_confirmation)
        LS_SNPRINTF(t_ls_lap_15s_stopped_the_board, lap_state.crash, sizeof(lap_state.crash), "%.15s stopped the board", a->manifest.name);
    const ls_lap_info_t *other = ls_lap_by_id(a->manifest.id);
    if (other && other->installed) {
        /* The same app in the internal storage and on the card: one tile,
           the newer version (the card's when they are equal: scanned last). */
        if (!strcmp(other->path, a->path) || ls_lap_is_open(a->manifest.id) ||
            version_cmp(a->manifest.version, other->manifest.version) < 0) {
            rc = 0;
            goto done;
        }
    }
    rc = register_info(a);
done:
    heap_caps_free(a);
    return rc;
}

/* The file at path is not the one scanned there (copied over by hand or a tool): read it again into its
   own tile, whatever its version. ls_lap_scan_file keeps a listed path and an older version on purpose
   (boot de-duplication), so it cannot do this. Only the same app id at the same path is refreshed. */
static int refresh_file(const char *path) {
    ls_lap_info_t *a = heap_caps_calloc(1, sizeof(*a), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!a)
        return -1;
    int rc = -1;
    if (read_info(path, a, false, lap_state.error, sizeof(lap_state.error))) {
        a->needs_confirmation = must_confirm(a);
        const ls_lap_info_t *other = ls_lap_by_id(a->manifest.id);
        if (other && other->installed && !strcmp(other->path, path))
            rc = register_info(a);
    }
    heap_caps_free(a);
    return rc;
}

/* The apps in the internal app storage (/spiffs/apps/<name>.lap), before the
   card's: the names are listed by the flash-safe worker, each file is then
   scanned like a card app. Returns how many were added. */
#define INTERNAL_APPS 16
typedef struct {
    char names[INTERNAL_APPS][40];
    int count;
} internal_list;
static esp_err_t internal_list_run(void *ctx) {
    internal_list *l = ctx;
    DIR *d = opendir(LS_LAP_INTERNAL_DIR);
    if (!d)
        return ESP_OK;
    struct dirent *e;
    while (l->count < INTERNAL_APPS && (e = readdir(d)) != NULL) {
        const char *dot = strrchr(e->d_name, '.');
        if (dot && !strcmp(dot, ".lap") && strlen(e->d_name) < sizeof(l->names[0]))
            strcpy(l->names[l->count++], e->d_name);
    }
    closedir(d);
    return ESP_OK;
}
int ls_lap_scan_internal(void) {
    internal_list *l = heap_caps_calloc(1, sizeof(*l), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int added = 0;
    if (!l)
        return 0;
    ls_nvs_run(internal_list_run, l, 0);
    for (int i = 0; i < l->count; i++) {
        char path[64];
        snprintf(path, sizeof(path), LS_LAP_INTERNAL_DIR "/%s", l->names[i]);
        if (ls_lap_scan_file(path) > 0)
            added++;
    }
    heap_caps_free(l);
    return added;
}

const char *ls_lap_last_error(void) { return lap_state.error[0] ? lap_state.error : NULL; }
const ls_lap_info_t *ls_lap_at(int i) { return i >= 0 && i < catalog.count ? &catalog.apps[i] : NULL; }
const ls_lap_info_t *ls_lap_by_id(const char *id) {
    if (id)
        for (int i = 0; i < catalog.count; i++)
            if (!strcmp(catalog.apps[i].manifest.id, id))
                return &catalog.apps[i];
    return NULL;
}
const char (*ls_lap_icon_art(const char *id))[LAP_ICON_W + 1] {
    const ls_lap_info_t *a = ls_lap_by_id(id);
    return a && a->installed ? a->manifest.icon_art : NULL;
}
const ls_lap_status_t *ls_lap_status(void) { return &lap_state.status; }
const char *ls_lap_last_crash(void) {
    crash_boot();
    return lap_state.crash[0] ? lap_state.crash : NULL;
}
static bool __attribute__((unused)) selected_is_open(const char *id) {
    int op = atomic_load_explicit(&operation, memory_order_acquire);
    if (!id || op == IO_IDLE || op == IO_CLEANED)
        return false;
    int i = atomic_load(&open_slot);
    return i >= 0 && i < catalog.count && !strcmp(id, catalog.apps[i].manifest.id);
}
bool ls_lap_is_open(const char *id) {
    if (!id) return false;
    for (unsigned i=0;i<LS_LAP_CONTEXTS;i++) {
        int op=atomic_load(&operations[i]);
        int a=residents[i].active;
        if (op!=IO_IDLE && op!=IO_CLEANED && a>=0 && a<catalog.count && !strcmp(id,catalog.apps[a].manifest.id)) return true;
    }
    return false;
}
bool ls_lap_catalog_busy(void) { return atomic_load_explicit(&gate, memory_order_acquire) >= 2; }

unsigned ls_lap_stack_unused(void) { return lap_state.stack_unused; }
static void before(void) {
    ls_trail_native_callback(lap_state.status.id);
    ls_lap_api_callback(true);
}
static void after(void) {
    ls_lap_api_callback(false);
    ls_trail_native_callback(NULL);
    if (++lap_state.callbacks == 1 || !(lap_state.callbacks & 63u)) {
        unsigned n = uxTaskGetStackHighWaterMark(NULL);
        if (!lap_state.stack_unused || n < lap_state.stack_unused)
            lap_state.stack_unused = n;
    }
}
static bool executable(uintptr_t ptr) {
    if (!ptr)
        return true;
    if (ptr & 1u)
        return false;
    for (unsigned i = 0; i < lap_state.nexec; i++)
        if (ptr >= lap_state.exec[i].start && ptr < lap_state.exec[i].end)
            return true;
    return false;
}
/* One big job at a time. A receiver left running in the background - P25
   on a busy system takes a core almost whole - leaves an app a third of its
   frame rate, so the receiver mode HOME was keeping is parked while an app
   is open and asked for again when the app's screen is left. A screen
   switched to after that asks for its own receiver, which wins. An app
   that names a radio in its manifest asks for that one itself. */
static char s_radio_held[16];
static uint32_t s_entered_ms;     /* when the app last opened */
static void radio_hold(const lap_app_t *app) {
    const char *claimed = ls_tui_radio_claimed();
    for(unsigned i=0;i<LS_LAP_CONTEXTS;i++) if(residents[i].radio_requested) return;
    if (s_radio_held[0] || !claimed || app->radio[0])
        return;
    snprintf(s_radio_held, sizeof(s_radio_held), "%s", claimed);
    ls_tui_radio_want(NULL);
}
bool ls_lap_wants_receiver(void) {
    if (ls_lap_cell_wanted()) return true;
    for (unsigned i = 0; i < LS_LAP_CONTEXTS; i++) {
        const lap_app_t *app = residents[i].app;
        if (residents[i].visible && app && (app->flags & LAP_CAP_RADIO_RX)) return true;
    }
    return false;
}
static void radio_release(void) {
    for(unsigned i=0;i<LS_LAP_CONTEXTS;i++) if(residents[i].radio_requested) return;
    if (!s_radio_held[0])
        return;
    ls_tui_radio_want(s_radio_held);
    s_radio_held[0] = 0;
}
/* API 2.1: how the shared controls and the service tick call into the app. */
static bool code_ok(uintptr_t fn) { return fn && executable(fn); }
static const ls_lap_guard_t guard = {code_ok, before, after};

/* A service keeps the app loaded while its screen is closed. */
static bool hidden(void) { return lap_state.entered && !ls_lap_service_shown(); }
static void release_manifest_radio(void) {
    if(!lap_state.radio_requested) return;
    const char *claimed=ls_tui_radio_claimed();
    if(claimed&&lap_state.app&&!strcmp(claimed,lap_state.app->radio)) ls_tui_radio_want(NULL);
    lap_state.radio_requested=false;
    ls_lap_resource_claim(LS_LAP_LEASE_LEGACY_RADIO,false);
    bool visible=false;
    for(unsigned i=0;i<LS_LAP_CONTEXTS;i++) visible=visible||residents[i].visible;
    if(!visible) radio_release();
}
static bool hints[LS_LAP_CONTEXTS];
#define hint_given hints[ls_lap_context_index()]
/* the "keeps running" notice, once a launch */
static void close_active(void);
static bool hide(void);
static void request(int op);
/* Ends the service. With the screen closed the app goes too: its `stopped`
   callback, then everything an app close gives back. */
static void service_kill(const char *why) {
    const bool was = ls_lap_service_on();
    void (*stopped)(void) = ls_lap_service_off(why);
    if (was && why) {
        char line[64];
        snprintf(line, sizeof(line), "stopped: %s", why);
        ls_lap_service_notice(line);
    }
    if (!hidden())
        return;
    if (stopped && code_ok((uintptr_t)stopped)) {
        before();
        stopped();
        after();
    }
    release_manifest_radio();
    ls_lap_sys_end();
    lap_state.entered = false;
    ls_lap_service_set_shown(true);
    if (atomic_load_explicit(&operation, memory_order_acquire) == IO_READY)
        atomic_store_explicit(&operation, IO_CLOSE_FRAME, memory_order_release);
}

static void unload(void) {
    ls_lap_api_log_service();
    ls_lap_api_cleanup();
    ls_lap_api_set_image(NULL, 0);
    esp_elf_deinit(&lap_state.elf);
    lap_state.app = NULL;
    lap_state.image_size = 0;
    lap_state.nexec = 0;
}
/* esp_elf_relocate ends with a cache flush that disables the caches
   (spi_flash_disable_interrupts_caches_and_other_cpu), and that asserts when
   the calling task's stack is in PSRAM - which lap_io's is. So the relocation
   alone runs on a short task whose stack and TCB are internal, borrowed for
   the few milliseconds it takes and returned at once.
   The flush asserts that the stack is in main DRAM or, with RTC fast memory
   on the heap, in the LP RAM; MALLOC_CAP_INTERNAL alone can return the P4's
   TCM, which it rejects - as it did whenever P25 had taken most of DRAM. So
   the stack comes from the LP RAM first, which the radios leave alone (P25
   decoding leaves no 6 KB piece of DRAM), then from DMA-capable DRAM.
   Linking DICE used 468 bytes of it; 2 KB leaves four times that. */
#define RELOC_STACK 3072   /* DICE left only 44 of 2048 bytes on 2026-11-13. COMPASS's "left 0 of 3072" (2026-11-19) was
                              not a dry stack: the wait ended before the link ran (see relocate_internal) */
static unsigned s_link_spare;      /* stack the last link left, for the module load line */
unsigned ls_lap_link_spare(void) { return s_link_spare; }
typedef struct {
    esp_elf_t elf;                  /* its own copy: a link that never came back goes on writing here */
    const uint8_t *data;
    int rc;
    unsigned spare;                 /* bytes of the stack never touched */
    atomic_bool done;               /* rc and spare are the link's own */
} reloc_job;
static bool reloc_stack_ok(const void *p) {
    const uint8_t *a = p, *b = a + RELOC_STACK - 1;
    if (esp_ptr_in_dram(a) && esp_ptr_in_dram(b))
        return true;
#if CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP
    if (esp_ptr_in_rtc_dram_fast(a) && esp_ptr_in_rtc_dram_fast(b))
        return true;
#endif
    return false;
}
static StackType_t *reloc_stack(void) {
    static const uint32_t caps[] = {
#if CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP
        MALLOC_CAP_RTCRAM | MALLOC_CAP_8BIT,
#endif
        MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT,
    };
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); i++) {
        StackType_t *p = heap_caps_malloc(RELOC_STACK, caps[i]);
        if (p && reloc_stack_ok(p))
            return p;
        heap_caps_free(p);
    }
    return NULL;
}
static void reloc_task(void *arg) {
    reloc_job *j = arg;
    j->rc = esp_elf_relocate(&j->elf, j->data);
    j->spare = (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t));
    atomic_store_explicit(&j->done, true, memory_order_release);
    ls_static_task_park(); /* not over yet: the caller waits until it has really stopped (ls_static_task_reap) */
}
/* What esp_elf_relocate's error means, for a status line. */
static const char *elf_error_text(int rc) {
    switch (-rc) {
    case ENOMEM: return "no PSRAM for it";
    case ENOSYS: return "a symbol did not resolve";
    case EINVAL: return "bad ELF layout";
    case EOVERFLOW: return "sections overflow";
    case EIO: return "cache sync failed";
    default: return "loader error";
    }
}
/* The link stack and its TCB, set aside once at boot (after the console has
   its block, before any radio app has cut DRAM into small pieces), so opening
   an app never depends on finding 2 KB of internal RAM in one piece later. */
static StackType_t *s_rsv_stack;
static StaticTask_t *s_rsv_tcb;
void ls_lap_link_stack(const void **at, size_t *size) {
    *at = s_rsv_stack;
    *size = s_rsv_stack ? RELOC_STACK : 0;
}
void ls_lap_reserve_link_memory(bool early) {
#if CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP
    /* At the start of boot the LP RAM is still empty: take it from there, so
       the DRAM the console and radios need later is untouched. */
    if (!s_rsv_stack) {
        StackType_t *p = heap_caps_malloc(RELOC_STACK, MALLOC_CAP_RTCRAM | MALLOC_CAP_8BIT);
        if (p && reloc_stack_ok(p)) s_rsv_stack = p; else heap_caps_free(p);
    }
    if (!s_rsv_tcb) s_rsv_tcb = heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_RTCRAM | MALLOC_CAP_8BIT);
#endif
    if (early) return;
    if (!s_rsv_stack) s_rsv_stack = reloc_stack();
    if (!s_rsv_tcb) s_rsv_tcb = heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    /* The address names the link task in a crash record (its SP). */
    ESP_LOGI("lap", "app link memory %s (%u B stack at %p)", s_rsv_stack && s_rsv_tcb ? "set aside" : "not set aside, found per load",
             (unsigned)RELOC_STACK, (void *)s_rsv_stack);
}
/* Failures are written to why (the app's or the module's status line).

   The stack and the TCB serve one link after the other, so the task must be gone
   from the kernel's lists before they are used again. "Done" does not say that: the
   task still has to suspend itself, and its caller may see the flag from the other
   core before it has. Deleted there and then, a task that still runs only goes on
   the list for the idle task; it suspends itself out of that list again and hangs,
   unowned, in the list of all tasks that wait for ever. The next link then sets up
   the same TCB, and the ready list leads into that list: tasks run that nobody woke,
   one goes twice into the queue it waits in, and the kernel walks a list without an
   end (24 December, records 36 and 37). ls_static_task_reap() deletes it only once
   it is suspended and on no core.

   A link that does not come back in time may hold the heap's lock and still writes
   its image. Nothing it touches is used or freed again: task, stack, TCB, its copy
   of elf and data. LS_LAP_LINK_LOST tells the caller to leave data alone. */
static int relocate_internal(esp_elf_t *elf, const uint8_t *data, char *why, size_t cap) {
    const bool own_stack = !s_rsv_stack, own_tcb = !s_rsv_tcb;   /* lap_io loads one app at a time */
    StackType_t *stack = own_stack ? reloc_stack() : s_rsv_stack;
    StaticTask_t *tcb = own_tcb ? heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : s_rsv_tcb;
    int rc = -1;
    bool gone = true;       /* no task lives in stack and tcb */
    reloc_job *j = calloc(1, sizeof(*j));
    if (stack && tcb && j) {
        *j = (reloc_job){.elf = *elf, .data = data, .rc = -1};
        atomic_init(&j->done, false);
        TaskHandle_t t = xTaskCreateStaticPinnedToCore(reloc_task, "lap_reloc", RELOC_STACK / sizeof(StackType_t), j,
                                                       uxTaskPriorityGet(NULL), stack, tcb, xPortGetCoreID());
        if (t) {
            /* Wait on the job's own flag, never on the caller's task
               notification: that belongs to whoever wakes the caller. The UI
               task keeps one pending from boot (compact_ui_start notifies it
               during the splash) and lap_io is woken by its apps; taking one
               of those ended the wait before the link had run, so the first
               module opened after boot failed as "linking left 0 of 6144",
               "link failed" (COMPASS, 2026-11-19). */
            const TickType_t t0 = xTaskGetTickCount();
            while (!atomic_load_explicit(&j->done, memory_order_acquire) &&
                   xTaskGetTickCount() - t0 < pdMS_TO_TICKS(10000))
                vTaskDelay(1);
            if (atomic_load_explicit(&j->done, memory_order_acquire)) {
                rc = j->rc;
                *elf = j->elf;
                s_link_spare = j->spare;
                if (j->spare < 512)         /* an app with far more relocations than any so far */
                    ESP_LOGW("lap", "linking left %u of %u stack bytes", j->spare, (unsigned)RELOC_STACK);
                gone = ls_static_task_reap(&t, 2000);
            } else {
                LS_SNPUTS(t_ls_lap_elf_relocation_timed_out, why, cap, "ELF relocation timed out");
                rc = LS_LAP_LINK_LOST;
                memset(elf, 0, sizeof(*elf));
                gone = false;
                j = NULL;
            }
            if (!gone) {
                s_rsv_stack = NULL;         /* the next link finds its own */
                s_rsv_tcb = NULL;
                ESP_LOGE("lap", "link task %s: its stack %p and TCB %p are left alone", j ? "does not stop" : "does not come back", (void *)stack, (void *)tcb);
            }
        } else
            snprintf(why, cap, "no task for the link");
    } else
        LS_SNPUTS(t_ls_lap_memory_is_short_stop, why, cap, "memory is short: stop a radio app (RADIOS) and open again");
    if (own_stack && gone) heap_caps_free(stack);
    if (own_tcb && gone) heap_caps_free(tcb);
    free(j);
    return rc;
}
/* One link at a time: the loader's symbol resolver and the link stack are
   single. Apps link on lap_io, firmware modules (ls_mod.c) on the UI task or
   its preload task. */
static atomic_flag s_linking = ATOMIC_FLAG_INIT;
static void link_lock(void) {
    while (atomic_flag_test_and_set(&s_linking))
        vTaskDelay(1);
}
static void link_unlock(void) { atomic_flag_clear(&s_linking); }
int ls_lap_link_module(void *elf, const uint8_t *data, uintptr_t (*resolver)(const char *), char *why,
                       size_t cap) {
    link_lock();
    elf_set_symbol_resolver(resolver);
    why[0] = 0;
    int rc = esp_elf_init(elf);
    if (rc)
        snprintf(why, cap, "loader init failed (%d)", rc);
    else if ((rc = relocate_internal(elf, data, why, cap)) != 0 && !why[0])
        snprintf(why, cap, "link: %s (%d)", elf_error_text(rc), rc);
    if (rc)
        esp_elf_deinit(elf);
    elf_set_symbol_resolver(ls_lap_resolve);
    link_unlock();
    return rc;
}
static bool load(void) {
    ls_lap_info_t *a = &catalog.apps[lap_state.active];
    struct stat st;
    uint8_t *data = NULL;
    FILE *f = NULL;
    bool ok = false;
    lap_state.work_error[0] = 0;
    /* Each way this can fail says which: a file replaced on the card since the scan used to read as
       "cannot read app into PSRAM", which the screen shows as "not enough free memory". */
    if (internal_path(a->path)) {
        size_t n = 0;
        if (!(data = slurp_internal(a->path, &n)) || n != a->size) {
            if (data) snprintf(lap_state.work_error, sizeof(lap_state.work_error), "%s", LS_LAP_FILE_CHANGED);
            goto done;
        }
    } else if (stat(a->path, &st)) {
        snprintf(lap_state.work_error, sizeof(lap_state.work_error), "app removed; restart to refresh");
        goto done;
    } else if (st.st_size != (long)a->size) {
        snprintf(lap_state.work_error, sizeof(lap_state.work_error), "%s", LS_LAP_FILE_CHANGED);
        goto done;
    } else if (!(data = ls_mem_plain(heap_caps_malloc(a->size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)))) {
        goto done;                                  /* the PSRAM message below is the true one */
    } else if (!(f = fopen(a->path, "rb")) || fread(data, 1, a->size, f) != a->size) {
        snprintf(lap_state.work_error, sizeof(lap_state.work_error), "cannot read the app file from the card");
        goto done;
    }
    ls_lap_reader_t r = {memory_read, data, a->size};
    uint8_t hash[32];
    size_t elf_size;
    bool signed_app;
    ls_lap_api_begin(a->manifest.id, ++lap_state.generation, lap_state.opened_ms);
    ls_lap_system_ephemeral(a->manifest.api_major==2&&a->manifest.api_minor>=6);
    if (!digest(&r, hash) || (a->signature_checked && memcmp(hash, a->sha256, 32))) {
        LS_SNPUTS(t_ls_lap_app_changed_since_scan, lap_state.work_error, sizeof(lap_state.work_error), "app changed since scan");
        goto done;
    }
    if (!ls_lap_signature(&r, ls_lap_verify_release, NULL, &elf_size, &signed_app, lap_state.work_error,
                          sizeof(lap_state.work_error)) ||
        !ls_lap_preflight_resolved(data, elf_size, ls_lap_resolve, lap_state.work_error,
                                   sizeof(lap_state.work_error)))
        goto done;
    lap_app_t current_manifest;
    if (!ls_lap_manifest(data, elf_size, &current_manifest, lap_state.work_error, sizeof(lap_state.work_error)) ||
        memcmp(&current_manifest, &a->manifest, LS_LAP_MANIFEST_BYTES)) {
        LS_SNPUTS(t_ls_lap_app_manifest_changed_since, lap_state.work_error, sizeof(lap_state.work_error), "app manifest changed since scan");
        goto done;
    }
    {
        char roles[sizeof(((lap_pins_t *)0)->roles) + 1];
        const ls_lap_reader_t er = {memory_read, (void *)data, elf_size};
        s_pins_note[0] = 0;
        if (ls_lap_pins_read(&er, roles)) ls_lap_pins_note(roles, s_pins_note, sizeof(s_pins_note));
    }
    link_lock();
    elf_set_symbol_resolver(ls_lap_resolve);
    const int link_rc = esp_elf_init(&lap_state.elf) ? -1 : relocate_internal(&lap_state.elf, data, lap_state.work_error,
                                                                              sizeof(lap_state.work_error));
    link_unlock();
    if (link_rc == LS_LAP_LINK_LOST) data = NULL;       /* the lost link still reads it */
    if (link_rc) {
        if (!lap_state.work_error[0] && ls_lap_missing_symbol()[0])
            snprintf(lap_state.work_error, sizeof(lap_state.work_error), "%s", ls_lap_missing_symbol());
        else if (!lap_state.work_error[0])
            snprintf(lap_state.work_error, sizeof(lap_state.work_error), "ELF relocation failed: %s (%d)",
                     elf_error_text(link_rc), link_rc);
        goto done;
    }
    /* RISC-V loader 1.3.5 adds svaddr when applying relocations: require zero base. */
    if (lap_state.elf.svaddr || !esp_ptr_external_ram(lap_state.elf.psegment)) {
        LS_SNPUTS(t_ls_lap_elf_must_execute_in, lap_state.work_error, sizeof(lap_state.work_error), "ELF must execute in PSRAM with zero base");
        goto done;
    }
    lap_state.nexec = 0;
    lap_state.image_size = 0;
    uint32_t ph = le32(data + 28);
    unsigned np = le16(data + 44);
    for (unsigned i = 0; i < np; i++) {
        const uint8_t *p = data + ph + i * 32;
        uint32_t addr = le32(p + 8), mem = le32(p + 20);
        if (le32(p) != 1)
            continue;
        if (addr + mem > lap_state.image_size)
            lap_state.image_size = addr + mem;
        if (le32(p + 24) & 1) {
            lap_state.exec[lap_state.nexec].start = (uintptr_t)lap_state.elf.psegment + addr;
            lap_state.exec[lap_state.nexec++].end = (uintptr_t)lap_state.elf.psegment + addr + mem;
        }
    }
    ls_lap_api_set_image(lap_state.elf.psegment, lap_state.image_size);
    heap_caps_free(data);
    data = NULL;
    fclose(f);
    f = NULL;
    if (!ls_lap_api_files_load(LS_LAP_DATA_ROOT)) {
        snprintf(lap_state.work_error, sizeof(lap_state.work_error), "%s", ls_lap_api_error());
        goto done;
    }
    memcpy(lap_state.work_hash, hash, 32);
    lap_state.work_signed = signed_app;
    ok = true;
done:
    if (f)
        fclose(f);
    /* relocate copies every PT_LOAD, and dynamic shared object tables are disabled. */
    heap_caps_free(data);
    if (!ok) {
        if (!lap_state.work_error[0])
            LS_SNPUTS(t_ls_lap_cannot_read_app_into, lap_state.work_error, sizeof(lap_state.work_error), "cannot read app into PSRAM");
        unload();
    }
    return ok;
}
static void io_service(void) {
    int op = atomic_load_explicit(&operation, memory_order_acquire);
    if (op == IO_LOAD) {
        load();
        atomic_store_explicit(&operation, IO_READY, memory_order_release);
    } else if (op == IO_CLEAN || op == IO_CLOSE) {
        if (op == IO_CLOSE) ls_lap_sys_close_radios();
        if (!ls_lap_api_files_flush())
            snprintf(lap_state.work_error, sizeof(lap_state.work_error), "%s", ls_lap_api_error());
        unload();
        atomic_store_explicit(&operation, IO_CLEANED, memory_order_release);
        release_active();
    }
}
static void io_task(void *arg) {
    (void)arg;
    for (;;) {
        static bool busy;
#if CONFIG_LS_TDP4_UNIVERSAL
        /* The microphone shares this worker with RX teardown. Keep the
           80 ms codec queue serviced during a hold, even on a busy UI. */
        static bool capturing;
        bool mic=ls_lap_mic_active();
        if(mic!=capturing) {
            vTaskPrioritySet(NULL,mic?7:2);
            capturing=mic;
        }
        ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(mic?5:busy?20:1000));
#else
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(busy ? 20 : 1000));
#endif
        ls_lap_console_expire();
        busy=false;
        for(unsigned i=0;i<LS_LAP_CONTEXTS;i++) if(ls_lap_instance_at(i)) {
            bind_slot(i);
            ls_lap_api_log_service(); io_service();
            if (atomic_load_explicit(&operation, memory_order_acquire) != IO_CLOSE_FRAME)
                busy=ls_lap_sys_service()||busy;
        }
        busy = ls_lap_sys_card_idle() || busy;    /* also when the app that wrote is gone */
        ls_lap_grants_save(LS_LAP_GRANTS_PATH);   /* only when a grant changed */
    }
}
static void wake_io(void) {
    if (worker)
        xTaskNotifyGive(worker);
}
bool ls_lap_start_worker(void) {
    if (!worker)
        worker = xTaskCreateStaticPinnedToCore(io_task, "lap_io", sizeof(worker_stack), NULL, 2,
                                               worker_stack, &worker_tcb, 0);
    if (worker) {
        ls_lap_api_set_wake(wake_io);
        ls_lap_sys_set_wake(wake_io);
        ls_lap_radio_set_wake(wake_io);
    }
    return worker != NULL;
}
static void request(int op) {
    atomic_store_explicit(&operation, op, memory_order_release);
    xTaskNotifyGive(worker);
}
/* Only a complete screen (or the end of the UI session) releases the
   retiring app's radios to the worker. Loading and services have their own
   slots and can continue while that close finishes. */
void ls_lap_presented(void)
{
    bool wake = false;
    for (unsigned i = 0; i < LS_LAP_CONTEXTS; i++) {
        int expected = IO_CLOSE_FRAME;
        if (atomic_compare_exchange_strong_explicit(&operations[i], &expected, IO_CLOSE,
                                                     memory_order_acq_rel, memory_order_relaxed))
            wake = true;
    }
    if (wake) wake_io();
}

static void close_active(void) {
    const int op = atomic_load_explicit(&operation, memory_order_acquire);
    if (op == IO_READY)
        atomic_store_explicit(&operation, IO_CLOSE_FRAME, memory_order_release);
    ls_lap_input_enable(false);
    if (lap_state.entered && lap_state.app && lap_state.app->leave && !hidden()) {
        before();
        lap_state.app->leave();
        after();
    }
    release_manifest_radio();
    if (lap_state.entered || op == IO_READY)
        ls_lap_sys_end(); /* never race context construction on the load worker */
    lap_state.entered = false;
    ls_lap_service_set_shown(true);
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
}
static void ls_lap_select(const char *id) {
    const bool showing=lap_state.visible;
    int desired = -1;
    for (int i = 0; i < catalog.count; i++)
        if (!strcmp(id, catalog.apps[i].manifest.id))
            desired = i;
    if (lap_state.entered && lap_state.status.state == LS_LAP_RUNNING && desired == lap_state.active) {
        /* Its service kept it loaded: the screen comes back as it was. */
        lap_state.desired = desired;
        radio_hold(&catalog.apps[desired].manifest);
        return;
    }
    /* Existing residents survive foreground switches. Reopen the matching
       instance, otherwise use a free slot (N services plus one foreground). */
    unsigned target=LS_LAP_CONTEXTS;
    for(unsigned i=0;i<LS_LAP_CONTEXTS;i++)
        if(residents[i].entered && residents[i].active==desired) { target=i; break; }
    if(target==LS_LAP_CONTEXTS) for(unsigned i=0;i<LS_LAP_CONTEXTS;i++)
        if(atomic_load(&operations[i])==IO_IDLE || atomic_load(&operations[i])==IO_CLEANED) { target=i; break; }
    if(target==LS_LAP_CONTEXTS) { snprintf(lap_state.error,sizeof(lap_state.error),"Stop a service in SETTINGS first"); return; }
    if(lap_state.visible && !hidden() && !hide()) close_active();
    lap_state.visible=false;
    if(!ls_lap_instance_at(target)) {
        if(!ls_lap_instance_new()) { snprintf(lap_state.error,sizeof(lap_state.error),"No service context memory"); return; }
    }
    foreground_slot=target; bind_slot(target);
    lap_state.visible=showing;
    if(lap_state.entered && lap_state.active==desired && lap_state.app) {
        lap_state.desired=desired; radio_hold(lap_state.app); return;
    }
    lap_state.desired = desired;
    if (desired >= 0 && (catalog.apps[desired].manifest.flags & LAP_CAP_NETWORK))
        catalog.apps[desired].needs_confirmation = true;
    /* Radio access is asked once per install, then remembered. */
    if (desired >= 0 && !ls_lap_grant_has(&catalog.apps[desired], catalog.apps[desired].manifest.flags))
        catalog.apps[desired].needs_confirmation = true;
    lap_state.opened_ms = (uint32_t)(esp_timer_get_time() / 1000);
    lap_state.status.state = desired >= 0 ? LS_LAP_LOADING : LS_LAP_IDLE;
    if (desired >= 0)
        radio_hold(&catalog.apps[desired].manifest);
}
static void enter(void) {
    bind_slot(foreground_slot);
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    lap_state.visible = true;
    ls_lap_poll();
}
/* The screen closes with a service running: the app's leave() runs, the
   screen is given back, and the app stays loaded for its tick. */
static bool hide(void) {
    if (!lap_state.entered || lap_state.status.state != LS_LAP_RUNNING || !lap_state.app || !ls_lap_service_on() ||
        ls_lap_api_exit_requested())
        return false;
    ls_lap_input_enable(false);
    if (lap_state.app->leave) {
        before();
        lap_state.app->leave();
        after();
    }
    ls_lap_service_set_shown(false); /* leave() has run: close_active must not run it again */
    if (!ls_lap_service_on())        /* it stopped its service on the way out */
        return false;
    ls_lap_sys_hide();
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    if (!hint_given) {
        hint_given = true;
        ls_lap_service_notice(LS_TEXT(t_ls_lap_keeps_running_stop_in, "keeps running; STOP in RADIOS"));
    }
    return true;
}
static void leave(void) {
    lap_state.visible = false;
    lap_state.desired = -1;
    if (!hide())
        close_active();
    radio_release();
}
bool ls_lap_confirm(const char *id) {
    for (int i = 0; i < catalog.count; i++)
        if (id && !strcmp(id, catalog.apps[i].manifest.id)) {
            catalog.apps[i].needs_confirmation = false;
            ls_lap_grant_set(&catalog.apps[i], (uint8_t)(catalog.apps[i].manifest.flags |
                             (catalog.apps[i].signature_present ? 0 : LS_LAP_GRANT_UNSIGNED)));
            if (lap_state.visible && lap_state.desired == i && lap_state.status.needs_confirmation) {
                lap_state.status.state = LS_LAP_IDLE;
                lap_state.status.needs_confirmation = false;
            }
            return true;
        }
    return false;
}
/* The screensaver opens with nobody there to answer a question. A saver that
   would ask is not opened, except the first time the chosen one opens: picking
   it in SETTINGS was the yes, kept for that install only. A different file
   under the same id, a crash last time, or network access still ask. */
bool ls_lap_unattended_ok(const char *id) {
    for (int i = 0; id && i < catalog.count; i++) {
        ls_lap_info_t *a = &catalog.apps[i];
        if (strcmp(id, a->manifest.id)) continue;
        if (!a->installed || crashed_last(a) || (a->manifest.flags & LAP_CAP_NETWORK)) return false;
        if (!a->needs_confirmation && ls_lap_grant_has(a, a->manifest.flags)) return true;
        if (ls_lap_grant_known(id)) return false;
        return ls_lap_confirm(id);
    }
    return false;
}
static void poll_selected(void) {
    if (atomic_load_explicit(&pending, memory_order_acquire)) {
        register_info(&update);
        atomic_store(&pending, false);
        ls_lap_maintenance_end();
    }
    if (lap_state.entered && lap_state.status.state == LS_LAP_RUNNING && lap_state.app) {
        if (ls_lap_service_take_stop())
            service_kill("STOP pressed");
        else if (ls_lap_service_poll() < 0)
            service_kill(ls_lap_service_why()[0] ? ls_lap_service_why() : NULL);
        if (hidden() && ls_lap_api_exit_requested())
            service_kill(NULL);
    }
    if (lap_state.visible && hidden() && lap_state.desired == lap_state.active && lap_state.app) {
        /* Shown again: the app is entered again with everything it kept. */
        ls_lap_input_enable(true);
        ls_lap_service_set_shown(true);
        ls_lap_kit_begin();
        s_entered_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if (lap_state.app->enter) {
            before();
            lap_state.app->enter();
            after();
        }
    }
    int op = atomic_load_explicit(&operation, memory_order_acquire);
    if (op == IO_CLEANED) {
        if (lap_state.work_error[0])
            memmove(lap_state.error, lap_state.work_error, sizeof(lap_state.error));
        atomic_store(&operation, IO_IDLE);
        release_active();
        op = IO_IDLE;
        if (lap_state.status.state != LS_LAP_FAILED || lap_state.desired != lap_state.active)
            lap_state.status.state = LS_LAP_IDLE;
    }
    if (op == IO_READY && (!lap_state.visible || lap_state.desired != lap_state.active) && !hidden()) {
        request(IO_CLEAN);
        return;
    }
    if (op == IO_IDLE && lap_state.visible && lap_state.desired >= 0 && lap_state.status.state != LS_LAP_FAILED) {
        lap_state.active = lap_state.desired;
        atomic_store(&open_slot, lap_state.active);
        ls_lap_info_t *a = &catalog.apps[lap_state.active];
        lap_state.status = (ls_lap_status_t){LS_LAP_LOADING,        a->manifest.id, lap_state.error,
                                     a->needs_confirmation, a->is_signed,   a->signature_checked};
        if (!a->installed || a->needs_confirmation || !ls_lap_start_worker()) {
            snprintf(lap_state.error, sizeof(lap_state.error), "%s",
                     a->needs_confirmation ? "confirmation required"
                     : !a->installed       ? "app removed; restart to refresh"
                                           : "cannot start app worker");
            lap_state.status.state = LS_LAP_FAILED;
            return;
        }
        int free_gate = 0;
        if (!atomic_compare_exchange_strong(&gate, &free_gate, 1) && free_gate!=1) {
            LS_SNPUTS(t_ls_lap_app_install_in_progress, lap_state.error, sizeof(lap_state.error), "app install in progress");
            lap_state.status.state = LS_LAP_FAILED;
            return;
        }
        lap_state.error[0] = 0;
        request(IO_LOAD);
        return;
    }
    if (op == IO_READY && lap_state.status.state == LS_LAP_LOADING) {
        if (lap_state.work_error[0]) {
            if (!strcmp(lap_state.work_error, LS_LAP_FILE_CHANGED) && lap_state.rescanned != lap_state.active + 1) {
                /* Read the new file into the catalog here on the UI task, then open it again through
                   the normal path (clean, idle, load). A second failure shows its error. */
                lap_state.rescanned = lap_state.active + 1;
                char path[sizeof(catalog.apps[0].path)];
                snprintf(path, sizeof(path), "%s", catalog.apps[lap_state.active].path);
                lap_state.work_error[0] = 0;
                const int rc = refresh_file(path);
                ESP_LOGW("lap", "%s changed on the card since the scan: rescanned (%d), opening again", path, rc);
                request(IO_CLEAN);
                return;
            }
            memmove(lap_state.error, lap_state.work_error, sizeof(lap_state.error));
            lap_state.status.state = LS_LAP_FAILED;
            return;
        }
        lap_state.rescanned = 0;
        memcpy(catalog.apps[lap_state.active].sha256, lap_state.work_hash, 32);
        catalog.apps[lap_state.active].is_signed = lap_state.work_signed;
        catalog.apps[lap_state.active].signature_present = lap_state.work_signed;
        catalog.apps[lap_state.active].signature_checked = true;
        lap_state.status.is_signed = lap_state.work_signed;
        lap_state.status.signature_checked = true;
        before();
        lap_state.app = ((const lap_app_t *(*)(void))(uintptr_t)lap_state.elf.entry)();
        after();
        uintptr_t p = (uintptr_t)lap_state.app, base = (uintptr_t)lap_state.elf.psegment;
        if (!lap_state.app || p % _Alignof(lap_app_t) || p < base || p - base > lap_state.image_size ||
            sizeof(lap_app_t) > lap_state.image_size - (p - base) ||
            memcmp(lap_state.app, &catalog.apps[lap_state.active].manifest, LS_LAP_MANIFEST_BYTES) ||
            !executable((uintptr_t)lap_state.app->enter) || !executable((uintptr_t)lap_state.app->leave) ||
            !executable((uintptr_t)lap_state.app->draw) || !executable((uintptr_t)lap_state.app->key) ||
            !executable((uintptr_t)lap_state.app->touch)) {
            lap_state.app = NULL;
            ls_lap_system_detach();
            LS_SNPUTS(t_ls_lap_app_descriptor_differs_from, lap_state.error, sizeof(lap_state.error), "app descriptor differs from scanned manifest");
            lap_state.status.state = LS_LAP_FAILED;
            request(IO_CLEAN);
            return;
        }
        if (ls_lap_api_exit_requested()) {
            ls_tui_screen_show(0);
            return;
        }
        /* Legacy manifest receivers are an exclusive lease too. They must
           not park a hidden service's mode merely to open another screen. */
        if(lap_state.app->radio[0]) {
            bool busy=false;
            for(unsigned i=0;i<LS_LAP_CONTEXTS;i++) if(i!=ls_lap_context_index()&&residents[i].radio_requested) busy=true;
            if(busy||ls_lap_rx_physical_busy()||ls_lap_io_radio_busy()||!ls_lap_resource_claim(LS_LAP_LEASE_LEGACY_RADIO,true)) {
                snprintf(lap_state.error,sizeof(lap_state.error),"radio held by another app service");
                lap_state.status.state=LS_LAP_FAILED; request(IO_CLEAN); return;
            }
        }
        lap_state.status.state = LS_LAP_RUNNING;
        lap_state.entered = true;
        if (s_pins_note[0]) {
            ls_notice_t n = {.hue = TUI_YELLOW, .accent = TUI_YELLOW, .steady = true, .quiet = true, .screen = -1};
            snprintf(n.title, sizeof(n.title), "%.15s PINS", lap_state.app->name);
            snprintf(n.body, sizeof(n.body), "%s", s_pins_note);
            const ls_app_t *pins = ls_app_by_id("pins");
            if (pins && pins->screen) n.screen = ls_tui_screen_index_of(pins->screen);
            ls_notify_post_hold(&n, 8);
            s_pins_note[0] = 0;
        }
        s_entered_ms = (uint32_t)(esp_timer_get_time() / 1000);
        static const char *const RADIOS[] = {"FM", "P25", "ADS-B", "REC"};
        if (memchr(lap_state.app->radio, 0, sizeof(lap_state.app->radio)))
            for (unsigned i = 0; i < sizeof(RADIOS) / sizeof(RADIOS[0]); i++)
                if (!strcmp(lap_state.app->radio, RADIOS[i])) {
                    ls_tui_radio_want(RADIOS[i]);
                    lap_state.radio_requested=true;
                }
        if(!lap_state.radio_requested) ls_lap_resource_claim(LS_LAP_LEASE_LEGACY_RADIO,false);
        ls_lap_set_guard(&guard);
        hint_given = false;
        ls_lap_sys_begin();
        ls_lap_net_begin((lap_state.app->flags & LAP_CAP_NETWORK) != 0);
        ls_lap_radio_begin(lap_state.app);   /* declared TX, plus completed RX/service grants */
        if (lap_state.app->enter) {
            before();
            lap_state.app->enter();
            after();
        }
    }
    if (lap_state.entered && lap_state.visible && ls_lap_api_exit_requested())
        ls_tui_screen_show(0);
}
void ls_lap_poll(void) {
    /* Round-robin starting point prevents the first resident owning every tick. */
    static unsigned first;
    for(unsigned n=0;n<LS_LAP_CONTEXTS;n++) {
        unsigned i=(first+n)%LS_LAP_CONTEXTS;
        if(ls_lap_instance_at(i)) { bind_slot(i); poll_selected(); }
    }
    first=(first+1)%LS_LAP_CONTEXTS;
    bind_slot(foreground_slot);
}
/* A full-screen app has hidden the tab strip, so the board keeps a way
   out on the glass itself: a close button in the top right corner, drawn
   over the app and answered before the app sees the tap. Apps leave the
   CLOSE_W x CLOSE_H cells there clear (lakeshark_app.h says so); a tap
   anywhere in the wider CLOSE_HIT corner counts, so a thumb finds it. */
#define CLOSE_W 7
#define CLOSE_H 3
#define CLOSE_HIT_W 10
#define CLOSE_HIT_H 5
static tui_rect close_rect(void) {
    return tui_rect_make(lap_state.area.x + lap_state.area.w - CLOSE_W, lap_state.area.y, CLOSE_W, CLOSE_H);
}
static tui_rect close_hit(void) {
    return tui_rect_make(lap_state.area.x + lap_state.area.w - CLOSE_HIT_W, lap_state.area.y, CLOSE_HIT_W, CLOSE_HIT_H);
}
static void draw_close(tui_surface *sf) {
    /* A bold X three cells square, in quadrant blocks, on a red tab. */
    const tui_rect r = close_rect();
    const uint8_t at = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED);
    tui_fill(sf, r, ' ', at);
    const int x = r.x + (r.w - 3) / 2;
    tui_put_char(sf, r, x, r.y, LS_TUI_QUAD(1, 0, 0, 1), at);
    tui_put_char(sf, r, x + 2, r.y, LS_TUI_QUAD(0, 1, 1, 0), at);
    tui_put_char(sf, r, x + 1, r.y + 1, LS_TUI_QUAD(1, 1, 1, 1), at);
    tui_put_char(sf, r, x, r.y + 2, LS_TUI_QUAD(0, 1, 1, 0), at);
    tui_put_char(sf, r, x + 2, r.y + 2, LS_TUI_QUAD(1, 0, 0, 1), at);
}
/* For a few seconds after an app opens, the top line says which receiver
   it paused, so nobody comes back to P25 wondering why it missed calls. */
#define PAUSED_NOTE_MS 4000
static void draw_paused(tui_surface *sf) {
    if (!s_radio_held[0] || (uint32_t)(esp_timer_get_time() / 1000) - s_entered_ms > PAUSED_NOTE_MS)
        return;
    const char *who = s_radio_held;
    char line[96];
    LS_SNPRINTF(t_ls_lap_s_paused_until_this, line, sizeof(line), " %s PAUSED UNTIL THIS APP CLOSES ", who);
    /* A desk window says it in its status bar, not over the app's top row. */
    if (ls_tui_compact()) { ls_tui_status_set(line + 1, NULL); return; }
    if (ls_tui_is_square()) return;     /* a row of 26: the app's own first line stays */
    const tui_rect r = tui_rect_make(lap_state.area.x, lap_state.area.y, lap_state.area.w - CLOSE_W - 1, 1);
    if (r.w < 8)
        return;
    const int n = (int)strlen(line) < r.w ? (int)strlen(line) : r.w;
    tui_fill(sf, tui_rect_make(r.x, r.y, n, 1), ' ', TUI_ATTR(TUI_BLACK, TUI_YELLOW));
    tui_put_str(sf, r, r.x, r.y, line, TUI_ATTR(TUI_BLACK, TUI_YELLOW));
}
#include "ls_rf_panel.h"
#include "../../lakeshark/core/radio_choice.h"
extern int ls_lap_gain_target(int *setting);
static const char lap_gain_view;

static void draw(tui_surface *sf, tui_rect area) {
    area = ls_tui_below_camera(area);
    lap_state.area = area;
    if (lap_state.status.state == LS_LAP_RUNNING && lap_state.app && lap_state.app->draw) {
        int setting;
        int job=ls_lap_gain_target(&setting)>=0 ? LS_GAIN_LAP : -1;
        lap_state.area=ls_rf_aux_begin(area,job,&lap_gain_view);
        ls_lap_sys_frame(lap_state.area);
        ls_lap_api_draw_begin(sf,lap_state.area);
        before();
        lap_state.app->draw();
        ls_lap_api_draw_end();
        ls_rf_aux_draw(sf,area);
        after();
        if (ls_tui_screen_is_bare() && !ls_lap_sys_immersive() && !ls_tui_compact())   /* a desk window: its title bar closes it */
            draw_close(sf);
        draw_paused(sf);
        if (ls_lap_api_exit_requested())
            ls_tui_screen_show(0);
    } else {
        const ls_lap_info_t *a = lap_state.desired >= 0 && lap_state.desired < catalog.count ? &catalog.apps[lap_state.desired] : NULL;
        const char *crashed = ls_trail_last_native();
        ls_lap_ui_draw(sf, area, a, &lap_state.status, lap_state.error,
                       a && a->signature_present && crashed && !strcmp(crashed, a->manifest.id));
    }
}
/* OPEN on the question releases the app; BACK goes HOME. */
static bool frame_act(ls_lap_ui_act_t act) {
    if (act == LS_LAP_UI_OPEN && lap_state.desired >= 0 && lap_state.desired < catalog.count) {
        ls_lap_confirm(catalog.apps[lap_state.desired].manifest.id);
        return true;
    }
    if (act == LS_LAP_UI_BACK) {
        ls_tui_screen_show(0);
        return true;
    }
    return false;
}
static bool key(ls_tk_t k, char ch) {
    bool used = false;
    if (lap_state.status.state != LS_LAP_RUNNING) {
        if (k == LS_TK_WHEEL_UP || k == LS_TK_WHEEL_DOWN) k = k == LS_TK_WHEEL_UP ? LS_TK_UP : LS_TK_DOWN;
        return frame_act(ls_lap_ui_key(k, ch, &lap_state.status));
    }
    before();
    used = ls_rf_aux_key(&lap_gain_view,k,ch);
    after();
    if (used) return true;
    if (lap_state.entered && lap_state.app && ls_lap_menu_key(k, ch)) return true;
    const bool pulse = lap_state.entered && lap_state.app && ls_lap_input_key(k, ch);
    if (lap_state.entered && lap_state.status.state == LS_LAP_RUNNING && lap_state.app && lap_state.app->key && k >= LS_TK_CHAR &&
        (k <= LS_TK_WHEEL_DOWN || (lap_state.app->api_major == 2 && lap_state.app->api_minor >= 3))) {
        /* The enum vocabularies are identical through WHEEL_DOWN (API 1.2); ESC is BACK.
           An app that leaves the wheel alone gets it again as UP or DOWN. */
        before();
        lap_state.speech_tap = true;
        used = lap_state.app->key((lap_key_t)k, ch);
        lap_state.speech_tap = false;
        if (!used && (k == LS_TK_WHEEL_UP || k == LS_TK_WHEEL_DOWN))
            used = lap_state.app->key(k == LS_TK_WHEEL_UP ? LAP_KEY_UP : LAP_KEY_DOWN, 0);
        after();
    }
    if (pulse) ls_lap_input_key_up(k, ch);
    if (ls_lap_api_exit_requested()) {
        ls_tui_screen_show(0);
        return true;
    }
    return used;
}
/* One foreground touch or key callback may authorize one StarLight clip.
 * No timer, background or later draw callback inherits it. */
bool ls_lap_take_speech_tap(void) {
    if(!ls_lap_api_inside() || !lap_state.speech_tap) return false;
    lap_state.speech_tap=false;
    return true;
}

static bool touch(int col, int row) {
    bool used = false;
    if (lap_state.status.state != LS_LAP_RUNNING)
        return frame_act(ls_lap_ui_touch(col, row));
    /* The board's close key works for every running app, also one that reads
       touch itself through lap_touch() and has no .touch callback. */
    if (lap_state.entered && lap_state.status.state == LS_LAP_RUNNING && lap_state.app &&
        ls_tui_screen_is_bare() && !ls_lap_sys_immersive() && !ls_tui_compact() && tui_rect_contains(close_hit(), col, row)) {
        ls_tui_screen_show(0);
        return true;
    }
    before();
    used = ls_rf_aux_touch(&lap_gain_view,col,row);
    after();
    if (used) return true;
    if (lap_state.entered && lap_state.app && ls_lap_menu_tap(col, row)) return true;
    if (lap_state.entered && lap_state.status.state == LS_LAP_RUNNING && lap_state.app && lap_state.app->touch) {
        /* Router supplies absolute cells. area from last draw owns the origin. */
        if (!tui_rect_contains(lap_state.area, col, row) && row < LS_DECK_ROW)
            return false;                 /* a key of its on the bottom sheet lies on rows no screen has */
        /* A desk window: its toolbar is the app's keys (ls_lap_kit.c), and the
           app's own cells start below it. */
        const int desk_key = ls_lap_kit_desk_key(col, row);
        if (desk_key > 0) return key(LS_TK_CHAR, (char)desk_key);
        const tui_rect at = ls_lap_api_desk_bar(NULL) ? ls_lap_api_area() : lap_state.area;
        before();
        lap_state.speech_tap=true;
        used = lap_state.app->touch(col - at.x, row - at.y);
        lap_state.speech_tap=false;
        after();
    }
    if (ls_lap_api_exit_requested()) {
        ls_tui_screen_show(0);
        return true;
    }
    return used;
}
const ls_tui_screen_t ls_lap_screen = {.name = "APP",
                                       .hint = "ESC  HOME",
                                       .enter = enter,
                                       .leave = leave,
                                       .draw = draw,
                                       .key = key,
                                       .touch = touch,
                                       .wheel = true};
#else
int ls_lap_scan_file(const char *path) {
    (void)path;
    return -1;
}
int ls_lap_scan_internal(void) { return 0; }
bool ls_lap_inspect_file(const char *path, ls_lap_info_t *out, char *why, size_t cap) {
    (void)path;
    (void)out;
    if (why && cap)
        snprintf(why, cap, "native apps need the board");
    return false;
}
const char *ls_lap_last_error(void) { return "native apps need the board"; }
const ls_lap_info_t *ls_lap_at(int i) {
    (void)i;
    return NULL;
}
const ls_lap_info_t *ls_lap_by_id(const char *id) {
    (void)id;
    return NULL;
}
const char (*ls_lap_icon_art(const char *id))[LAP_ICON_W + 1] {
    (void)id;
    return NULL;
}
const ls_lap_status_t *ls_lap_status(void) {
    static const ls_lap_status_t status = {.state = LS_LAP_FAILED,
                                           .reason = "native apps need the board"};
    return &status;
}
const char *ls_lap_last_crash(void) { return NULL; }
bool ls_lap_confirm(const char *id) {
    (void)id;
    return false;
}
bool ls_lap_is_open(const char *id) {
    (void)id;
    return false;
}
bool ls_lap_unattended_ok(const char *id) {
    (void)id;
    return false;
}
unsigned ls_lap_stack_unused(void) { return 0; }
void ls_lap_presented(void) {}
void ls_lap_poll(void) {}
void ls_lap_console_register(void) {}
bool ls_lap_catalog_busy(void) { return false; }
bool ls_lap_maintenance_begin(const char *id) {
    (void)id;
    return false;
}
void ls_lap_maintenance_end(void) {}
bool ls_lap_publish(const ls_lap_info_t *i) {
    (void)i;
    return false;
}
void ls_lap_console_expire(void) {}
#endif
