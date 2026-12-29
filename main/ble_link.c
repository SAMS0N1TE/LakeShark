#include "ls_task_reap.h"
#include "display_ctl.h"
#include "ls_board_hw.h"
#include "tui/ls_lap_capture.h"
#include "tui/ls_sweep_app.h"
#include "tui/ls_rid.h"
#include "tui/ls_ble_heard.h"
#include "tui/ls_ble_ad.h"
#include "tui/ls_rt_hook.h"
#include "ble_link.h"
#include "tui/ls_lap_net_audio.h"
#include "ble_hid.h"
#include "ble_link_observer.h"
#include "ble_link_scan.h"
#include "ble_link_legacy.h"
static volatile ble_scan_mode_t s_scan_mode;
static bool s_ext_rejected;
static uint64_t s_le_features;
static volatile bool s_scan_coded;
static bool s_hid_scan_mode;
extern uint64_t ble_hs_hci_get_le_supported_feat(void); /* IDF 5.5 NimBLE startup HCI query cache. */
static volatile bool s_scanning, s_scan_connected, s_scan_failed;
static volatile bool s_quiet;   /* LAKE TV plays: no search for a head */
static bool s_c6_inhibit;
static bool s_radio_hold;               /* the coprocessor's radio records for an app */
static bool s_c6_stopped;
static int s_c6_stop_error;

#include "ls_board.h"   /**/

#include <stdio.h>
#include "esp_attr.h"
#include <ctype.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"

#include "os/os_mbuf.h"
#include "nimble/nimble_port.h"
static struct ble_npl_event s_scan_event;
static bool s_scan_event_ready;
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "nimble/nimble_opt.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#if CONFIG_LS_LAP_GATT_SERVER
#include "services/gatt/ble_svc_gatt.h"
#endif
#include "store/config/ble_store_config.h"
#include "host/ble_store.h"

#include "esp_hosted_misc.h"
#include "flipper_link.h"
/**/
#include "ls_version.h"
/**/
#include "ble_link_core.h"
#include "ble_link_host_task.h"
#include "ble_hci_rx_guard.h"
/**/
#include "nvs.h"
#include "nvs_flash.h"
#include "ls_nvs_safe.h"

/* NimBLE's EXT_ADV build routes ble_gap_disc_report through an extended
 * descriptor cast, even for legacy HCI reports. Normalize the legacy input
 * before that boundary so real legacy fallback retains addresses and data. */
#if MYNEWT_VAL(BLE_EXT_ADV)
extern void ble_gap_rx_ext_adv_report(struct ble_gap_ext_disc_desc *desc);
#endif
extern void __real_ble_gap_rx_adv_report(struct ble_gap_disc_desc *desc);
void __wrap_ble_gap_rx_adv_report(struct ble_gap_disc_desc *desc)
{
#if MYNEWT_VAL(BLE_EXT_ADV)
    struct ble_gap_ext_disc_desc ext={0};
    ext.props=BLE_HCI_ADV_LEGACY_MASK;
    if(desc->event_type==BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP)ext.props|=BLE_HCI_ADV_SCAN_RSP_MASK;
    ext.data_status=BLE_GAP_EXT_ADV_DATA_STATUS_COMPLETE;
    ext.legacy_event_type=desc->event_type;ext.addr=desc->addr;ext.rssi=desc->rssi;
    ext.data=desc->data;ext.length_data=desc->length_data;
    ble_gap_rx_ext_adv_report(&ext);
#else
    __real_ble_gap_rx_adv_report(desc);
#endif
}

static const char *TAG = "ble_link";
static EXT_RAM_BSS_ATTR ble_link_observer_t s_adverts;
static TaskHandle_t s_advert_task;
static portMUX_TYPE s_start_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_starting;
static bool observing(void);

/* Duplicate filtering is disabled: observers need repeated payloads. */
void ls_sweep_transport_stats(ls_sweep_transport_stats_t *out)
{
    memset(out, 0, sizeof(*out));out->available=true;
    out->adverts_in=__atomic_load_n(&s_adverts.received,__ATOMIC_RELAXED);
    out->dispatched=__atomic_load_n(&s_adverts.dispatched,__ATOMIC_RELAXED);
    out->ring_drops=__atomic_load_n(&s_adverts.dropped,__ATOMIC_RELAXED);
    out->ring_overflow=__atomic_load_n(&s_adverts.overflow,__ATOMIC_RELAXED);
    out->invalid_reports=__atomic_load_n(&s_adverts.invalid,__ATOMIC_RELAXED);
    uint32_t r=__atomic_load_n(&s_adverts.read,__ATOMIC_ACQUIRE);
    uint32_t w=__atomic_load_n(&s_adverts.write,__ATOMIC_ACQUIRE);
    out->ring_size=w-r>BLE_LINK_AD_DEPTH?BLE_LINK_AD_DEPTH:w-r;
    out->ring_capacity=BLE_LINK_AD_DEPTH;
    out->coded_phy=s_scan_coded;out->scanning=s_scanning;out->while_connected=s_scanning && s_scan_connected;
    if(s_scan_mode!=BLE_SCAN_OFF) {
        out->scan_interval_units=s_scan_mode==BLE_SCAN_OBSERVER?BLE_LINK_OBSERVER_INTERVAL:BLE_LINK_HEAD_INTERVAL;
        out->scan_window_units=s_scan_mode==BLE_SCAN_OBSERVER?BLE_LINK_OBSERVER_WINDOW:BLE_LINK_HEAD_WINDOW;
        if(s_scan_coded)out->scan_window_units/=2;
    }
    out->ring_high_water=__atomic_load_n(&s_adverts.high_water,__ATOMIC_RELAXED);
}

static void sweep_advert(const ble_link_advert_t *a, void *ctx)
{
    (void)ctx;
    ls_sweep_ble(a->addr, a->addr_type, a->rssi, a->data, a->len, a->seen_us);
}

static void rid_advert(const ble_link_advert_t *a, void *ctx)
{
    (void)ctx;
    ls_rid_advert(a->addr, a->addr_type, a->rssi, a->data, a->len, a->seen_us);
}

static void heard_advert(const ble_link_advert_t *a, void *ctx)
{
    (void)ctx;
    /* NimBLE's parser owns shared UUID arrays and is host-task-only.
     * This worker borrows only bytes owned by the ring; callees copy names.
     * A malformed AD still counts as a heard device, with no name. */
    size_t name_len;
    const uint8_t *name = ls_ble_ad_name(a->data, a->len, &name_len);
    ls_lap_ble_advert_push(a->addr,a->addr_type,a->rssi,a->scan_response,a->data,a->len,a->seen_us/1000);
    ls_ble_heard_note(a->addr, (const char *)name, name_len, a->rssi, a->seen_us);
    ls_ble_heard_note_ad(a->addr, a->data, a->len);
    ls_ble_heard_note_type(a->addr, a->addr_type);
    if (ls_rt_hook.advert) ls_rt_hook.advert(a->addr, a->addr_type, a->rssi, a->data, a->len, a->seen_us);
}

static void start_scan(void);
static bool worker_ends(TaskHandle_t *self, bool head, int64_t *off_since);

static void advert_task(void *arg)
{
    (void)arg;
    int64_t off_since = 0;
    for (unsigned turn = 0; !worker_ends(&s_advert_task, false, &off_since); turn++) {
        ble_link_observer_dispatch(&s_adverts, BLE_LINK_AD_DEPTH);
        ble_hid_console_pump();
        /* Discovery that stopped or did not start: with a head ble_tel sees to it. */
        if (turn % 10 == 0 && observing()) start_scan();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ls_task_retire_self();
}

static bool advert_worker_start(void)
{
    if (s_advert_task) return true;
    ble_link_observer_subscribe(&s_adverts, sweep_advert, NULL);
    ble_link_observer_subscribe(&s_adverts, rid_advert, NULL);
    ble_link_observer_subscribe(&s_adverts, heard_advert, NULL);
#if CONFIG_LS_RAM_BUDGET
    /* Dispatch only: SWEEP/RID/SEEN update RAM/queues; HID pump prints.
     * Nothing here touches FAT, flash or NVS (the Wi-Fi/BLE survey that
     * wrote SD from this task moved to the WIFI SURVEY app). Keep 4096 B;
     * re-audit before adding a callback that does storage. */
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
#else
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
#endif
    return xTaskCreateWithCaps(advert_task, "ble_adverts", 4096, NULL, 3,
        &s_advert_task, caps) == pdPASS;
}
static uint32_t s_heap_max_us, s_snapshot_max_us, s_write_max_us;

static void perf_max(uint32_t *value, int64_t started)
{
    uint32_t elapsed = (uint32_t)(esp_timer_get_time() - started);
    uint32_t old = __atomic_load_n(value, __ATOMIC_RELAXED);
    while (elapsed > old && !__atomic_compare_exchange_n(value, &old, elapsed,
            false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

void ble_link_perf_stats(uint32_t *heap, uint32_t *snapshot, uint32_t *write)
{
    *heap = __atomic_load_n(&s_heap_max_us, __ATOMIC_RELAXED);
    *snapshot = __atomic_load_n(&s_snapshot_max_us, __ATOMIC_RELAXED);
    *write = __atomic_load_n(&s_write_max_us, __ATOMIC_RELAXED);
}

#define BLE_TX_ALLOC_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT)

#define BLE_TX_HDR_BYTES 16

#define BLE_TX_ALIGN_SLACK 64

/* Was 512, which made this guard - not the heap - the thing that stopped telemetry. */

#define BLE_TX_DMA_MARGIN 128

void ble_store_config_init(void);

static const ble_uuid128_t SVC_SERIAL = BLE_UUID128_INIT(
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4b,
    0x52, 0x41, 0x48, 0x53, 0x45, 0x4b, 0x41, 0x4c);

static const ble_uuid128_t CHR_RX = BLE_UUID128_INIT(
    0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4b,
    0x52, 0x41, 0x48, 0x53, 0x45, 0x4b, 0x41, 0x4c);

static const ble_uuid128_t CHR_TX = BLE_UUID128_INIT(
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4b,
    0x52, 0x41, 0x48, 0x53, 0x45, 0x4b, 0x41, 0x4c);

/* The 16-bit id the head puts in its ADVERTISEMENT.

   SVC_SERIAL above is the 128-bit UUID of the GATT service, which is what
   the head SERVES - it is not what it advertises. A 128-bit UUID costs 18
   of the 31 bytes in an ADV_IND packet, so ls_ble_profile.c advertises the
   16-bit 0x18FF instead (`config->adv_service.Service_UUID_16`), exactly as
   ZeroMesh does. Change one and this must change with it. */
#define LS_HEAD_ADV_UUID16 0x18FF

/* What the Flipper advertises when our app is NOT holding the radio:
   ble_profile_serial's 0x3080 | hw_colour, so 0x3080..0x3083. Recognised
   only so the log can name it. */
#define FLIPPER_STOCK_ADV_UUID16_BASE 0x3080
#define FLIPPER_STOCK_ADV_UUID16_MASK 0xfffc

/* BLE_LINE_MAX, RECONNECT_BACKOFF_*, BLE_MIN_PAYLOAD and the
   CONN_ITVL/TIMEOUT figures moved to ble_link_core.h so the bench sees the
   same numbers this code does. */
#define BLE_LINE_MAX BLE_LINK_LINE_MAX

/**/
#define REPLY_MAX 384
/**/
#define TEL_MAX   576

#define NO_SVC_BACKOFF_S 8

/**/
#define CMD_Q_DEPTH 8

typedef struct {
    char line[BLE_LINE_MAX];
} ble_cmd_t;

static volatile ble_link_state_t s_state = BLE_LINK_OFF;
static volatile bool s_run     = false;
static volatile bool s_verbose = false;

static uint16_t s_conn    = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_rx_hnd  = 0;
static uint16_t s_tx_hnd  = 0;
static uint16_t s_tx_cccd = 0;
 static bool     s_rx_no_rsp = true;
static bool     s_tx_indicate = false;

static char s_name_filter[24] = "";
/* When a Flipper on its stock profile was last heard, so `ble`
   can say why nothing is connected. 0 = never. */
static int64_t s_stock_head_seen_us = 0;
static char s_peer_name[32]   = "";
static char s_peer_addr[20]   = "";
static ble_addr_t s_peer_id;

/* Pinned peer, so two boards do not race for one Flipper.  Loaded
   from NVS at ble_link_start(), rewritten only by ble_link_pin_peer() and
   ble_link_unpin_peer().  Passed to ble_link_scan_decide() on every adv. */
#define NVS_BLE_NS   "lakeshark"
#define NVS_BLE_PIN  "ble_pin"
static ble_link_peer_addr_t s_pinned = { .valid = 0 };

static uint32_t s_rx_lines = 0, s_tx_frames = 0, s_drops = 0;
static int      s_tel_hz   = 5;

static volatile bool s_tel_allowed = false;

static volatile bool     s_pk_wait = false;
static uint16_t          s_pk_conn = BLE_HS_CONN_HANDLE_NONE;

static volatile bool     s_pk_early_valid = false;
static volatile uint32_t s_pk_early = 0;

static bool     s_pair_failed  = false;
/**/
static int      s_last_enc_status = 0;
static volatile int64_t s_rescan_at_us = 0;

static bool     s_disc_started = false;

static bool s_passive;
static bool s_sdk_peripheral;
static volatile bool s_disconnect_requested, s_cancel_connect_requested;
static bool     s_stack_up     = false;
static bool observing(void) { return s_run && s_passive; }

/* Frame reassembly lives in ble_link_core so the bench can drive it. */
static ble_link_rx_t s_rx = { .pos = 0, .lines = 0, .drops = 0 };
static uint32_t      s_rx_drops_last = 0;

static TaskHandle_t s_tel_task = NULL;

/**/
static QueueHandle_t s_cmd_q    = NULL;
static TaskHandle_t  s_cmd_task = NULL;

/**/
static volatile uint16_t s_mtu = 0;

/**/
static uint32_t s_backoff_ms = BLE_LINK_RECONNECT_BACKOFF_MS;

/**/
static uint16_t s_svc_start = 0, s_svc_end = 0;
static uint32_t s_notify_foreign = 0;

/**/
static uint32_t s_notify_rx = 0;
static uint32_t s_notify_bytes = 0;

static int  gap_event(struct ble_gap_event *event, void *arg);
static void start_scan(void);
/* introduced pinned_load_nvs after ble_link_start(), and
   -Wimplicit-function-declaration is a hard error under IDF, so the p4-nano
   build refused it as soon as anything else in this file changed.  Forward
   declare here; the definition still lives with pinned_save_nvs. */
static void pinned_load_nvs(void);

const char *ble_link_state_name(void)
{
    return ble_link_state_name_of(s_state);
}

ble_link_state_t ble_link_state(void) { return s_state; }

void ble_link_set_name_filter(const char *s)
{
    strlcpy(s_name_filter, s ? s : "", sizeof(s_name_filter));
}

/**/
bool ble_link_stock_head_seen(void)
{
    if (s_stock_head_seen_us == 0) return false;
    return (esp_timer_get_time() - s_stock_head_seen_us) < 120000000;
}

void ble_link_get_name_filter(char *out, size_t len)
{
    if (out) strlcpy(out, s_name_filter, len);
}

void ble_link_peer(char *name, size_t nl, char *addr, size_t al)
{
    bool live = s_run && !s_passive && s_state >= BLE_LINK_CONNECTING;
    if (name) strlcpy(name, live ? s_peer_name : "", nl);
    if (addr) strlcpy(addr, live ? s_peer_addr : "", al);
}

void ble_link_stats(uint32_t *rx, uint32_t *tx, uint32_t *drops)
{
    if (rx)    *rx    = s_rx_lines;
    if (tx)    *tx    = s_tx_frames;
    if (drops) *drops = s_drops;
}

/**/
void ble_link_rx_debug(uint16_t *tx_hnd, uint16_t *svc_start, uint16_t *svc_end,
                       uint32_t *foreign)
{
    if (tx_hnd)    *tx_hnd    = s_tx_hnd;
    if (svc_start) *svc_start = s_svc_start;
    if (svc_end)   *svc_end   = s_svc_end;
    if (foreign)   *foreign   = s_notify_foreign;
}

/**/
void ble_link_notify_stats(uint32_t *notifies, uint32_t *bytes)
{
    if (notifies) *notifies = s_notify_rx;
    if (bytes)    *bytes    = s_notify_bytes;
}

void ble_link_set_tel_hz(int hz)
{
    if (hz < 0)  hz = 0;
    if (hz > 20) hz = 20;
    s_tel_hz = hz;
}
int  ble_link_tel_hz(void)          { return s_tel_hz; }
void ble_link_set_verbose(bool en)  { s_verbose = en; }

void ble_link_allow_telemetry(bool allow)
{
    if (s_tel_allowed != allow) {
        ESP_LOGI(TAG, "telemetry %s", allow ? "enabled" : "held off");
    }
    s_tel_allowed = allow;
}

/**/
static int ble_payload_cap(uint16_t conn)
{
    uint16_t mtu = s_mtu;
    if (!mtu) mtu = ble_att_mtu(conn);
    return ble_link_payload_cap(mtu);
}

/**/
static bool ble_write(const char *data, int len)
{
    uint16_t conn = s_conn;
    uint16_t hnd  = s_rx_hnd;

    if (s_state != BLE_LINK_READY || !hnd || conn == BLE_HS_CONN_HANDLE_NONE) {
        return false;
    }
    if (len <= 0) return true;

    if (os_msys_num_free() < 4) {
        s_drops++;
        if (s_drops < 5 || s_verbose) {
            ESP_LOGW(TAG, "mbuf pool low (%d free) - dropping a frame rather "
                          "than risking the NimBLE tx assert", os_msys_num_free());
        }
        return false;
    }

    int cap = ble_payload_cap(conn);

    /* A frame is all or nothing. */

    int64_t heap_started = esp_timer_get_time();
    size_t largest  = heap_caps_get_largest_free_block(BLE_TX_ALLOC_CAPS);
    perf_max(&s_heap_max_us, heap_started);
    size_t overhead = BLE_TX_HDR_BYTES + BLE_TX_ALIGN_SLACK + BLE_TX_DMA_MARGIN;
    int    fit      = ble_link_tx_chunk(largest, overhead,
                                        len < cap ? len : cap);
    if (fit <= 0) {
        s_drops++;
        if (s_drops < 5 || s_verbose) {
            ESP_LOGW(TAG, "DMA-capable heap tight (largest block %u B, need at "
                          "least %u) - dropping a frame rather than panicking "
                          "in the transport",
                     (unsigned)largest,
                     (unsigned)(overhead + BLE_LINK_MIN_PAYLOAD));
        }
        return false;
    }
    /* Only shrink the write when the whole frame still gets out in
       chunks of that size; never emit a partial line. */
    if (fit < cap) {
        if (s_verbose) {
            ESP_LOGD(TAG, "DMA heap tight - writing %d B chunks instead of %d",
                     fit, cap);
        }
        cap = fit;
    }

    int sent = 0;
    while (sent < len) {
        int n = len - sent;
        if (n > cap) n = cap;

        int64_t write_started = esp_timer_get_time();
        int rc = s_rx_no_rsp
                     ? ble_gattc_write_no_rsp_flat(conn, hnd, data + sent, (uint16_t)n)
                     : ble_gattc_write_flat(conn, hnd, data + sent, (uint16_t)n,
                                            NULL, NULL);
        perf_max(&s_write_max_us, write_started);
        if (rc != 0) {
            s_drops++;
            if (s_verbose || s_drops < 5) {
                ESP_LOGW(TAG, "write failed rc=%d (%d of %d B out)", rc, sent, len);
            }
            /**/
            if (sent > 0 && data[len - 1] == '\n') {
                ble_gattc_write_no_rsp_flat(conn, hnd, "\n", 1);
            }
            return false;
        }
        sent += n;

        if (sent < len && os_msys_num_free() < 4) {
            vTaskDelay(1);
        }
    }
    s_tx_frames++;
    return true;
}

/**/
static void cmd_task(void *arg)
{
    (void)arg;
    ble_cmd_t cmd;
    char      reply[REPLY_MAX];
    int64_t   off_since = 0;

    while (!worker_ends(&s_cmd_task, true, &off_since)) {
        if (xQueueReceive(s_cmd_q, &cmd, pdMS_TO_TICKS(200)) != pdTRUE) continue;
        if (!s_run) continue;

        reply[0] = '\0';
        flipper_link_inject(cmd.line, reply, sizeof(reply));
        if (reply[0]) ble_write(reply, (int)strlen(reply));
    }
    ls_task_retire_self();
}

static void tel_task(void *arg)
{
    (void)arg;
    char tel[TEL_MAX];
    int64_t off_since = 0;
    while (!worker_ends(&s_tel_task, true, &off_since)) {
        if (!s_run) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }

        start_scan(); /* Idempotent recovery if discovery stopped or start failed. */
        /**/
        int hz = s_tel_hz;
        if (hz <= 0 || s_state != BLE_LINK_READY || !s_tel_allowed) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        int64_t snapshot_started = esp_timer_get_time();
        int len = flipper_link_snapshot(tel, sizeof(tel));
        perf_max(&s_snapshot_max_us, snapshot_started);
        if (len > 0) {
            if (len > (int)sizeof(tel) - 1) len = (int)sizeof(tel) - 1;
            ble_write(tel, len);
        }
        char eqline[96];
        int eqn = flipper_link_eq_snapshot(eqline, sizeof(eqline));
        if (eqn > 0) ble_write(eqline, eqn);
        static EXT_RAM_BSS_ATTR char scanline[192];
        int scn = flipper_link_scan_snapshot(scanline, sizeof(scanline));
        if (scn > 0) ble_write(scanline, scn);
        vTaskDelay(pdMS_TO_TICKS(1000 / hz));
    }
    ls_task_retire_self();
}

/**/ /**/
static void on_rx_line(const char *line, void *user)
{
    (void)user;
    s_rx_lines++;
    if (s_verbose) ESP_LOGI(TAG, "RX <%s>", line);

    if (s_cmd_q) {
        ble_cmd_t cmd;
        strlcpy(cmd.line, line, sizeof(cmd.line));
        if (xQueueSend(s_cmd_q, &cmd, 0) != pdTRUE) {
            s_drops++;
            if (s_drops < 5 || s_verbose) {
                ESP_LOGW(TAG, "command queue full - dropped <%s>", line);
            }
        }
    }
}

static void feed_rx(const uint8_t *data, int len)
{
    ble_link_rx_feed(&s_rx, data, len, on_rx_line, NULL);
    /* Overlong-line drops are counted inside the reassembler. Mirror the
       delta into s_drops so the transport-level counter still sees them. */
    uint32_t d = s_rx.drops - s_rx_drops_last;
    if (d) {
        s_drops        += d;
        s_rx_drops_last = s_rx.drops;
    }
}

static int on_cccd_written(uint16_t conn, const struct ble_gatt_error *err,
                           struct ble_gatt_attr *attr, void *arg)
{
    (void)conn; (void)attr; (void)arg;
    if (err->status != 0) {
        ESP_LOGE(TAG, "subscribe failed status=%d", err->status);
        ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }
    /**/
    s_state = ble_link_state_step(s_state, BLE_LINK_EV_SUBSCRIBED);
    s_backoff_ms = BLE_LINK_RECONNECT_BACKOFF_MS;
    ESP_LOGI(TAG, "link ready: %s [%s] - subscribed, telemetry at %d Hz",
             s_peer_name, s_peer_addr, s_tel_hz);

    /**/ /* The update is gone: it KILLED the link at 40 s. */

    /**/ /**/
    /* HELLO on the BLE side too, so a Flipper reconnecting over BLE gets
       the firmware string without waiting for the first SYS reply. */
    char v[LS_VERSION_LINE_MAX];
    ls_version_line(v, sizeof(v));
    ble_link_sanitize_field(v);
    char hello[LS_VERSION_LINE_MAX + 32];
    int n = ble_link_format_hello(hello, sizeof(hello),
                                  FLIPPER_LINK_PROTO_VERSION, v);
    ble_write(hello, n);
    return 0;
}

static int on_dsc(uint16_t conn, const struct ble_gatt_error *err,
                  uint16_t chr_val_handle, const struct ble_gatt_dsc *dsc,
                  void *arg)
{
    (void)conn; (void)chr_val_handle; (void)arg;

    if (err->status == 0 && dsc &&
        ble_uuid_u16(&dsc->uuid.u) == BLE_GATT_DSC_CLT_CFG_UUID16) {
        s_tx_cccd = dsc->handle;
        ESP_LOGI(TAG, "CCCD for subscribe target at handle=%u", s_tx_cccd);
        return 0;
    }

    if (err->status == BLE_HS_EDONE) {
        if (!s_tx_cccd) {
            ESP_LOGE(TAG, "no CCCD on the TX characteristic");
            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        uint8_t val[2] = { s_tx_indicate ? (uint8_t)0x02 : (uint8_t)0x01, 0x00 };
        ESP_LOGI(TAG, "enabling %s via CCCD %u",
                 s_tx_indicate ? "indications" : "notifications", s_tx_cccd);
        int rc = ble_gattc_write_flat(s_conn, s_tx_cccd, val, sizeof(val),
                                      on_cccd_written, NULL);
        if (rc != 0) {
            ESP_LOGE(TAG, "cccd write rc=%d", rc);
            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
        }
    }
    return 0;
}

static int on_chr(uint16_t conn, const struct ble_gatt_error *err,
                  const struct ble_gatt_chr *chr, void *arg)
{
    (void)arg;

    if (err->status == 0 && chr) {

        bool ours = (ble_uuid_cmp(&chr->uuid.u, &CHR_RX.u) == 0) ||
                    (ble_uuid_cmp(&chr->uuid.u, &CHR_TX.u) == 0);
        if (!ours) return 0;

        if (chr->properties & (BLE_GATT_CHR_PROP_NOTIFY | BLE_GATT_CHR_PROP_INDICATE)) {
            s_tx_hnd = chr->val_handle;

            s_tx_indicate =
                (chr->properties & BLE_GATT_CHR_PROP_INDICATE) != 0;
            ESP_LOGI(TAG, "subscribe target: handle=%u props=0x%02x",
                     s_tx_hnd, chr->properties);
        }
        if (chr->properties & (BLE_GATT_CHR_PROP_WRITE |
                               BLE_GATT_CHR_PROP_WRITE_NO_RSP)) {
            s_rx_hnd = chr->val_handle;
            s_rx_no_rsp = (chr->properties & BLE_GATT_CHR_PROP_WRITE_NO_RSP) != 0;
            ESP_LOGI(TAG, "write target: handle=%u props=0x%02x no_rsp=%d",
                     s_rx_hnd, chr->properties, s_rx_no_rsp);
        }
        return 0;
    }

    if (err->status == BLE_HS_EDONE) {
        if (!s_rx_hnd || !s_tx_hnd) {
            ESP_LOGE(TAG, "serial characteristics missing (rx=%u tx=%u) - is the "
                          "LakeShark app running on the head?", s_rx_hnd, s_tx_hnd);
            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }

        int rc = ble_gattc_disc_all_dscs(conn, s_tx_hnd, s_tx_hnd + 2, on_dsc, NULL);
        if (rc != 0) {
            ESP_LOGE(TAG, "disc dscs rc=%d", rc);
            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
        }
    }
    return 0;
}

static int on_svc(uint16_t conn, const struct ble_gatt_error *err,
                  const struct ble_gatt_svc *svc, void *arg)
{
    (void)arg;

    if (err->status == 0 && svc) {
        /**/
        s_svc_start = svc->start_handle;
        s_svc_end   = svc->end_handle;
        ESP_LOGI(TAG, "serial service at handles %u..%u",
                 svc->start_handle, svc->end_handle);
        int rc = ble_gattc_disc_all_chrs(conn, svc->start_handle,
                                         svc->end_handle, on_chr, NULL);
        if (rc != 0) ESP_LOGE(TAG, "disc chrs rc=%d", rc);
        return 0;
    }

    if (err->status == BLE_HS_EDONE && !s_rx_hnd && !s_tx_hnd) {

        ESP_LOGE(TAG, "peer has no LakeShark service - is the head's app running "
                      "and set to BLE? backing off %d s", NO_SVC_BACKOFF_S);
        s_rescan_at_us = esp_timer_get_time() + NO_SVC_BACKOFF_S * 1000000LL;
        ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

static const char *strcasestr_ci(const char *hay, const char *needle)
{
    if (!*needle) return hay;
    for (; *hay; hay++) {
        const char *h = hay, *n = needle;
        while (*h && *n && tolower((unsigned char)*h) == tolower((unsigned char)*n)) {
            h++; n++;
        }
        if (!*n) return hay;
    }
    return NULL;
}

static bool adv_has_our_service(const struct ble_hs_adv_fields *f)
{
    for (int i = 0; i < f->num_uuids16; i++) {
        if (f->uuids16[i].value == LS_HEAD_ADV_UUID16) return true;
    }
    for (int i = 0; i < f->num_uuids128; i++) {
        if (ble_uuid_cmp((const ble_uuid_t *)&f->uuids128[i], &SVC_SERIAL.u) == 0) {
            return true;
        }
    }
    return false;
}

static bool adv_is_flipper_stock(const struct ble_hs_adv_fields *f)
{
    for (int i = 0; i < f->num_uuids16; i++) {
        if ((f->uuids16[i].value & FLIPPER_STOCK_ADV_UUID16_MASK) ==
            FLIPPER_STOCK_ADV_UUID16_BASE) {
            return true;
        }
    }
    return false;
}

static void adv_name_copy(const struct ble_hs_adv_fields *f, char *out, size_t len)
{
    int nl = f->name_len;
    if (!f->name || nl <= 0) { strlcpy(out, "(no name)", len); return; }
    char tmp[32];
    if (nl > (int)sizeof(tmp) - 1) nl = (int)sizeof(tmp) - 1;
    memcpy(tmp, f->name, nl);
    tmp[nl] = '\0';
    strlcpy(out, tmp, len);
}

static bool adv_name_filter_hit(const struct ble_hs_adv_fields *f)
{
    const uint8_t *n = f->name;
    int nl = f->name_len;
    /* No filter set means "any head", not "no head". The service
       UUID has already established that this IS one of ours by the time
       the name is consulted. */
    if (s_name_filter[0] == 0) return true;
    if (!n || nl <= 0) return false;

    char tmp[32];
    if (nl > (int)sizeof(tmp) - 1) nl = (int)sizeof(tmp) - 1;
    memcpy(tmp, n, nl);
    tmp[nl] = '\0';

    return strcasestr_ci(tmp, s_name_filter) != NULL;
}

/* Look up the advertiser as a ble_link_peer_addr_t so the pure
   scan-decision helper (bench-tested) can be handed the raw bytes. */
static void adv_to_core_addr(const ble_addr_t *in, ble_link_peer_addr_t *out)
{
    memcpy(out->val, in->val, 6);
    out->type  = in->type;
    out->valid = 1;
}

static bool adv_name_matches(const struct ble_hs_adv_fields *f,
                             const ble_addr_t *addr,
                             char *out, size_t len)
{
    bool has_svc = adv_has_our_service(f);
    bool name_hit = adv_name_filter_hit(f);

    ble_link_peer_addr_t adv;
    adv_to_core_addr(addr, &adv);

    if (ble_link_scan_decide(has_svc, name_hit, &adv, &s_pinned) !=
        BLE_LINK_SCAN_CONNECT) {
        return false;
    }

    /* Copy the name for logging / display, matching pre-behaviour. */
    if (has_svc) {
        adv_name_copy(f, out, len);
    } else {
        const uint8_t *n = f->name;
        int nl = f->name_len;
        char tmp[32];
        if (nl > (int)sizeof(tmp) - 1) nl = (int)sizeof(tmp) - 1;
        memcpy(tmp, n, nl);
        tmp[nl] = '\0';
        strlcpy(out, tmp, len);
    }
    return true;
}

static void addr_str(const ble_addr_t *a, char *out, size_t len)
{
    snprintf(out, len, "%02x:%02x:%02x:%02x:%02x:%02x",
             a->val[5], a->val[4], a->val[3], a->val[2], a->val[1], a->val[0]);
}

static void scan_refresh(struct ble_npl_event *event)
{
    (void)event;
    if (__atomic_load_n(&s_c6_inhibit, __ATOMIC_ACQUIRE)) return;
    if (!ble_hs_synced()) return;
    if (__atomic_load_n(&s_sdk_peripheral, __ATOMIC_ACQUIRE)) {
        if (ble_gap_disc_active()) ble_gap_disc_cancel();
        s_scanning=false; s_scan_mode=BLE_SCAN_OFF; return;
    }
    if (ble_hid_head_blocked() && s_conn != BLE_HS_CONN_HANDLE_NONE)
        ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    if (s_disconnect_requested) {
        s_disconnect_requested = false;
        if (s_conn != BLE_HS_CONN_HANDLE_NONE)
            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
        else if (s_cancel_connect_requested) {
            ble_gap_conn_cancel();
            s_state = s_run ? BLE_LINK_SCANNING : BLE_LINK_OFF;
        }
    }
    s_cancel_connect_requested = false;
    if (s_rescan_at_us && esp_timer_get_time() >= s_rescan_at_us) s_rescan_at_us=0;
    bool connected = s_conn != BLE_HS_CONN_HANDLE_NONE;
    ble_scan_mode_t want = ble_scan_wanted(s_run, connected,
        s_state == BLE_LINK_CONNECTING, s_adverts.listener_count != 0,
        s_passive, s_rescan_at_us != 0);
    if (__atomic_load_n(&s_quiet, __ATOMIC_ACQUIRE) && want == BLE_SCAN_HEAD && !connected)
        want = s_adverts.listener_count ? BLE_SCAN_OBSERVER : BLE_SCAN_OFF;
    bool hid_scan = ble_hid_scan_wanted();
    if (hid_scan && s_run && !ble_gap_conn_active()) {
        if(ble_hid_discovery_active())want=BLE_SCAN_HEAD;
        else if(want==BLE_SCAN_OFF)want=BLE_SCAN_OBSERVER;
    }
    if (ble_gap_conn_active() || __atomic_load_n(&s_radio_hold, __ATOMIC_ACQUIRE)) want=BLE_SCAN_OFF;
    bool active = ble_gap_disc_active();
    ble_scan_action_t action = ble_scan_action(want, s_scan_mode, active);
    /* Looking for the head with the screen dark: the observer's 30 % duty
       instead of 100 %. It still connects when it sees one; a keyboard
       being paired keeps the full rate. */
    static bool s_scan_lowduty;
    const bool lowduty = want == BLE_SCAN_HEAD && !ble_hid_discovery_active() && display_ctl_off();
    if (action == BLE_SCAN_KEEP && want == BLE_SCAN_HEAD && lowduty != s_scan_lowduty) action = BLE_SCAN_RESTART;
    /* A keyboard scan needs no restart of its own: the running scan's legacy
       adverts already reach ble_hid_advert (extended reports are folded into
       DISC). Restarting into legacy commands after extended ones is refused by
       the controller (0x0C, rc=524) for as long as the keyboard scan lasts. */
    s_hid_scan_mode=hid_scan;
    s_scanning = active;
    s_scan_connected = connected;
    if (action == BLE_SCAN_KEEP) return;
    if (action == BLE_SCAN_STOP || action == BLE_SCAN_RESTART) {
        ble_gap_disc_cancel();
        s_scanning = false;
        memset(s_adverts.chains,0,sizeof(s_adverts.chains));
        s_adverts.chain_quarantine=esp_timer_get_time()+2000000;
    }
    if (want == BLE_SCAN_OFF) {s_scan_mode=want;s_scan_failed=false;return;}
    struct ble_gap_disc_params p = {0};
    p.passive = want == BLE_SCAN_OBSERVER;
    if (p.passive) {
        p.itvl = BLE_LINK_OBSERVER_INTERVAL;
        p.window = BLE_LINK_OBSERVER_WINDOW;
    }
    else if (lowduty) {p.itvl=BLE_LINK_OBSERVER_INTERVAL;p.window=BLE_LINK_OBSERVER_WINDOW;}
    else {p.itvl=BLE_LINK_HEAD_INTERVAL;p.window=BLE_LINK_HEAD_WINDOW;}
    s_scan_lowduty = lowduty;
    p.filter_duplicates = 0;
    int rc;
    s_scan_coded=false;
#if MYNEWT_VAL(BLE_EXT_ADV)
    if(ble_scan_long_range(s_le_features,true,s_ext_rejected)) {
        ble_link_legacy_scan(false);
        /* Split existing duty between PHYs: observer 15% each, head 50%.
         * Only 1M head discovery needs active scan responses. */
        struct ble_gap_ext_disc_params phy={.itvl=p.itvl,.window=p.window/2,.passive=p.passive};
        struct ble_gap_ext_disc_params coded=phy;coded.passive=true;
        rc=ble_gap_ext_disc(BLE_OWN_ADDR_PUBLIC,0,0,0,0,0,&phy,&coded,gap_event,NULL);
        if(!rc)s_scan_coded=true;
        else {s_ext_rejected=true;ble_gap_disc_cancel();}
    } else rc=BLE_HS_ENOTSUP;
    ble_link_legacy_scan(!s_scan_coded);
    if(!s_scan_coded)
#endif
        rc = ble_gap_disc(BLE_OWN_ADDR_PUBLIC, BLE_HS_FOREVER, &p, gap_event, NULL);
    s_scanning = rc == 0 || ble_gap_disc_active();
    s_scan_failed=!s_scanning;
    if (rc == 0) {
        s_scan_mode = want;
        if (!connected && !s_rescan_at_us) s_state = BLE_LINK_SCANNING;
        ESP_LOGI(TAG, "scanning %s", p.passive ? "passive observers" : "for head");
    } else if (rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "ble_gap_disc rc=%d; retrying", rc);
    }
}

/* Serialize reconciliation with GAP callbacks on NimBLE's host queue. Repeated
 * requests coalesce; telemetry only requests recovery, never changes scan mode. */
static void start_scan(void)
{
    if (s_scan_event_ready) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_scan_event);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;

    switch (event->type) {

#if MYNEWT_VAL(BLE_EXT_ADV)
    case BLE_GAP_EVENT_EXT_DISC:
        if(!s_run)return 0;
        if(event->ext_disc.props & BLE_HCI_ADV_LEGACY_MASK) {
            /* Keep Flipper discovery on the same host-only parser path. */
            if(event->ext_disc.data_status!=BLE_GAP_EXT_ADV_DATA_STATUS_COMPLETE)return 0;
            struct ble_gap_event legacy={.type=BLE_GAP_EVENT_DISC};
            legacy.disc.addr=event->ext_disc.addr;legacy.disc.rssi=event->ext_disc.rssi;
            legacy.disc.event_type=event->ext_disc.legacy_event_type;
            legacy.disc.data=event->ext_disc.data;legacy.disc.length_data=event->ext_disc.length_data;
            return gap_event(&legacy,arg);
        }
        /* A transport-pressure drop can remove the middle of a chain. */
        static uint32_t chain_drops;
        uint32_t drops=ble_hci_rx_advertisement_drops();
        if(drops!=chain_drops) {
            chain_drops=drops;memset(s_adverts.chains,0,sizeof(s_adverts.chains));
            s_adverts.chain_quarantine=esp_timer_get_time()+2000000;
        }
        ble_link_observer_ext(&s_adverts,event->ext_disc.addr.val,event->ext_disc.addr.type,
            event->ext_disc.sid,event->ext_disc.rssi,
            (event->ext_disc.props & BLE_HCI_ADV_SCAN_RSP_MASK)!=0,event->ext_disc.data_status,
            event->ext_disc.data,event->ext_disc.length_data,esp_timer_get_time());
        return 0;
#endif
    case BLE_GAP_EVENT_DISC: {
        if (!s_run) return 0;
        ble_hid_advert(&event->disc);
        ls_lap_capture_ble(event->disc.addr.val, event->disc.addr.type, event->disc.event_type,
            event->disc.rssi, event->disc.data, event->disc.length_data, esp_timer_get_time());
        ble_link_observer_push(&s_adverts, event->disc.addr.val, event->disc.addr.type,
            event->disc.rssi, event->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP,
            event->disc.data, event->disc.length_data, esp_timer_get_time());
        if (ls_rid_is_advert(event->disc.data, event->disc.length_data)) {
            return 0; /* Receive only: no connection or packet log, even if malformed. */
        }
        struct ble_hs_adv_fields f;
        /* Host GAP callback only: parser UUID storage is not reentrant.
         * Never call this parser from observer/listener workers. */
        if (ble_hs_adv_parse_fields(&f, event->disc.data,
                                    event->disc.length_data) != 0) {
            return 0;
        }

        if (s_passive || ble_hid_head_blocked() || ble_hid_busy()) {
            return 0;
        }
        char name[32];
        bool matched = adv_name_matches(&f, &event->disc.addr, name, sizeof(name));

        static uint32_t s_adv_since = 0;
        s_adv_since++;

        int64_t now_us = esp_timer_get_time();
        bool due = s_verbose;
        if (due) {
            char seen[36] = "(no name)";
            if (f.name && f.name_len > 0) {
                int n = f.name_len < (int)sizeof(seen) - 1
                            ? f.name_len : (int)sizeof(seen) - 1;
                memcpy(seen, f.name, n);
                seen[n] = '\0';
            }
            char a[20];
            addr_str(&event->disc.addr, a, sizeof(a));
            /* Print the advertised 16-bit service id. It is the one
               field that says which profile owns the head's radio, and not
               having it in the log is why the stock-profile connect went
               unnoticed for so long. */
            char svc[16] = "";
            if (f.num_uuids16 > 0) {
                snprintf(svc, sizeof(svc), " svc=0x%04x", f.uuids16[0].value);
            }
            ESP_LOGI(TAG, "adv: \"%s\" [%s]%s rssi=%d%s (%lu heard)", seen, a,
                     svc, event->disc.rssi, matched ? " *MATCH*" : "",
                     (unsigned long)s_adv_since);
            s_adv_since = 0;
        }

        if (!matched && adv_is_flipper_stock(&f)) {
            static int64_t s_last_stock_log_us = 0;
            s_stock_head_seen_us = now_us;
            if (now_us - s_last_stock_log_us >= 60000000) {
                s_last_stock_log_us = now_us;
                char a[20];
                addr_str(&event->disc.addr, a, sizeof(a));
                ESP_LOGW(TAG, "Flipper [%s] is advertising its own BLE profile, "
                              "not ours - open the LakeShark app on it", a);
            }
        }

        if (!matched || s_scan_mode != BLE_SCAN_HEAD ||
            s_conn != BLE_HS_CONN_HANDLE_NONE || s_state != BLE_LINK_SCANNING) return 0;

        s_peer_id = event->disc.addr;
        addr_str(&event->disc.addr, s_peer_addr, sizeof(s_peer_addr));
        strlcpy(s_peer_name, name, sizeof(s_peer_name));
        ESP_LOGI(TAG, "found \"%s\" [%s] rssi=%d - connecting",
                 s_peer_name, s_peer_addr, event->disc.rssi);

        ble_gap_disc_cancel();
        s_scanning = false;
        /* Connect with OUR parameters, not NimBLE's defaults. */

        ble_link_conn_params_t cpc;
        ble_link_default_conn_params(&cpc);
        struct ble_gap_conn_params cp = {
            .scan_itvl           = cpc.scan_itvl,
            .scan_window         = cpc.scan_window,
            .itvl_min            = cpc.itvl_min,
            .itvl_max            = cpc.itvl_max,
            .latency             = cpc.latency,
            .supervision_timeout = cpc.supervision_timeout,
            .min_ce_len          = 0,
            .max_ce_len          = 0,
        };
        /**/
        s_state = ble_link_state_step(s_state, BLE_LINK_EV_SCAN_MATCH);
        int rc = ble_gap_connect(BLE_OWN_ADDR_PUBLIC, &event->disc.addr,
                                 10000, &cp, gap_event, NULL);
        if (rc != 0) {
            ESP_LOGE(TAG, "connect rc=%d", rc);
            start_scan();
        }
        return 0;
    }

    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            /**/
            ESP_LOGW(TAG, "connect failed status=%d - retrying in %lu ms",
                     event->connect.status, (unsigned long)s_backoff_ms);
            s_rescan_at_us = esp_timer_get_time() + (int64_t)s_backoff_ms * 1000;
            /**/
            s_state       = ble_link_state_step(s_state, BLE_LINK_EV_CONNECT_FAIL);
            s_backoff_ms  = ble_link_backoff_next(s_backoff_ms);
            return 0;
        }
        if (!s_run || s_passive) {
            ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            start_scan();return 0;
        }
        s_conn    = event->connect.conn_handle;
        s_rx_hnd  = s_tx_hnd = s_tx_cccd = 0;
        ble_link_rx_reset(&s_rx);
        s_rx_drops_last = 0;
        s_pair_failed  = false;
        s_pk_wait      = false;
        s_disc_started = false;
        s_mtu          = 0;
        s_svc_start = s_svc_end = 0;
        /**/
        s_state = ble_link_state_step(s_state, BLE_LINK_EV_CONNECT_OK);

        /**/
        {
            int mrc = ble_gattc_exchange_mtu(s_conn, NULL, NULL);
            if (mrc != 0 && mrc != BLE_HS_EALREADY) {
                ESP_LOGW(TAG, "early exchange_mtu rc=%d", mrc);
            }
        }

        /* Discover FIRST. */

        s_disc_started = true;
        ESP_LOGI(TAG, "connected - discovering service (no pairing required)");
        {
            int drc = ble_gattc_disc_svc_by_uuid(s_conn, &SVC_SERIAL.u, on_svc, NULL);
            if (drc != 0) ESP_LOGW(TAG, "disc_svc_by_uuid rc=%d", drc);
        }

        if (!s_pinned.valid) {
            ESP_LOGI(TAG, "peer not pinned - `ble pin %s` locks this board to it",
                     s_peer_addr);
        }
        start_scan();
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGW(TAG, "disconnected (reason=%d)", event->disconnect.reason);
        s_conn   = BLE_HS_CONN_HANDLE_NONE;
        s_rx_hnd = s_tx_hnd = s_tx_cccd = 0;
        s_pk_wait      = false;
        s_mtu          = 0;
        s_svc_start = s_svc_end = 0;

        s_pk_early_valid = false;
        s_disc_started = false;

        /**/ /**/

        {
            ble_link_enc_kind_t last_kind = BLE_LINK_ENC_NONE;
            if (s_last_enc_status == 0) {
                last_kind = BLE_LINK_ENC_NONE;
            } else if (s_last_enc_status == BLE_HS_SM_PEER_ERR(BLE_SM_ERR_AUTHREQ)) {
                last_kind = BLE_LINK_ENC_AUTHREQ_REFUSED;
            } else if (s_last_enc_status == BLE_HS_HCI_ERR(BLE_ERR_PINKEY_MISSING) ||
                       s_last_enc_status == BLE_HS_SM_PEER_ERR(BLE_SM_ERR_ENC_KEY_SZ) ||
                       s_last_enc_status == BLE_HS_SM_US_ERR(BLE_SM_ERR_ENC_KEY_SZ)) {
                last_kind = BLE_LINK_ENC_KEY_REJECTED;
            } else if (s_last_enc_status == BLE_HS_ETIMEOUT) {
                last_kind = BLE_LINK_ENC_TIMEOUT;
            } else {
                last_kind = BLE_LINK_ENC_OTHER_FAIL;
            }

            const bool auth_or_pinkey =
                (event->disconnect.reason == BLE_HS_HCI_ERR(BLE_ERR_AUTH_FAIL) ||
                 event->disconnect.reason == BLE_HS_HCI_ERR(BLE_ERR_PINKEY_MISSING));
            switch (ble_link_classify_disc(auth_or_pinkey, last_kind)) {
            case BLE_LINK_DISC_AUTHREQ_REFUSAL:
                /* Delete it, do not keep it. A head that answers with
                   AUTHREQ has no pairing method at all, so a bond for it can
                   never be used - but while one is stored NimBLE re-encrypts
                   at connection setup, the head refuses again and drops the
                   link. That is the loop seen on the bench: pairing fails
                   before discovery even starts, every connect, forever. The
                   enc_change path already wipes the bond for this reason; this
                   path contradicted it and kept the link permanently broken. */
                ESP_LOGW(TAG, "head refused our security level - forgetting the "
                              "bond so the next connect does not re-encrypt");
                ble_store_util_delete_peer(&s_peer_id);
                s_pair_failed = true;
                break;
            case BLE_LINK_DISC_KEY_REJECT:
                ESP_LOGW(TAG, "head rejected our stored keys - forgetting the bond, "
                              "expect a fresh passkey on the next attempt");
                ble_store_util_delete_peer(&s_peer_id);
                s_pair_failed = true;
                break;
            case BLE_LINK_DISC_UNRELATED:
                break;
            }
            s_last_enc_status = 0;
        }

        if (!s_run) {
            /**/
            s_state = ble_link_state_step(s_state, BLE_LINK_EV_DISCONNECT_STOPPING);
        } else if (s_pair_failed) {

            /* Back off, and stop narrating every attempt. */

            s_pair_failed  = false;
            s_rescan_at_us = esp_timer_get_time() + (int64_t)s_backoff_ms * 1000;
            /**/
            s_state        = ble_link_state_step(s_state, BLE_LINK_EV_DISCONNECT_RUNNING);
            if (s_backoff_ms == BLE_LINK_RECONNECT_BACKOFF_MS) {
                ESP_LOGW(TAG, "head refuses our security level - backing off "
                              "and retrying quietly (is the app open on it?)");
            }
            s_backoff_ms = ble_link_backoff_next(s_backoff_ms);
        } else if (s_rescan_at_us) {

            /**/
            s_state = ble_link_state_step(s_state, BLE_LINK_EV_DISCONNECT_RUNNING);
        } else {
            /**/
            s_rescan_at_us = esp_timer_get_time() + (int64_t)s_backoff_ms * 1000;
            /**/
            s_state        = ble_link_state_step(s_state, BLE_LINK_EV_DISCONNECT_RUNNING);
            ESP_LOGI(TAG, "rescanning in %lu ms", (unsigned long)s_backoff_ms);
            s_backoff_ms = ble_link_backoff_next(s_backoff_ms);
        }
        start_scan();
        return 0;

    case BLE_GAP_EVENT_DISC_COMPLETE:
        s_scanning = false;
        start_scan(); /* Host queue recovery; no connection from observer path. */
        return 0;

    /**/
    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint16_t h = event->notify_rx.attr_handle;
        if (h != s_tx_hnd) {
            s_notify_foreign++;
            static int64_t last_us = 0;
            int64_t now = esp_timer_get_time();
            if (s_verbose || s_notify_foreign <= 3 || now - last_us > 5000000LL) {
                last_us = now;
                ESP_LOGW(TAG, "notification on handle %u ignored (expected %u, "
                              "service %u..%u) - %lu so far", h, s_tx_hnd,
                         s_svc_start, s_svc_end,
                         (unsigned long)s_notify_foreign);
            }
            return 0;
        }
        /**/
        s_notify_rx++;
        {
            int total = 0, segs = 0;
            for (struct os_mbuf *m = event->notify_rx.om; m; m = SLIST_NEXT(m, om_next)) {
                total += m->om_len;
                segs++;
            }
            s_notify_bytes += (uint32_t)total;
            if (s_verbose) {
                ESP_LOGI(TAG, "notify #%lu h=%u len=%d segs=%d",
                         (unsigned long)s_notify_rx, h, total, segs);
            }
        }

        struct os_mbuf *om = event->notify_rx.om;
        while (om) {
            feed_rx(om->om_data, om->om_len);
            om = SLIST_NEXT(om, om_next);
        }
        return 0;
    }

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (event->enc_change.status != 0) {

            if (s_pair_failed) return 0;
            s_pair_failed = true;
            s_pk_wait     = false;
            /**/
            s_last_enc_status = event->enc_change.status;
            ESP_LOGE(TAG, "pairing failed status=%d%s", event->enc_change.status,
                     event->enc_change.status == BLE_HS_SM_PEER_ERR(BLE_SM_ERR_AUTHREQ)
                         ? " (head rejected our authentication requirements)"
                         : event->enc_change.status == BLE_HS_ETIMEOUT
                               ? " (nobody entered the passkey - see \"ble passkey\")"
                               : "");

            /**/
            ble_link_enc_kind_t k = BLE_LINK_ENC_OTHER_FAIL;
            if (event->enc_change.status == BLE_HS_HCI_ERR(BLE_ERR_PINKEY_MISSING) ||
                event->enc_change.status == BLE_HS_SM_PEER_ERR(BLE_SM_ERR_ENC_KEY_SZ) ||
                event->enc_change.status == BLE_HS_SM_US_ERR(BLE_SM_ERR_ENC_KEY_SZ)) {
                k = BLE_LINK_ENC_KEY_REJECTED;
            } else if (event->enc_change.status == BLE_HS_SM_PEER_ERR(BLE_SM_ERR_AUTHREQ)) {
                /**/
                k = BLE_LINK_ENC_AUTHREQ_REFUSED;
            } else if (event->enc_change.status == BLE_HS_ETIMEOUT) {
                k = BLE_LINK_ENC_TIMEOUT;
            }
            if (ble_link_enc_kind_wipes_bond(k)) {
                ESP_LOGW(TAG, "stored security state is unusable with this head - forgetting it");
                ble_store_util_delete_peer(&s_peer_id);
            }

            if (!ble_link_enc_kind_needs_teardown(k)) {
                ESP_LOGW(TAG, "continuing unencrypted - this head does not pair");
                return 0;
            }

            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        ESP_LOGI(TAG, "encryption change status=%d", event->enc_change.status);

        if (s_disc_started) {
            ESP_LOGD(TAG, "encryption re-reported - discovery already running");
            return 0;
        }
        s_disc_started = true;

        ESP_LOGI(TAG, "paired, discovering serial service");
        ble_gattc_disc_svc_by_uuid(s_conn, &SVC_SERIAL.u, on_svc, NULL);
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING:

        ESP_LOGW(TAG, "repeat pairing - dropping the old bond");
        {
            struct ble_gap_conn_desc d;
            if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &d) == 0) {
                ble_store_util_delete_peer(&d.peer_id_addr);
            }
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        switch (event->passkey.params.action) {

        case BLE_SM_IOACT_INPUT:

            s_pk_conn = event->passkey.conn_handle;
            s_pk_wait = true;

            if (s_pk_early_valid) {
                uint32_t code = s_pk_early;
                s_pk_early_valid = false;
                ESP_LOGI(TAG, "PAIRING: applying passkey %06lu received before "
                              "the request", (unsigned long)code);
                struct ble_sm_io io = { 0 };
                io.action  = BLE_SM_IOACT_INPUT;
                io.passkey = code;
                int rc = ble_sm_inject_io(s_pk_conn, &io);
                if (rc == 0) {
                    s_pk_wait = false;
                    return 0;
                }
                ESP_LOGW(TAG, "early passkey rejected (rc=%d), asking again", rc);
            }

            ESP_LOGW(TAG, "PAIRING: the head is showing a 6-digit code. "
                          "Type it here:  ble passkey <code>");
            return 0;

        case BLE_SM_IOACT_NUMCMP:

            ESP_LOGI(TAG, "numeric comparison %06u - accepting",
                     (unsigned)event->passkey.params.numcmp);
            {
                struct ble_sm_io io = { 0 };
                io.action        = BLE_SM_IOACT_NUMCMP;
                io.numcmp_accept = 1;
                ble_sm_inject_io(event->passkey.conn_handle, &io);
            }
            return 0;

        default:
            ESP_LOGW(TAG, "passkey action %d is not something a headless "
                          "central can answer", event->passkey.params.action);
            return 0;
        }

    /**/
    case BLE_GAP_EVENT_MTU:
        s_mtu = event->mtu.value;
        ESP_LOGI(TAG, "MTU now %d (payload cap %d B)", event->mtu.value,
                 ble_payload_cap(event->mtu.conn_handle));
        return 0;

    /**/
    case BLE_GAP_EVENT_CONN_UPDATE: {
        start_scan();
        struct ble_gap_conn_desc d;
        if (event->conn_update.status == 0 &&
            ble_gap_conn_find(s_conn, &d) == 0) {
            ESP_LOGI(TAG, "conn params: itvl=%u latency=%u timeout=%u",
                     d.conn_itvl, d.conn_latency, d.supervision_timeout);
        } else if (event->conn_update.status != 0) {
            ESP_LOGW(TAG, "conn param update rejected status=%d",
                     event->conn_update.status);
        }
        return 0;
    }

    default:
        return 0;
    }
}

static void on_sync(void)
{
    s_le_features=ble_hs_hci_get_le_supported_feat();
    s_ext_rejected=false;
    ble_link_legacy_scan(false);
    ble_hs_util_ensure_addr(0);
    ESP_LOGI(TAG, "controller synced");
    ble_hid_sync();
    start_scan();
}

static void on_reset(int reason)
{
    ESP_LOGE(TAG, "controller reset, reason=%d", reason);
    ble_hid_reset();
    extern void ls_lap_peripheral_host_reset(void);
    ls_lap_peripheral_host_reset();
    s_state = ble_link_reset_state(s_run);
    s_conn=BLE_HS_CONN_HANDLE_NONE;
    s_scanning=false;s_scan_coded=false;s_scan_connected=false;s_scan_mode=BLE_SCAN_OFF;
    memset(s_adverts.chains,0,sizeof(s_adverts.chains));s_adverts.chain_quarantine=0;
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    ble_link_host_task_exit();
}

/**/
/* The workers for a head: its commands and what is sent to it. Observers only
   listen, and do with ble_adverts alone. */
static bool workers_start(void)
{
    if (!s_cmd_q) {     /* only tasks use it, none with the cache off */
        s_cmd_q = xQueueCreateWithCaps(CMD_Q_DEPTH, sizeof(ble_cmd_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_cmd_q) {
            ESP_LOGE(TAG, "command queue alloc failed");
            return false;
        }
    }
    /* Command handlers MUST retain their internal stack (NVS/REC LOAD). */

    if (!s_cmd_task &&
        /**/ /**/
        /* follow-up: the 3 KB budget measured on short commands is insufficient for
           REC LOAD's nested FATFS/stdio path. LCD-4.3 hardware reproduced a
           stack protection fault in _svfprintf_r during a Flipper download
           on 2026-09-08, corrupting this task's TCB. Restore the 6 KB budget;
           retain INTERNAL caps because command handlers can write NVS. */
        xTaskCreateWithCaps(cmd_task, "ble_cmd", 6144, NULL, 4, &s_cmd_task,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "command task create failed (internal RAM exhausted?)");
        return false;
    }
#if CONFIG_LS_RAM_BUDGET
    /* tel_task only posts scan events to nimble_host, reads snapshots and
     * sends GATT data. It never dispatches commands or writes flash/NVS.
     * Keep the full float-formatting budget. */
    const uint32_t tel_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
#else
    const uint32_t tel_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
#endif
    if (!s_tel_task &&
        /**/
        /* 6144 with 3680 unused - about 2464 B in use, so this one keeps
           more of its margin than ble_cmd. */
        xTaskCreateWithCaps(tel_task, "ble_tel", 4608, NULL, 4, &s_tel_task,
                            tel_caps) != pdPASS) {
        ESP_LOGE(TAG, "telemetry task create failed");
        return false;
    }
    return true;
}

static esp_err_t store_init_job(void *ctx) { (void)ctx; ble_store_config_init(); return ESP_OK; }
static esp_err_t pinned_load_job(void *ctx) { (void)ctx; pinned_load_nvs(); return ESP_OK; }

static esp_err_t link_start(void)
{
    if (s_run) return ESP_ERR_INVALID_STATE;
    /* Register listeners and allocate their consumer before NimBLE can publish. */
    if (!advert_worker_start()) return ESP_ERR_NO_MEM;

    if (s_stack_up) {
        s_run   = true;
        /**/
        s_state = ble_link_state_step(s_state, BLE_LINK_EV_START_UP);
        s_rescan_at_us = 0;
        s_backoff_ms   = BLE_LINK_RECONNECT_BACKOFF_MS;

        if (!s_passive && !workers_start()) {
            s_run = false;
            s_state = BLE_LINK_OFF;
            return ESP_ERR_NO_MEM;
        }
        start_scan();
        return ESP_OK;
    }

    /*, accept an initialized controller, then enable HCI. */
    esp_err_t rc = ble_hci_controller_prepare(esp_hosted_bt_controller_init,
        esp_hosted_bt_controller_disable, esp_hosted_bt_controller_enable);
    ESP_LOGI(TAG, "co-processor BT preparation: %s", esp_err_to_name(rc));
    if (rc != ESP_OK) {
        ESP_LOGE(TAG, "co-processor BT controller would not enable - leaving BLE off");
        return rc;
    }

    esp_err_t err = ble_hci_rx_prepare(nimble_port_init);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(err));
        return err;
    }

    ble_npl_event_init(&s_scan_event, scan_refresh, NULL);
    s_scan_event_ready=true;
    /* The two NVS reads of a cold start (security keys, pinned peer) go
       through ls_nvs_run: callers include the SD app worker, whose stack is
       PSRAM, and a flash read from there asserts. */
    ls_nvs_run(store_init_job, NULL, 0);
    ESP_LOGI(TAG, "NimBLE ready; discarded %lu pre-init HCI packets",
             (unsigned long)ble_hci_rx_early_packets());

    ESP_LOGW(TAG, "NIMBLE_BLE_SM=%d BLE_SM_LEGACY=%d BLE_SM_SC=%d",
             (int)NIMBLE_BLE_SM, (int)MYNEWT_VAL(BLE_SM_LEGACY),
             (int)MYNEWT_VAL(BLE_SM_SC));

    ble_hs_cfg.sync_cb  = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    ble_hs_cfg.sm_io_cap        = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding       = 0;
    ble_hs_cfg.sm_mitm          = 0;
    ble_hs_cfg.sm_sc            = 0;
    ble_hs_cfg.sm_our_key_dist  = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb  = ble_store_util_status_rr;
    ble_hid_init();

    /**/
#if CONFIG_BT_NIMBLE_GATT_SERVER
    ble_svc_gap_init();
#endif
#if CONFIG_LS_LAP_GATT_SERVER
    ble_svc_gatt_init(); /* baseline captured/restored by the app peripheral host */
#endif
    /* Say which board this is. Two boards both advertising "LakeShark"
       are indistinguishable in a scanner, on the head, and in a bug report -
       which is exactly the confusion that made a pairing failure look like two
       boards fighting over one Flipper. */
#if CONFIG_BT_NIMBLE_GATT_SERVER
    ble_svc_gap_device_name_set("LakeShark " LS_BOARD_NAME);
#endif

    ls_nvs_run(pinned_load_job, NULL, 0);

    /**/
    {
        int prc = ble_att_set_preferred_mtu(MYNEWT_VAL(BLE_ATT_PREFERRED_MTU));
        if (prc != 0) ESP_LOGW(TAG, "preferred MTU rc=%d", prc);
    }

    _Static_assert(BLE_LINK_HOST_STACK_BYTES == NIMBLE_HS_STACK_SIZE,
                   "NimBLE host stack storage must match Kconfig");

    s_stack_up   = true;
    s_run        = true;
    /**/
    s_state      = ble_link_state_step(s_state, BLE_LINK_EV_START_COLD);
    s_backoff_ms = BLE_LINK_RECONNECT_BACKOFF_MS;
    /* ble_hs_startup_go restores the NimBLE security database on this
       task. The matching e176126 coredump names nimble_host and shows the
       restore -> nvs_get -> esp_flash_read chain with SP=0x30101050 in P4 TCM.
       A fixed 5120-byte internal-RAM stack is reserved by ble_link_host_task. */
    if (!ble_link_host_task_start(host_task, configMAX_PRIORITIES - 4,
                                  NIMBLE_CORE)) {
        s_stack_up = false;
        s_run = false;
        s_state = BLE_LINK_OFF;
        ESP_LOGE(TAG, "NimBLE host task create failed");
        return ESP_ERR_NO_MEM;
    }

    if (!s_passive && !workers_start()) {
        s_run = false;
        s_state = BLE_LINK_OFF;
        start_scan();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static bool s_primary, s_sweep_observer, s_rid_observer, s_find_observer, s_hid_observer, s_sdk_observer;

/* Bluetooth off, or no head any more: five seconds later a worker ends and
   gives its internal stack back (6, 4.6 and 4 KB). The next start makes it
   again. NimBLE's own host stays: its stack is a fixed 5 KB reservation, its
   pools are in PSRAM, and a deinit and second init of it on this link does not
   come back reliably. */
#define WORKER_LINGER_US 5000000
static bool worker_ends(TaskHandle_t *self, bool head, int64_t *off_since)
{
    if (s_run && !(head && s_passive)) { *off_since = 0; return false; }
    const int64_t now = esp_timer_get_time();
    if (!*off_since) *off_since = now;
    if (now - *off_since < WORKER_LINGER_US) return false;
    /* A start sets s_starting, or s_run and s_passive, under this lock before
       it looks whether the worker is there. */
    portENTER_CRITICAL(&s_start_mux);
    const bool over = !s_starting && !(s_run && !(head && s_passive));
    if (over) *self = NULL;
    portEXIT_CRITICAL(&s_start_mux);
    return over;
}

static void stop_mode(unsigned observer)
{
    portENTER_CRITICAL(&s_start_mux);
    if (observer==6) s_sdk_peripheral = false;
    else if (observer==5) s_sdk_observer = false;
    else if (observer==4) s_hid_observer = false;
    else if (observer==3) s_find_observer = false;
    else if (observer==2) s_rid_observer = false;
    else if (observer) s_sweep_observer = false;
    else s_primary = false;
    bool keep = s_sweep_observer || s_rid_observer || s_find_observer || s_hid_observer || s_sdk_observer || s_sdk_peripheral || s_primary;
    bool passive = !s_primary;
    if (!s_run || s_starting || (observer && keep)) {
        portEXIT_CRITICAL(&s_start_mux);return;
    }
    s_starting = true;
    s_run = keep;
    if (passive) {s_passive = true;s_rescan_at_us = 0;}
    portEXIT_CRITICAL(&s_start_mux);
    s_cancel_connect_requested = s_state == BLE_LINK_CONNECTING;
    s_disconnect_requested = true;
    if (!keep) s_state = BLE_LINK_OFF;
    start_scan();
    portENTER_CRITICAL(&s_start_mux);
    s_starting = false;
    portEXIT_CRITICAL(&s_start_mux);
}
void ble_link_stop(void) {stop_mode(false);}

bool ble_link_passkey_pending(void) { return s_pk_wait; }

esp_err_t ble_link_submit_passkey(uint32_t code)
{
    if (code > 999999) return ESP_ERR_INVALID_ARG;

    if (!s_pk_wait || s_pk_conn == BLE_HS_CONN_HANDLE_NONE) {

        s_pk_early       = code;
        s_pk_early_valid = true;
        ESP_LOGI(TAG, "passkey %06lu held - the request has not arrived yet",
                 (unsigned long)code);
        return ESP_OK;
    }

    struct ble_sm_io io = { 0 };
    io.action  = BLE_SM_IOACT_INPUT;
    io.passkey = code;

    int rc = ble_sm_inject_io(s_pk_conn, &io);
    if (rc != 0) {
        ESP_LOGE(TAG, "inject_io rc=%d", rc);
        return ESP_FAIL;
    }
    s_pk_wait = false;
    ESP_LOGI(TAG, "passkey submitted, finishing pairing");
    return ESP_OK;
}

void ble_link_quiet(bool on)
{
    __atomic_store_n(&s_quiet, on, __ATOMIC_RELEASE);
    start_scan();
}

void ble_link_rescan(void)
{
    if (!s_run) return;
    s_rescan_at_us = 0;
    s_cancel_connect_requested = s_state == BLE_LINK_CONNECTING;
    s_disconnect_requested = true;
    start_scan();
}

/* Pinned-peer persistence and API. */

static esp_err_t pinned_write_blob(void *ctx)
{
    (void)ctx;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_BLE_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    if (s_pinned.valid) {
        err = nvs_set_blob(h, NVS_BLE_PIN, &s_pinned, sizeof(s_pinned));
    } else {
        err = nvs_erase_key(h, NVS_BLE_PIN);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;  /* already absent */
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static void pinned_save_nvs(void)
{
    esp_err_t err = ls_nvs_run(pinned_write_blob, NULL, 0);
    if (err != ESP_OK)
        ESP_LOGW(TAG, "pinned peer not saved: %s", esp_err_to_name(err));
}

/* The flash access runs on an internal-stack worker. */

static esp_err_t pinned_read_blob(void *ctx)
{
    ble_link_peer_addr_t *out = (ble_link_peer_addr_t *)ctx;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_BLE_NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    size_t len = sizeof(*out);
    err = nvs_get_blob(h, NVS_BLE_PIN, out, &len);
    if (err == ESP_OK && len != sizeof(*out)) err = ESP_ERR_INVALID_SIZE;
    nvs_close(h);
    return err;
}

static void pinned_load_nvs(void)
{
    ble_link_peer_addr_t p = { 0 };
    if (ls_nvs_run(pinned_read_blob, &p, 0) != ESP_OK) return;
    if (!p.valid) return;

    s_pinned = p;
    char pretty[24];
    ble_link_peer_addr_format(&s_pinned, pretty, sizeof(pretty));
    ESP_LOGI(TAG, "pinned peer restored from NVS: %s (type=%u)",
             pretty, (unsigned)s_pinned.type);
}

/* Parse "aa:bb:cc:dd:ee:ff" into an addr.  Big-endian on the wire, so val[0]
   is the last byte typed - matches addr_str() and ble_link_peer_addr_format
   both ways. */
static bool addr_parse(const char *s, ble_link_peer_addr_t *out)
{
    if (!s || !out) return false;
    unsigned b[6];
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (b[i] > 0xff) return false;
        out->val[5 - i] = (uint8_t)b[i];
    }
    out->type  = 0;   /* public; NimBLE will match either way on discovery */
    out->valid = 1;
    return true;
}

bool ble_link_get_pinned(char *out_addr, size_t out_len)
{
    if (!s_pinned.valid) {
        if (out_addr && out_len) out_addr[0] = '\0';
        return false;
    }
    if (out_addr) ble_link_peer_addr_format(&s_pinned, out_addr, out_len);
    return true;
}

esp_err_t ble_link_pin_peer(const char *addr)
{
    ble_link_peer_addr_t p = { .valid = 0 };
    if (addr && *addr) {
        if (!addr_parse(addr, &p)) return ESP_ERR_INVALID_ARG;
    } else {
        /* Pin the currently-connected peer, if any. */
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) return ESP_ERR_NOT_FOUND;
        memcpy(p.val, s_peer_id.val, 6);
        p.type  = s_peer_id.type;
        p.valid = 1;
    }
    s_pinned = p;
    pinned_save_nvs();
    char pretty[24];
    ble_link_peer_addr_format(&s_pinned, pretty, sizeof(pretty));
    ESP_LOGW(TAG, "peer pinned: %s - other advertisers with our service are ignored",
             pretty);
    return ESP_OK;
}

void ble_link_unpin_peer(void)
{
    if (!s_pinned.valid) return;
    s_pinned.valid = 0;
    pinned_save_nvs();
    ESP_LOGW(TAG, "peer unpinned - the scanner will accept any matching device");
}

esp_err_t ble_link_forget_bonds(void)
{
    /* Ordinary head forget is identity scoped; HID keys must survive it. */
    struct ble_gap_conn_desc desc;
    ble_addr_t identity;
    if (s_conn != BLE_HS_CONN_HANDLE_NONE && !ble_gap_conn_find(s_conn, &desc))
        identity=desc.peer_id_addr;
    else if (s_pinned.valid) {
        identity.type=s_pinned.type;
        memcpy(identity.val,s_pinned.val,6);
    } else return ESP_ERR_NOT_FOUND;
    int rc = ble_gap_unpair(&identity);
    if (rc != 0) {
        ESP_LOGE(TAG, "head unpair rc=%d", rc);
        return ESP_FAIL;
    }
    ESP_LOGW(TAG, "head identity bond removed; HID bonds retained");

    if (s_conn != BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    return ESP_OK;
}

esp_err_t ble_link_rssi(int *rssi)
{
    int8_t value;
    uint16_t conn = s_conn;
    if (!rssi) return ESP_ERR_INVALID_ARG;
    if (conn == BLE_HS_CONN_HANDLE_NONE) return ESP_ERR_INVALID_STATE;
    if (ble_gap_conn_rssi(conn, &value) != 0) return ESP_FAIL;
    *rssi = value;
    return ESP_OK;
}

const char *ble_link_radio_user(void)
{
    if (__atomic_load_n(&s_c6_inhibit, __ATOMIC_ACQUIRE)) return "an update";
    if (s_sdk_peripheral) return "an app on Bluetooth";
    return s_run && (s_conn != BLE_HS_CONN_HANDLE_NONE || ble_gap_conn_active()) ? "a Bluetooth connection" : NULL;
}
void ble_link_radio_hold(bool hold)
{
    __atomic_store_n(&s_radio_hold, hold, __ATOMIC_RELEASE);
    start_scan();                        /* the host task looks again what it should do */
}

bool ble_link_is_connected(void)
{
    return s_conn != BLE_HS_CONN_HANDLE_NONE;
}

static esp_err_t start_mode(bool passive, unsigned observer)
{
    if (!ls_board_hw_c6_fitted()) return ESP_ERR_NOT_SUPPORTED;
    portENTER_CRITICAL(&s_start_mux);
    bool busy = __atomic_load_n(&s_c6_inhibit, __ATOMIC_ACQUIRE) ||
                s_starting || (observer != 6 && s_sdk_peripheral) ||
                (observer == 6 && (s_primary || s_sweep_observer || s_rid_observer || s_find_observer || s_hid_observer || s_sdk_observer)) || (!observer && s_primary && (passive || s_passive));
    bool warm = s_run;
    if (!busy) {
        if (observer==6) s_sdk_peripheral = true;
        else if (observer==5) s_sdk_observer = true;
        else if (observer==4) s_hid_observer = true;
        else if (observer==3) s_find_observer = true;
        else if (observer==2) s_rid_observer = true;
        else if (observer) s_sweep_observer = true;
        else {s_primary = true;s_passive = passive;}
        if (!warm) {s_starting = true;s_passive = passive;}
    }
    portEXIT_CRITICAL(&s_start_mux);
    if (busy) return ESP_ERR_INVALID_STATE;
    if (warm) {
        if (!observer && !passive) {
            if (!workers_start()) {     /* observers ran without them */
                stop_mode(0);
                return ESP_ERR_NO_MEM;
            }
            ble_link_rescan();
        }
        else start_scan();
        return ESP_OK;
    }
    esp_err_t rc = link_start();
    portENTER_CRITICAL(&s_start_mux);
    s_starting = false;
    if (rc != ESP_OK) {
        if (observer==6) s_sdk_peripheral = false;
        else if (observer==5) s_sdk_observer = false;
        else if (observer==4) s_hid_observer = false;
        else if (observer==3) s_find_observer = false;
        else if (observer==2) s_rid_observer = false;
        else if (observer) s_sweep_observer = false;
        else s_primary = false;
    }
    bool abandoned = !s_primary && !s_sweep_observer && !s_rid_observer && !s_find_observer && !s_hid_observer && !s_sdk_observer && !s_sdk_peripheral;
    portEXIT_CRITICAL(&s_start_mux);
    if (rc == ESP_OK && abandoned) stop_mode(true);
    return rc;
}

esp_err_t ble_link_start(void) { return start_mode(false, false); }

static void c6_host_stopped(int status, void *arg)
{
    (void)arg;
    s_c6_stop_error = status;
    __atomic_store_n(&s_c6_stopped, true, __ATOMIC_RELEASE);
}

/* The host is stopped, so nothing on the P4 uses the controller any more. Some
   C6 images answer the disable RPC with -1 (FeatureControl, seen on ESP-Hosted
   2.12.9 with the monitor forwarder); the C6 restarts after its update anyway,
   so a refused disable must not stop the update. */
static esp_err_t c6_controller_off(void)
{
    esp_err_t e = esp_hosted_bt_controller_disable();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE)
        ESP_LOGW(TAG, "C6 BT controller disable refused (%s); host stopped, going on", esp_err_to_name(e));
    return ESP_OK;
}

esp_err_t ble_link_c6_quiesce(void)
{
    portENTER_CRITICAL(&s_start_mux);
    __atomic_store_n(&s_c6_inhibit, true, __ATOMIC_RELEASE);
    portEXIT_CRITICAL(&s_start_mux);
    int64_t until = esp_timer_get_time() + 10000000;
    for (;;) {
        portENTER_CRITICAL(&s_start_mux);
        bool starting = s_starting;
        if (!starting) s_primary = s_sweep_observer = s_rid_observer = s_find_observer = s_sdk_observer = s_hid_observer = s_sdk_peripheral = false;
        portEXIT_CRITICAL(&s_start_mux);
        if (!starting) break;
        if (esp_timer_get_time() >= until) return ESP_ERR_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (!s_stack_up) return c6_controller_off();
    stop_mode(0);
    /* Unlike just cancelling discovery, this also prevents NimBLE from
     * resynchronizing itself while Hosted's SDIO/RPC transport is rebuilt. */
    static struct ble_hs_stop_listener listener;
    int rc = ble_hs_stop(&listener, c6_host_stopped, NULL);
    if (rc == BLE_HS_EALREADY) c6_host_stopped(0, NULL);
    else if (rc && rc != BLE_HS_EBUSY) return ESP_FAIL;
    do {
        if (__atomic_load_n(&s_c6_stopped, __ATOMIC_ACQUIRE)) {
            if (s_c6_stop_error) return ESP_FAIL;
            s_scanning = false;
            return c6_controller_off();
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    } while (esp_timer_get_time() < until);
    return ESP_ERR_TIMEOUT;
}
esp_err_t ble_link_hid_observer(bool on) { if(on)return start_mode(true,4);stop_mode(4);return ESP_OK; }
esp_err_t ble_link_sweep_observer(bool on)
{
    if (on) return start_mode(true, true);
    stop_mode(true);
    return ESP_OK;
}

esp_err_t ble_link_rid_observer(bool on)
{
    if (on) return start_mode(true, 2);
    stop_mode(2);
    return ESP_OK;
}
esp_err_t ble_link_find_observer(bool on)
{
    if (on) return start_mode(true, 3);
    stop_mode(3);
    return ESP_OK;
}

void ble_link_receiver(bool *running, bool *scanning, bool *failed)
{
    *running=s_run; *scanning=s_run && s_scanning; *failed=s_run && s_scan_failed;
}

int ls_lap_ble_lease(bool on) {
    if (!on) { stop_mode(5); return 0; }
    const esp_err_t e = start_mode(true, 5);
    if (e != ESP_OK) ESP_LOGW(TAG, "app BLE lease refused: %s", esp_err_to_name(e));
    return e == ESP_OK ? 0 : LAP_IO_EBUSY;
}

#if CONFIG_LS_LAP_BLE_ADVERTISER
int ls_lap_peripheral_lease(bool on) {
    if (on) return start_mode(true,6)==ESP_OK ? 0 : LAP_IO_EBUSY;
    stop_mode(6); return 0;
}
#endif

bool ble_link_peripheral_owned(void) { return __atomic_load_n(&s_sdk_peripheral, __ATOMIC_ACQUIRE); }

/* Queue admission and idle release are serialized with peripheral acquisition.
 * Called under HID's queue lock; never allocate, start a task, or post events. */
bool ble_link_hid_command_claim(void) {
    portENTER_CRITICAL(&s_start_mux);
    bool ok=!s_sdk_peripheral && !s_c6_inhibit;
    if(ok)s_hid_observer=true;
    portEXIT_CRITICAL(&s_start_mux);
    return ok;
}
void ble_link_hid_idle_release(void) {
    portENTER_CRITICAL(&s_start_mux);
    s_hid_observer=false;
    portEXIT_CRITICAL(&s_start_mux);
}
