/* FM and P25 on the SX1262. The FSK modem holds one endless "1" and the
   deviation register follows the voice, 25000 values a second, so the carrier
   never breaks and there is no bit stream to filter out. Separate 255-byte
   packets left 1.6 ms of silence every 22 ms. A changed carrier frequency makes
   the synthesizer lock again, a changed deviation does not. */
#include <math.h>
#include <stdatomic.h>
#include "esp_intr_alloc.h"
#include "esp_private/periph_ctrl.h"
#include "hal/timer_ll.h"

enum {
    SX_REG_FDEV = 0x06A5,           /* the low 16 bits, one step is 32 MHz / 2^25 */
    SX_REG_PACKET_END = 0x06BB,
    SX_VOICE_CENTER = 5243,         /* 5 kHz: the carrier sits this far below */
    SX_VOICE_PEAK = 2621,           /* 2.5 kHz */
    SX_VOICE_RATE = 25000, SX_VOICE_RING = 2048, SX_VOICE_LEAD = 1600,
};
typedef struct {
    intr_handle_t timer;            /* the second timer of group 1, bare: its driver is 4 KB */
    bool bus;
    atomic_uint wr, rd, late;
    unsigned ticks, skipped;
    uint64_t next;
    int32_t last;
    uint64_t bits;                  /* the last 64 bits of the stream */
    int16_t fir[16][16];            /* by nibble position and value, eighths */
    int16_t ring[SX_VOICE_RING];
} sx_voice_t;                       /* internal RAM: a flash write stops the rest */
static sx_voice_t *s_sx_voice;

/* Bytes go out from the low end of the word: command, address, value. */
#define SX_REG_WORD(reg, value) (OP_WRITE_REGISTER | ((reg) >> 8) << 8 | ((reg) & 0xffu) << 16 | (uint32_t)(value) << 24)

static void IRAM_ATTR sx_voice_tick(void *context)
{
    sx_voice_t *v = context;
    timer_ll_clear_intr_status(&TIMERG1, TIMER_LL_EVENT_ALARM(1));
    const unsigned r = atomic_load_explicit(&v->rd, memory_order_relaxed);
    const unsigned left = atomic_load_explicit(&v->wr, memory_order_acquire) - r;
    if (left) v->last = v->ring[r % SX_VOICE_RING];
    const unsigned step = (unsigned)(SX_VOICE_CENTER + v->last);
    ls_lora_hw_stream_write(SX_REG_WORD(SX_REG_FDEV, step >> 8), step & 0xff, 5);

    /* When the system held this back, the values it missed are skipped. That
       keeps the speech in time and leaves room for the rest of the system. */
    timer_ll_trigger_soft_capture(&TIMERG1, 1);
    const uint64_t now = timer_ll_get_counter_value(&TIMERG1, 1);
    unsigned passed = 0;
    do {
        v->ticks++;
        passed++;
        v->next += 1000000 / SX_VOICE_RATE;
        /* The packet ends when its byte count meets this register. Two ticks
           are one byte: keep it 64 behind. */
        if (v->ticks % 64 == 0)
            ls_lora_hw_stream_write(SX_REG_WORD(SX_REG_PACKET_END, (uint8_t)(v->ticks / 2 - 64)), 0, 4);
    } while (v->next < now + 15);
    timer_ll_set_alarm_value(&TIMERG1, 1, v->next);
    timer_ll_enable_alarm(&TIMERG1, 1, true);
    if (left < passed) atomic_fetch_add_explicit(&v->late, passed - left, memory_order_relaxed);
    if (passed > 1) v->skipped += passed - 1;
    atomic_store_explicit(&v->rd, r + (left < passed ? left : passed), memory_order_release);
}

/* 64 taps at the bit rate, 4.4 kHz wide, as a table for each nibble. */
static void sx_voice_filter(sx_voice_t *v)
{
    float tap[64], sum = 0;
    for (int i = 0; i < 64; i++) {
        const float x = i - 31.5f, a = 2 * (float)M_PI * 4400 / LS_DEVIATION_BIT_RATE;
        tap[i] = sinf(a * x) / x * (0.54f - 0.46f * cosf(2 * (float)M_PI * i / 63));
        sum += tap[i];
    }
    for (int n = 0; n < 16; n++)
        for (int k = 0; k < 16; k++) {
            float y = 0;
            for (int b = 0; b < 4; b++) y += tap[4 * n + b] * ((k >> b & 1) ? 1 : -1);
            v->fir[n][k] = (int16_t)lrintf(y / sum * SX_VOICE_PEAK * 8);
        }
}

esp_err_t sx_deviation_begin(uint32_t hz, int dbm)
{
    sx_voice_t *v = heap_caps_calloc(1, sizeof(*v), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!v) return ESP_ERR_NO_MEM;
    sx_voice_filter(v);
    v->bits = 0xaaaaaaaaaaaaaaaaull;
    const esp_err_t err = sx_deviation_configure(hz - 5000, LS_DEVIATION_BIT_RATE, 5000,
                                                 LS_DEVIATION_PACKET_MAX, dbm);
    if (err != ESP_OK) free(v);
    else s_sx_voice = v;
    return err;
}

/* Hands the bus back and says whether the carrier lasted. */
static esp_err_t sx_voice_stop(void)
{
    sx_voice_t *v = s_sx_voice;
    if (!v) return ESP_OK;
    s_sx_voice = NULL;
    if (v->timer) {
        timer_ll_enable_counter(&TIMERG1, 1, false);
        timer_ll_enable_intr(&TIMERG1, TIMER_LL_EVENT_ALARM(1), false);
        (void)esp_intr_free(v->timer);
    }
    esp_err_t err = ESP_OK;
    if (v->bus) {
        ls_lora_hw_stream_end();
        uint16_t irq = 0;
        err = get_irq(&irq);
        if (err == ESP_OK && (irq & (IRQ_TX_DONE | IRQ_TIMEOUT))) err = ESP_ERR_TIMEOUT;
        const unsigned late = atomic_load(&v->late);
        if (late > 50 || v->skipped > 50)
            ESP_LOGW(TAG, "voice: %u late, %u skipped of %u", late, v->skipped, v->ticks);
    }
    free(v);
    return err;
}

static esp_err_t sx_voice_key(sx_voice_t *v, int64_t end_us)
{
    uint8_t ones[LS_DEVIATION_PACKET_MAX + 1];
    memset(ones, 0xff, sizeof(ones));
    esp_err_t err = sx_deviation_preload(ones, 128);
    if (err == ESP_OK) {
        /* The other half, byte 255 included: the sender stays on that one. */
        uint8_t *packet = ls_lora_hw_pkt();
        packet[0] = OP_WRITE_BUFFER;
        packet[1] = 128;
        memset(packet + 2, 0xff, 128);
        if (!ls_lora_hw_wait_not_busy(20)) return ESP_ERR_TIMEOUT;
        spi_transaction_t fifo = { .length = 130 * 8, .tx_buffer = packet };
        err = ls_lora_hw_transmit(&fifo);
    }
    if (err == ESP_OK) err = fsk_packet_params(LS_DEVIATION_PACKET_MAX);
    const int64_t left = end_us - esp_timer_get_time();
    if (left < LS_DEVIATION_PACKET_MARGIN_US) return ESP_ERR_TIMEOUT;
    if (err != ESP_OK) return err;

    timer_ll_enable_counter(&TIMERG1, 1, false);
    if ((err = esp_intr_alloc(ETS_TG1_T1_INTR_SOURCE, ESP_INTR_FLAG_LEVEL3 | ESP_INTR_FLAG_IRAM, sx_voice_tick, v, &v->timer)) != ESP_OK)
        return err;

    /* The part stops itself at the session limit if this side dies. */
    const uint32_t ticks = ls_deviation_ticks((uint32_t)left, 64000);
    const uint8_t tx[] = { OP_SET_TX, (uint8_t)(ticks >> 16), (uint8_t)(ticks >> 8), (uint8_t)ticks };
    if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;
    s_tx_busy = true;
    if (!ls_lora_hw_wait_not_busy(5)) return ESP_ERR_TIMEOUT;
    if (!ls_lora_hw_stream_begin()) return ESP_ERR_INVALID_STATE;
    v->bus = true;
    PERIPH_RCC_ATOMIC() {
        timer_ll_set_clock_source(1, 1, GPTIMER_CLK_SRC_XTAL);
        timer_ll_enable_clock(1, 1, true);
    }
    timer_ll_set_clock_prescale(&TIMERG1, 1, 40);
    timer_ll_set_count_direction(&TIMERG1, 1, GPTIMER_COUNT_UP);
    timer_ll_set_reload_value(&TIMERG1, 1, 0);
    timer_ll_trigger_soft_reload(&TIMERG1, 1);
    v->next = 1000000 / SX_VOICE_RATE;
    timer_ll_set_alarm_value(&TIMERG1, 1, v->next);
    timer_ll_enable_auto_reload(&TIMERG1, 1, false);
    timer_ll_clear_intr_status(&TIMERG1, TIMER_LL_EVENT_ALARM(1));
    timer_ll_enable_intr(&TIMERG1, TIMER_LL_EVENT_ALARM(1), true);
    timer_ll_enable_alarm(&TIMERG1, 1, true);
    timer_ll_enable_counter(&TIMERG1, 1, true);
    return ESP_OK;
}

static unsigned sx_voice_queued(sx_voice_t *v)
{
    return atomic_load(&v->wr) - atomic_load_explicit(&v->rd, memory_order_acquire);
}

esp_err_t sx_deviation_feed(const uint8_t *data, size_t len, int64_t end_us)
{
    sx_voice_t *v = s_sx_voice;
    if (!v) return ESP_ERR_INVALID_STATE;
    while (len) {
        if (esp_timer_get_time() >= end_us) return ESP_ERR_TIMEOUT;
        if (sx_voice_queued(v) > SX_VOICE_LEAD) {
            if (!s_tx_busy) {
                const esp_err_t err = sx_voice_key(v, end_us);
                if (err != ESP_OK) return err;
            }
            vTaskDelay(1);
            continue;
        }
        unsigned w = atomic_load(&v->wr);
        for (int half = 4; half >= 0; half -= 4) {
            v->bits = v->bits << 4 | (*data >> half & 15);
            int32_t y = 4;
            for (int n = 0; n < 16; n++) y += v->fir[n][v->bits >> (4 * n) & 15];
            v->ring[w++ % SX_VOICE_RING] = (int16_t)(y >> 3);
        }
        atomic_store_explicit(&v->wr, w, memory_order_release);
        data++;
        len--;
    }
    return ESP_OK;
}

esp_err_t sx_deviation_finish(int64_t end_us)
{
    sx_voice_t *v = s_sx_voice;
    if (!v || !atomic_load(&v->wr)) return ESP_OK;
    static const uint8_t quiet[4] = { 0xaa, 0xaa, 0xaa, 0xaa };
    esp_err_t err = sx_deviation_feed(quiet, sizeof(quiet), end_us);     /* what the filter still holds */
    if (err == ESP_OK && !s_tx_busy) err = sx_voice_key(v, end_us);
    while (err == ESP_OK && sx_voice_queued(v)) {
        if (esp_timer_get_time() >= end_us) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    return err;
}
