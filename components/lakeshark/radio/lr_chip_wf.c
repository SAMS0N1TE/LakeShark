#include "../core/ls_mem_plain.h"
#include "lr_chip_wf.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <stdatomic.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

#define SLOW_ROW_MS 250          /* a longer row is shown while it fills */
#define WF_PRIO_FFT  6           /* sleeps in every long BUSY wait */
#define WF_PRIO_STEP 2           /* counts microseconds between steps: beside the console, not over it */

typedef struct {
    atomic_bool stop, done;
    esp_err_t error;
    lr_chip_wf_cfg_t cfg;        /* the worker's own */
    uint32_t asked;              /* which request that was */
    bool begun, fresh;
    int misses;
    int64_t row_t0, shown;
} session_t;

static atomic_flag s_box = ATOMIC_FLAG_INIT;   /* the row and the request */
static EXT_RAM_BSS_ATTR float s_row_db[LR_CHIP_WF_MAX], s_work[LR_CHIP_WF_MAX];
static lr_chip_wf_row_t s_row;
static lr_chip_wf_cfg_t s_ask;
static uint32_t s_ask_n;
static atomic_uint s_center, s_rows, s_frames, s_per_row;
static atomic_int s_error;
static session_t *session;

static void rest(int ms)
{
#ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(ms));
#else
    (void)ms;
#endif
}
/* A sweep in steps (SX1262, or an LR2021 without its FFT) cannot sleep while a
   step settles. A third of what the pass took goes to the rest of the core:
   with 3 ms after 20 it held 88 % of it, the console crawled and the watchdog
   of the idle task barked. */
static int step_rest_ms(int64_t pass_us)
{
    const int ms = (int)((pass_us + 2999) / 3000);
    return ms < 3 ? 3 : ms > 12 ? 12 : ms;
}
static void step_prio(bool fft)
{
#ifdef ESP_PLATFORM
    const UBaseType_t want = fft ? WF_PRIO_FFT : WF_PRIO_STEP;
    if (uxTaskPriorityGet(NULL) != want) vTaskPrioritySet(NULL, want);
#else
    (void)fft;
#endif
}
static void box_take(void) { while (atomic_flag_test_and_set_explicit(&s_box, memory_order_acquire)) rest(1); }
static void box_give(void) { atomic_flag_clear_explicit(&s_box, memory_order_release); }

static void publish(const session_t *s, int n, bool fft, bool done)
{
    const int64_t now = esp_timer_get_time();
    const uint32_t points = fft ? (uint32_t)lr20xx_scan_wide_points() : (uint32_t)n;
    const uint32_t serial = s_row.serial + 1;
    /* A row still filling keeps the one before it where it has not been. */
    int have = done || !fft ? n : lr20xx_scan_wide_at();
    if (have > n) have = n;
    box_take();
    if (s_row.n != n || s_row.lo_hz != s->cfg.lo_hz || s_row.hi_hz != s->cfg.hi_hz) have = n;
    memcpy(s_row_db, s_work, (size_t)have * sizeof(*s_work));
    s_row = (lr_chip_wf_row_t){
        .lo_hz = s->cfg.lo_hz, .hi_hz = s->cfg.hi_hz, .serial = serial ? serial : 1,
        .period_ms = (uint32_t)((now - s->row_t0) / 1000),
        .gap_ms = fft ? lr20xx_scan_wide_gap_ms() : 0, .passes = fft ? lr20xx_scan_wide_passes() : 1,
        .points = points, .n = n, .fft = fft, .done = done,
    };
    box_give();
}

/* One hold of the radio. False when the session is over. */
static bool step(session_t *s)
{
    if (atomic_load(&s->stop)) return false;
    box_take();
    const bool moved = !s->begun || s->asked != s_ask_n;
    if (moved) { s->cfg = s_ask; s->asked = s_ask_n; }
    box_give();
    if (moved) {
        lr20xx_scan_wide(s->cfg.cols);
        s->error = ls_lora_scan_begin(s->cfg.lo_hz, s->cfg.hi_hz);
        if (s->error != ESP_OK) return false;
        s->begun = true;
        s->row_t0 = 0;
        s->fresh = true;
        atomic_store(&s_center, s->cfg.lo_hz + (s->cfg.hi_hz - s->cfg.lo_hz) / 2);
    }
    const int64_t now = esp_timer_get_time();
    if (!s->row_t0) s->row_t0 = s->shown = now;
    bool fft = lr20xx_scan_is_wide();
    step_prio(fft);
    const int n = fft ? s->cfg.cols : s->cfg.points;
    if (s->fresh) { for (int i = 0; i < n; i++) s_work[i] = -200; }
    s->fresh = false;
    bool done = false;
    if (ls_lora_scan_pass(s_work, n, &done) <= 0) {
        /* The chip's FFT given up falls back by itself; anything else that
           goes on is the radio not answering. */
        s->row_t0 = 0;
        s->error = ESP_FAIL;
        rest(2);
        return ++s->misses < 8;
    }
    s->misses = 0; s->error = ESP_OK;
    atomic_fetch_add(&s_frames, 1);
    if (lr20xx_scan_is_wide() != fft) { s->fresh = true; s->row_t0 = 0; return true; }
    if (done) {
        publish(s, n, fft, true);
        atomic_store(&s_per_row, fft ? lr20xx_scan_wide_passes() : 1);
        atomic_fetch_add(&s_rows, 1);
        s->row_t0 = 0;
    } else if (now - s->row_t0 > SLOW_ROW_MS * 1000 && now - s->shown > 100000) {
        s->shown = now;
        publish(s, n, fft, false);
    }
    /* Let the others at the radio and at this core. */
    rest(fft ? 1 : step_rest_ms(esp_timer_get_time() - now));
    return true;
}

static void finish(session_t *s)
{
    if (s->begun) (void)ls_lora_scan_end();
    lr20xx_scan_wide(0);
    atomic_store(&s_center, 0);
    atomic_store(&s_error, atomic_load(&s->stop) ? ESP_OK : s->error);
    atomic_store_explicit(&s->done, true, memory_order_release);
}

#ifdef ESP_PLATFORM
static void owner(void *arg)
{
    session_t *s = arg;
    /* The scan needs the LoRa owner configured, as the I/Q stream does. */
    if (!ls_lora_present() || !ls_lora_cfg()) {
        ls_lora_cfg_t cfg;
        ls_lora_cfg_default(&cfg);
        s->error = ls_lora_configure(&cfg);
    }
    if (s->error == ESP_OK) while (step(s)) { }
    finish(s);
    vTaskDelete(NULL);
}
static session_t *session_new(void)
{
    session_t *s = ls_mem_plain(heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    /* Core 0 with the radio tasks; it sleeps in every long BUSY wait. */
    if (s && xTaskCreatePinnedToCore(owner, "wf_chip", 4096, s, WF_PRIO_FFT, NULL, 0) != pdPASS) { heap_caps_free(s); s = NULL; }
    return s;
}
static void session_free(session_t *s) { heap_caps_free(s); }
#else
/* Without tasks each read is one pass, on the caller. */
static session_t *session_new(void) { static session_t s; memset(&s, 0, sizeof(s)); return &s; }
static void session_free(session_t *s) { (void)s; }
#endif

/* The UI task starts, reads and asks to stop; the receiver worker reaps. */
static atomic_bool s_session_busy;
static void session_lock(void) { while (atomic_exchange_explicit(&s_session_busy, true, memory_order_acquire)) rest(1); }
static void session_unlock(void) { atomic_store_explicit(&s_session_busy, false, memory_order_release); }

bool lr_chip_wf_try_stop(void)
{
    if (atomic_exchange_explicit(&s_session_busy, true, memory_order_acquire)) return false;
    if (session) atomic_store(&session->stop, true);
#ifndef ESP_PLATFORM
    if (session && !atomic_load(&session->done)) finish(session);
#endif
    const bool done = !session || atomic_load_explicit(&session->done, memory_order_acquire);
    if (done && session) { session_free(session); session = NULL; }
    session_unlock();
    return done;
}
void lr_chip_wf_stop(void) { while (!lr_chip_wf_try_stop()) rest(1); }

esp_err_t lr_chip_wf_start(const lr_chip_wf_cfg_t *cfg)
{
    if (!cfg || cfg->hi_hz <= cfg->lo_hz || cfg->cols > LR_CHIP_WF_MAX || cfg->points < 2 || cfg->points > LR_CHIP_WF_MAX)
        return ESP_ERR_INVALID_ARG;
    session_lock();
    esp_err_t err = ESP_OK;
    if (memcmp(cfg, &s_ask, sizeof(s_ask))) {
        box_take();
        s_ask = *cfg; s_ask_n++;
        box_give();
    }
    if (session) err = atomic_load_explicit(&session->done, memory_order_acquire) ?
                       session->error == ESP_OK ? ESP_FAIL : session->error : ESP_OK;
    else {
        box_take(); s_row.lo_hz = s_row.hi_hz = 0; box_give();       /* not the last visit's row */
        if (!(session = session_new())) err = ESP_ERR_NO_MEM;
    }
    session_unlock();
    return err;
}

bool lr_chip_wf_read(float *dbm, lr_chip_wf_row_t *row, uint32_t seen)
{
    if (!dbm || !row) return false;
#ifndef ESP_PLATFORM
    if (session && !atomic_load(&session->done) && !step(session)) finish(session);
#endif
    if (atomic_flag_test_and_set_explicit(&s_box, memory_order_acquire)) return false;
    const bool ok = s_row.serial && s_row.serial != seen && s_row.lo_hz == s_ask.lo_hz && s_row.hi_hz == s_ask.hi_hz;
    if (ok) { memcpy(dbm, s_row_db, (size_t)s_row.n * sizeof(*dbm)); *row = s_row; }
    box_give();
    return ok;
}

void lr_chip_wf_status(lr_chip_wf_status_t *out)
{
    if (!out) return;
    out->active = atomic_load(&s_center) != 0;
    out->hz = atomic_load(&s_center);
    out->rows = atomic_load(&s_rows);
    out->frames = atomic_load(&s_frames);
    out->frames_per_row = atomic_load(&s_per_row);
    out->error = (esp_err_t)atomic_load(&s_error);
}
