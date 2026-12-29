#include "../core/ls_mem_plain.h"
#include "lr_chip_wf.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "../../../app-sdk/include/lakeshark_fft_window.h"
#include <stdatomic.h>
#include <string.h>

/* Entry 9 sums segment powers. A bin-centred int8 tone with peak 127
   has coherent Hann gain 128, an extra 128 from Q15 >> 8, and -20 dB
   in the half-dB encoder. 20*log10(127*128*128) - 20 = 106.36447. */
#define CHIP_WF_SEGMENTS 2u
#define CHIP_DB_FULL_SCALE 106.36447f

typedef struct {
    atomic_bool stop, done;
    uint32_t hz;
    esp_err_t error;
    lap_fft_window_t window;
} session_t;

typedef struct {
    float bins[256];
    uint32_t frames;
    lr_spec_line line;
} box_t;
static EXT_RAM_BSS_ATTR box_t s_box;
static atomic_flag s_mailbox = ATOMIC_FLAG_INIT;
static atomic_uint s_center, s_rows, s_frames, s_per_row;
static atomic_bool s_failed;
static atomic_int s_error;
static session_t *session;
/* Power of each half-dB code: 10^(code / 20). */
static EXT_RAM_BSS_ATTR float s_pow[256];
LS_PLAIN_STATIC(s_pow);
static bool s_pow_ready;

static void publish(session_t *s, uint32_t now_ms)
{
    if (atomic_flag_test_and_set_explicit(&s_mailbox, memory_order_acquire)) {
        lap_fft_sum(&s->window, NULL);
        return;
    }
    const uint32_t frames = lap_fft_sum(&s->window, s_box.bins);
    s_box.frames = frames;
    s_box.line.center_hz = s->hz;
    s_box.line.captured_ms = now_ms;
    if (!++s_box.line.sequence) ++s_box.line.sequence;
    atomic_flag_clear_explicit(&s_mailbox, memory_order_release);
    atomic_store(&s_per_row, frames);
    atomic_fetch_add(&s_rows, 1);
}

static bool sink(void *ctx, const uint8_t *db, uint32_t chip_us)
{
    (void)chip_us;
    session_t *s = ctx;
    if (atomic_load(&s->stop)) return false;
    atomic_fetch_add(&s_frames, 1);
    const int64_t now = esp_timer_get_time();
    if (lap_fft_feed(&s->window, db, s_pow, now, LR_CHIP_WF_HOP_MS * 1000))
        publish(s, (uint32_t)(now / 1000));
    return true;
}

static void owner(void *arg)
{
    session_t *s = arg;
    /* The chip program needs the LoRa owner configured, as the I/Q stream does. */
    esp_err_t err = ESP_OK;
    if (!ls_lora_present() || !ls_lora_cfg()) {
        ls_lora_cfg_t cfg;
        ls_lora_cfg_default(&cfg);
        err = ls_lora_configure(&cfg);
    }
    if (err == ESP_OK) {
        /* A quick reopen at the same centre must not replay a previous row. */
        while (atomic_flag_test_and_set_explicit(&s_mailbox, memory_order_acquire)) vTaskDelay(1);
        s_box.line.center_hz = 0;
        atomic_flag_clear_explicit(&s_mailbox, memory_order_release);
        atomic_store(&s_center, s->hz);
        /* Two segments a frame: about 5 ms on the chip, ~20 frames a row. */
        const lr20xx_chip_spec_cfg_t cfg = {.hz = s->hz, .bw_hz = 62500, .nseg = CHIP_WF_SEGMENTS, .gain = 0};
        lr20xx_chip_result_t r;
        err = lr20xx_chip_spectrum(&cfg, sink, s, &r);
    }
    atomic_store(&s_center, 0);
    s->error = err;
    atomic_store(&s_error, err);
    if (!atomic_load(&s->stop)) atomic_store(&s_failed, true);
    atomic_store_explicit(&s->done, true, memory_order_release);
    vTaskDelete(NULL);
}

static atomic_bool s_session_busy;
static void session_lock(void)
{
    while (atomic_exchange_explicit(&s_session_busy, true, memory_order_acquire)) vTaskDelay(1);
}
static void session_unlock(void) { atomic_store_explicit(&s_session_busy, false, memory_order_release); }

static void stop_locked(void)
{
    if (!session) return;
    atomic_store(&session->stop, true);
    while (!atomic_load_explicit(&session->done, memory_order_acquire)) vTaskDelay(1);
    heap_caps_free(session);
    session = NULL;
}

void lr_chip_wf_stop(void)
{
    session_lock();
    stop_locked();
    atomic_store(&s_failed, false);
    session_unlock();
}

bool lr_chip_wf_try_stop(void)
{
    if (atomic_exchange_explicit(&s_session_busy,true,memory_order_acquire)) return false;
    if (session) atomic_store(&session->stop,true);
    const bool done = !session || atomic_load_explicit(&session->done,memory_order_acquire);
    if (done) {
        heap_caps_free(session);
        session=NULL;
        atomic_store(&s_failed,false);
    }
    session_unlock();
    return done;
}

esp_err_t lr_chip_wf_start(uint32_t hz)
{
    session_lock();
    esp_err_t err = ESP_OK;
    if (session && session->hz != hz) stop_locked();
    if (session) {
        err = atomic_load_explicit(&session->done, memory_order_acquire) ? session->error : ESP_OK;
    } else if (ls_lora_fitted() != LS_LORA_CHIP_LR20XX) {
        err = ESP_ERR_NOT_SUPPORTED;
    } else if (!ls_lora_packet_rx_hz_ok(ls_lora_fitted_caps(), hz)) {
        err = ESP_ERR_INVALID_ARG;
    } else if (lr20xx_stream_source2_active() || ls_lora_fsk_active() || ls_lora_scanning()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        if (!s_pow_ready) {
            for (unsigned i = 0; i < 256; i++) s_pow[i] = powf(10.0f, (float)i / 20.0f);
            s_pow_ready = true;
        }
        session_t *s = ls_mem_plain(heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!s) err = ESP_ERR_NO_MEM;
        else {
            atomic_init(&s->stop, false);
            atomic_init(&s->done, false);
            s->hz = hz;
            atomic_store(&s_failed, false);
            /* Core 0 with the radio tasks; it sleeps in every BUSY wait. */
            if (xTaskCreatePinnedToCore(owner, "wf_chip", 4096, s, 10, NULL, 0) != pdPASS) {
                heap_caps_free(s);
                err = ESP_ERR_NO_MEM;
            } else session = s;
        }
    }
    session_unlock();
    return err;
}

bool lr_chip_wf_read(float *bins, lr_spec_line *line, uint32_t now_ms)
{
    if (!bins || !line || !atomic_load(&s_center) ||
        atomic_flag_test_and_set_explicit(&s_mailbox, memory_order_acquire)) return false;
    const bool ok = s_box.line.sequence && s_box.line.center_hz == atomic_load(&s_center) &&
                    (uint32_t)(now_ms - s_box.line.captured_ms) <= 500;
    const uint32_t frames = s_box.frames;
    if (ok) { memcpy(bins, s_box.bins, sizeof(s_box.bins)); *line = s_box.line; }
    atomic_flag_clear_explicit(&s_mailbox, memory_order_release);
    /* The radio owner can start the next capture while the UI converts. */
    if (ok) lap_fft_levels(bins, frames, CHIP_WF_SEGMENTS, CHIP_DB_FULL_SCALE);
    return ok;
}

bool lr_chip_wf_failed(void) { return atomic_load(&s_failed); }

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
