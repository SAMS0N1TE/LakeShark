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
 * observer scan running beside the link for the wardrive helper.
 *
 * A second connection may be a Bluetooth mouse host (node_hid.c, `pad to
 * hid`): it pairs, only its own characteristics ask for encryption. A new
 * connection is nobody's until it shows what it is: the P4 subscribes to EVT
 * or writes CMD, a HID host subscribes to a report or encrypts. */
#include "node.h"
#include "node_napp.h"
#include "node_hid.h"
#include <stdatomic.h>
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
#include "host/ble_store.h"
void ble_store_config_init(void);

#define UUID_LS(b) BLE_UUID128_INIT(0x68, 0x53, 0x65, 0x6b, 0x61, 0x4c, 0x00, 0x80, 0x45, 0x44, 0x4f, 0x4e, b, 0x00, 0x73, 0x6c)
static const ble_uuid128_t svc_uuid = UUID_LS(0x01);
static const ble_uuid128_t cmd_uuid = UUID_LS(0x02);
static const ble_uuid128_t evt_uuid = UUID_LS(0x03);

static uint16_t evt_handle;
static volatile uint16_t conn = BLE_HS_CONN_HANDLE_NONE;   /* the P4 */
static uint16_t unknown[2] = {BLE_HS_CONN_HANDLE_NONE, BLE_HS_CONN_HANDLE_NONE};   /* connected, not yet shown what they are */
static volatile bool subscribed;
static volatile unsigned mtu = 23;
static uint8_t own_addr_type;
static bool scan_wanted;
static RingbufHandle_t txq;
static unsigned tx_drops;
static atomic_uint disconnects;
static const char *adv_name;

static int gap_event(struct ble_gap_event *ev, void *arg);
static void advertise(void);

bool link_up(void) { return conn != BLE_HS_CONN_HANDLE_NONE; }
bool link_subscribed(void) { return link_up() && subscribed; }
unsigned link_drops(void) { return atomic_load_explicit(&disconnects, memory_order_relaxed); }
unsigned link_mtu(void) { return mtu; }
int link_rssi(void)
{
    int8_t r = 0;
    if(!link_up() || ble_gap_conn_rssi(conn, &r)) return 0;
    return r;
}

static void send_line(const char *s, unsigned n, unsigned generation)
{
    if(!txq) return;
    char b[sizeof(generation) + NODE_EVENT_MAX + 1];
    if(n > NODE_EVENT_MAX) return;
    memcpy(b, &generation, sizeof(generation));
    memcpy(b + sizeof(generation), s, n);
    b[sizeof(generation) + n++] = '\n';
    if(xRingbufferSend(txq, b, sizeof(generation) + n, 0) != pdTRUE) tx_drops++;
}

void link_send_line(const char *s, unsigned n) { send_line(s, n, 0); }
void link_send_reply(unsigned generation, const char *s)
{
    if(generation && link_subscribed() && generation == link_generation()) send_line(s, strlen(s), generation);
}

static void tx_task(void *arg)
{
    (void)arg;
    for(;;) {
        size_t n;
        char *item = xRingbufferReceive(txq, &n, portMAX_DELAY);
        if(!item) continue;
        unsigned generation;
        memcpy(&generation, item, sizeof(generation));
        size_t off = sizeof(generation);
        while(off < n && link_subscribed()) {
            const uint16_t peer = conn;
            if(generation && generation != link_generation()) break;
            const unsigned m = ble_att_mtu(peer), chunk = m > 3 ? m - 3 : 20;
            const size_t len = n - off < chunk ? n - off : chunk;
            /* Leave mbufs for ATT responses: a full pool drops the P4's
             * write response and the P4 gives the link up. */
            if(os_msys_num_free() < 8) { vTaskDelay(pdMS_TO_TICKS(4)); continue; }
            struct os_mbuf *om = ble_hs_mbuf_from_flat(item + off, len);
            int e = om ? ble_gatts_notify_custom(peer, evt_handle, om) : BLE_HS_ENOMEM;
            if(e == 0) { off += len; continue; }
            if(e == BLE_HS_ENOMEM) { vTaskDelay(pdMS_TO_TICKS(5)); continue; }
            break; /* link gone */
        }
        vRingbufferReturnItem(txq, item);
    }
}

static void forget_unknown(uint16_t c)
{
    for(int i = 0; i < 2; i++) if(unknown[i] == c) unknown[i] = BLE_HS_CONN_HANDLE_NONE;
}
/* c showed it is the P4 */
static volatile unsigned link_gen;
unsigned link_generation(void) { return link_gen; }
static void is_p4(uint16_t c)
{
    if(conn == c) return;
    forget_unknown(c);
    link_gen++;
    conn = c;
    mtu = ble_att_mtu(c);
    snprintf(V.note, sizeof(V.note), "P4 linked");
}
static void maybe_advertise(void);

static int chr_access(uint16_t c, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    (void)attr; (void)arg;
    if(ctx->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if(!hid_claims(c) && conn == BLE_HS_CONN_HANDLE_NONE) is_p4(c);
        const unsigned generation = c == conn && subscribed ? link_generation() : 0;
        char b[NODE_LINE_MAX + 1];
        uint16_t len = 0;
        if(ble_hs_mbuf_to_flat(ctx->om, b, sizeof(b) - 1, &len)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        b[len] = 0;
        char *p = b;
        while(*p) {
            char *e = strpbrk(p, "\r\n");
            if(e) *e = 0;
            if(*p) node_submit_link(p, generation);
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
    static const ble_uuid16_t hid_uuid = BLE_UUID16_INIT(0x1812);
    if(hid_enabled()) {                  /* a mouse, to a phone or a PC looking for one */
        f.uuids16 = &hid_uuid;
        f.num_uuids16 = 1;
        f.uuids16_is_complete = 0;
        f.appearance = 0x03C2;
        f.appearance_is_present = 1;
    }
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

/* Advertise while someone may still come: the P4 when it is not here, a
 * mouse host when HID is on and none is paired; two connections at most. */
static void maybe_advertise(void)
{
    int used = conn != BLE_HS_CONN_HANDLE_NONE;
    for(int i = 0; i < 2; i++) used += unknown[i] != BLE_HS_CONN_HANDLE_NONE;
    used += hid_host() != BLE_HS_CONN_HANDLE_NONE;
    const bool p4_slot = conn == BLE_HS_CONN_HANDLE_NONE && unknown[0] == BLE_HS_CONN_HANDLE_NONE &&
                         unknown[1] == BLE_HS_CONN_HANDLE_NONE;
    const bool hid_slot = hid_enabled() && hid_host() == BLE_HS_CONN_HANDLE_NONE;
    const bool want = used < 2 && (p4_slot || hid_slot);
    if(!want) { if(ble_gap_adv_active()) ble_gap_adv_stop(); return; }
    if(ble_gap_adv_active()) ble_gap_adv_stop();   /* the fields may have changed (HID on or off) */
    advertise();
}
void link_readvertise(void) { if(ble_hs_synced()) maybe_advertise(); }

static int disc_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    if(ev->type == BLE_GAP_EVENT_DISC) {
        scan_ble_advert(ev->disc.addr.val, ev->disc.addr.type, ev->disc.rssi, ev->disc.data, ev->disc.length_data);
        napp_ble_in(ev->disc.addr.val, ev->disc.addr.type, ev->disc.event_type, ev->disc.rssi, ev->disc.data, ev->disc.length_data);
        drones_ble(ev->disc.addr.val, ev->disc.addr.type, ev->disc.rssi, ev->disc.data, ev->disc.length_data);
    } else if(ev->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        if(scan_wanted) link_scan(true);
    }
    return 0;
}

static unsigned scan_who;
int link_scan_for(unsigned who, bool on)
{
    const unsigned w = on ? __atomic_or_fetch(&scan_who, who, __ATOMIC_ACQ_REL)
                          : __atomic_and_fetch(&scan_who, ~who, __ATOMIC_ACQ_REL);
    return link_scan(w != 0);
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

static bool c_is_p4(uint16_t c) { return conn != BLE_HS_CONN_HANDLE_NONE && c == conn; }

/* A BLE HID mouse feels slow at the default connection interval. Once the
 * host subscribes to a report, ask for 7.5..15 ms; the host may hold it off
 * but usually grants it. Never asked of the P4 link. */
static void hid_fast_link(uint16_t c)
{
    const struct ble_gap_upd_params p = {.itvl_min = 6, .itvl_max = 12, .latency = 0, .supervision_timeout = 400};
    ble_gap_update_params(c, &p);
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch(ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if(ev->connect.status == 0) {
            const uint16_t c = ev->connect.conn_handle;
            if(unknown[0] == BLE_HS_CONN_HANDLE_NONE) unknown[0] = c;
            else unknown[1] = c;
        }
        maybe_advertise();
        break;
    case BLE_GAP_EVENT_DISCONNECT: {
        const uint16_t c = ev->disconnect.conn.conn_handle;
        forget_unknown(c);
        if(hid_claims(c)) hid_gone(c);
        if(c == conn) {
            atomic_fetch_add_explicit(&disconnects, 1, memory_order_relaxed);
            conn = BLE_HS_CONN_HANDLE_NONE;
            subscribed = false;
            snprintf(V.note, sizeof(V.note), "P4 lost (%d)", ev->disconnect.reason);
            printf("link: disconnected reason 0x%x\n", ev->disconnect.reason);
        }
        maybe_advertise();
        if(scan_wanted) link_scan(true);
        break;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE:
        maybe_advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE: {
        const uint16_t c = ev->subscribe.conn_handle;
        if(ev->subscribe.attr_handle == evt_handle) {
            if(ev->subscribe.cur_notify) is_p4(c);
            if(c == conn) {
                subscribed = ev->subscribe.cur_notify;
                if(subscribed) node_submit("hello");
            }
        } else {
            hid_subscribe(c, ev->subscribe.attr_handle, ev->subscribe.cur_notify);
            if(hid_claims(c)) { forget_unknown(c); if(ev->subscribe.cur_notify) hid_fast_link(c); }
        }
        maybe_advertise();
        break;
    }
    case BLE_GAP_EVENT_ENC_CHANGE:
        if(c_is_p4(ev->enc_change.conn_handle)) break;   /* the P4 never pairs: nothing to do */
        hid_encrypted(ev->enc_change.conn_handle, ev->enc_change.status == 0);
        if(hid_claims(ev->enc_change.conn_handle)) forget_unknown(ev->enc_change.conn_handle);
        maybe_advertise();
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* a host that lost its bond pairs again: drop the old one */
        struct ble_gap_conn_desc d;
        if(ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_MTU:
        if(ev->mtu.conn_handle == conn) mtu = ev->mtu.value;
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
    maybe_advertise();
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
    /* pairing, for a mouse host only: Just Works, bonded (the bond lives in NVS) */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_appearance_set(0x03C2);
    ble_gatts_count_cfg(svcs);
    ble_gatts_add_svcs(svcs);
    ble_gatts_count_cfg(hid_svcs());
    ble_gatts_add_svcs(hid_svcs());
    ble_store_config_init();
    ble_svc_gap_device_name_set(name);
    xTaskCreatePinnedToCore(tx_task, "node_tx", 4096, NULL, 5, NULL, 0);
    nimble_port_freertos_init(host_task);
}
