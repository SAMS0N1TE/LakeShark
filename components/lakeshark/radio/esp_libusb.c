/* SPDX-License-Identifier: GPL-3.0-or-later
   LakeShark original. Not librtlsdr - see UPSTREAM.md in this
   directory for which files here are third-party and which are ours. */
#include "usb/usb_host.h"
#include "../core/ls_mem_plain.h"
#include "esp_log.h"
#include "esp_libusb_private.h"
#include "rtl_adapter_private.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
/**/
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <string.h>
#include "ls_cold.h"
#include "ls_usb_string.h"

static class_adsb_dev *adsbdev;

/* One control transfer at a time. */

static SemaphoreHandle_t s_ctl_mux;

static unsigned s_ctl_init;
static portMUX_TYPE s_ctrl_state = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_ctrl_generation, s_ctrl_completed;

LS_COLD esp_err_t init_adsb_dev(void)
{
    unsigned expected = 0;
    while (!__atomic_compare_exchange_n(&s_ctl_init, &expected, 1, false,
                                         __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        if (expected == 2) return ESP_OK;
        vTaskDelay(1);
        expected = 0;
    }
    class_adsb_dev *dev = calloc(1, sizeof(*dev));
    SemaphoreHandle_t mux = NULL;
    if (!dev) goto fail;
    dev->is_adsb = true;
    dev->response_buf = calloc(256, 1);
    dev->done_sem = xSemaphoreCreateBinary();
    mux = xSemaphoreCreateMutex();
    if (!dev->response_buf || !dev->done_sem || !mux) goto fail;
    if (usb_host_transfer_alloc(256, 0, &dev->transfer) != ESP_OK) goto fail;
    s_ctl_mux = mux;
    adsbdev = dev;
    __atomic_store_n(&s_ctl_init, 2, __ATOMIC_RELEASE);
    return ESP_OK;
fail:
    if (dev) {
        if (dev->transfer) usb_host_transfer_free(dev->transfer);
        if (dev->done_sem) vSemaphoreDelete(dev->done_sem);
        free(dev->response_buf);
        free(dev);
    }
    if (mux) vSemaphoreDelete(mux);
    __atomic_store_n(&s_ctl_init, 0, __ATOMIC_RELEASE);
    return ESP_ERR_NO_MEM;
}

void bulk_transfer_read_cb(usb_transfer_t *transfer)
{
    adsbdev->is_success = (transfer->status == 0);
    adsbdev->bytes_transferred = transfer->actual_num_bytes;
    xSemaphoreGive(adsbdev->done_sem);
}

/* The device a control transfer is outstanding on, from submit until the
   host library hands it back through transfer_read_cb. A wait that times out
   gives up on the transfer but the host does not: IDF 5.4 neither enforces
   timeout_ms nor cancels control transfers, and usb_host_device_close()
   asserts while one is in flight. So this outlives the timeout, and whoever
   closes the device asks it first. */
static volatile usb_device_handle_t s_ctrl_pending_hdl;

void transfer_read_cb(usb_transfer_t *transfer)
{
    portENTER_CRITICAL(&s_ctrl_state);
    const uint32_t generation = (uint32_t)(uintptr_t)transfer->context;
    if (s_ctrl_pending_hdl && generation == s_ctrl_generation) {
        int bytes = transfer->actual_num_bytes;
        if (bytes < 0) bytes = 0;
        if (bytes > 256) bytes = 256;
        memcpy(adsbdev->response_buf, transfer->data_buffer, (size_t)bytes);
        adsbdev->is_success = transfer->status == 0 && bytes >= (int)sizeof(usb_setup_packet_t);
        adsbdev->bytes_transferred = bytes >= (int)sizeof(usb_setup_packet_t)
                                  ? bytes - sizeof(usb_setup_packet_t) : 0;
        s_ctrl_completed = generation;
        /* Publish all response state and the wakeup before transfer reuse. */
        xSemaphoreGive(adsbdev->done_sem);
        s_ctrl_pending_hdl = NULL;
    }
    portEXIT_CRITICAL(&s_ctrl_state);
}

#define BULK_XFER_SLOTS 4
static usb_transfer_t   *s_xfer[BULK_XFER_SLOTS]      = {0};
static SemaphoreHandle_t s_xfer_sem[BULK_XFER_SLOTS]  = {0};
static volatile bool     s_xfer_ok[BULK_XFER_SLOTS]   = {0};
static volatile int      s_xfer_bytes[BULK_XFER_SLOTS]= {0};
static int               s_nslots    = 0;
static int               s_read_idx  = 0;
static bool              s_primed    = false;
static size_t            s_xfer_size = 0;
static usb_device_handle_t s_bulk_dev = NULL;
static unsigned char     s_bulk_ep   = 0;

void esp_libusb_stream_stop(void);

void esp_libusb_bulk_teardown(void)
{
    if (!s_xfer[0] && !s_xfer_sem[0]) {
        s_bulk_dev = NULL;
        s_bulk_ep = 0;
        return;
    }
    if (s_bulk_dev) {
        usb_host_endpoint_halt(s_bulk_dev, s_bulk_ep);
        usb_host_endpoint_flush(s_bulk_dev, s_bulk_ep);
        usb_host_endpoint_clear(s_bulk_dev, s_bulk_ep);
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    for (int i = 0; i < BULK_XFER_SLOTS; i++) {
        if (s_xfer[i])     { usb_host_transfer_free(s_xfer[i]); s_xfer[i] = NULL; }
        if (s_xfer_sem[i]) { vSemaphoreDelete(s_xfer_sem[i]);   s_xfer_sem[i] = NULL; }
    }
    s_nslots = 0; s_read_idx = 0; s_primed = false;
    s_bulk_dev = NULL; s_bulk_ep = 0;
}

void esp_libusb_bulk_teardown_for(class_driver_t *driver_obj)
{
    if (driver_obj && s_bulk_dev == driver_obj->dev_hdl)
        esp_libusb_bulk_teardown();
}

static void bulk_transfer_read_cb_pp(usb_transfer_t *transfer)
{
    int slot = (int)(intptr_t)transfer->context;
    if (slot < 0 || slot >= BULK_XFER_SLOTS) return;
    s_xfer_ok[slot]    = (transfer->status == 0);
    s_xfer_bytes[slot] = transfer->actual_num_bytes;
    xSemaphoreGive(s_xfer_sem[slot]);
}

extern int64_t esp_timer_get_time(void);

static int bulk_xfer_init(class_driver_t *driver_obj, int length,
                          unsigned char endpoint)
{
    esp_libusb_stream_stop();
    s_bulk_dev = driver_obj->dev_hdl;
    s_bulk_ep  = endpoint;
    s_xfer_size = usb_round_up_to_mps(length, 512);
    s_nslots = 0; s_read_idx = 0; s_primed = false;
    for (int i = 0; i < BULK_XFER_SLOTS; i++) {
        s_xfer_sem[i] = xSemaphoreCreateBinary();
        if (!s_xfer_sem[i]) break;
        if (usb_host_transfer_alloc(s_xfer_size, 0, &s_xfer[i]) != ESP_OK) {
            vSemaphoreDelete(s_xfer_sem[i]);
            s_xfer_sem[i] = NULL;
            break;
        }
        s_xfer[i]->num_bytes        = s_xfer_size;
        s_xfer[i]->device_handle    = driver_obj->dev_hdl;
        s_xfer[i]->bEndpointAddress = endpoint;
        s_xfer[i]->callback         = bulk_transfer_read_cb_pp;
        s_xfer[i]->context          = (void *)(intptr_t)i;
        s_nslots++;
    }
    if (s_nslots == 0) {
        ESP_LOGE(TAG_ADSB, "bulk_xfer_init: no transfer slots (out of DMA)");
        return -1;
    }
    ESP_LOGI(TAG_ADSB, "bulk: %d slots x %u B (~%d ms in-flight buffer)",
             s_nslots, (unsigned)s_xfer_size,
             (int)((s_nslots * s_xfer_size) / 1920));
    return 0;
}

static esp_err_t bulk_submit(usb_transfer_t *x, unsigned int timeout)
{
    x->timeout_ms = timeout;
    esp_err_t r = ESP_FAIL;
    for (int a = 0; a < 3; a++) {
        r = usb_host_transfer_submit(x);
        if (r == ESP_OK) break;
        if (r == 0x10C) { vTaskDelay(pdMS_TO_TICKS(5)); continue; }
        break;
    }
    return r;
}

static int s_recover_fails = 0;
static int s_teardowns     = 0;

#define CTRL_DEAD_AFTER 8
static usb_device_handle_t s_ctrl_dead_hdl;
static int                 s_ctrl_invalid_state;

static void bulk_recover(class_driver_t *driver_obj, unsigned char endpoint)
{

    usb_host_endpoint_halt(driver_obj->dev_hdl, endpoint);
    usb_host_endpoint_flush(driver_obj->dev_hdl, endpoint);
    usb_host_endpoint_clear(driver_obj->dev_hdl, endpoint);
    for (int i = 0; i < s_nslots; i++)
        xSemaphoreTake(s_xfer_sem[i], pdMS_TO_TICKS(20));
    s_primed = false;
    s_read_idx = 0;

    if (++s_recover_fails >= 4) {
        s_recover_fails = 0;
        if (++s_teardowns >= 3) {
            s_teardowns = 0;
            ESP_LOGE(TAG_ADSB, "bulk: pipe unrecoverable -> reporting RTL endpoint fault");
            rtl_adapter_note_transport_fault();
        } else {
            ESP_LOGW(TAG_ADSB, "bulk: repeated recovery failures -> full teardown + reinit");
            esp_libusb_bulk_teardown();
        }
    }
}

/**/ /**/
static volatile uint32_t s_total_rx;
static volatile int64_t  s_bulk_last_us;

/**/
bool esp_libusb_bulk_active(void)
{
    int64_t t = s_bulk_last_us;
    return t != 0 && (esp_timer_get_time() - t) < 1000000LL;
}

int esp_libusb_bulk_transfer(class_driver_t *driver_obj, unsigned char endpoint,
                             unsigned char *data, int length, int *transferred,
                             unsigned int timeout)
{
    if (!s_xfer[0]) {
        if (bulk_xfer_init(driver_obj, length, endpoint) != 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            return -1;
        }
    }

    if (!s_primed) {
        s_read_idx = 0;
        for (int i = 0; i < s_nslots; i++) {
            xSemaphoreTake(s_xfer_sem[i], 0);
            if (bulk_submit(s_xfer[i], timeout) != ESP_OK) {
                static int64_t le = 0; int64_t now = esp_timer_get_time();
                if (now - le > 1000000LL) { ESP_LOGE(TAG_ADSB, "bulk prime failed (slot %d)", i); le = now; }
                bulk_recover(driver_obj, endpoint);
                vTaskDelay(pdMS_TO_TICKS(50));
                return -1;
            }
        }
        s_primed = true;
    }

    int idx = s_read_idx;

    if (xSemaphoreTake(s_xfer_sem[idx], pdMS_TO_TICKS(timeout + 500)) != pdTRUE) {
        ESP_LOGE(TAG_ADSB, "bulk timeout (slot %d)", idx);
        bulk_recover(driver_obj, endpoint);
        return -1;
    }
    if (!s_xfer_ok[idx]) {
        ESP_LOGW(TAG_ADSB, "bulk STALL/fail (slot %d)", idx);
        bulk_recover(driver_obj, endpoint);
        vTaskDelay(pdMS_TO_TICKS(20));
        return -1;
    }

    int done_bytes = s_xfer_bytes[idx];
    /**/
    s_total_rx    += (uint32_t)done_bytes;
    s_bulk_last_us = esp_timer_get_time();
    *transferred = done_bytes;
    memcpy(data, s_xfer[idx]->data_buffer, done_bytes);
    s_recover_fails = 0;
    s_teardowns     = 0;

    xSemaphoreTake(s_xfer_sem[idx], 0);
    if (bulk_submit(s_xfer[idx], timeout) != ESP_OK) {
        static int64_t lr = 0; int64_t now = esp_timer_get_time();
        if (now - lr > 1000000LL) { ESP_LOGE(TAG_ADSB, "bulk repost failed (slot %d)", idx); lr = now; }
        bulk_recover(driver_obj, endpoint);
        return 0;
    }
    s_read_idx = (idx + 1) % s_nslots;
    return 0;
}

#ifndef STREAM_XFER_NUM
/* Fifteen slots still buffer almost a full second at REC's 256 kSPS and
 * keep the high-rate pump continuously posted.  The sixteenth allocation
 * consumed the last useful DMA block, however, leaving FAT/SDMMC unable to
 * obtain even its 181-byte bounce buffer when a capture was saved. */
#define STREAM_XFER_NUM   15
#endif
#define STREAM_XFER_LEN   16384
#define STREAM_RING_SIZE  (256u * 1024u)
#define STREAM_PUMP_STACK_BYTES 4096u
#define STREAM_QUEUE_LEN (STREAM_XFER_NUM * 2u)

static uint8_t           *s_sring;
static volatile uint32_t  s_shead, s_stail;
static usb_transfer_t    *s_sxfer[STREAM_XFER_NUM];
static usb_device_handle_t s_sdev;
static unsigned char      s_sep;
static volatile bool      s_streaming;
static uint64_t           s_sdropped;
static ls_radio_iq_transport_t s_stream_evidence;
static uint64_t s_stream_epoch;
static portMUX_TYPE s_drop_lock = portMUX_INITIALIZER_UNLOCKED;
static void evidence_add(uint64_t *counter,uint64_t amount)
{
    if(UINT64_MAX-*counter<amount){*counter=UINT64_MAX;s_stream_evidence.counters_saturated=true;}
    else *counter+=amount;
}
static void evidence_new_epoch(uint64_t discarded)
{
    portENTER_CRITICAL(&s_drop_lock);
    if(s_stream_epoch!=UINT64_MAX)++s_stream_epoch;
    s_stream_evidence=(ls_radio_iq_transport_t){.known=s_stream_epoch!=UINT64_MAX,
        .epoch=s_stream_epoch,.flush_discarded_bytes=discarded,
        .counters_saturated=s_stream_epoch==UINT64_MAX};
    portEXIT_CRITICAL(&s_drop_lock);
}
static void stream_drop(uint32_t bytes)
{
    portENTER_CRITICAL(&s_drop_lock);
    s_sdropped+=bytes;
    portEXIT_CRITICAL(&s_drop_lock);
}
static void stream_ring_rejected(uint32_t bytes)
{
    portENTER_CRITICAL(&s_drop_lock);
    evidence_add(&s_stream_evidence.ring_rejected_bytes,bytes);
    portEXIT_CRITICAL(&s_drop_lock);stream_drop(bytes);
}
static void stream_transfer_error(void)
{
    portENTER_CRITICAL(&s_drop_lock);
    evidence_add(&s_stream_evidence.transfer_error_events,1);
    portEXIT_CRITICAL(&s_drop_lock);stream_drop(STREAM_XFER_LEN);
}
static QueueHandle_t      s_squeue;
static StaticQueue_t s_squeue_ctrl;
static uint8_t s_squeue_store[STREAM_QUEUE_LEN * sizeof(int)];
static TaskHandle_t       s_spump;
static StackType_t
    s_spump_stack[STREAM_PUMP_STACK_BYTES / sizeof(StackType_t)]
        __attribute__((aligned(16)));
static StaticTask_t s_spump_tcb;

/**/
#define LS_STREAM_JOIN_MS 2000

uint32_t esp_libusb_total_bytes(void) { return s_total_rx; }
bool     esp_libusb_streaming(void)   { return s_streaming; }

/**/
LS_COLD void esp_libusb_note_device_gone(usb_device_handle_t device)
{
    /**/
    bool bulk_gone = s_bulk_dev == device;
    bool stream_gone = s_sdev == device;
    if (bulk_gone) {
        s_bulk_last_us = 0;
        s_bulk_dev = NULL;
        s_primed = false;
    }
    if (stream_gone) {
        s_streaming = false;
        s_sdev = NULL;
        s_sep = 0;
    }
    /* The control path latches a handle it has given up on. A real
       removal of that same handle retires the latch with it, so nothing
       carries over to whatever enumerates next. */
    if (s_ctrl_dead_hdl == device) {
        s_ctrl_dead_hdl = NULL;
        s_ctrl_invalid_state = 0;
    }
    /* Handles must be invalidated before cleanup so neither path calls an
     * endpoint API on a vanished device. Transfer objects are still ours. */
    if (stream_gone) esp_libusb_stream_stop();
    if (bulk_gone) esp_libusb_bulk_teardown();
}

/**/
static void stream_push(const uint8_t *buf, uint32_t len)
{
    /**/
    s_total_rx += len;

    uint32_t head  = s_shead;
    uint32_t tail  = __atomic_load_n(&s_stail, __ATOMIC_ACQUIRE);
    uint32_t space = STREAM_RING_SIZE - (head - tail);
    if (len > space) { stream_ring_rejected(len); return; }
    uint32_t off   = head % STREAM_RING_SIZE;
    uint32_t first = STREAM_RING_SIZE - off;
    if (first >= len) {
        memcpy(s_sring + off, buf, len);
    } else {
        memcpy(s_sring + off, buf, first);
        memcpy(s_sring, buf + first, len - first);
    }
    __atomic_store_n(&s_shead, head + len, __ATOMIC_RELEASE);
}

/* A flush queues completions asynchronously. A fixed delay does not prove
 * that the host has returned ownership of every transfer buffer. */
static uint32_t s_stream_pending;
static uint32_t s_stream_callbacks;
static volatile bool s_repriming;
static bool stream_submit(int slot)
{
    uint32_t bit=1u<<slot;
    if(__atomic_fetch_or(&s_stream_pending,bit,__ATOMIC_ACQ_REL)&bit)return false;
    if(usb_host_transfer_submit(s_sxfer[slot])==ESP_OK)return true;
    portENTER_CRITICAL(&s_drop_lock);
    evidence_add(&s_stream_evidence.submission_error_events,1);
    portEXIT_CRITICAL(&s_drop_lock);
    __atomic_fetch_and(&s_stream_pending,~bit,__ATOMIC_RELEASE);
    return false;
}
static bool stream_completions_drained(uint32_t timeout_ms)
{
    for(uint32_t waited=0;__atomic_load_n(&s_stream_pending,__ATOMIC_ACQUIRE) ||
                          __atomic_load_n(&s_stream_callbacks,__ATOMIC_ACQUIRE);waited+=5) {
        if(waited>=timeout_ms)return false;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return true;
}
static void stream_xfer_cb(usb_transfer_t *t)
{
    static unsigned completions;
    static int64_t budget_start;
    int slot = (int)(intptr_t)t->context;
    if (slot<0 || slot>=STREAM_XFER_NUM)return;
    __atomic_fetch_or(&s_stream_callbacks, 1u << slot, __ATOMIC_ACQ_REL);
    if (s_streaming && !s_repriming) {
        if(t->status == USB_TRANSFER_STATUS_COMPLETED && t->actual_num_bytes > 0)
            stream_push(t->data_buffer, (uint32_t)t->actual_num_bytes);
        else if(t->status != USB_TRANSFER_STATUS_COMPLETED)
            stream_transfer_error();
    }
    __atomic_fetch_and(&s_stream_pending,~(1u<<slot),__ATOMIC_RELEASE);
    if (s_streaming && !s_repriming) {
        /* The client task (priority 14) can stay runnable while completions
         * arrive faster than the priority-12 recovery pump gets scheduled.
         * Repost here while the IN buffer is already ours. ESP-IDF clears
         * usb_host_inflight before invoking this callback; async submission
         * is permitted here. A queued retry is only needed on failure. */
        if(!stream_submit(slot) && s_squeue && xQueueSend(s_squeue,&slot,0)!=pdTRUE)
            stream_drop(STREAM_XFER_LEN);
    }
    int64_t now = esp_timer_get_time();
    if (++completions >= 32 || now - budget_start >= 2000) {
        completions = 0;
        vTaskDelay(1); /* client-task context: a real break lets core 1 idle run */
        budget_start = esp_timer_get_time();
    }
    __atomic_fetch_and(&s_stream_callbacks, ~(1u << slot), __ATOMIC_RELEASE);
}

static bool stream_reprime(void)
{
    if (!s_sdev) return false;
    s_repriming=true;
    usb_host_endpoint_halt(s_sdev, s_sep);
    usb_host_endpoint_flush(s_sdev, s_sep);
    if(!stream_completions_drained(250) || !s_streaming) {s_repriming=false;return false;}
    /* A recovered pipe is a new software epoch. No FIFO reset was proved by
     * this path, so the adapter's old post-reset binding no longer matches. */
    evidence_new_epoch(0);
    esp_libusb_stream_reset();
    if (s_squeue) xQueueReset(s_squeue);
    usb_host_endpoint_clear(s_sdev, s_sep);
    s_repriming=false;

    int posted = 0;
    for (int i = 0; i < STREAM_XFER_NUM; i++) {
        if (!s_sxfer[i]) continue;
        s_sxfer[i]->device_handle    = s_sdev;
        s_sxfer[i]->bEndpointAddress = s_sep;
        if (stream_submit(i)) posted++;
    }
    return posted > 0;
}

/* Transfers the host controller failed on a bad descriptor (hcd_dwc.c, as
 * patched by bench/patches): each is a dropped transfer here, not a panic. */
extern volatile uint32_t hcd_dwc_desc_errors;

static void stream_pump_task(void *arg)
{
    (void)arg;
    uint32_t last_head  = s_shead;
    int64_t  last_log   = esp_timer_get_time();
    int      stall_secs = 0;
    while (s_streaming) {
        int slot;
        if (xQueueReceive(s_squeue, &slot, pdMS_TO_TICKS(50)) == pdTRUE &&
            s_streaming && slot >= 0 && slot < STREAM_XFER_NUM && s_sxfer[slot]) {
            if (!stream_submit(slot)) {
                vTaskDelay(pdMS_TO_TICKS(2));
                if(!(__atomic_load_n(&s_stream_pending,__ATOMIC_ACQUIRE)&(1u<<slot)))
                    xQueueSend(s_squeue, &slot, 0);
            }
        }

        int64_t now = esp_timer_get_time();
        if (now - last_log >= 1000000) {
            uint32_t bytes = s_shead - last_head;
            if (s_streaming && bytes == 0) {
                /**/
                stall_secs++;
                ESP_LOGW(TAG_ADSB, "stream stalled %ds, re-priming pipe (dropped=%llu, usb errors=%lu)",
                         stall_secs, (unsigned long long)esp_libusb_stream_dropped(), (unsigned long)hcd_dwc_desc_errors);
                stream_reprime();
            } else {
                stall_secs = 0;
                ESP_LOGW(TAG_ADSB, "stream throughput: %u B/s (%.2f MB/s), dropped=%llu, usb errors=%lu",
                         (unsigned)bytes, bytes / 1e6, (unsigned long long)esp_libusb_stream_dropped(),
                         (unsigned long)hcd_dwc_desc_errors);
            }
            last_head = s_shead; last_log = now;
        }
    }
    /* this task owns a fixed internal stack.  Suspend at the terminal
     * point and let stop() observe that kernel state before deleting the TCB;
     * clearing a software handle before the last stack access made immediate
     * reentry capable of reusing a still-running static stack. */
    vTaskSuspend(NULL);
}

static bool stream_pump_join(uint32_t timeout_ms)
{
    TaskHandle_t task = s_spump;
    if (!task) return true;

    uint32_t waited_ms = 0;
    while (eTaskGetState(task) != eSuspended) {
        if (waited_ms >= timeout_ms) return false;
        vTaskDelay(pdMS_TO_TICKS(5));
        waited_ms += 5;
    }
    vTaskDelete(task);
    s_spump = NULL;
    return true;
}

LS_COLD int esp_libusb_stream_start(class_driver_t *driver_obj, unsigned char endpoint)
{
    /* RTL and HackRF endpoints may coexist, but the current USB
     * transport has one transfer pool and one PSRAM ring. Refuse a second
     * producer instead of stopping the first radio or mixing its samples. */
    if ((s_sdev && s_sdev != driver_obj->dev_hdl) ||
        (s_bulk_dev && s_bulk_dev != driver_obj->dev_hdl)) {
        ESP_LOGW(TAG_ADSB, "IQ transport busy on another USB radio");
        return ESP_LIBUSB_ERR_BUSY;
    }

    esp_libusb_bulk_teardown_for(driver_obj);
    if (s_streaming || s_spump || esp_libusb_stream_slots())esp_libusb_stream_stop();
    if(s_spump || esp_libusb_stream_slots() || __atomic_load_n(&s_stream_pending,__ATOMIC_ACQUIRE)) {
        ESP_LOGE(TAG_ADSB,"stream start deferred: USB completions still pending");
        return ESP_LIBUSB_ERR_BUSY;
    }

    if (!s_sring) {
        s_sring = ls_mem_plain(heap_caps_malloc(STREAM_RING_SIZE, MALLOC_CAP_SPIRAM));
        if (!s_sring) {
            ESP_LOGE(TAG_ADSB, "stream ring alloc failed");
            return ESP_LIBUSB_ERR_NO_MEM;
        }
    }
    /* cold LCD entry had 27 bytes internal free and no sufficiently
     * large contiguous block, so dynamic queue/TCB/stack allocation failed
     * every 405 ms.  These ISR/task-owned resources are fixed in internal
     * DRAM; FM teardown ordering can no longer decide whether P25 starts. */
    if (!s_squeue)
        s_squeue = xQueueCreateStatic(STREAM_QUEUE_LEN, sizeof(int),
                                      s_squeue_store, &s_squeue_ctrl);
    if (!s_squeue) {
        ESP_LOGE(TAG_ADSB, "stream static queue init failed");
        return ESP_LIBUSB_ERR_NO_MEM;
    }

    /**/
    if (!stream_pump_join(200)) {
        ESP_LOGE(TAG_ADSB, "previous rtl_pump has not exited - refusing to start a "
                           "stream that would have no pump to repost transfers");
        return -1;
    }

    xQueueReset(s_squeue);
    uint64_t discarded=esp_libusb_stream_avail();
    s_shead = s_stail = 0;
    evidence_new_epoch(discarded);
    portENTER_CRITICAL(&s_drop_lock);s_sdropped=0;portEXIT_CRITICAL(&s_drop_lock);
    s_repriming=false;
    s_sdev = driver_obj->dev_hdl; s_sep = endpoint;
    s_streaming = true;

    s_spump = xTaskCreateStaticPinnedToCore(
        stream_pump_task, "rtl_pump", sizeof(s_spump_stack), NULL, 12,
        s_spump_stack, &s_spump_tcb, 1);
    if (!s_spump) {
        /* reporting success here posted one finite USB window with no
         * consumer to repost it: one finite window of posted transfers. Refuse
         * the stream before submitting anything, so the app
         * sees a start failure instead of ACTIVE followed by watchdog churn. */
        s_streaming = false;
        s_spump = NULL;
        s_sdev = NULL;
        s_sep = 0;
        ESP_LOGE(TAG_ADSB,
                 "stream: rtl_pump task start failed (internal=%u largest=%u); no transfers posted",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return ESP_LIBUSB_ERR_NO_MEM;
    }

    int posted = 0;
    bool transfer_alloc_failed = false;
    for (int i = 0; i < STREAM_XFER_NUM; i++) {
        s_sxfer[i] = NULL;
        if (usb_host_transfer_alloc(STREAM_XFER_LEN, 0, &s_sxfer[i]) != ESP_OK) {
            s_sxfer[i] = NULL;
            transfer_alloc_failed = true;
            break;
        }
        s_sxfer[i]->num_bytes        = STREAM_XFER_LEN;
        s_sxfer[i]->device_handle    = s_sdev;
        s_sxfer[i]->bEndpointAddress = endpoint;
        s_sxfer[i]->callback         = stream_xfer_cb;
        s_sxfer[i]->context          = (void *)(intptr_t)i;
        if (!stream_submit(i)) {
            usb_host_transfer_free(s_sxfer[i]); s_sxfer[i] = NULL; break;
        }
        posted++;
    }
    if (posted == 0) {
        s_streaming = false;
        ESP_LOGE(TAG_ADSB, "stream: 0 transfers posted (%s)",
                 transfer_alloc_failed ? "out of DMA" : "USB submit failed");
        esp_libusb_stream_stop();
        return transfer_alloc_failed ? ESP_LIBUSB_ERR_NO_MEM : -1;
    }
    ESP_LOGI(TAG_ADSB, "stream: %d x %d B posted, %u KB PSRAM IQ ring, pump up",
             posted, STREAM_XFER_LEN, (unsigned)(STREAM_RING_SIZE / 1024));
    return 0;
}

/**/
LS_COLD void esp_libusb_stream_stop(void)
{
    /**/
    if (!s_streaming && !s_spump && esp_libusb_stream_slots() == 0) return;
    s_streaming = false;

    bool joined = stream_pump_join(LS_STREAM_JOIN_MS);

    if (s_sdev) {
        usb_host_endpoint_halt(s_sdev, s_sep);
        usb_host_endpoint_flush(s_sdev, s_sep);
    }
    if (!joined || !stream_completions_drained(250)) {
        ESP_LOGE(TAG_ADSB,"USB stop pending: preserving %d transfer buffers until callbacks return",esp_libusb_stream_slots());
        return;
    }
    if(s_sdev)usb_host_endpoint_clear(s_sdev,s_sep);
    {
        for (int i = 0; i < STREAM_XFER_NUM; i++) {
            if (s_sxfer[i]) { usb_host_transfer_free(s_sxfer[i]); s_sxfer[i] = NULL; }
        }
    }

    /**/
    s_sdev = NULL;
    s_sep  = 0;
}

void esp_libusb_stream_stop_for(class_driver_t *driver_obj)
{
    if (driver_obj && s_sdev == driver_obj->dev_hdl)
        esp_libusb_stream_stop();
}

bool esp_libusb_stream_owned_by(const class_driver_t *driver_obj)
{
    return driver_obj && s_streaming && s_sdev == driver_obj->dev_hdl;
}

/**/
int esp_libusb_stream_read(uint8_t *dst, int max)
{
    uint32_t tail  = s_stail;
    uint32_t avail = __atomic_load_n(&s_shead, __ATOMIC_ACQUIRE) - tail;
    if (avail == 0) return 0;
    if ((uint32_t)max > avail) max = (int)avail;
    uint32_t off   = tail % STREAM_RING_SIZE;
    uint32_t first = STREAM_RING_SIZE - off;
    if (first >= (uint32_t)max) {
        memcpy(dst, s_sring + off, (size_t)max);
    } else {
        memcpy(dst, s_sring + off, first);
        memcpy(dst + first, s_sring, (size_t)max - first);
    }
    __atomic_store_n(&s_stail, tail + (uint32_t)max, __ATOMIC_RELEASE);
    return max;
}

int esp_libusb_stream_read_timeout(uint8_t *dst, int max,
                                   uint32_t timeout_ms)
{
    uint32_t waited_ms = 0;
    for (;;) {
        if (!s_streaming) return -1;
        int read_bytes = esp_libusb_stream_read(dst, max);
        if (read_bytes != 0) return read_bytes;
        if (waited_ms >= timeout_ms) return 0;
        vTaskDelay(pdMS_TO_TICKS(1));
        ++waited_ms;
    }
}

void esp_libusb_stream_reset(void)
{
    const uint32_t head=__atomic_load_n(&s_shead,__ATOMIC_ACQUIRE);
    const uint32_t tail=__atomic_load_n(&s_stail,__ATOMIC_ACQUIRE);
    portENTER_CRITICAL(&s_drop_lock);
    evidence_add(&s_stream_evidence.flush_discarded_bytes,head-tail);
    portEXIT_CRITICAL(&s_drop_lock);
    __atomic_store_n(&s_stail,head,__ATOMIC_RELEASE);
}

uint32_t esp_libusb_stream_avail(void)
{
    return __atomic_load_n(&s_shead, __ATOMIC_ACQUIRE) - s_stail;
}

uint64_t esp_libusb_stream_dropped(void)
{
    portENTER_CRITICAL(&s_drop_lock);
    uint64_t bytes=s_sdropped;
    portEXIT_CRITICAL(&s_drop_lock);
    return bytes;
}

LS_COLD bool esp_libusb_stream_evidence(ls_radio_iq_transport_t *out)
{
    if(!out)return false;
    portENTER_CRITICAL(&s_drop_lock);*out=s_stream_evidence;portEXIT_CRITICAL(&s_drop_lock);
    out->known=out->known && s_streaming && !s_repriming;
    return out->known;
}

int esp_libusb_stream_slots(void)
{
    int n = 0;
    for (int i = 0; i < STREAM_XFER_NUM; i++) if (s_sxfer[i]) n++;
    return n;
}

/* A control pipe that is gone has to stop asking. */

static int control_transfer_locked(class_driver_t *driver_obj, uint8_t bm_req_type, uint8_t b_request, uint16_t wValue, uint16_t wIndex, unsigned char *data, uint16_t wLength, unsigned int timeout)
{
    if (!adsbdev || !adsbdev->transfer) return -1;
    if (!driver_obj || !driver_obj->dev_hdl || wLength > 256 - sizeof(usb_setup_packet_t)) return -1;
    if (s_ctrl_dead_hdl && driver_obj->dev_hdl == s_ctrl_dead_hdl) return -1;
    /* The one control transfer object is still the host's from a wait that
       timed out: not a byte of it may change, and submitting it again is not
       allowed. The device it is stuck on is not answering anyway; a root-port
       reset or unplug retires it and clears this. */
    portENTER_CRITICAL(&s_ctrl_state);
    bool pending = s_ctrl_pending_hdl != NULL;
    const uint32_t generation = pending ? 0 : ++s_ctrl_generation;
    if (!pending) s_ctrl_pending_hdl = driver_obj->dev_hdl;
    portEXIT_CRITICAL(&s_ctrl_state);
    if (pending) return -1;

    size_t sizePacket = sizeof(usb_setup_packet_t) + wLength;

    USB_SETUP_PACKET_INIT_CONTROL((usb_setup_packet_t *)adsbdev->transfer->data_buffer,
                                  bm_req_type, b_request, wValue, wIndex, wLength);

    adsbdev->transfer->num_bytes = sizePacket;
    adsbdev->transfer->device_handle = driver_obj->dev_hdl;
    adsbdev->transfer->timeout_ms = timeout;
    adsbdev->transfer->context = (void *)(uintptr_t)generation;
    adsbdev->transfer->callback = transfer_read_cb;

    if (bm_req_type == CTRL_OUT && data && wLength > 0) {
        for (uint16_t i = 0; i < wLength; i++) {
            adsbdev->transfer->data_buffer[sizeof(usb_setup_packet_t) + i] = data[i];
        }
    }

    xSemaphoreTake(adsbdev->done_sem, 0);

    esp_err_t r = usb_host_transfer_submit_control(driver_obj->client_hdl, adsbdev->transfer);
    if (r != ESP_OK) {
        portENTER_CRITICAL(&s_ctrl_state);
        s_ctrl_pending_hdl = NULL;
        portEXIT_CRITICAL(&s_ctrl_state);

        if (r == ESP_ERR_INVALID_STATE && ++s_ctrl_invalid_state >= CTRL_DEAD_AFTER) {
            s_ctrl_dead_hdl = driver_obj->dev_hdl;
            ESP_LOGE(TAG_ADSB, "control pipe dead after %d submits - no further "
                               "attempts on this device until it re-enumerates",
                     s_ctrl_invalid_state);
        } else {
            ESP_LOGE(TAG_ADSB, "libusb_control_transfer failed to submit: %d", r);
        }
        vTaskDelay(pdMS_TO_TICKS(50));
        return -1;
    }
    s_ctrl_invalid_state = 0;

    if (xSemaphoreTake(adsbdev->done_sem, pdMS_TO_TICKS(timeout + 500)) != pdTRUE) {
        ESP_LOGE(TAG_ADSB, "Control transfer timed out - still owned by the "
                           "USB host; control requests refused until it returns");
        return -1;
    }

    portENTER_CRITICAL(&s_ctrl_state);
    bool completed = s_ctrl_completed == generation;
    portEXIT_CRITICAL(&s_ctrl_state);
    if (!completed || !adsbdev->is_success) {
        ESP_LOGW(TAG_ADSB, "libusb_control_transfer STALL/Fail");
        vTaskDelay(pdMS_TO_TICKS(50));
        return -1;
    }

    if (bm_req_type == CTRL_IN && data && wLength > 0) {
        if (wLength > adsbdev->bytes_transferred) wLength = adsbdev->bytes_transferred;
        for (uint16_t i = 0; i < wLength; i++) {
            data[i] = adsbdev->response_buf[sizeof(usb_setup_packet_t) + i];
        }
    }

    return adsbdev->bytes_transferred;
}

bool esp_libusb_ctrl_lock(uint32_t timeout_ms)
{
    if (!s_ctl_mux) return false;
    return xSemaphoreTake(s_ctl_mux, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void esp_libusb_ctrl_unlock(void)
{
    if (s_ctl_mux) xSemaphoreGive(s_ctl_mux);
}

bool esp_libusb_ctrl_pending(usb_device_handle_t device)
{
    portENTER_CRITICAL(&s_ctrl_state);
    bool pending = device && s_ctrl_pending_hdl == device;
    portEXIT_CRITICAL(&s_ctrl_state);
    return pending;
}

/* bLength counts the descriptor's two header bytes. Copying bLength / 2 code
   units ran one past the end and appended whatever followed in memory, so
   "Blog V4" could come out as "Blog V4" plus a stray character, and the V4
   check that unlocks HF failed. Callers pass 256-byte buffers; a descriptor
   holds at most 126 characters. */
void esp_libusb_get_string_descriptor_ascii(const usb_str_desc_t *str_desc, char *str)
{
    if (str_desc == NULL) {
        return;
    }

    ls_usb_string_ascii((const uint8_t *)str_desc, str, 256);
}

int esp_libusb_control_transfer(class_driver_t *driver_obj, uint8_t bm_req_type,
                                uint8_t b_request, uint16_t wValue, uint16_t wIndex,
                                unsigned char *data, uint16_t wLength, unsigned int timeout)
{
    if (init_adsb_dev() != ESP_OK) return -1;

    if (xSemaphoreTake(s_ctl_mux, pdMS_TO_TICKS(timeout + 1000)) != pdTRUE) {
        ESP_LOGE(TAG_ADSB, "control transfer: mutex timeout, request dropped");
        return -1;
    }
    int r = control_transfer_locked(driver_obj, bm_req_type, b_request,
                                    wValue, wIndex, data, wLength, timeout);
    xSemaphoreGive(s_ctl_mux);
    return r;
}
