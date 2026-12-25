/* PARTY on the board (party_io.h): esp_timer, ls_location and the compass,
   the fuel gauge, the haptic driver, the SD card, PSRAM, a FreeRTOS mutex
   and a worker task, and ls_notify for banners. */
#include "party_io.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "ls_gauge.h"
#include "../ls_inbox.h"
#include "../ls_map_share.h"
#include "ls_mesh.h"
#include "ls_nodes.h"
#include "ls_haptic.h"
#include "ls_imu.h"
#include "ls_location.h"
#include "ls_sdcard.h"
#include "ls_task_reap.h"
#include "ls_time.h"

static SemaphoreHandle_t s_mutex;
static TaskHandle_t s_task;
static bool s_restart;
static int (*s_fn)(void);

uint32_t party_io_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

bool party_io_fix(party_fix_t *f)
{
    ls_location_t l;
    ls_location_get(&l);
    f->fix = l.fix;
    f->lat = l.lat;
    f->lon = l.lon;
    f->acc_m = l.hdop > 0 ? l.hdop * 5.0f : -1;
    f->speed_mps = -1;
    f->course_deg = -1;
    const float h = ls_imu_heading();
    f->heading_deg = h >= 0 && h <= 360 ? h : -1;
    return f->fix;
}

static struct {
    bool sent;
    uint32_t at;
    double lat, lon;
} s_mesh_last;

bool party_io_mesh_pos(const char *call, double lat, double lon)
{
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180 || (lat == 0 && lon == 0)) return false;
    const uint32_t now = party_io_ms();
    const double dy = (lat - s_mesh_last.lat) * 111320.0;
    const double dx = (lon - s_mesh_last.lon) * 111320.0 * cos(lat * 0.017453292519943295);
    if (s_mesh_last.sent && now - s_mesh_last.at < 300000u && dx * dx + dy * dy < 500.0 * 500.0) return false;
    bool any = false;
    if (ls_mesh_running() && ls_mesh_tx_enabled()) {
        ls_share_item_t it;
        memset(&it, 0, sizeof(it));
        it.id = ls_mesh_now() ^ 0x5A5A0000u;
        snprintf(it.name, sizeof(it.name), "%s", call && call[0] ? call : "PARTY");
        it.n = 1;
        it.lat[0] = lat;
        it.lon[0] = lon;
        char text[LS_SHARE_TEXT + 1];
        any = ls_share_encode(&it, 1, text, sizeof(text)) && ls_mesh_send_text_on(ls_mesh_channel_active(), text) == ESP_OK;
    }
    if (ls_inbox_live(LS_NODE_NET_MESHTASTIC) &&
        ls_inbox_queue(LS_NODE_NET_MESHTASTIC, LS_INBOX_OUT_POS, 0, 0, "", lat, lon))
        any = true;
    if (any) {
        s_mesh_last.sent = true;
        s_mesh_last.at = now;
        s_mesh_last.lat = lat;
        s_mesh_last.lon = lon;
    }
    return any;
}

int party_io_batt(void)
{
    ls_gauge_t g;
    return ls_gauge_get(&g) && g.present ? g.percent : -1;
}

bool party_io_vibe(int ms, int strength) { return ls_haptic_buzz(ms, strength); }
bool party_io_vibe_present(void) { return ls_haptic_present() && ls_haptic_enabled(); }

int party_io_local_hour(void)
{
    if (!ls_time_is_synced()) return -1;
    const time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    return tm.tm_hour;
}

const char *party_io_dir(void) { return "/sdcard/party"; }
bool party_io_card(void) { return ls_sdcard_mounted(); }
bool party_io_mkdir(const char *path) { return mkdir(path, 0775) == 0; }
void *party_io_alloc(size_t bytes) { return heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

void party_io_lock(void)
{
    SemaphoreHandle_t mutex = __atomic_load_n(&s_mutex, __ATOMIC_ACQUIRE);
    if (!mutex) {
        mutex = xSemaphoreCreateMutex();
        configASSERT(mutex);
        SemaphoreHandle_t expected = NULL;
        if (!__atomic_compare_exchange_n(&s_mutex, &expected, mutex, false, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            vSemaphoreDelete(mutex);
            mutex = expected;
        }
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
}
void party_io_unlock(void) { if (s_mutex) xSemaphoreGive(s_mutex); }
void party_io_end(void)
{
    if (s_mutex) vSemaphoreDelete(s_mutex);
    s_mutex = NULL;
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        int wait = s_fn();
        if (wait > 0) { vTaskDelay(pdMS_TO_TICKS(wait)); continue; }
        party_io_lock();
        bool again = s_restart;
        s_restart = false;
        if (!again) s_task = NULL;
        party_io_unlock();
        if (!again) break;
    }
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    ls_task_retire_self();          /* no helper task in internal RAM (ls_task_reap.h) */
#else
    vTaskDelete(NULL);
#endif
}

bool party_io_spawn(int (*fn)(void))
{
    party_io_lock();
    if (s_task) { s_restart = true; party_io_unlock(); return true; }
    s_fn = fn;
    /* The link, the card and the motor: no NVS or internal flash, so the
       stack may be PSRAM, as WARDRIVE's worker is. */
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    const BaseType_t ok = xTaskCreateWithCaps(worker, "party", 6144, NULL, 3, &s_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t ok = xTaskCreate(worker, "party", 6144, NULL, 3, &s_task);
#endif
    if (ok != pdPASS) s_task = NULL;
    party_io_unlock();
    return ok == pdPASS;
}

bool party_io_worker_alive(void) { return s_task != NULL; }

static void run_task(void *arg)
{
    ((void (*)(void))arg)();
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    ls_task_retire_self();      /* no helper task in internal RAM (ls_task_reap.h) */
#else
    vTaskDelete(NULL);
#endif
}

bool party_io_run(void (*job)(void))
{
    if (!job) return false;
    /* A card read, as the worker's: the stack may be PSRAM. */
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    const BaseType_t ok = xTaskCreateWithCaps(run_task, "party_job", 4096, (void *)job, 2, NULL,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t ok = xTaskCreate(run_task, "party_job", 4096, (void *)job, 2, NULL);
#endif
    return ok == pdPASS;
}
const party_link_ops_t *party_io_link(void) { return party_link_board(); }
uint32_t party_io_random(void) { return esp_random(); }
