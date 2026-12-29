#ifndef LS_WIRELESS_H
#define LS_WIRELESS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_WIRELESS_APS 16
#define LS_WIRELESS_SAMPLES 60
#define LS_WIRELESS_WIFI_VALID 1
#define LS_WIRELESS_BT_VALID 2
#define LS_WIRELESS_RATE_VALID 4

typedef enum {
    LS_WIRELESS_NONE, LS_WIRELESS_SCAN, LS_WIRELESS_JOIN,
    LS_WIRELESS_SAVED, LS_WIRELESS_LEAVE, LS_WIRELESS_FORGET,
    LS_WIRELESS_BT_START, LS_WIRELESS_BT_STOP, LS_WIRELESS_BT_RESCAN,
    LS_WIRELESS_BT_PIN, LS_WIRELESS_BT_UNPIN, LS_WIRELESS_BT_FILTER, LS_WIRELESS_BT_TELEMETRY
} ls_wireless_op_t;

typedef struct {
    char ssid[33];
    int rssi, channel;
    bool secure, saved;
} ls_wireless_ap_t;

typedef struct {
    int8_t wifi, bt;
    uint8_t valid;
    uint16_t rx, tx;
} ls_wireless_sample_t;

typedef struct {
    ls_wireless_sample_t samples[LS_WIRELESS_SAMPLES];
    unsigned count, next;
    uint32_t last_ms, last_rx, last_tx;
    bool last_ready;
} ls_wireless_history_t;

typedef struct {
    bool wifi_available, bt_available, busy, wifi_connected, bt_ready;
    bool no_module;           /* the Wi-Fi/Bluetooth add-on this board takes is not fitted */
    bool wifi_running, bt_running, bt_failed;
    ls_wireless_op_t operation;
    uint32_t now_ms, scan_ms, scan_revision;
    int ap_count, bt_state;
    int saved_count;
    char saved[8][33];
    char message[80], wifi_status[112], ssid[33], ip[20];
    char bt_status[24], peer[40], address[20], pinned[20], name_filter[24];
    int tel_hz;
    int wifi_rssi, bt_rssi, channel;
    bool wifi_signal, bt_signal, stock_head_seen;
    uint32_t rx, tx, drops;
    ls_wireless_ap_t aps[LS_WIRELESS_APS];
    ls_wireless_history_t history;
} ls_wireless_snapshot_t;

typedef enum { LS_RID_RX_OFF, LS_RID_RX_UNAVAILABLE, LS_RID_RX_STARTING,
    LS_RID_RX_FAILED, LS_RID_RX_PAUSED, LS_RID_RX_LISTENING,
    LS_RID_RX_LENT,     /* the coprocessor's radio is recording for an app (c6_sdr.h): no Bluetooth, no Wi-Fi */
} ls_rid_rx_t;
/* LS_RID_RX_LENT: who has the radio, as it named itself, and since when (esp_timer). */
bool ls_wireless_lent(char who[32], int64_t *since_us);
void ls_wireless_rid_request(bool on);
/* Drone Watch's independent passive RID observer, ORed with the screen. */
void ls_wireless_drone_rid(bool on);
/* Ensure the shared observer/detector worker exists without opening a screen. */
void ls_wireless_wake(void);
ls_rid_rx_t ls_wireless_rid_status(void);
/* Who asked for Remote ID, NULL when nobody does. WARDRIVE asks by the same call. */
const char *ls_wireless_rid_watcher(void);
/* only the worker talks to the radios; draw reads one snapshot. */
void ls_wireless_set_active(bool active);
void ls_wireless_observe(bool active);
void ls_wireless_find_ble(bool active);
void ls_wireless_get(ls_wireless_snapshot_t *out);
bool ls_wireless_request(ls_wireless_op_t op, const char *ssid, const char *pass);
void ls_wireless_history_push(ls_wireless_history_t *h, uint32_t now_ms,
    int wifi, bool wifi_valid, int bt, bool bt_valid, bool ready,
    uint32_t rx, uint32_t tx);

#ifdef __cplusplus
}
#endif
#endif
