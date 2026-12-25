/* See ls_lap_range.h. One measurement for the whole board: the first app that
 * asks has it until it stops or closes. */
#include "ls_lap_range.h"
#include "ls_lap_api.h"
#include "ls_lap_context.h"
#include "ls_lap_radio.h"
#include "ls_range.h"
#include "esp_timer.h"
#include <string.h>

_Static_assert(sizeof(lap_range_config_t) == 16 && sizeof(lap_range_hit_t) == 16 && sizeof(lap_range_status_t) == 32, "lap_range_* is app ABI");

#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static void lk(void) { portENTER_CRITICAL(&mux); }
static void ulk(void) { portEXIT_CRITICAL(&mux); }
#define ON_BOARD 1
#else
static void lk(void) {}
static void ulk(void) {}
#define ON_BOARD 0
#endif

#define KEEP 32u
static struct {
    volatile bool lives, stop;          /* the task, or the bench's turn; asked to end */
    int slot;                           /* whose, -1 nobody's any more */
    bool open;                          /* the radio is measuring */
    int error;
    ls_range_cfg_t cfg;
    uint32_t every_us, asked, n, given, answered;
    int64_t next_us, answered_us;
    lap_range_hit_t hit[KEEP];
} g = { .slot = -1 };

static int64_t us(void) { return esp_timer_get_time(); }

/* False when it is over. */
static bool step(void)
{
    if (g.stop) return false;
    if (!g.open) {
        const esp_err_t e = ls_range_begin(&g.cfg);
        if (e != ESP_OK) {
            g.error = e == ESP_ERR_NOT_SUPPORTED ? LAP_RX_EUNSUPPORTED : e == ESP_ERR_INVALID_STATE ? LAP_RX_EBUSY : LAP_RX_EIO;
            return false;
        }
        g.open = true;
        g.next_us = us();
    }
    const unsigned k = ls_range_answered();
    if (k) { lk(); g.answered += k; g.answered_us = us(); ulk(); }
    if (g.every_us && us() >= g.next_us) {
        ls_range_hit_t h = { 0 };
        const esp_err_t e = ls_range_ask(&h);
        /* Not on the beat: two boards that ask at the same moment would go on doing it. */
        g.next_us = us() + g.every_us * 3 / 4 + (uint32_t)(us() * 2654435761u >> 8) % (g.every_us / 2 + 1);
        lk();
        g.asked++;
        if (e == ESP_OK)
            g.hit[g.n++ % KEEP] = (lap_range_hit_t){ .ms = (uint32_t)(us() / 1000), .m = (float)h.counts * LS_RANGE_M_PER_COUNT,
                                                     .rssi_dbm = h.rssi_dbm };
        ulk();
    }
    return true;
}
static void over(void)
{
    if (g.open) ls_range_end();
    g.open = false;
    g.lives = false;
}

#if ON_BOARD
static void task(void *arg)
{
    (void)arg;
    while (step()) vTaskDelay(pdMS_TO_TICKS(10));
    over();
    vTaskDeleteWithCaps(NULL);
}
bool ls_lap_range_service(void) { return false; }
static bool go(void) { return xTaskCreatePinnedToCoreWithCaps(task, "range", 4096, NULL, 6, NULL, 0, MALLOC_CAP_SPIRAM) == pdPASS; }
#else
bool ls_lap_range_service(void) { if (g.lives && !step()) over(); return false; }
static bool go(void) { return true; }
#endif

int lap_range_start(const lap_range_config_t *cfg)
{
    if (!ls_lap_api_inside() || !ls_lap_api_readable(cfg, sizeof(*cfg)) || cfg->dbm < -9 || cfg->dbm > 22 || cfg->far > 1 ||
        (cfg->ask_ms && (cfg->ask_ms < 50 || cfg->ask_ms > 60000))) return LAP_RX_EINVAL;
    if (!(ls_lap_granted() & LAP_CAP_RADIO_TX)) return LAP_RX_EACCES;
    if (!ls_range_supported()) return LAP_RX_EUNSUPPORTED;
    if (g.lives) return LAP_RX_EBUSY;
    memset(&g, 0, sizeof(g));
    g.slot = (int)ls_lap_context_index();
    g.cfg = (ls_range_cfg_t){ .hz = cfg->hz, .pair = cfg->pair, .dbm = cfg->dbm, .far = cfg->far };
    g.every_us = cfg->ask_ms * 1000u;
    g.lives = true;
    if (go()) return LAP_RX_OPENING;
    g.lives = false; g.slot = -1;
    return LAP_RX_EIO;
}
static bool mine(void) { return g.slot >= 0 && g.slot == (int)ls_lap_context_index(); }

void lap_range_stop(void) { if (ls_lap_api_inside() && mine()) g.stop = true; }

void ls_lap_range_end(void)
{
    if (!mine()) return;
    g.stop = true;
    g.slot = -1;
#if !ON_BOARD
    if (g.lives) over();
#endif
}

int lap_range_status(lap_range_status_t *out)
{
    if (!ls_lap_api_inside() || !ls_lap_api_readable(out, sizeof(*out))) return LAP_RX_EINVAL;
    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out); out->version = 1;
    out->can = ls_range_supported();
    if (!mine()) { out->state = g.lives ? LAP_RANGE_TAKEN : LAP_RANGE_OFF; return 0; }
    lk();
    out->state = !g.lives ? LAP_RANGE_OFF : g.open ? LAP_RANGE_ON : LAP_RANGE_STARTING;
    out->error = g.error;
    out->asked = g.asked; out->measured = g.n; out->answered = g.answered;
    out->answered_age_ms = g.answered ? (uint32_t)((us() - g.answered_us) / 1000) : UINT32_MAX;
    ulk();
    return 0;
}

int lap_range_read(lap_range_hit_t *out, int max)
{
    if (!ls_lap_api_inside() || max <= 0 || max > 1024 || !ls_lap_api_readable(out, sizeof(*out) * (size_t)max)) return LAP_RX_EINVAL;
    if (!mine()) return 0;
    int k = 0;
    const uint32_t clock = lap_millis() - (uint32_t)(us() / 1000);     /* the app's clock starts with the app */
    lk();
    if (g.n - g.given > KEEP) g.given = g.n - KEEP;
    while (k < max && g.given != g.n) { out[k] = g.hit[g.given++ % KEEP]; out[k++].ms += clock; }
    ulk();
    return k;
}
