/* The node as a Bluetooth mouse and remote (HID over GATT), beside the P4
 * link. `pad to hid` turns it on: the node then advertises as a mouse too,
 * and a phone, tablet or PC pairs with it like any Bluetooth mouse (Just
 * Works, bonded, so it comes back after a restart). The P4 link never pairs:
 * only the HID characteristics ask for encryption.
 *
 * Three input reports:
 *   1 mouse     buttons (3 bits), X, Y (16 bit), wheel (8 bit)
 *   2 consumer  one 16-bit usage: volume, mute, next, previous, play
 *   3 keyboard  modifiers, reserved, six keys: arrows, Enter, Esc */
#include "node.h"
#include "node_hid.h"
#include <stdio.h>
#include <string.h>
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "os/os_mbuf.h"

#define NONE BLE_HS_CONN_HANDLE_NONE

static const uint8_t REPORT_MAP[] = {
    /* 1: mouse */
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x01, 0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x05, 0x81, 0x03,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06,
    0xC0, 0xC0,
    /* 2: consumer control */
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x03, 0x19, 0x00, 0x2A, 0xFF, 0x03,
    0x75, 0x10, 0x95, 0x01, 0x81, 0x00, 0xC0,
    /* 3: keyboard */
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x03,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
    0xC0,
};

static uint16_t h_report[3], h_batt;
static volatile uint16_t host = NONE;   /* the paired HID host */
static volatile bool on, encrypted;
static bool notify_on[3];
static uint8_t protocol = 1;
static uint32_t sent, dropped;

bool hid_enabled(void) { return on; }
bool hid_ready(void) { return on && host != NONE && encrypted; }
uint16_t hid_host(void) { return host; }

static int batt_pct(void)
{
    const float v = node_battery_v();
    if(!(v == v) || v < 3.0f) return 100;   /* on USB with no cell */
    int p = (int)((v - 3.3f) / (4.15f - 3.3f) * 100.0f + 0.5f);
    return p < 0 ? 0 : p > 100 ? 100 : p;
}

static int hid_access(uint16_t c, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    (void)c; (void)attr;
    const uintptr_t what = (uintptr_t)arg;
    if(ctx->op == BLE_GATT_ACCESS_OP_READ_DSC) {   /* report reference: id, input */
        const uint8_t ref[2] = {(uint8_t)what, 1};
        return os_mbuf_append(ctx->om, ref, 2) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    if(ctx->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if(what == 0x2A4E) {
            uint8_t m = 1;
            uint16_t n = 0;
            ble_hs_mbuf_to_flat(ctx->om, &m, 1, &n);
            if(n == 1) protocol = m;
        }
        return 0;                                    /* the control point: suspend / exit suspend */
    }
    uint8_t b[8] = {0};
    const void *src = b;
    size_t n = 0;
    switch(what) {
    case 0x2A4A: b[0] = 0x11; b[1] = 0x01; b[2] = 0; b[3] = 0x02; n = 4; break;   /* HID 1.11, normally connectable */
    case 0x2A4B: src = REPORT_MAP; n = sizeof(REPORT_MAP); break;
    case 0x2A4E: b[0] = protocol; n = 1; break;
    case 0x2A19: b[0] = (uint8_t)batt_pct(); n = 1; break;
    case 0x2A29: src = "LakeShark"; n = 9; break;
    case 0x2A50: b[0] = 0x02; b[1] = 0x3A; b[2] = 0x30; b[3] = 0x01; b[4] = 0x80; b[5] = 0x00; b[6] = 0x01; n = 7; break;   /* USB VID 0x303A, PID 0x8001 */
    case 1: n = 6; break;                            /* reports read as idle */
    case 2: n = 2; break;
    case 3: n = 8; break;
    default: return BLE_ATT_ERR_UNLIKELY;
    }
    return os_mbuf_append(ctx->om, src, n) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
}

#define ENC_R (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)
#define DSC_REF(id) \
    (struct ble_gatt_dsc_def[]){{.uuid = BLE_UUID16_DECLARE(0x2908), .att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC, \
                                 .access_cb = hid_access, .arg = (void *)(id)}, {0}}

static const struct ble_gatt_svc_def SVCS[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = BLE_UUID16_DECLARE(0x1812),
     .characteristics = (struct ble_gatt_chr_def[]){
         {.uuid = BLE_UUID16_DECLARE(0x2A4A), .access_cb = hid_access, .arg = (void *)0x2A4A, .flags = ENC_R},
         {.uuid = BLE_UUID16_DECLARE(0x2A4B), .access_cb = hid_access, .arg = (void *)0x2A4B, .flags = ENC_R},
         {.uuid = BLE_UUID16_DECLARE(0x2A4C), .access_cb = hid_access, .arg = (void *)0x2A4C,
          .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC},
         {.uuid = BLE_UUID16_DECLARE(0x2A4E), .access_cb = hid_access, .arg = (void *)0x2A4E,
          .flags = ENC_R | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC},
         {.uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = hid_access, .arg = (void *)1, .flags = ENC_R | BLE_GATT_CHR_F_NOTIFY,
          .val_handle = &h_report[0], .descriptors = DSC_REF(1)},
         {.uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = hid_access, .arg = (void *)2, .flags = ENC_R | BLE_GATT_CHR_F_NOTIFY,
          .val_handle = &h_report[1], .descriptors = DSC_REF(2)},
         {.uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = hid_access, .arg = (void *)3, .flags = ENC_R | BLE_GATT_CHR_F_NOTIFY,
          .val_handle = &h_report[2], .descriptors = DSC_REF(3)},
         {0}}},
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = BLE_UUID16_DECLARE(0x180F),
     .characteristics = (struct ble_gatt_chr_def[]){
         {.uuid = BLE_UUID16_DECLARE(0x2A19), .access_cb = hid_access, .arg = (void *)0x2A19,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_batt},
         {0}}},
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = BLE_UUID16_DECLARE(0x180A),
     .characteristics = (struct ble_gatt_chr_def[]){
         {.uuid = BLE_UUID16_DECLARE(0x2A29), .access_cb = hid_access, .arg = (void *)0x2A29, .flags = BLE_GATT_CHR_F_READ},
         {.uuid = BLE_UUID16_DECLARE(0x2A50), .access_cb = hid_access, .arg = (void *)0x2A50, .flags = BLE_GATT_CHR_F_READ},
         {0}}},
    {0}};

const struct ble_gatt_svc_def *hid_svcs(void) { return SVCS; }

void hid_enable(bool want)
{
    on = want;
    if(!want && host != NONE) ble_gap_terminate(host, BLE_ERR_REM_USER_CONN_TERM);
}

/* ---- from node_link.c's GAP handler ---- */
bool hid_claims(uint16_t c) { return host != NONE && c == host; }
void hid_subscribe(uint16_t c, uint16_t attr, bool notify)
{
    for(int i = 0; i < 3; i++)
        if(attr == h_report[i]) {
            notify_on[i] = notify;
            if(host == NONE) host = c;
        }
}
void hid_encrypted(uint16_t c, bool ok)
{
    if(!ok) return;
    if(c == host || host == NONE) { host = c; encrypted = true; }
    node_emit("PD hid paired");
}
void hid_gone(uint16_t c)
{
    if(c != host) return;
    host = NONE;
    encrypted = false;
    memset(notify_on, 0, sizeof(notify_on));
    node_emit("PD hid lost");
}

static bool report(int i, const void *data, unsigned n)
{
    if(!hid_ready() || !notify_on[i]) return false;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, n);
    if(!om) { dropped++; return false; }
    if(ble_gatts_notify_custom(host, h_report[i], om)) { dropped++; return false; }
    sent++;
    return true;
}

bool hid_mouse(int dx, int dy, unsigned buttons, int wheel)
{
    if(dx > 32767) dx = 32767;
    if(dx < -32767) dx = -32767;
    if(dy > 32767) dy = 32767;
    if(dy < -32767) dy = -32767;
    if(wheel > 127) wheel = 127;
    if(wheel < -127) wheel = -127;
    const uint8_t r[6] = {(uint8_t)(buttons & 7), (uint8_t)dx, (uint8_t)((unsigned)dx >> 8), (uint8_t)dy,
                          (uint8_t)((unsigned)dy >> 8), (uint8_t)(int8_t)wheel};
    return report(0, r, sizeof(r));
}

/* a key: pressed and let go in two reports */
bool hid_key(const char *name)
{
    static const struct { const char *n; uint16_t consumer; uint8_t key; } K[] = {
        {"vol+", 0xE9, 0}, {"vol-", 0xEA, 0}, {"mute", 0xE2, 0}, {"next", 0xB5, 0}, {"prev", 0xB6, 0}, {"play", 0xCD, 0},
        {"up", 0, 0x52}, {"down", 0, 0x51}, {"left", 0, 0x50}, {"right", 0, 0x4F}, {"enter", 0, 0x28}, {"esc", 0, 0x29},
    };
    for(unsigned i = 0; i < sizeof(K) / sizeof(K[0]); i++) {
        if(strcmp(name, K[i].n)) continue;
        if(K[i].consumer) {
            const uint8_t d[2] = {(uint8_t)K[i].consumer, (uint8_t)(K[i].consumer >> 8)}, u[2] = {0, 0};
            return report(1, d, 2) && report(1, u, 2);
        }
        const uint8_t d[8] = {0, 0, K[i].key, 0, 0, 0, 0, 0}, u[8] = {0};
        return report(2, d, 8) && report(2, u, 8);
    }
    return false;
}

void hid_status(char *out, unsigned cap)
{
    snprintf(out, cap, "hid=%s host=%s sent=%lu dropped=%lu", on ? "on" : "off",
             host == NONE ? "none" : encrypted ? "paired" : "connected", (unsigned long)sent, (unsigned long)dropped);
}

/* bonds: forget every paired host (pad hid forget) */
void hid_forget(void)
{
    if(host != NONE) ble_gap_terminate(host, BLE_ERR_REM_USER_CONN_TERM);
    ble_store_clear();
}
