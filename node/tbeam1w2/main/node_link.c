/* BLE link to the P4: NimBLE peripheral with one LakeShark Node service.
 *
 *   service 6c730001-4e4f-4445-8000-4c616b655368
 *   CMD     6c730002-...  write / write without response: command text, one
 *                         or more lines ('\n' separated)
 *   EVT     6c730003-...  notify: event text. Every line ends in '\n'; a line
 *                         longer than the ATT payload arrives in several
 *                         notifications, so the P4 joins until '\n'.
 *
 * No pairing, no bonding, and the node never asks for a connection parameter
 * update (the P4's own BLE stack does not want one). The node keeps an
 * observer scan running beside the link for the wardrive helper. */
#include "node.h"
#include <string.h>
#include <stdio.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "os/os_mbuf.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define UUID_LS(b) BLE_UUID128_INIT(0x68, 0x53, 0x65, 0x6b, 0x61, 0x4c, 0x00, 0x80, 0x45, 0x44, 0x4f, 0x4e, b, 0x00, 0x73, 0x6c)
static const ble_uuid128_t svc_uuid = UUID_LS(0x01);
static const ble_uuid128_t cmd_uuid = UUID_LS(0x02);
static const ble_uuid128_t evt_uuid = UUID_LS(0x03);

static uint16_t evt_handle;
static volatile uint16_t conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool subscribed;
static volatile unsigned mtu = 23;
static uint8_t own_addr_type;
static bool scan_wanted;
static RingbufHandle_t txq;
static unsigned tx_drops;
static const char *adv_name;

static int gap_event(struct ble_gap_event *ev, void *arg);
static void advertise(void);

bool link_up(void) { return conn != BLE_HS_CONN_HANDLE_NONE; }
bool link_subscribed(void) { return link_up() && subscribed; }
unsigned link_mtu(void) { return mtu; }
int link_rssi(void)
{
    int8_t r = 0;
    if(!link_up() || ble_gap_conn_rssi(conn, &r)) return 0;
    return r;
}

void link_send_line(const char *s, unsigned n)
{
    if(!txq) return;
    char b[NODE_LINE_MAX + 2];
    if(n > NODE_LINE_MAX) n = NODE_LINE_MAX;
    memcpy(b, s, n);
    b[n++] = '\n';
    if(xRingbufferSend(txq, b, n, 0) != pdTRUE) tx_drops++;
}

static void tx_task(void *arg)
{
    (void)arg;
    for(;;) {
        size_t n;
        char *item = xRingbufferReceive(txq, &n, portMAX_DELAY);
        if(!item) continue;
        size_t off = 0;
        while(off < n && link_subscribed()) {
            const unsigned chunk = mtu > 3 ? mtu - 3 : 20;
            const size_t len = n - off < chunk ? n - off : chunk;
            /* Leave mbufs for ATT responses: a full pool drops the P4's
             * write response and the P4 gives the link up. */
            if(os_msys_num_free() < 8) { vTaskDelay(pdMS_TO_TICKS(4)); continue; }
            struct os_mbuf *om = ble_hs_mbuf_from_flat(item + off, len);
            int e = om ? ble_gatts_notify_custom(conn, evt_handle, om) : BLE_HS_ENOMEM;
            if(e == 0) { off += len; continue; }
            if(e == BLE_HS_ENOMEM) { vTaskDelay(pdMS_TO_TICKS(5)); continue; }
            break; /* link gone */
        }
        vRingbufferReturnItem(txq, item);
    }
}

static int chr_access(uint16_t c, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    (void)c; (void)attr; (void)arg;
    if(ctx->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        char b[NODE_LINE_MAX + 1];
        uint16_t len = 0;
        if(ble_hs_mbuf_to_flat(ctx->om, b, sizeof(b) - 1, &len)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        b[len] = 0;
        char *p = b;
        while(*p) {
            char *e = strpbrk(p, "\r\n");
            if(e) *e = 0;
            if(*p) node_submit(p);
            if(!e) break;
            p = e + 1;
        }
        return 0;
    }
    if(ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        static const char hi[] = "LakeShark Node " NODE_FW "\n";
        return os_mbuf_append(ctx->om, hi, sizeof(hi) - 1) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def svcs[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &svc_uuid.u,
     .characteristics = (struct ble_gatt_chr_def[]){
         {.uuid = &cmd_uuid.u, .access_cb = chr_access, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP},
         {.uuid = &evt_uuid.u, .access_cb = chr_access, .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ,
          .val_handle = &evt_handle},
         {0}}},
    {0}};

/* Scan response: name plus a status record any LakeShark can read without
 * connecting: company 0xFFFF, "LS", job, wardrive, battery in 0.05 V steps. */
void link_adv_status(void)
{
    if(!adv_name || link_up()) return;
    struct ble_hs_adv_fields rsp = {0};
    rsp.name = (const uint8_t *)adv_name;
    rsp.name_len = strlen(adv_name);
    rsp.name_is_complete = 1;
    const float vb = node_battery_v();
    uint8_t mfg[7] = {0xFF, 0xFF, 'L', 'S', (uint8_t)job_current(), (uint8_t)wd_on(),
                      (uint8_t)(vb == vb && vb > 0 ? (vb * 20 > 255 ? 255 : vb * 20) : 0)};
    rsp.mfg_data = mfg;
    rsp.mfg_data_len = sizeof(mfg);
    ble_gap_adv_rsp_set_fields(&rsp);
}

static void advertise(void)
{
    struct ble_hs_adv_fields f = {0};
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = (ble_uuid128_t *)&svc_uuid;
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    int e = ble_gap_adv_set_fields(&f);
    if(e) { printf("link: adv fields %d\n", e); return; }
    link_adv_status();
    struct ble_gap_adv_params p = {0};
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = BLE_GAP_ADV_ITVL_MS(100);
    p.itvl_max = BLE_GAP_ADV_ITVL_MS(150);
    e = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if(e && e != BLE_HS_EALREADY) printf("link: adv start %d\n", e);
}

static int disc_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    if(ev->type == BLE_GAP_EVENT_DISC) {
        scan_ble_advert(ev->disc.addr.val, ev->disc.addr.type, ev->disc.rssi, ev->disc.data, ev->disc.length_data);
    } else if(ev->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        if(scan_wanted) link_scan(true);
    }
    return 0;
}

int link_scan(bool on)
{
    scan_wanted = on;
    if(!ble_hs_synced()) return 0;
    if(!on) { ble_gap_disc_cancel(); return 0; }
    if(ble_gap_disc_active()) return 0;
    /* Passive, 30 ms of every 100 ms: leaves air time for Wi-Fi and the link. */
    struct ble_gap_disc_params dp = {.itvl = 160, .window = 48, .passive = 1, .filter_duplicates = 0};
    int e = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &dp, disc_event, NULL);
    if(e) printf("link: scan start %d\n", e);
    return e;
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch(ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if(ev->connect.status == 0) {
            conn = ev->connect.conn_handle;
            mtu = 23;
            snprintf(V.note, sizeof(V.note), "P4 linked");
        } else {
            advertise();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        conn = BLE_HS_CONN_HANDLE_NONE;
        subscribed = false;
        snprintf(V.note, sizeof(V.note), "P4 lost (%d)", ev->disconnect.reason);
        printf("link: disconnected reason 0x%x\n", ev->disconnect.reason);
        advertise();
        if(scan_wanted) link_scan(true);
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if(!link_up()) advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if(ev->subscribe.attr_handle == evt_handle) {
            subscribed = ev->subscribe.cur_notify;
            if(subscribed) node_submit("hello");
        }
        break;
    case BLE_GAP_EVENT_MTU:
        mtu = ev->mtu.value;
        break;
    default:
        break;
    }
    return 0;
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &own_addr_type);
    advertise();
    if(scan_wanted) link_scan(true);
}

static void on_reset(int reason) { printf("link: host reset %d\n", reason); }

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void link_init(const char *name)
{
    adv_name = name;
    txq = xRingbufferCreate(8192, RINGBUF_TYPE_NOSPLIT);
    if(nimble_port_init() != ESP_OK) { printf("link: nimble init failed\n"); return; }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_gatts_count_cfg(svcs);
    ble_gatts_add_svcs(svcs);
    ble_svc_gap_device_name_set(name);
    xTaskCreatePinnedToCore(tx_task, "node_tx", 4096, NULL, 5, NULL, 0);
    nimble_port_freertos_init(host_task);
}
