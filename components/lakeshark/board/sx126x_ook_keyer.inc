/* On/off keying on the SX1262 by a timer interrupt: one or two bytes to the
   part at every edge. Keyed by a task, a code of 300 edges had 20 to 50 of them
   over 100 us late on a board with an RTL-SDR and a moving screen, and the
   receiver read other bits. The pulses go through a small ring in internal RAM,
   because a flash write shuts the rest off while this has to go on. */
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
#include <stdatomic.h>
#include "esp_intr_alloc.h"
#include "esp_private/periph_ctrl.h"
#include "hal/timer_ll.h"

enum { SX_KEYER_RING = 512, SX_KEYER_BUSY_TRIES = 2000 };
typedef struct {
    intr_handle_t timer;            /* the second timer of group 1, as the voice carrier uses it */
    atomic_uint wr, rd;
    atomic_int done;                /* 1: all out, -1: the part stayed busy */
    uint32_t count, turns, late, worst, busy;
    uint64_t next;
    int32_t ring[SX_KEYER_RING];
} sx_keyer_t;

#if LS_BOARD_DEVIATION
static bool sx_voice_running(void);     /* sx126x_voice_carrier.inc has the same timer */
#endif

static void IRAM_ATTR sx_keyer_tick(void *context)
{
    sx_keyer_t *k = context;
    timer_ll_clear_intr_status(&TIMERG1, TIMER_LL_EVENT_ALARM(1));
    timer_ll_trigger_soft_capture(&TIMERG1, 1);
    const uint64_t now = timer_ll_get_counter_value(&TIMERG1, 1);
    const unsigned r = atomic_load_explicit(&k->rd, memory_order_relaxed);
    const bool over = r == k->count;
    if (!over && ls_lora_hw_stream_busy()) {
        if (++k->busy > SX_KEYER_BUSY_TRIES) { atomic_store(&k->done, -1); return; }
        timer_ll_set_alarm_value(&TIMERG1, 1, now + 10);
        timer_ll_enable_alarm(&TIMERG1, 1, true);
        return;
    }
    if (over || atomic_load_explicit(&k->wr, memory_order_acquire) == r) {
        ls_lora_hw_stream_write(OP_SET_STANDBY | STANDBY_XOSC << 8, 0, 2);
        atomic_store(&k->done, over ? 1 : -1);
        return;
    }
    const int32_t us = k->ring[r % SX_KEYER_RING];
    if (us > 0) ls_lora_hw_stream_write(OP_SET_TX_CW, 0, 1);
    else ls_lora_hw_stream_write(OP_SET_STANDBY | STANDBY_XOSC << 8, 0, 2);
    k->busy = 0;
    const uint32_t behind = (uint32_t)(now - k->next);
    if (behind > 50) k->late++;
    if (behind > k->worst) k->worst = behind;
    k->next += (uint32_t)(us > 0 ? us : -us);
    atomic_store_explicit(&k->rd, r + 1, memory_order_release);
    timer_ll_set_alarm_value(&TIMERG1, 1, k->next > now + 15 ? k->next : now + 15);
    timer_ll_enable_alarm(&TIMERG1, 1, true);
}

static void sx_keyer_feed(sx_keyer_t *k, const int32_t *edges)
{
    unsigned w = atomic_load(&k->wr);
    while (w < k->count && w - atomic_load_explicit(&k->rd, memory_order_acquire) < SX_KEYER_RING) {
        k->ring[w % SX_KEYER_RING] = edges[w];
        atomic_store_explicit(&k->wr, ++w, memory_order_release);
    }
}

/* ESP_ERR_NOT_SUPPORTED: nothing was sent, key it the other way. */
static esp_err_t sx_keyer_run(const int32_t *edges, size_t count)
{
#if LS_BOARD_DEVIATION
    if (sx_voice_running()) return ESP_ERR_NOT_SUPPORTED;
#endif
    sx_keyer_t *k = heap_caps_calloc(1, sizeof(*k), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!k) return ESP_ERR_NOT_SUPPORTED;
    k->count = (uint32_t)count;
    sx_keyer_feed(k, edges);
    timer_ll_enable_counter(&TIMERG1, 1, false);
    if (esp_intr_alloc(ETS_TG1_T1_INTR_SOURCE, ESP_INTR_FLAG_LEVEL3 | ESP_INTR_FLAG_IRAM, sx_keyer_tick, k, &k->timer) != ESP_OK) {
        free(k);
        return ESP_ERR_NOT_SUPPORTED;
    }
    ls_lora_hw_lock();
    if (!ls_lora_hw_wait_not_busy(20) || !ls_lora_hw_stream_begin()) {
        ls_lora_hw_unlock();
        (void)esp_intr_free(k->timer);
        free(k);
        return ESP_ERR_NOT_SUPPORTED;
    }
    PERIPH_RCC_ATOMIC() {
        timer_ll_set_clock_source(1, 1, GPTIMER_CLK_SRC_XTAL);
        timer_ll_enable_clock(1, 1, true);
    }
    timer_ll_set_clock_prescale(&TIMERG1, 1, 40);
    timer_ll_set_count_direction(&TIMERG1, 1, GPTIMER_COUNT_UP);
    timer_ll_set_reload_value(&TIMERG1, 1, 0);
    timer_ll_trigger_soft_reload(&TIMERG1, 1);
    k->next = 200;
    timer_ll_set_alarm_value(&TIMERG1, 1, k->next);
    timer_ll_enable_auto_reload(&TIMERG1, 1, false);
    timer_ll_clear_intr_status(&TIMERG1, TIMER_LL_EVENT_ALARM(1));
    timer_ll_enable_intr(&TIMERG1, TIMER_LL_EVENT_ALARM(1), true);
    timer_ll_enable_alarm(&TIMERG1, 1, true);
    timer_ll_enable_counter(&TIMERG1, 1, true);

    int64_t total = 1000000;
    for (size_t i = 0; i < count; i++) total += edges[i] < 0 ? -(int64_t)edges[i] : edges[i];
    const int64_t end = esp_timer_get_time() + total;
    while (!atomic_load(&k->done) && esp_timer_get_time() < end) {
        vTaskDelay(1);
        sx_keyer_feed(k, edges);
    }
    timer_ll_enable_counter(&TIMERG1, 1, false);
    timer_ll_enable_intr(&TIMERG1, TIMER_LL_EVENT_ALARM(1), false);
    (void)esp_intr_free(k->timer);
    ls_lora_hw_stream_end();
    ls_lora_hw_unlock();
    const esp_err_t err = atomic_load(&k->done) == 1 ? ESP_OK : ESP_ERR_TIMEOUT;
    if (k->late || err != ESP_OK)
        ESP_LOGW(TAG, "OOK: %u of %u edges late, worst %u us%s", (unsigned)k->late, (unsigned)count, (unsigned)k->worst,
                 err == ESP_OK ? "" : ", stopped early");
    free(k);
    return err;
}
#else
static esp_err_t sx_keyer_run(const int32_t *edges, size_t count) { (void)edges; (void)count; return ESP_ERR_NOT_SUPPORTED; }
#endif
