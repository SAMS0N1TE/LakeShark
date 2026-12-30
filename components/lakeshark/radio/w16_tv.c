/* SPDX-License-Identifier: GPL-3.0-or-later
   LakeShark original. See w16_tv.h.

   The W16 runs its own firmware, driven over its USB console: `laketv 0`
   tunes its LR2021 to the station (FLRC, 915 MHz) and turns the port into a
   stream of 192-byte packets; a `k` every 3 s keeps it going, `x` ends it.

   Contexts: transfer callbacks and DEV_GONE run in the class driver task (the
   USB client), which is the packet ring's one producer. Setup, teardown and
   the session run in their own tasks with PSRAM stacks.

   Without LS_TV_RX_USB (the T-Display-P4, which has its own radio) this is the
   "w16" module: a second receiver, for the spectrum and for MESH. */
#include "ls_board.h"
#include "../core/ls_mem_plain.h"
#include "ls_caps.h"

#if LS_W16_HOST

#include "w16_tv.h"
#include "w16_tv_stream.h"
#include "w16_spec.h"
#include "w16_lora.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if LS_TV_RX_USB
#include "driver/jpeg_decode.h"
#include "driver/jpeg_encode.h"
#include "driver/ppa.h"
#include "tv_rx.h"
#endif
#include "esp_attr.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ls_task_reap.h"

static const char *TAG = "w16tv";

#define W16_VID      0x303A
#define W16_PID      0x1001
#define W16_HZ       915000000u     /* the one frequency `laketv` tunes */
#define W16_BPS      650000u
#define N_RX         4
#define RX_BYTES     1024           /* a multiple of the 64-byte packet size */
#define BEAT_US      3000000        /* `k`; the W16 stops 12 s after the last */
#define LOST_US      320000         /* no packets this long: start it again */
#define FIRST_US     2500000        /* the same, before the first one: then a look at the level */
#define DB_UNKNOWN   (-400)         /* half dB steps: the stream carries no RSSI */

typedef struct {
    usb_host_client_handle_t client;
    usb_device_handle_t dev;
    uint8_t intf, in_ep, out_ep;
    usb_transfer_t *rx[N_RX], *tx;
    SemaphoreHandle_t tx_done;
    int inflight, users;
    bool gone, claimed;
} w16_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static w16_t *s_w16;                 /* published */
static usb_device_handle_t s_setup_dev;
static bool s_setup_active, s_setup_gone;

#if LS_TV_RX_USB
/* tv_rx.h's side. */
volatile bool tv_running;
volatile bool tv_screen;
struct tv_pkt *tvq;
unsigned tv_head, tv_tail, tv_drop;
tv_lab_config_t tv_knobs = { .lock_timeout_ms = 1600, .use_parity = true, .conceal = 1,
    .jitter_ms = 150, .volume = 60, .mute_on_loss = true };
#else
#define tv_running 0
#endif
static volatile bool s_quit;
static volatile bool s_listen;       /* callbacks feed the parser only while set */
static volatile bool s_closing;      /* and s_tail only while this is */
static w16_tail_t s_tail;
static volatile bool s_looking;      /* and s_level only while this is */
static w16_level_t s_level;
/* The spectrum's session (w16_spec.h). One of the two sessions talks to the
   W16 at a time: s_turn is held by the one that does. */
static SemaphoreHandle_t s_turn;
static volatile bool s_spec_run, s_spec_quit, s_spec_turn, s_surveying;
static volatile w16_spec_state_t s_spec_state;
static volatile uint32_t s_spec_lo, s_spec_hi;
static volatile int64_t s_spec_asked_us, s_spec_row_us;
static EXT_RAM_BSS_ATTR w16_spec_text_t s_spec_text;
/* MESH's listening shares that session: it runs whenever no survey is asked for. */
static volatile bool s_lora_on, s_listening;
static volatile int64_t s_lora_asked_us;
static ls_lora_cfg_t s_lora_cfg;
static volatile uint32_t s_lora_gen;
static EXT_RAM_BSS_ATTR w16_lora_text_t s_lora_text;
#define LORA_RING 8
static EXT_RAM_BSS_ATTR w16_lora_pkt_t s_lora_ring[LORA_RING];
static volatile unsigned s_lora_in, s_lora_out;      /* lost packets are the oldest */
static EXT_RAM_BSS_ATTR w16_spec_row_t s_spec_row;
static volatile int64_t s_rx_us;
static unsigned s_fault;
#if LS_TV_RX_USB
static tv_lab_air_t s_air;
static volatile int64_t s_pkt_us;
static unsigned s_count, s_first, s_last, s_bad, s_restarts, s_gap, s_outages;
static EXT_RAM_BSS_ATTR w16_stream_t s_stream;
static uint32_t s_epoch, s_band_packets, s_band_start, s_band_last;
static int64_t s_t0, s_t1;

bool tv_playout_busy(void) { return tv_screen; }
bool ls_tv_running(void) { return tv_running; }

/* ---- the scan: one frequency, so it only listens for the station's name --- */

static struct {
    volatile bool active;
    int done;
    int n;
    int64_t deadline;
    tv_lab_found_t found;
} s_scan;

esp_err_t tv_lab_scan_start(void)
{
    if (s_scan.active || !tv_running) return ESP_ERR_INVALID_STATE;
    s_scan.done = 0;
    __atomic_store_n(&s_scan.n, 0, __ATOMIC_RELEASE);
    s_scan.deadline = esp_timer_get_time() + 5000000;
    s_scan.active = true;
    return ESP_OK;
}
bool tv_lab_scan_busy(uint32_t *freq, int *done, int *total)
{
    if (freq) *freq = W16_HZ;
    if (done) *done = s_scan.done;
    if (total) *total = 1;
    return s_scan.active;
}
int tv_lab_scan_found(tv_lab_found_t *out, int max)
{
    if (!out || max <= 0 || !__atomic_load_n(&s_scan.n, __ATOMIC_ACQUIRE)) return 0;
    out[0] = s_scan.found;
    return 1;
}
static void scan_end(void) { s_scan.done = 1; s_scan.active = false; }
static void scan_packet(const uint8_t *p)
{
    if ((p[10] & 15) != 6 || memcmp(p + 20, "STV1", 4)) return;
    s_scan.found.freq_hz = W16_HZ;
    s_scan.found.rssi_dbm = DB_UNKNOWN / 2;
    s_scan.found.channels = p[24];
    memcpy(s_scan.found.station, p + 33, 15);
    s_scan.found.station[15] = 0;
    __atomic_store_n(&s_scan.n, 1, __ATOMIC_RELEASE);
    scan_end();
}

/* ---- packets (USB client task) ---- */

static uint32_t crc32_fn(const uint8_t *p, size_t n) { return esp_rom_crc32_le(0, p, n); }

static void packet(const uint8_t *p, void *ctx)
{
    (void)ctx;
    const int64_t now = esp_timer_get_time();
    uint32_t seq;
    memcpy(&seq, p + 4, 4);
    if (!s_count) { s_first = seq; s_t0 = now; }
    else if (seq > s_last + 1 && seq - s_last < 100000) {
        const unsigned gap = seq - s_last - 1;
        if (gap > s_gap) s_gap = gap;
        if (gap >= 8) s_outages++;
    }
    if (!s_band_packets) s_band_start = seq;
    s_band_packets++;
    s_band_last = seq;
    s_last = seq;
    s_t1 = now;
    s_count++;
    __atomic_store_n(&s_pkt_us, now, __ATOMIC_RELEASE);
    if (s_scan.active) scan_packet(p);
    if (!tv_screen || !tvq) return;
    const unsigned h = __atomic_load_n(&tv_head, __ATOMIC_RELAXED);
    if (h - __atomic_load_n(&tv_tail, __ATOMIC_ACQUIRE) >= TVQ) { tv_drop++; return; }
    memcpy(tvq[h % TVQ].b, p, TV_WIRE);
    tvq[h % TVQ].db = DB_UNKNOWN;
    tvq[h % TVQ].received = now;
    __atomic_store_n(&tv_head, h + 1, __ATOMIC_RELEASE);
}
#endif

static void inflight_add(w16_t *w, int v) { __atomic_add_fetch(&w->inflight, v, __ATOMIC_ACQ_REL); }
static bool is_gone(w16_t *w) { return __atomic_load_n(&w->gone, __ATOMIC_ACQUIRE); }

static void spec_whole(const w16_spec_row_t *row, void *ctx)
{
    (void)ctx;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    const uint32_t serial = s_spec_row.serial + 1;
    s_spec_row = *row;
    s_spec_row.serial = serial;
    s_spec_row.pass_ms = s_spec_row_us ? (uint32_t)((now - s_spec_row_us) / 1000) : 0;
    s_spec_row_us = now;
    portEXIT_CRITICAL(&s_lock);
}

static void lora_whole(const w16_lora_pkt_t *p, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&s_lock);
    s_lora_ring[s_lora_in % LORA_RING] = *p;
    s_lora_in++;
    if (s_lora_in - s_lora_out > LORA_RING) s_lora_out = s_lora_in - LORA_RING;
    portEXIT_CRITICAL(&s_lock);
}

static void rx_done(usb_transfer_t *t)
{
    w16_t *w = t->context;
    if (t->status == USB_TRANSFER_STATUS_COMPLETED) {
        if (t->actual_num_bytes > 0) {
            __atomic_store_n(&s_rx_us, esp_timer_get_time(), __ATOMIC_RELEASE);
#if LS_TV_RX_USB
            if (__atomic_load_n(&s_listen, __ATOMIC_ACQUIRE))
                w16_stream_feed(&s_stream, t->data_buffer, (size_t)t->actual_num_bytes, crc32_fn, packet, NULL);
            else
#endif
            if (__atomic_load_n(&s_closing, __ATOMIC_ACQUIRE))
                w16_tail_add(&s_tail, t->data_buffer, (size_t)t->actual_num_bytes);
            else if (__atomic_load_n(&s_looking, __ATOMIC_ACQUIRE))
                w16_level_feed(&s_level, t->data_buffer, (size_t)t->actual_num_bytes);
            else if (__atomic_load_n(&s_surveying, __ATOMIC_ACQUIRE))
                w16_spec_feed(&s_spec_text, t->data_buffer, (size_t)t->actual_num_bytes, spec_whole, NULL);
            else if (__atomic_load_n(&s_listening, __ATOMIC_ACQUIRE))
                w16_lora_feed(&s_lora_text, t->data_buffer, (size_t)t->actual_num_bytes, lora_whole, NULL);
        }
    } else {
        s_fault++;
        if (t->status != USB_TRANSFER_STATUS_ERROR && t->status != USB_TRANSFER_STATUS_OVERFLOW) {
            inflight_add(w, -1);
            return;
        }
    }
    if (is_gone(w) || usb_host_transfer_submit(t) != ESP_OK) inflight_add(w, -1);
}

static void tx_done(usb_transfer_t *t)
{
    w16_t *w = t->context;
    xSemaphoreGive(w->tx_done);
    inflight_add(w, -1);
}

/* ---- lifetime ---- */

bool ls_w16_matches(uint16_t vid, uint16_t pid) { return vid == W16_VID && pid == W16_PID; }

bool ls_w16_present(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool on = s_w16 != NULL;
    portEXIT_CRITICAL(&s_lock);
    return on;
}

static w16_t *hold(void)
{
    portENTER_CRITICAL(&s_lock);
    w16_t *w = s_w16;
    if (w) w->users++;
    portEXIT_CRITICAL(&s_lock);
    return w;
}
static void let_go(w16_t *w)
{
    portENTER_CRITICAL(&s_lock);
    w->users--;
    portEXIT_CRITICAL(&s_lock);
}
static int users(w16_t *w)
{
    portENTER_CRITICAL(&s_lock);
    const int n = w->users;
    portEXIT_CRITICAL(&s_lock);
    return n;
}

static void teardown(w16_t *w)
{
    __atomic_store_n(&w->gone, true, __ATOMIC_RELEASE);
    for (int waited = 0; waited < 4000 && (users(w) > 0 || __atomic_load_n(&w->inflight, __ATOMIC_ACQUIRE) > 0);
         waited += 50) {
        if (w->claimed) {
            usb_host_endpoint_halt(w->dev, w->in_ep);
            usb_host_endpoint_flush(w->dev, w->in_ep);
            usb_host_endpoint_halt(w->dev, w->out_ep);
            usb_host_endpoint_flush(w->dev, w->out_ep);
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    const bool idle = !users(w) && __atomic_load_n(&w->inflight, __ATOMIC_ACQUIRE) <= 0;
    if (w->claimed) {
        usb_host_endpoint_clear(w->dev, w->in_ep);
        usb_host_endpoint_clear(w->dev, w->out_ep);
        usb_host_interface_release(w->client, w->dev, w->intf);
    }
    if (idle) {
        for (int i = 0; i < N_RX; i++) if (w->rx[i]) usb_host_transfer_free(w->rx[i]);
        if (w->tx) usb_host_transfer_free(w->tx);
    } else {
        ESP_LOGE(TAG, "transfers did not drain; leaving them allocated");
    }
    if (w->dev) usb_host_device_close(w->client, w->dev);
    if (idle) {
        if (w->tx_done) vSemaphoreDelete(w->tx_done);
        free(w);
    }
}

static void w16_cleanup_task(void *arg)
{
    teardown(arg);
    ls_task_retire_self();
}

bool ls_w16_note_removed(usb_device_handle_t device)
{
    portENTER_CRITICAL(&s_lock);
    w16_t *w = s_w16 && s_w16->dev == device ? s_w16 : NULL;
    if (w) s_w16 = NULL;
    const bool setup = !w && s_setup_active && s_setup_dev == device;
    if (setup) s_setup_gone = true;
    portEXIT_CRITICAL(&s_lock);
    if (!w) return setup;
    __atomic_store_n(&w->gone, true, __ATOMIC_RELEASE);
    ESP_LOGW(TAG, "W16 removed");
    if (xTaskCreatePinnedToCoreWithCaps(w16_cleanup_task, "w16_gone", 3072, w, 4, NULL, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        ESP_LOGE(TAG, "no memory for the cleanup task");
    return true;
}

static bool send(w16_t *w, const char *text)
{
    const size_t n = strlen(text);
    if (is_gone(w) || n > 64) return false;
    memcpy(w->tx->data_buffer, text, n);
    w->tx->num_bytes = (int)n;
    xSemaphoreTake(w->tx_done, 0);
    inflight_add(w, 1);
    if (usb_host_transfer_submit(w->tx) != ESP_OK) { inflight_add(w, -1); s_fault++; return false; }
    if (xSemaphoreTake(w->tx_done, pdMS_TO_TICKS(500)) != pdTRUE) {
        /* Not reading its port: cancel, so the transfer is ours again. */
        usb_host_endpoint_halt(w->dev, w->out_ep);
        usb_host_endpoint_flush(w->dev, w->out_ep);
        usb_host_endpoint_clear(w->dev, w->out_ep);
        xSemaphoreTake(w->tx_done, pdMS_TO_TICKS(500));
        s_fault++;
        return false;
    }
    return w->tx->status == USB_TRANSFER_STATUS_COMPLETED;
}

#if !LS_TV_RX_USB
/* Every ESP32-S3 has these USB IDs, so it is asked who it is before anything
   else is written to it: "HI node=... caps=...survey...". */
static bool answers(w16_t *w)
{
    bool yes = false;
    for (int k = 0; k < 3 && !yes && !is_gone(w); k++) {
        s_tail.n = 0;
        __atomic_store_n(&s_closing, true, __ATOMIC_RELEASE);
        send(w, "\rhello\r");
        vTaskDelay(pdMS_TO_TICKS(500));
        __atomic_store_n(&s_closing, false, __ATOMIC_RELEASE);
        vTaskDelay(pdMS_TO_TICKS(20));
        char t[sizeof(s_tail.b) + 1];
        size_t n = s_tail.n < sizeof(s_tail.b) ? s_tail.n : sizeof(s_tail.b);
        for (size_t i = 0; i < n; i++) t[i] = s_tail.b[i] ? (char)s_tail.b[i] : ' ';
        t[n] = 0;
        const char *caps = strstr(t, "caps=");
        yes = caps && strstr(caps, "survey");
    }
    return yes;
}
#endif

/* The CDC data interface: the one with a bulk endpoint each way, class 0x0A.
   (The other bulk pair on this chip is its JTAG port.) */
static bool find_data_intf(const usb_config_desc_t *cd, w16_t *w)
{
    const uint8_t *p = (const uint8_t *)cd, *end = p + cd->wTotalLength;
    bool data = false;
    for (; p + 2 <= end && p[0] >= 2 && p + p[0] <= end; p += p[0]) {
        if (p[1] == USB_B_DESCRIPTOR_TYPE_INTERFACE && p[0] >= 9) {
            if (w->in_ep && w->out_ep) return true;
            data = p[5] == 0x0A;
            if (data) { w->intf = p[2]; w->in_ep = w->out_ep = 0; }
        } else if (data && p[1] == USB_B_DESCRIPTOR_TYPE_ENDPOINT && p[0] >= 7 && (p[3] & 3) == 2) {
            if (p[2] & 0x80) w->in_ep = p[2]; else w->out_ep = p[2];
        }
    }
    return w->in_ep && w->out_ep;
}

typedef struct { uint8_t addr; usb_host_client_handle_t client; } setup_arg_t;

static void w16_setup_task(void *arg)
{
    const setup_arg_t a = *(setup_arg_t *)arg;
    free(arg);
    bool published = false;
    esp_err_t e = ESP_ERR_NO_MEM;
    w16_t *w = calloc(1, sizeof(*w));
    if (!w || !(w->tx_done = xSemaphoreCreateBinary())) goto out;
    w->client = a.client;
    if ((e = usb_host_device_open(a.client, a.addr, &w->dev)) != ESP_OK) { w->dev = NULL; goto out; }
    portENTER_CRITICAL(&s_lock);
    s_setup_dev = w->dev;
    portEXIT_CRITICAL(&s_lock);
    const usb_device_desc_t *dd = NULL;          /* another device may have its address by now */
    if ((e = usb_host_get_device_descriptor(w->dev, &dd)) != ESP_OK) goto out;
    if (!dd || dd->idVendor != W16_VID || dd->idProduct != W16_PID) { e = ESP_ERR_NOT_FOUND; goto out; }
    const usb_config_desc_t *cd = NULL;
    if ((e = usb_host_get_active_config_descriptor(w->dev, &cd)) != ESP_OK) goto out;
    if (!cd || !find_data_intf(cd, w)) { e = ESP_ERR_NOT_SUPPORTED; goto out; }
    if ((e = usb_host_interface_claim(w->client, w->dev, w->intf, 0)) != ESP_OK) goto out;
    w->claimed = true;
    for (int i = 0; i <= N_RX; i++) {
        usb_transfer_t **t = i < N_RX ? &w->rx[i] : &w->tx;
        if ((e = usb_host_transfer_alloc(i < N_RX ? RX_BYTES : 64, 0, t)) != ESP_OK) goto out;
        (*t)->device_handle = w->dev;
        (*t)->bEndpointAddress = i < N_RX ? w->in_ep : w->out_ep;
        (*t)->callback = i < N_RX ? rx_done : tx_done;
        (*t)->context = w;
        (*t)->num_bytes = i < N_RX ? RX_BYTES : 0;
    }
    /* Reading from here on, session or not: a full port stalls the W16. */
    for (int i = 0; i < N_RX && e == ESP_OK; i++) {
        inflight_add(w, 1);
        if ((e = usb_host_transfer_submit(w->rx[i])) != ESP_OK) inflight_add(w, -1);
    }
    if (e != ESP_OK) goto out;
#if !LS_TV_RX_USB
    if (!answers(w)) { e = ESP_ERR_NOT_SUPPORTED; goto out; }
#endif
    portENTER_CRITICAL(&s_lock);
    published = !s_setup_gone && !s_w16;
    if (published) s_w16 = w;
    portEXIT_CRITICAL(&s_lock);
    if (!published) { e = ESP_ERR_INVALID_STATE; goto out; }
    ESP_LOGI(TAG, "W16 on USB: interface %u in 0x%02x out 0x%02x", w->intf, w->in_ep, w->out_ep);
out:
    if (!published) {
        ESP_LOGW(TAG, "W16 setup failed: %s", esp_err_to_name(e));
        if (w && w->dev) teardown(w);
        else if (w) { if (w->tx_done) vSemaphoreDelete(w->tx_done); free(w); }
    }
    portENTER_CRITICAL(&s_lock);
    s_setup_dev = NULL;
    s_setup_active = s_setup_gone = false;
    portEXIT_CRITICAL(&s_lock);
    ls_task_retire_self();
}

void ls_w16_probe_async(uint8_t dev_addr, usb_host_client_handle_t client)
{
    portENTER_CRITICAL(&s_lock);
    const bool busy = s_setup_active || s_w16;
    if (!busy) s_setup_active = true;
    portEXIT_CRITICAL(&s_lock);
    if (busy) { ESP_LOGW(TAG, "one W16 at a time; ignoring addr %u", dev_addr); return; }
    setup_arg_t *a = malloc(sizeof(*a));
    if (a) *a = (setup_arg_t){ .addr = dev_addr, .client = client };
    if (!a || xTaskCreatePinnedToCoreWithCaps(w16_setup_task, "w16_setup", 4096, a, 4, NULL, 1,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "setup task create failed");
        free(a);
        portENTER_CRITICAL(&s_lock);
        s_setup_active = false;
        portEXIT_CRITICAL(&s_lock);
    }
}

/* ---- the session ---- */

static bool stop_wanted(w16_t *w) { return (s_spec_turn ? s_spec_quit : s_quit) || is_gone(w); }

static void nap(w16_t *w, int ms)
{
    for (; ms > 0 && !stop_wanted(w); ms -= 20) vTaskDelay(pdMS_TO_TICKS(20));
}

/* Ends whatever `laketv` was left running and waits for a quiet port. On the
   way out a stop is already wanted, so only an unplugged W16 cuts it short:
   without that wait its closing count was never read. */
static char s_says[128];
static void hush(w16_t *w)
{
    const bool leaving = s_quit;
    s_tail.n = 0;
    __atomic_store_n(&s_closing, true, __ATOMIC_RELEASE);
    send(w, "x");
    const int64_t until = esp_timer_get_time() + 3000000;
    __atomic_store_n(&s_rx_us, esp_timer_get_time(), __ATOMIC_RELEASE);
    while (!(leaving ? is_gone(w) : stop_wanted(w)) && esp_timer_get_time() < until &&
           esp_timer_get_time() - __atomic_load_n(&s_rx_us, __ATOMIC_ACQUIRE) < 250000)
        vTaskDelay(pdMS_TO_TICKS(20));
    __atomic_store_n(&s_closing, false, __ATOMIC_RELEASE);
    char line[128];
    if (w16_tail_line(&s_tail, line, sizeof(line))) {
        strlcpy(s_says, line, sizeof(s_says));
#if LS_TV_RX_USB
        s_air.broken = w16_tail_count(line, "bad=");
#endif
    }
}

#if LS_TV_RX_USB
/* Nothing heard: how strong the channel is, half a second of the W16's own
   level reads at the station's frequency. */
static void look(w16_t *w)
{
    hush(w);
    if (stop_wanted(w)) return;
    memset(&s_level, 0, sizeof(s_level));
    __atomic_store_n(&s_looking, true, __ATOMIC_RELEASE);
    if (send(w, "\rtune 915000000\r")) {
        nap(w, 200);
        const int64_t until = esp_timer_get_time() + 1500000;
        if (send(w, "agcrssi 16 30\r"))
            while (!stop_wanted(w) && !__atomic_load_n(&s_level.done, __ATOMIC_ACQUIRE) && esp_timer_get_time() < until)
                vTaskDelay(pdMS_TO_TICKS(20));
    }
    __atomic_store_n(&s_looking, false, __ATOMIC_RELEASE);
    vTaskDelay(pdMS_TO_TICKS(20));       /* a read in the callback is over */
    if (!s_level.count) return;
    s_air.lo_dbm = (int16_t)(s_level.lo / 2);
    s_air.hi_dbm = (int16_t)(s_level.hi / 2);
    s_air.mean_dbm = (int16_t)(s_level.sum / s_level.count / 2);
    s_air.serial++;
}

static void session(w16_t *w)
{
    hush(w);
    if (stop_wanted(w)) return;
    w16_stream_reset(&s_stream);
    const unsigned before = s_count;
    __atomic_store_n(&s_listen, true, __ATOMIC_RELEASE);
    int64_t now = esp_timer_get_time(), beat = now + BEAT_US;
    bool quiet_air = false;
    const int64_t answer = now + 4000000;
    bool ok = send(w, "\rlaketv 0\r");
    while (ok && !stop_wanted(w) && !s_stream.ready && !s_stream.failed && esp_timer_get_time() < answer)
        vTaskDelay(pdMS_TO_TICKS(20));
    ok = ok && s_stream.ready;
    if (!ok && !stop_wanted(w))
        ESP_LOGW(TAG, "W16 did not start LAKE TV (%s)", s_stream.failed ? "busy or its radio refused" : "no answer");
    __atomic_store_n(&s_pkt_us, esp_timer_get_time(), __ATOMIC_RELEASE);
    while (ok && !stop_wanted(w)) {
        vTaskDelay(pdMS_TO_TICKS(20));
        now = esp_timer_get_time();
        if (s_scan.active && now >= s_scan.deadline) scan_end();
        if (s_stream.ended || s_stream.failed) break;
        if (now - __atomic_load_n(&s_pkt_us, __ATOMIC_ACQUIRE) > (s_count != before ? LOST_US : FIRST_US)) {
            quiet_air = s_count == before;
            break;
        }
        if (now >= beat) { beat = now + BEAT_US; if (!send(w, "k")) break; }
    }
    __atomic_store_n(&s_listen, false, __ATOMIC_RELEASE);
    s_bad += s_stream.bad;
    if (is_gone(w)) return;
    if (s_quit) hush(w);
    else if (!ok) { send(w, "\rstop\r"); nap(w, 1500); }   /* a survey or watch left running */
    else if (quiet_air) look(w);
}

/* While TV plays the board is TV's, as with a built-in receiver. */
#pragma weak ls_tm_quiet
#pragma weak ble_link_quiet
void ls_tm_quiet(bool on);
void ble_link_quiet(bool on);
static void quiet(bool on)
{
    if (ls_tm_quiet) ls_tm_quiet(on);
    if (ble_link_quiet) ble_link_quiet(on);
}

static void w16_session_task(void *arg)
{
    (void)arg;
    bool mine = false;
    while (!s_quit && !(mine = xSemaphoreTake(s_turn, pdMS_TO_TICKS(20)) == pdTRUE)) s_spec_quit = true;
    quiet(true);
    while (!s_quit) {
        w16_t *w = hold();
        if (!w) {                                /* unplugged: it carries on when it is back */
            if (s_scan.active) scan_end();
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        session(w);
        let_go(w);
        if (!s_quit) s_restarts++;
    }
    s_scan.active = false;
    quiet(false);
    if (mine) xSemaphoreGive(s_turn);
    tv_running = false;
    ls_task_retire_self();
}

#endif

/* ---- the spectrum's session ---- */

/* After a stop is wanted, so without hush(): the job ends, the port is quiet. */
static void survey_end(w16_t *w)
{
    send(w, "\rstop\r");
    const int64_t until = esp_timer_get_time() + 1500000;
    __atomic_store_n(&s_rx_us, esp_timer_get_time(), __ATOMIC_RELEASE);
    while (!is_gone(w) && esp_timer_get_time() < until && esp_timer_get_time() - __atomic_load_n(&s_rx_us, __ATOMIC_ACQUIRE) < 120000)
        vTaskDelay(pdMS_TO_TICKS(10));
}

static bool fresh_ask(int64_t at) { return at && esp_timer_get_time() - at < 2000000; }

static void survey(w16_t *w)
{
    hush(w);
    while (!stop_wanted(w)) {
        const uint32_t lo = s_spec_lo, hi = s_spec_hi, span = hi - lo;
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "\rsurvey %lu.%03lu %lu.%03lu k=%u pb=%u\r", (unsigned long)(lo / 1000000), (unsigned long)(lo / 1000 % 1000),
                 (unsigned long)(hi / 1000000), (unsigned long)(hi / 1000 % 1000), w16_spec_k(span), w16_spec_pb(span));
        memset(&s_spec_text, 0, sizeof(s_spec_text));
        s_spec_row_us = 0;
        __atomic_store_n(&s_surveying, true, __ATOMIC_RELEASE);
        int64_t since = esp_timer_get_time();
        const bool ok = send(w, cmd);
        /* twice the time a pass should take; one that never comes is asked for again */
        const int64_t patience = 2500000 + (int64_t)w16_spec_pass_ms(span) * 2000;
        while (ok && !stop_wanted(w) && lo == s_spec_lo && hi == s_spec_hi) {
            vTaskDelay(pdMS_TO_TICKS(20));
            const int64_t now = esp_timer_get_time(), row = s_spec_row_us;
            if (row) { s_spec_state = W16_SPEC_RUNNING; since = row; }
            if (now - since > patience) {
                s_spec_state = W16_SPEC_NO_ANSWER;
                ESP_LOGW(TAG, "no survey from the W16; it said: %.100s", s_spec_text.said);
                break;
            }
            if (!fresh_ask(s_spec_asked_us)) break;
        }
        __atomic_store_n(&s_surveying, false, __ATOMIC_RELEASE);
        if (!fresh_ask(s_spec_asked_us)) break;
        if (!ok) nap(w, 500);
    }
    if (!is_gone(w)) survey_end(w);
}

/* `mesh` with MESH's own settings, until it stops asking, retunes, or a
   survey or LAKE TV wants the W16. Its `tx` is never written. */
static void listen_lora(w16_t *w)
{
    const uint32_t gen = s_lora_gen;
    const ls_lora_cfg_t c = s_lora_cfg;
    char cmd[64];
    s_spec_state = W16_SPEC_STARTING;
    hush(w);
    snprintf(cmd, sizeof(cmd), "\rmesh MC %lu.%06lu sf=%u bw=%s cr=%u sync=%02X pre=%u\r", (unsigned long)(c.freq_hz / 1000000),
             (unsigned long)(c.freq_hz % 1000000), c.sf, c.bw_hz < 100000 ? "62.5" : c.bw_hz < 200000 ? "125" : c.bw_hz < 400000 ? "250" : "500",
             c.cr, c.sync_word, c.preamble);
    memset(&s_lora_text, 0, sizeof(s_lora_text));
    __atomic_store_n(&s_listening, true, __ATOMIC_RELEASE);
    bool ok = send(w, cmd);
    const int64_t sent = esp_timer_get_time();
    while (ok && !stop_wanted(w) && s_lora_on && gen == s_lora_gen && fresh_ask(s_lora_asked_us) && !fresh_ask(s_spec_asked_us)) {
        vTaskDelay(pdMS_TO_TICKS(20));
        if (!s_lora_text.on_air && esp_timer_get_time() - sent > 2500000) ok = false;
    }
    __atomic_store_n(&s_listening, false, __ATOMIC_RELEASE);
    s_lora_text.on_air = false; /* mod-lint: ok a flag, no callback */
    if (is_gone(w)) return;
    survey_end(w);
    if (!ok) nap(w, 1000);
}

static void w16_spec_task(void *arg)
{
    (void)arg;
    bool mine = false;
    while (!s_spec_quit && !(mine = xSemaphoreTake(s_turn, pdMS_TO_TICKS(20)) == pdTRUE)) { }
    if (mine) {
        s_spec_turn = true;
        while (!s_spec_quit) {
            w16_t *w = hold();
            if (w) {
                if (fresh_ask(s_spec_asked_us)) survey(w);
                else if (s_lora_on && fresh_ask(s_lora_asked_us)) listen_lora(w);
                let_go(w);
            }
            else { s_spec_state = W16_SPEC_NO_W16; vTaskDelay(pdMS_TO_TICKS(100)); }
            if (!fresh_ask(s_spec_asked_us) && !(s_lora_on && fresh_ask(s_lora_asked_us))) s_spec_quit = true;
        }
        s_spec_turn = false;
        xSemaphoreGive(s_turn);
    }
    s_spec_state = W16_SPEC_OFF;
    __atomic_store_n(&s_spec_run, false, __ATOMIC_RELEASE);
    ls_task_retire_self();
}

/* Made by the heap: a module's own statics are in PSRAM, where a lock may not be. */
static bool turn_init(void) { if (!s_turn) s_turn = xSemaphoreCreateMutex(); return s_turn != NULL; }

static w16_spec_state_t session_wake(void)
{
    portENTER_CRITICAL(&s_lock);                 /* a survey and MESH may ask at once */
    const bool up = s_spec_run;
    s_spec_run = true;
    portEXIT_CRITICAL(&s_lock);
    if (up) return s_spec_quit || s_listening ? W16_SPEC_STARTING : s_spec_state;
    if (!turn_init()) { s_spec_run = false; return W16_SPEC_OFF; }
    s_spec_quit = false;
    s_spec_state = W16_SPEC_STARTING;
    if (xTaskCreatePinnedToCoreWithCaps(w16_spec_task, "w16spec", 4096, NULL, 4, NULL, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_spec_run = false;
        return W16_SPEC_OFF;
    }
    return W16_SPEC_STARTING;
}

w16_spec_state_t ls_w16_spec_ask(uint32_t lo, uint32_t hi)
{
    if (!ls_w16_present()) return W16_SPEC_NO_W16;
    if (hi < lo + W16_SPEC_MIN_HZ || hi - lo > W16_SPEC_MAX_HZ) return W16_SPEC_OFF;
    if (tv_running) return W16_SPEC_WAIT_TV;
    s_spec_lo = lo;
    s_spec_hi = hi;
    s_spec_asked_us = esp_timer_get_time();
    return session_wake();
}
void ls_w16_spec_stop(void) { s_spec_asked_us = 0; }
bool ls_w16_spec_read(w16_spec_row_t *out, uint32_t last)
{
    portENTER_CRITICAL(&s_lock);
    const bool fresh = s_spec_row.serial && s_spec_row.serial != last && s_spec_row.lo_hz / 1000 == s_spec_lo / 1000 && s_spec_row.hi_hz / 1000 == s_spec_hi / 1000;
    if (fresh) *out = s_spec_row;
    portEXIT_CRITICAL(&s_lock);
    return fresh;
}

/* ---- MESH's radio (w16_lora.h) ---- */

static esp_err_t lora_configure(const ls_lora_cfg_t *c)
{
    if (!c || !ls_w16_present()) return ESP_ERR_NOT_FOUND;
    if (!s_lora_on || memcmp(&s_lora_cfg, c, sizeof(*c))) { s_lora_cfg = *c; s_lora_gen++; }
    s_lora_on = true;
    return ESP_OK;
}
static const ls_lora_cfg_t *lora_cfg(void) { return s_lora_on ? &s_lora_cfg : NULL; }
/* Called while MESH runs; LAKE TV or a survey may have the W16 meanwhile. */
static bool lora_ask(void)
{
    if (!s_lora_on || !ls_w16_present()) return false;
    s_lora_asked_us = esp_timer_get_time();
    if (!tv_running && !s_spec_run) (void)session_wake();
    return s_listening && s_lora_text.on_air;
}
static esp_err_t lora_receive(void) { return s_lora_on && ls_w16_present() ? (void)lora_ask(), ESP_OK : ESP_ERR_NOT_FOUND; }
static bool lora_receiving(void) { return s_listening && s_lora_text.on_air; }
static esp_err_t lora_send(const uint8_t *d, size_t n) { (void)d; (void)n; return ESP_ERR_NOT_SUPPORTED; }
static int lora_poll(uint8_t *buf, size_t max, float *rssi, float *snr)
{
    lora_ask();
    int n = 0;
    portENTER_CRITICAL(&s_lock);
    if (s_lora_out != s_lora_in) {
        const w16_lora_pkt_t *p = &s_lora_ring[s_lora_out % LORA_RING];
        if (p->len <= max) { n = p->len; memcpy(buf, p->data, p->len); if (rssi) *rssi = p->rssi; if (snr) *snr = p->snr; }
        s_lora_out++;
    }
    portEXIT_CRITICAL(&s_lock);
    return n;
}
static esp_err_t lora_rssi(float *dbm) { (void)dbm; return ESP_ERR_NOT_SUPPORTED; }
static uint32_t lora_airtime(int len)
{
    const ls_lora_cfg_t *c = &s_lora_cfg;
    if (!c->bw_hz || !c->sf) return 0;
    const float sym = (float)(1u << c->sf) * 1000.0f / (float)c->bw_hz;
    const int de = sym > 16.0f ? 2 : 0, bits = 8 * len - 4 * c->sf + 44;
    const int n = 8 + (bits > 0 ? (bits + 4 * (c->sf - de) - 1) / (4 * (c->sf - de)) * c->cr : 0);
    return (uint32_t)(((float)(c->preamble + n) + 4.25f) * sym);
}
static esp_err_t lora_park(void) { s_lora_on = false; s_lora_asked_us = 0; s_lora_out = s_lora_in; return ESP_OK; }
static const char *lora_name(void) { return "W16"; }
static bool lora_yes(void) { return true; }
static bool lora_no(void) { return false; }
static int lora_peek(void) { return -1; }

const ls_radio_lora_t *ls_w16_lora(void)
{
    static const ls_radio_lora_t T = {
        .configure = lora_configure, .cfg = lora_cfg, .receive = lora_receive, .is_receiving = lora_receiving,
        .is_transmitting = lora_no, .send = lora_send, .send_done = lora_yes, .poll = lora_poll, .rssi_inst = lora_rssi,
        .airtime_ms = lora_airtime, .park = lora_park, .present = ls_w16_present, .chip_name = lora_name,
        .fsk_active = lora_no, .modes_active = lora_no, .ook_active = lora_no, .scanning = lora_no, .rx_peek = lora_peek,
    };
    /* kept while MESH runs on it, even unplugged */
    return s_lora_on || (ls_w16_present() && (!LS_TV_RX_USB || !ls_lora_present())) ? &T : NULL;
}

ls_w16_job_t ls_w16_job(void)
{
    return !ls_w16_present() ? W16_JOB_NONE : s_surveying ? W16_JOB_SWEEP : s_listening && s_lora_text.on_air ? W16_JOB_MESH : W16_JOB_READY;
}

#if LS_TV_RX_USB
esp_err_t tv_rx_begin(uint32_t hz, bool high)
{
    (void)hz;                                    /* the W16 has the one frequency */
    if (tv_running) return ESP_ERR_INVALID_STATE;
    if (high) return ESP_ERR_NOT_SUPPORTED;
    if (!ls_w16_present()) return ESP_ERR_NOT_FOUND;
    if (!tvq) tvq = ls_mem_plain(heap_caps_calloc(TVQ, sizeof(*tvq), MALLOC_CAP_SPIRAM));
    if (!tvq) return ESP_ERR_NO_MEM;
    tv_head = tv_tail = tv_drop = 0;
    s_count = s_first = s_last = s_bad = s_fault = s_restarts = s_gap = s_outages = 0;
    s_epoch = s_band_packets = s_band_start = s_band_last = 0;
    s_t0 = s_t1 = 0;
    memset(&s_air, 0, sizeof(s_air));
    if (!turn_init()) return ESP_ERR_NO_MEM;
    s_spec_quit = true;                          /* the survey gives the W16 back */
    s_quit = false;
    tv_running = true;
    if (xTaskCreatePinnedToCoreWithCaps(w16_session_task, "w16tv", 4096, NULL, 6, NULL, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        tv_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t tv_rx_end(void)
{
    s_quit = true;
    const int64_t deadline = esp_timer_get_time() + 4500000;
    while (tv_running) {
        if (esp_timer_get_time() >= deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    return ESP_OK;
}

void tv_rx_counts(tv_rx_counts_t *o)
{
    *o = (tv_rx_counts_t){ .freq_hz = W16_HZ, .rate_bps = W16_BPS, .retunes = s_restarts, .epoch = s_epoch,
        .band_packets = s_band_packets, .band_start = s_band_start, .band_last = s_band_last,
        .count = s_count, .first = s_first, .last = s_last, .bad = s_bad + s_stream.bad, .fault = s_fault,
        .peak = DB_UNKNOWN, .sum = (long long)s_count * DB_UNKNOWN, .span_us = s_t1 - s_t0,
        .sync_gap = s_gap, .sync_outages = s_outages, .air = s_air };
}

void tv_rx_wake_report(void)
{
    printf("TVLAB w16 present %d ready %d buffered %u\n", ls_w16_present(), s_stream.ready, (unsigned)s_stream.len);
}

extern int tv_console(int argc, char **argv);
#endif
/* `tv w16 hello|status|stats|survey ...|stop|laketv 1|tune HZ|agcrssi N MS`:
   what the W16 itself answers. `last` is its own count of good and broken
   packets from the LAKE TV run before.
   Only commands that listen; LAKE TV and the spectrum have to be closed. */
int ls_w16_say(int argc, char **argv)
{
    static const char *const OK[] = { "hello", "status", "stats", "survey", "stop", "laketv", "tune", "agcrssi" };
    if (argc < 1) { printf("a W16 command, or last\n"); return 1; }
    if (!strcmp(argv[0], "last")) { printf("the W16 counted: %s\n", s_says[0] ? s_says : "nothing yet"); return 0; }
    char cmd[60] = "\r";
    bool may = false;
    for (unsigned i = 0; i < sizeof(OK) / sizeof(OK[0]); i++) may |= !strcmp(argv[0], OK[i]);
    if (!may) { printf("tv w16 hello|status|stats|last|survey LO HI|laketv S|tune HZ|agcrssi N MS|stop\n"); return 1; }
    for (int i = 0; i < argc; i++) { strlcat(cmd, argv[i], sizeof(cmd) - 2); strlcat(cmd, i + 1 < argc ? " " : "\r", sizeof(cmd)); }
    if (!turn_init() || tv_running || xSemaphoreTake(s_turn, 0) != pdTRUE) { printf("the W16 is in use\n"); return 1; }
    w16_t *w = hold();
    if (w) {
        for (int k = 0; k < 6; k++) {
            s_tail.n = 0;
            __atomic_store_n(&s_closing, true, __ATOMIC_RELEASE);
            if (!k) send(w, cmd);
            vTaskDelay(pdMS_TO_TICKS(400));
            __atomic_store_n(&s_closing, false, __ATOMIC_RELEASE);
            vTaskDelay(pdMS_TO_TICKS(20));
            for (size_t i = 0; i < s_tail.n; i++) putchar(s_tail.b[i] == '\n' || (s_tail.b[i] >= ' ' && s_tail.b[i] < 127) ? s_tail.b[i] : '.');
        }
        printf("\n");
        survey_end(w);
        let_go(w);
    } else printf("no W16\n");
    xSemaphoreGive(s_turn);
    return 0;
}
#if LS_TV_RX_USB
static int cmd_tv(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "w16")) return ls_w16_say(argc - 2, argv + 2);
    char *v[8] = { "lora", "tv" };
    int n = 2;
    for (int i = 1; i < argc && n < 8; i++) v[n++] = argv[i];
    return tv_console(n, v);
}
void ls_w16_register_console(void)
{
    static const esp_console_cmd_t c = { .command = "tv",
        .help = "LAKE TV through the W16: tv start | stop | stats | link", .func = cmd_tv };
    esp_console_cmd_register(&c);
}

/* Engine set-up, as in board/lr2021_tv.inc: the drivers own DMA channels and
   interrupts. */
void *tv_hw_jpeg(void)
{
    static jpeg_decoder_handle_t h;
    jpeg_decode_engine_cfg_t e = { .timeout_ms = 60 };
    if (!h && jpeg_new_decoder_engine(&e, &h) != ESP_OK) h = NULL;
    return h;
}
void *tv_hw_ppa(void)
{
    static ppa_client_handle_t c;
    ppa_client_config_t cfg = { .oper_type = PPA_OPERATION_SRM };
    if (!c && ppa_register_client(&cfg, &c) != ESP_OK) c = NULL;
    return c;
}
esp_err_t tv_hw_jpeg_encode(const void *fmt, const uint8_t *in, uint32_t in_size,
                            uint8_t *out, uint32_t out_cap, uint32_t *out_size)
{
    jpeg_encode_engine_cfg_t cfg = { .timeout_ms = 100 };
    jpeg_encoder_handle_t enc = NULL;
    esp_err_t err = jpeg_new_encoder_engine(&cfg, &enc);
    if (err == ESP_OK) {
        err = jpeg_encoder_process(enc, fmt, in, in_size, out, out_cap, out_size);
        jpeg_del_encoder_engine(enc);
    }
    return err;
}
#endif

#endif
