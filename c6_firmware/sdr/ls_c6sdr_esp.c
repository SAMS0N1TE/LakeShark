/* SPDX-License-Identifier: GPL-3.0-or-later
   The receiver and its boot policy on the Hosted coprocessor. */
#include "ls_c6sdr_esp.h"
#include "ls_c6sdr.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_hosted_peer_data.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "ls_sdr_mode.h"

/* The SRAM bank the capture hardware writes to (ESP32-C6). */
#define BANK_AT    0x40840000u
#define BANK_END   0x40860000u
#define LOOK_BYTES 0x10000u

static const char *TAG = "ls_c6sdr";
static ls_c6sdr_t S;
static ls_c6trial_t T;
typedef struct {
    uint32_t arrived;
    uint16_t len;
    uint8_t data[sizeof(ls_c6sdr_hdr_t) + sizeof(ls_c6sdr_tx_t)];
} note_t;
static QueueHandle_t s_q;
static esp_timer_handle_t s_boot_timer;
static uint32_t s_first_rpc_ms;
static bool s_service_ready;

static uint64_t ms(void) { return (uint64_t)esp_timer_get_time() / 1000; }

/* ---- one trial start, then recovery after repeated failed starts ---- */

typedef struct {
    uint8_t image[32];
    uint8_t starts, pending;
} boot_record_t;

static ls_c6boot_state_t load_count(void *c, ls_c6boot_count_t *count)
{
    (void)c;
    if (!LS_SDR_CAPTURE) return LS_C6_BOOT_TRIAL;
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK ||
        state != ESP_OTA_IMG_VALID) return LS_C6_BOOT_TRIAL;

    boot_record_t record;
    size_t n = sizeof(record);
    nvs_handle_t h;
    esp_err_t e = nvs_flash_init();
    if (e == ESP_OK) e = nvs_open("ls_c6sdr", NVS_READONLY, &h);
    if (e == ESP_OK) {
        e = nvs_get_blob(h, "boot", &record, &n);
        nvs_close(h);
    }
    if (e == ESP_ERR_NVS_NOT_FOUND) return LS_C6_BOOT_KEPT;
    if (e != ESP_OK || n != sizeof(record) || record.starts > LS_C6_BOOT_LIMIT ||
        record.pending > 1 || (record.pending && !record.starts)) {
        ESP_LOGE(TAG, "unreadable boot record (%s)", esp_err_to_name(e));
        return LS_C6_BOOT_UNREADABLE;
    }
    if (!memcmp(record.image, esp_app_get_description()->app_elf_sha256, sizeof(record.image)))
        *count = (ls_c6boot_count_t){.starts = record.starts, .pending = record.pending};
    return LS_C6_BOOT_KEPT;
}

static bool save_count(void *c, ls_c6boot_count_t count)
{
    (void)c;
    nvs_handle_t h;
    esp_err_t e = nvs_open("ls_c6sdr", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        boot_record_t record = {.starts = count.starts, .pending = count.pending};
        memcpy(record.image, esp_app_get_description()->app_elf_sha256, sizeof(record.image));
        e = nvs_set_blob(h, "boot", &record, sizeof(record));
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) ESP_LOGE(TAG, "cannot save boot count: %s", esp_err_to_name(e));
    return e == ESP_OK;
}

static bool select_other(void *c)
{
    (void)c;
    const esp_partition_t *p = esp_ota_get_next_update_partition(NULL);
    /* it checks the whole image before it changes the choice */
    if (!p || p == esp_ota_get_running_partition() || esp_ota_set_boot_partition(p) != ESP_OK) {
        ESP_LOGE(TAG, "no bootable C6 return slot");
        return false;
    }
    return true;
}
static bool keep(void *c)
{
    (void)c;
    if (!LS_SDR_CAPTURE || !save_count(c, (ls_c6boot_count_t){0})) return false;
    if (esp_ota_set_boot_partition(esp_ota_get_running_partition()) != ESP_OK) return false;
    /* A fresh OTA selects UNDEFINED on this layout. Marking the selected
       app VALID distinguishes a kept image even when NVS can't be read. */
    if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
        select_other(c);
        return false;
    }
    if (s_boot_timer) esp_timer_stop(s_boot_timer);
    return true;
}
static void restart(void *c)
{
    (void)c;
    if (T.on) ESP_LOGW(TAG, "trial expired: returning to the other image");
    else if (T.count.starts == LS_C6_BOOT_LIMIT) ESP_LOGW(TAG, "three failed starts: returning to the other image");
    else ESP_LOGW(TAG, "Hosted did not become healthy: retrying this image");
    esp_restart();
}

void ls_c6sdr_hosted_rpc(void)
{
    /* A valid P4 request was processed and its reply accepted by the transport. */
    uint32_t none = 0;
    uint32_t now = (uint32_t)ms() + 1;
    __atomic_compare_exchange_n(&s_first_rpc_ms, &none, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}

static void boot_deadline(void *c)
{
    extern volatile uint8_t datapath;
    if (T.on) {
        restart(c);
        return;
    }
    const bool open = datapath != 0;
    if (!open) __atomic_store_n(&s_first_rpc_ms, 0, __ATOMIC_RELAXED);
    const uint32_t first = __atomic_load_n(&s_first_rpc_ms, __ATOMIC_RELAXED);
    const bool ready = open && __atomic_load_n(&s_service_ready, __ATOMIC_ACQUIRE);
    if (!ls_c6boot_tick(&T, ms(), ready ? first : 0)) {
        esp_timer_stop(s_boot_timer);
        esp_timer_delete(s_boot_timer);
    }
}

void ls_c6sdr_first(void)
{
    static const ls_c6trial_ops_t OPS = {.load = load_count, .save = save_count,
        .select_other = select_other, .keep = keep, .restart = restart};
    const esp_reset_reason_t reason = esp_reset_reason();
    const bool fault = reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT ||
                       reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT;
    ls_c6trial_begin(&T, &OPS, ms(), fault);
    if ((T.on && !T.no_way_back) || T.watching) {
        const esp_timer_create_args_t args = {.callback = boot_deadline, .name = "c6_boot"};
        esp_err_t e = esp_timer_create(&args, &s_boot_timer);
        if (e == ESP_OK) e = T.on ? esp_timer_start_once(s_boot_timer, LS_C6TRIAL_START_MS * 1000ULL)
                                 : esp_timer_start_periodic(s_boot_timer, 1000000);
        if (e != ESP_OK) {
            if (T.on) esp_restart();
            ESP_LOGE(TAG, "could not start boot monitor: %s", esp_err_to_name(e));
        }
    }
}

/* ---- what the session asks for ---- */

static uint64_t now_us(void *c) { (void)c; return (uint64_t)esp_timer_get_time(); }
static uint32_t rnd(void *c) { (void)c; return esp_random(); }
static bool to_p4(void *c, const void *msg, size_t n)
{
    (void)c;
    /* Hosted returns as soon as the event is queued. Let outstanding
       events drain before their copies consume the remaining heap.
       Control replies must still get through under pressure. */
    if (n > sizeof(ls_c6sdr_hdr_t) + sizeof(ls_c6sdr_hello_t)) {
        const size_t need = 4096 + 4 * (n + 128);
        const uint64_t deadline = ms() + 30;
        while (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < need) {
            if (ms() >= deadline) return false;
            vTaskDelay(1);
        }
    }
    return esp_hosted_send_custom_data(LS_C6SDR_TO_P4, msg, n) == ESP_OK;
}
static uint32_t free_bytes(void *c) { (void)c; return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
static bool in_bank(walker_heap_into_t heap, walker_block_info_t b, void *user)
{
    (void)heap;
    ls_c6sdr_memory_t *m = user;
    const uint32_t from = (uint32_t)b.ptr, to = from + (uint32_t)b.size;
    if (b.used && to > BANK_AT && from < BANK_END) {
        m->bank_used += (to < BANK_END ? to : BANK_END) - (from > BANK_AT ? from : BANK_AT);
        m->bank_blocks++;
    }
    return true;
}
static void memory(void *c, ls_c6sdr_memory_t *m)
{
    extern int _heap_start;
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    m->free_now = free_bytes(c);
    m->free_lowest = heap_caps_get_minimum_free_size(caps);
    m->largest = heap_caps_get_largest_free_block(caps);
    m->static_end = (uint32_t)&_heap_start;
    heap_caps_walk_all(in_bank, m);
    /* A probe alone may test allocating the bank. It would skew the real
       free-heap low-water mark on the capture build. */
#if LS_SDR_CAPTURE
    m->buffer_at = BANK_AT;
#else
    vTaskSuspendAll();
    void *p = heap_caps_aligned_alloc(LOOK_BYTES, LOOK_BYTES, caps);
    heap_caps_free(p);
    xTaskResumeAll();
    m->buffer_at = (uint32_t)p;
#endif
}
static int confirm(void *c)
{
    (void)c;
    return ls_c6trial_confirm(&T) ? LS_C6SDR_OK : LS_C6SDR_E_MEMORY;
}

/* ---- */

static void on_message(uint32_t id, const uint8_t *data, size_t len, void *c)
{
    (void)id; (void)c;
    note_t n = {.len = (uint16_t)len, .arrived = (uint32_t)esp_timer_get_time()};
    if (len > sizeof(n.data)) return;
    memcpy(n.data, data, len);
    if (len >= sizeof(ls_c6sdr_hdr_t) && data[1] == LS_C6SDR_STOP) {
        xQueueReset(s_q);    /* discard a start that has not run yet */
        xQueueSendToFront(s_q, &n, 0);
    } else xQueueSend(s_q, &n, 0);
}
#if LS_SDR_CAPTURE
#include "ls_c6_radio.inc"
/* The modem may take longer than one lease to leave station mode. No
 * carrier is enabled here. Discard only matching setup heartbeats, and
 * leave STOP and all other messages on the queue for normal handling. */
static bool tx_ready(void *ctx, uint32_t run)
{
    const int64_t ready = esp_timer_get_time();
    note_t n;
    while (esp_timer_get_time() - ready < 80000) {
        if (xQueuePeek(s_q, &n, 1) != pdTRUE) continue;
        ls_c6sdr_hdr_t h;
        if (n.len != sizeof(h)) return false;
        memcpy(&h, n.data, sizeof(h));
        if (h.major != LS_C6SDR_MAJOR || h.op != LS_C6SDR_PULSE || h.bytes || h.seq != run)
            return false;
        if ((int32_t)(n.arrived - (uint32_t)ready) >= 0)
            return esp_timer_get_time() - ready < 80000;
        if (xQueueReceive(s_q, &n, 0) != pdTRUE) return false;
        if (n.len != sizeof(h) || memcmp(&h, n.data, sizeof(h))) {
            xQueueSendToFront(s_q, &n, 0);
            return false;
        }
    }
    return false;
}
#endif
static void task(void *arg)
{
    (void)arg;
    note_t n;
    bool more = false;
    for (;;) {
        if (xQueueReceive(s_q, &n, more ? 0 : pdMS_TO_TICKS(100)) == pdTRUE) {
            ls_c6trial_link(&T, ms());
            S.about.trial = T.on;
            /* Backlogged TX or heartbeat messages do not renew a lease. */
            bool stale = n.len >= sizeof(ls_c6sdr_hdr_t) &&
                (n.data[1] == LS_C6SDR_TX || n.data[1] == LS_C6SDR_PULSE) &&
                (uint32_t)(esp_timer_get_time()-n.arrived) >= LS_C6_TX_LEASE;
            ls_c6sdr_message(&S, n.data, stale ? 0 : n.len);
        }
        more = ls_c6sdr_step(&S);
        ls_c6trial_tick(&T, ms());
    }
}
void ls_c6sdr_begin(void)
{
    static const ls_c6sdr_hw_t HW = {.now_us = now_us, .random = rnd, .send = to_p4,
#if LS_SDR_CAPTURE
        .packet_claim = packet_claim, .packet = send_packet, .tx_ready = tx_ready,
        .tone = carrier_on, .off = carrier_off, .attenuate = attenuate,
        .claim = claim, .restore = restore, .tune = tune, .prepare = prepare, .capture = capture, .pause_us = pause_us,
        /* Arm as soon as the appointment is within 4 ms. A ROM delay in
         * this window can return late, before the strobe guard even starts. */
        .arm_us = 4000, .look_message = (uint8_t *)(BANK_AT + LOOK_BYTES),
#endif
                                     .free_bytes = free_bytes, .memory = memory, .confirm = confirm};
    static const ls_c6sdr_hello_t ABOUT = {.chip = 6, .caps = LS_C6SDR_CAP_MEMORY | LS_C6SDR_CAP_TRIAL, .image = "stage 1, memory report"};
    ls_c6sdr_init(&S, &HW, &ABOUT);
#if LS_SDR_CAPTURE
    if (!T.no_way_back) {
        S.about = (ls_c6sdr_hello_t){.chip=6, .minor=LS_C6SDR_MINOR, .image="C6 Hosted IQ10",
            .caps=LS_C6SDR_CAP_MEMORY|LS_C6SDR_CAP_TRIAL|LS_C6SDR_CAP_LOOKS|LS_C6SDR_CAP_TIMED|LS_C6SDR_CAP_STATS,
            .formats=1u<<LS_C6SDR_IQ10, .band={{1950000,2700000}}, .max_gain=79, .max_pairs=16380,
            .rate_khz={80000,40000,16000}, .filter_100khz={540,390,200,150,120}};
        esp_timer_create_args_t args = {.callback = expired, .name = "tx_off"};
        if (esp_timer_create(&args, &cutoff) == ESP_OK &&
            esp_register_shutdown_handler(silence) == ESP_OK) {
            S.about.caps |= LS_C6SDR_CAP_TX;
            strcpy(S.about.image, "C6 IQ10 + burst");
        }
    }
#endif
    S.about.boot = esp_random() | 1u;
    S.about.trial = T.on;
    s_q = xQueueCreate(6, sizeof(note_t));
    if (!s_q || xTaskCreate(task, "ls_c6sdr", 4096, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no memory to start: the next start is the other image");
        if (T.on && !T.no_way_back) esp_restart();
        return;
    }
    const esp_err_t e = esp_hosted_register_custom_callback(LS_C6SDR_TO_C6, on_message, NULL);
    if (e != ESP_OK) ESP_LOGE(TAG, "no message channel: %s", esp_err_to_name(e));
    else __atomic_store_n(&s_service_ready, true, __ATOMIC_RELEASE);
}
