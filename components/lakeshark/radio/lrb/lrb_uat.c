/* UAT (978 MHz) on radio B through the LR2021's own GFSK packet engine,
   ported from lr2021-sdr's uat.c (MIT, verified radio-to-radio 97/97 frames).

   UAT is 1.041667 Mbit/s binary CPFSK, h = 0.6 (deviation 312.5 kHz), with a
   36-bit sync word and no preamble: downlink 0xEACDDA4E2, uplink its
   complement 0x153225B1D. The chip matches the 36-bit word itself, so the
   FIFO holds frame bytes aligned to the first data bit. Downlink is read as
   48 bytes (a basic frame is the first 30 of them), uplink as 552.

   The background receiver feeds AIR: it takes the radio lock for one step at
   a time, so console reads still get through, and queues whole frames for
   the ADS-B thread, which does all decoding. */
#include "lrb.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define UAT_BPS   1041667u
#define UAT_DEV   312500u
#define UAT_RXBW  8u            /* 1538 kHz FSK filter, Table 11-4 */
#define UAT_Q     12
#define ALT_US    2000000

static const char *TAG = "lrb_uat";

static int put(uint16_t op, const uint8_t *a, size_t n)
{
    const lr2021_iq_hal *h = lrb_hal();
    return h->write(h->context, op, a, n);
}

static int gfsk_setup(bool up, unsigned len)
{
    const lr2021_iq_hal *h = lrb_hal();
    const uint8_t type = 0x02;
    const uint8_t mod[9] = { (uint8_t)(UAT_BPS >> 24), (uint8_t)(UAT_BPS >> 16), (uint8_t)(UAT_BPS >> 8),
                             (uint8_t)UAT_BPS, 0, UAT_RXBW,
                             (uint8_t)(UAT_DEV >> 16), (uint8_t)(UAT_DEV >> 8), (uint8_t)UAT_DEV };
    const uint8_t pkt[7] = { 0, 8, 0, 0, (uint8_t)(len >> 8), (uint8_t)len, 0 };
    const uint64_t sw = up ? 0x153225B1Dull : 0xEACDDA4E2ull;
    uint8_t sync[9] = { 0 };
    for (int i = 0; i < 5; i++) sync[7 - i] = (uint8_t)(sw >> (8 * i));
    sync[8] = 0x80 | 36;
    int e = h->standby(h->context);
    if (!e) e = put(0x0207, &type, 1);
    if (!e) e = put(0x0240, mod, 9);
    if (!e) e = put(0x0241, pkt, 7);
    if (!e) e = put(0x0244, sync, 9);
    return e;
}

static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
static const uint8_t CONT[3] = { 0xFF, 0xFF, 0xFF };

int lrb_uat_rx_begin(bool uplink)
{
    int e = gfsk_setup(uplink, uplink ? LRB_UAT_UP_LEN : LRB_UAT_DOWN_LEN);
    if (!e) e = put(0x0116, ALL, 4);
    if (!e) e = put(0x011E, NULL, 0);
    if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
    return e;
}

static int drain(uint8_t *buf, size_t cap, size_t *have)
{
    uint8_t lv[2] = { 0 };
    int e = lrb_raw_read(0x011C, lv, 2);
    unsigned level = ((unsigned)lv[0] << 8) | lv[1];
    if (e || !level) return e;
    if (level > cap - *have) level = (unsigned)(cap - *have);
    if (level > 1020) level = 1020;
    if (!level) return 0;
    e = lrb_raw_fifo_read(buf + *have, level);
    if (!e) *have += level;
    return e;
}

int lrb_uat_rx_step(bool uplink, uint8_t *buf, size_t cap, size_t *have, float *rssi)
{
    (void)uplink;
    int e = drain(buf, cap, have);
    uint32_t q = 0;
    if (!e) e = lrb_raw_irq(&q);
    if (e) return e;
    if (!(q & LRB_IRQ_RX_DONE)) return 0;
    e = drain(buf, cap, have);
    uint8_t ps[6] = { 0 };
    if (!e) e = lrb_raw_read(0x0247, ps, 6);
    if (rssi) *rssi = -(float)(((unsigned)ps[3] << 1) | (ps[4] & 1u)) / 2.0f;
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
    if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
    return e ? e : 1;
}

/* ---- background receiver for AIR ------------------------------------------ */

static struct {
    TaskHandle_t task;
    SemaphoreHandle_t done;
    volatile bool stop, alternate, air_alternate;
    lrb_uat_frame_t *q;
    unsigned head, tail;          /* head: next write, tail: next read */
    lrb_uat_stats_t stats;
} s_bg;
static portMUX_TYPE s_bg_mux = portMUX_INITIALIZER_UNLOCKED;

bool lrb_uat_air_alternate(void) { return s_bg.air_alternate; }
void lrb_uat_set_air_alternate(bool on) { s_bg.air_alternate = on; }

static void push(const uint8_t *data, size_t len, bool up, float rssi)
{
    portENTER_CRITICAL(&s_bg_mux);
    const unsigned next = (s_bg.head + 1) % UAT_Q;
    const bool full = next == s_bg.tail;
    if (full) s_bg.stats.dropped++;
    portEXIT_CRITICAL(&s_bg_mux);
    if (full) return;
    lrb_uat_frame_t *f = &s_bg.q[s_bg.head];
    f->len = (uint16_t)len;
    f->uplink = up;
    f->rssi_tenths = (int16_t)(rssi * 10.0f);
    f->t_us = esp_timer_get_time();
    memcpy(f->data, data, len);
    portENTER_CRITICAL(&s_bg_mux);
    s_bg.head = next;
    if (up) s_bg.stats.up++;
    else s_bg.stats.down++;
    portEXIT_CRITICAL(&s_bg_mux);
}

bool lrb_uat_pop(lrb_uat_frame_t *out)
{
    if (!out || !s_bg.q) return false;
    portENTER_CRITICAL(&s_bg_mux);
    const bool empty = s_bg.tail == s_bg.head;
    portEXIT_CRITICAL(&s_bg_mux);
    if (empty) return false;
    const lrb_uat_frame_t *f = &s_bg.q[s_bg.tail];
    out->len = f->len;
    out->uplink = f->uplink;
    out->rssi_tenths = f->rssi_tenths;
    out->t_us = f->t_us;
    memcpy(out->data, f->data, f->len <= sizeof(out->data) ? f->len : sizeof(out->data));
    portENTER_CRITICAL(&s_bg_mux);
    s_bg.tail = (s_bg.tail + 1) % UAT_Q;
    portEXIT_CRITICAL(&s_bg_mux);
    return true;
}

void lrb_uat_stats(lrb_uat_stats_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_bg_mux);
    *out = s_bg.stats;
    portEXIT_CRITICAL(&s_bg_mux);
    out->running = s_bg.task != NULL;
}

bool lrb_uat_running(void) { return s_bg.task != NULL; }

static void bg_task(void *arg)
{
    (void)arg;
    uint8_t *buf = heap_caps_malloc(LRB_UAT_UP_LEN + 64, MALLOC_CAP_SPIRAM);
    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = LRB_UAT_HZ;
    rx.gain_step = 0;
    rx.boost = 7;
    bool up = false, armed = false;
    size_t have = 0;
    int64_t switch_at = 0;
    if (!buf || lrb_configure(&rx)) {
        ESP_LOGW(TAG, "radio B: UAT receive setup failed");
        s_bg.stats.errors++;
        s_bg.stop = true;
    }
    while (!s_bg.stop) {
        const int64_t now = esp_timer_get_time();
        if (s_bg.alternate && armed && now >= switch_at) {
            up = !up;
            armed = false;
        }
        lrb_lock();
        int e = 0;
        if (!armed) {
            e = lrb_uat_rx_begin(up);
            have = 0;
            armed = !e;
            switch_at = now + ALT_US;
        }
        float rssi = 0;
        if (!e) e = lrb_uat_rx_step(up, buf, LRB_UAT_UP_LEN + 64, &have, &rssi);
        lrb_unlock();
        if (e == 1) {
            const size_t len = up ? LRB_UAT_UP_LEN : LRB_UAT_DOWN_LEN;
            if (have >= len) push(buf, len, up, rssi);
            have = 0;
        } else if (e < 0) {
            portENTER_CRITICAL(&s_bg_mux);
            s_bg.stats.errors++;
            s_bg.stats.restarts++;
            portEXIT_CRITICAL(&s_bg_mux);
            armed = false;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        vTaskDelay(1);
    }
    lrb_lock();
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    (void)lrb_configure(&saved);
    heap_caps_free(buf);
    xSemaphoreGive(s_bg.done);
    vTaskSuspend(NULL);     /* lrb_uat_stop deletes it (WithCaps) */
}

bool lrb_iq_running(void);

bool lrb_uat_start(bool alternate)
{
    if (!lrb_ready()) return false;
    if (lrb_iq_running()) return false;     /* a network I/Q run owns radio B */
    if (s_bg.task) return true;
    if (!s_bg.q) s_bg.q = heap_caps_calloc(UAT_Q, sizeof(lrb_uat_frame_t), MALLOC_CAP_SPIRAM);
    if (!s_bg.done) s_bg.done = xSemaphoreCreateBinary();
    if (!s_bg.q || !s_bg.done) return false;
    portENTER_CRITICAL(&s_bg_mux);
    s_bg.head = s_bg.tail = 0;
    memset(&s_bg.stats, 0, sizeof(s_bg.stats));
    portEXIT_CRITICAL(&s_bg_mux);
    s_bg.stop = false;
    s_bg.alternate = alternate;
    /* PSRAM stack: SPI frames are staged through lrb.c's internal buffer and
       nothing here touches flash. */
    if (xTaskCreatePinnedToCoreWithCaps(bg_task, "lrb_uat", 4096, NULL, 5, &s_bg.task,
                                        tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS) {
        s_bg.task = NULL;
        return false;
    }
    ESP_LOGI(TAG, "radio B: UAT %s at 978 MHz", alternate ? "downlink/uplink every 2 s" : "downlink");
    return true;
}

void lrb_uat_stop(void)
{
    if (!s_bg.task) return;
    s_bg.stop = true;
    xSemaphoreTake(s_bg.done, portMAX_DELAY);
    vTaskDeleteWithCaps(s_bg.task);
    s_bg.task = NULL;
}
