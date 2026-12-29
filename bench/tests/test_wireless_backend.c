#include "ls_test.h"
#include "../../main/ls_wireless.c"

static int starts, scans, leaves, rid_starts, rid_stops;
static bool running, scanning, scan_failed, lent;
bool ls_c6_sdr_pausing(void) { return lent; }
static uint64_t lent_us;
static const char *lent_to;
void ls_c6_sdr_status(ls_c6_sdr_status_t *o) { memset(o, 0, sizeof(*o)); o->paused_us = lent_us; }
ls_radio_err_t ls_radio_endpoint_try_get(const char *id, ls_radio_endpoint_info_t *o)
{
    if (!lent_to) return LS_RADIO_ERR_BUSY;
    memset(o, 0, sizeof(*o)); o->leased = true; snprintf(o->owner, sizeof(o->owner), "%s", lent_to);
    return LS_RADIO_OK;
}
LS_CASE(the_app_that_has_the_chip_is_named)
{
    char who[32]; int64_t since;
    LS_CHECK(!ls_wireless_lent(who, &since) && !who[0]);
    lent_us = 5000000;
    LS_CHECK(ls_wireless_lent(who, &since) && !who[0] && since == 5000000);   /* registry busy: no name yet */
    lent_to = "SPECTRE";
    LS_CHECK(ls_wireless_lent(who, &since) && !strcmp(who, "SPECTRE"));
    lent_to = NULL;
    LS_CHECK(ls_wireless_lent(who, &since) && !strcmp(who, "SPECTRE"));       /* busy again: the name stays */
    lent_us = 9000000; lent_to = "SWEEP";
    LS_CHECK(ls_wireless_lent(who, &since) && !strcmp(who, "SWEEP") && since == 9000000);
    lent_us = 0; lent_to = NULL;
    LS_CHECK(!ls_wireless_lent(who, &since) && !who[0]);
}
static esp_err_t rid_result;
static char saved_join[33];
bool ls_sweep_pending(void) { return false; }
void ls_sweep_tick(void) {}
TaskHandle_t ls_flash_task_create_static(TaskFunction_t fn, const char *name,
    uint32_t bytes, void *arg, UBaseType_t priority, StackType_t *stack,
    StaticTask_t *tcb, BaseType_t core) { starts++; return (TaskHandle_t)1; }
bool ls_wifi_sta_connected(void) { return false; }
esp_err_t ls_wifi_sta_info(ls_wifi_scan_ap_t *ap) { return ESP_FAIL; }
void ls_wifi_sta_ip(char *out, int cap) { if (cap) out[0] = 0; }
void ls_wifi_sta_status(char *out, int cap) { snprintf(out, cap, "Disconnected"); }
int ls_wifi_saved_list(char names[][33], int cap) { return 0; }
int ls_wifi_sta_scan(ls_wifi_scan_ap_t *ap, int cap) { return 0; }
esp_err_t ls_wifi_sta_join(const char *ssid, const char *pass) { return ESP_OK; }
esp_err_t ls_wifi_sta_join_saved(const char *ssid) { snprintf(saved_join, 33, "%s", ssid); return ESP_OK; }
esp_err_t ls_wifi_sta_autojoin(void) { saved_join[0] = 0; return ESP_OK; }
esp_err_t ls_wifi_sta_leave(void) { return ESP_OK; }
esp_err_t ls_wifi_sta_forget_ssid(const char *ssid) { return ESP_OK; }
ble_link_state_t ble_link_state(void) { return BLE_LINK_SCANNING; }
const char *ble_link_state_name_of(ble_link_state_t state) { return "Scanning"; }
esp_err_t ble_link_start(void) { scans++; return ESP_OK; }
void ble_link_stop(void) { leaves++; }
void ble_link_peer(char *name, size_t nl, char *addr, size_t al) { if(nl) *name=0; if(al) *addr=0; }
void ble_link_stats(uint32_t *rx, uint32_t *tx, uint32_t *drop) {}
esp_err_t ble_link_rssi(int *rssi) { return ESP_FAIL; }
bool ble_link_stock_head_seen(void) { return false; }
bool ble_link_get_pinned(char *out, size_t n) { *out=0; return false; }
void ble_link_get_name_filter(char *out, size_t n) { *out=0; }
int ble_link_tel_hz(void) { return 5; }
esp_err_t ble_link_pin_peer(const char *addr) { return ESP_OK; }
void ble_link_unpin_peer(void) {}
void ble_link_set_name_filter(const char *name) {}
void ble_link_set_tel_hz(int hz) {}
static bool s_fitted = true;
bool ls_board_hw_c6_fitted(void) { return s_fitted; }
/* An add-on that shows up after boot: what a look finds, and whether its link comes up. */
static bool s_look_finds, s_ble_boot, s_wifi_boot;
static int s_looks, s_links, s_link_result;
bool ls_board_hw_c6_look(void) { s_looks++; return s_look_finds; }
int esp_hosted_connect_to_slave(void) { s_links++; return s_link_result; }
bool settings_get_ble_at_boot(void) { return s_ble_boot; }
bool settings_get_wifi_at_boot(void) { return s_wifi_boot; }
LS_CASE(a_missing_add_on_is_said_not_retried) {
    ls_wireless_snapshot_t out;
    s_fitted = false;
    ls_wireless_get(&out);
    LS_CHECK(!out.wifi_available && !out.bt_available && out.no_module);
    s_fitted = true;
    ls_wireless_get(&out);
    LS_CHECK(!out.no_module);
}
LS_CASE(cold_snapshot_reports_fitted_radios_without_starting_worker) {
    static ls_wireless_snapshot_t out;
    ls_wireless_get(&out);
    LS_CHECK(out.wifi_available && out.bt_available);
    LS_EQ_INT(starts, 0);
    LS_EQ_INT(out.bt_state, BLE_LINK_OFF);
}
LS_CASE(scan_acquires_head_intent_even_when_observer_is_scanning) {
    LS_EQ_INT(perform(LS_WIRELESS_BT_RESCAN, "", ""), ESP_OK);
    LS_EQ_INT(scans, 1);
    LS_EQ_INT(perform(LS_WIRELESS_BT_STOP, "", ""), ESP_OK);
    LS_EQ_INT(leaves, 1);
}
LS_CASE(saved_join_and_forget_have_explicit_targets) {
    LS_EQ_INT(perform(LS_WIRELESS_SAVED, "weaker AP", ""), ESP_OK);
    LS_CHECK(!strcmp(saved_join, "weaker AP"));
    LS_EQ_INT(perform(LS_WIRELESS_FORGET, "", ""), ESP_ERR_INVALID_ARG);
}

esp_err_t ble_link_rid_observer(bool on) { if(on) rid_starts++;else rid_stops++;return rid_result; }
void ble_link_receiver(bool *run,bool *scan,bool *failed) { *run=running;*scan=scanning;*failed=scan_failed; }
LS_CASE(drones_receiver_request_runs_on_worker_and_reports_real_state) {
    LS_EQ_INT(ls_wireless_rid_status(),LS_RID_RX_OFF);
    int initial_starts=starts, initial_leaves=leaves;
    int before=rid_starts;ls_wireless_rid_request(true);LS_EQ_INT(rid_starts,before);
    LS_EQ_INT(ls_wireless_rid_status(),LS_RID_RX_STARTING);
    rid_tick();LS_EQ_INT(rid_starts,before+1);LS_CHECK(s_rid_owned);
    ls_wireless_rid_request(true);rid_tick();LS_EQ_INT(rid_starts,before+2);
    running=true;LS_EQ_INT(ls_wireless_rid_status(),LS_RID_RX_PAUSED);
    scan_failed=true;LS_EQ_INT(ls_wireless_rid_status(),LS_RID_RX_FAILED);scan_failed=false;
    scanning=true;LS_EQ_INT(ls_wireless_rid_status(),LS_RID_RX_LISTENING);
    /* While the coprocessor records for an app nothing else may claim to listen. */
    lent=true;LS_EQ_INT(ls_wireless_rid_status(),LS_RID_RX_LENT);lent=false;
    LS_EQ_INT(ls_wireless_rid_status(),LS_RID_RX_LISTENING);
    ls_wireless_rid_request(false);rid_tick();LS_EQ_INT(rid_stops,1);
    LS_EQ_INT(leaves,initial_leaves);LS_EQ_INT(ls_wireless_rid_status(),LS_RID_RX_LISTENING);
    running=scanning=false;rid_result=ESP_FAIL;
    ls_wireless_rid_request(true);rid_tick();LS_EQ_INT(ls_wireless_rid_status(),LS_RID_RX_FAILED);
    LS_CHECK(!s_rid_owned && !s_rid_requested);
    rid_result=ESP_OK;ls_wireless_rid_request(true);rid_tick();LS_CHECK(s_rid_owned);
    ls_wireless_rid_request(false);rid_tick();
    starts=initial_starts;s_worker=false;s_worker_task=NULL;
}

static int find_starts, find_stops;
static esp_err_t find_result;
esp_err_t ble_link_find_observer(bool on) {
    if (on) find_starts++; else find_stops++;
    return find_result;
}
LS_CASE(compass_observer_reconciles_on_worker_and_retries_without_head_rescan) {
    int initial_starts=starts, initial_scans=scans, initial_leaves=leaves;
    ls_wireless_find_ble(true);
    LS_CHECK(s_find_ble_requested && !s_find_ble_owned);
    LS_EQ_INT(find_starts, 0);
    find_result=ESP_FAIL;find_ble_tick(s_find_ble_requested);
    LS_CHECK(!s_find_ble_owned);
    find_result=ESP_OK;find_ble_tick(s_find_ble_requested);
    LS_CHECK(s_find_ble_owned);LS_EQ_INT(find_starts, 2);
    find_ble_tick(true);LS_EQ_INT(find_starts, 2);
    ls_wireless_find_ble(false);LS_CHECK(s_find_ble_owned);
    find_ble_tick(s_find_ble_requested);LS_CHECK(!s_find_ble_owned);
    LS_EQ_INT(find_stops, 1);LS_EQ_INT(scans, initial_scans);LS_EQ_INT(leaves, initial_leaves);
    starts=initial_starts;s_worker=false;s_worker_task=NULL;
}

LS_CASE(a_late_add_on_is_looked_for_every_five_seconds_and_joins_as_at_boot) {
    const int bt = scans;
    s_ble_boot = s_wifi_boot = true;
    late_addon();                                   /* fitted: nothing to look for */
    LS_EQ_INT(s_looks, 0);
    s_fitted = false;
    ls_shim_time_advance(10000000);
    late_addon(); late_addon();
    LS_EQ_INT(s_looks, 1);
    LS_EQ_INT(s_links, 0);
    ls_shim_time_advance(6000000);
    s_look_finds = true; s_link_result = -1;        /* there, but its link does not come up */
    snprintf(saved_join, sizeof(saved_join), "kept");
    late_addon();
    LS_EQ_INT(s_links, 1);
    LS_EQ_INT(scans, bt);
    LS_CHECK(!strcmp(saved_join, "kept"));
    ls_shim_time_advance(6000000);
    s_link_result = 0; s_ble_boot = false;          /* only Wi-Fi was on at boot */
    late_addon();
    LS_EQ_INT(s_links, 2);
    LS_EQ_INT(scans, bt);
    LS_CHECK(!saved_join[0]);
    s_fitted = true;
}
