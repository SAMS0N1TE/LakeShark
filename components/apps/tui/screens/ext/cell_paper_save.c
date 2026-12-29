/* See cell_paper_save.h. */
#include "cell_paper_save.h"
#include "cell_core.h"
#include "cell_paper.h"
#include "ls_gps.h"
#include "ls_sdcard.h"
#include "ls_time.h"
#include "ls_version.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#ifdef ESP_PLATFORM
#include "ls_task_reap.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#if LS_MODULE_BUILD
#include "../../ls_mod.h"
#endif
#endif
#include <stdatomic.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define make_dir(p) mkdir(p, 0775)
#endif
#include <time.h>

typedef struct {
    cell_entry_t cell[CELL_BOOK_MAX];
    uint8_t how[CELL_BOOK_MAX]; int16_t db10[CELL_BOOK_MAX];
    lap_visit_t now, last;
    cell_here_t here;
    ls_gps_state_t gps;
    char made_by[72];
    cell_paper_t p;
} room_t;
static room_t *room;                    /* while one is written */
static atomic_bool busy, news;
static char said[80];

static void work(void)
{
    char stem[48], saved[64];
    room_t *r = room;
    ls_version_info_t v;
    ls_version_get(&v);
    snprintf(r->made_by, sizeof(r->made_by), "LakeShark %s", v.version);
    r->p.made_by = r->made_by;
    r->p.uptime_s = cell_store_uptime();
    r->p.unix_s = ls_time_is_synced() ? (uint32_t)time(NULL) : 0;
    unsigned visits = cell_store_snapshot(r->cell, &r->p.n, &r->now, &r->last);
    r->p.now = visits ? &r->now : NULL;
    r->p.last = visits > 1 ? &r->last : NULL;
    r->p.cell = r->cell; r->p.how = r->how; r->p.db10 = r->db10; r->p.here = &r->here;
    cell_here(r->cell, r->p.n, r->p.now, r->p.last, r->p.source, &r->here, r->how, r->db10);
    if (r->p.place) {
        ls_gps_get(&r->gps);
        r->p.fix = cell_gps_valid(r->gps.fix, r->gps.last_fix_us, esp_timer_get_time(), r->gps.lat_deg, r->gps.lon_deg, r->gps.hdop);
        r->p.lat = r->gps.lat_deg; r->p.lon = r->gps.lon_deg;
    }
    ls_time_render_filename(stem, sizeof(stem), "survey");
    (void)make_dir("/sdcard/cell");
    const bool ok = cell_paper_files(&r->p, "/sdcard/cell", stem, saved);
    if (ok) snprintf(said, sizeof(said), "Report: %.60s.txt, .csv", saved);
    else snprintf(said, sizeof(said), "The card did not take the report");
    heap_caps_free(r);
    room = NULL;
    news = true;
    busy = false;
}
#ifdef ESP_PLATFORM
static void task(void *arg)
{
    (void)arg;
    work();
#if LS_MODULE_BUILD
    ls_mod_task_exit("cell",true);
#else
    ls_task_retire_self();
#endif
}
#endif
bool cell_paper_start(uint8_t source, bool place)
{
    if (busy) return false;
    if (!ls_sdcard_mounted()) { snprintf(said, sizeof(said), "A report needs an SD card"); news = true; return false; }
    room = heap_caps_calloc(1, sizeof(*room), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!room) { snprintf(said, sizeof(said), "No memory for the report"); news = true; return false; }
    news = false;
    room->p.region = cell_region();
    room->p.source = source; room->p.place = place;
    busy = true;
#ifdef ESP_PLATFORM
#if LS_MODULE_BUILD
    if (!ls_mod_hold("cell")) {
        heap_caps_free(room); room = NULL; busy = false;
        return false;
    }
#endif
    if (xTaskCreateWithCaps(task, "cell_paper", 6144, NULL, 2, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        heap_caps_free(room); room = NULL; busy = false;
#if LS_MODULE_BUILD
        ls_mod_drop("cell");
#endif
        snprintf(said, sizeof(said), "No memory for the report"); news = true;
        return false;
    }
#else
    work();
#endif
    return true;
}
bool cell_paper_news(char *out, size_t n)
{
    if (busy || !atomic_exchange(&news, false)) return false;
    snprintf(out, n, "%s", said);
    return true;
}
