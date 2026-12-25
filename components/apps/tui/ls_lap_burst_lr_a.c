/* Primary LR2021 burst capture. The core 0 drain owns the radio. */
#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_lap_burst_hw.h"
#include "lr2021_iq_queue.h"
#include "ls_lora_lr20xx.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef struct {
    burst_hw_t *w;
    lr2021_iq_queue *queue;
    lr20xx_iq_config_t config;
    uint64_t epoch;
    lr20xx_stream_result_t result;
    esp_err_t error;
    bool full, bad_format;
    atomic_bool done;
} burst_a_stream_t;

static bool IRAM_ATTR burst_a_sink(void *arg, const uint8_t *data, size_t bytes, uint64_t first,
                                     uint32_t rate, lr20xx_iq_format_t format)
{
    burst_a_stream_t *s = arg;
    burst_hw_t *w = s->w;
    if (atomic_load(&w->stop))
        return false;
    if (format != LR20XX_IQ8 || rate != w->rate) {
        s->bad_format = true;
        return false;
    }
    if (!first) {
        uint64_t now = esp_timer_get_time(), elapsed = (bytes / 2) * UINT64_C(1000000) / rate;
        s->epoch = now > elapsed ? now - elapsed : 0;
    }
    if (!w->gain) {
        if (first >= rate / 50 && !atomic_load(&w->settled)) {
            uint32_t agc = 0;
            if (lr20xx_read_reg32(0xF30154u, &agc) == ESP_OK) {
                unsigned step = (agc >> 20) & 15;
                if (step >= 1 && step <= 13)
                    atomic_store(&w->settled, step);
            }
        }
        return true;
    }
    /* Sample the actual fixed gain every 256 stream callbacks. */
    if (++w->blocks % 256 == 0) {
        uint32_t agc = 0;
        if (lr20xx_read_reg32(0xF30154u, &agc) == ESP_OK)
            atomic_store(&w->agc, (int)((agc >> 20) & 15));
    }
    if (lr2021_iq_queue_push8(s->queue, data, bytes, first, 0))
        return true;
    s->full = true;
    return false;
}

static void burst_a_drain(void *arg)
{
    burst_a_stream_t *s = arg;
    s->error = lr20xx_stream_live(&s->config, burst_a_sink, s, &s->result);
    /* Last access. The consumer can now finish the queue and reuse s. */
    atomic_store(&s->done, true);
    vTaskDelete(NULL);
}

static void burst_a_consume(burst_a_stream_t *s)
{
    burst_hw_t *w = s->w;
    for (;;) {
        /* Observe completion before checking the queue for the final block. */
        bool done = atomic_load(&s->done);
        if (!atomic_load(&w->stop)) {
            const lr2021_iq_block *b = lr2021_iq_queue_peek(s->queue);
            if (b) {
                uint64_t us = s->epoch + b->first_pair * UINT64_C(1000000) / w->rate;
                bool more = ls_lap_burst_push(w->burst, (const int8_t *)b->data, b->bytes / 2, us);
                lr2021_iq_queue_release(s->queue);
                atomic_store(&w->state, LAP_BURST_LISTENING);
                if (!more)
                    atomic_store(&w->stop, true);
                continue;
            }
        }
        if (done)
            return;
        vTaskDelay(1);
    }
}

static int burst_a_run(burst_a_stream_t *s)
{
    unsigned failed = 0;
    burst_hw_t *w = s->w;
    while (!atomic_load(&w->stop)) {
        s->full = false;
        atomic_store(&s->done, false);
        if (xTaskCreatePinnedToCore(burst_a_drain, "lap_burst_rx", 4096, s,
                configMAX_PRIORITIES - 1, NULL, 0) != pdPASS)
            return LAP_RX_ENOMEM;
        burst_a_consume(s);
        if (s->bad_format)
            return LAP_RX_EIO;
        if (atomic_load(&w->stop))
            return 0;
        esp_err_t e = s->error;
        if (e == ESP_OK && !s->full)
            return 0;
        TickType_t delay = 1;
        if (s->result.recovery_error || !(s->full || s->result.overflows || s->result.underflows)) {
            if (e == ESP_ERR_INVALID_STATE)
                return LAP_RX_EBUSY;
            if (++failed > 5)
                return LAP_RX_EIO;
            delay = pdMS_TO_TICKS(20u * failed);
        } else {
            failed = 0;
        }
        ls_lap_burst_gap(w->burst);
        vTaskDelay(delay);
    }
    return 0;
}

int ls_lap_burst_a_run(burst_hw_t *w)
{
    lr2021_iq_queue *queue = ls_mem_plain(heap_caps_malloc(sizeof(*queue), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!queue)
        return LAP_RX_ENOMEM;
    burst_a_stream_t stream = { .w = w, .queue = queue, .config = {
        .route = ls_lap_burst_a_s1 && w->rate == 250000u ? LR20XX_IQ_SOURCE1 :
                 w->rate == 250000u ? LR20XX_IQ_SOURCE0_250 : LR20XX_IQ_SOURCE0_576,
        .code = 27, /* Source 1 divides 8 MHz by 32. */
        .frequency_hz = w->hz, .gain = (uint8_t)w->gain,
        .path = lr20xx_path_for_hz(w->hz),
    }};
    int error = lr2021_iq_queue_init(queue) ? burst_a_run(&stream) : LAP_RX_EIO;
    heap_caps_free(queue);
    return error;
}
