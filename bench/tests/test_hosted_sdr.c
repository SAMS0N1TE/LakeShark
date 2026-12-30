/* The receiver's board side: who is asked, who is never interrupted, and that
   everybody hears again afterwards. The real main/ls_hosted_sdr.c. */
#include "ls_test.h"
#undef CONFIG_LS_C6_SDR
#define CONFIG_LS_C6_SDR 1
#define xTaskCreateStatic(...) ((void)0)
#define esp_hosted_send_custom_data fake_send
#define esp_hosted_register_custom_callback fake_register
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
esp_err_t fake_send(uint32_t id, const uint8_t *data, size_t len);
esp_err_t fake_register(uint32_t id, void (*cb)(uint32_t, const uint8_t *, size_t, void *), void *ctx);
#include "../../main/ls_hosted_sdr.c"
bool ls_c6_serve(void) { return false; }
uint32_t ls_c6_delivered(void) { return 0; }
ls_radio_err_t ls_c6_sdr_stats(ls_c6sdr_stats_t *out) { return LS_RADIO_ERR_UNSUPPORTED; }
ls_radio_err_t ls_c6_sdr_limit(unsigned pairs, unsigned looks) { return LS_RADIO_ERR_UNAVAILABLE; }
void ls_c6_sdr_consent(void) {}

static bool stuck, wifi_busy, joined, ota, cast, hotspot, capture, scanning, held, wifi_held;
static const char *ble, *watcher;
static int64_t scan_seen;
bool ls_ota_working(void) { return ota; }
bool ls_wifi_sta_connected(void) { return joined; }
bool ls_cast_active(void) { return cast; }
bool ls_wifi_running(void) { return hotspot; }
bool ls_hosted_promisc_on(void) { return capture; }
const char *ble_link_radio_user(void) { return ble; }
const char *ls_wireless_rid_watcher(void) { return watcher; }
void ble_link_receiver(bool *a, bool *b, bool *c) { *a = true; *b = scanning && (stuck || !held); *c = false; }
void ble_link_radio_hold(bool h) { held = h; }
bool ls_wifi_sdr_hold(bool h) { if (h && wifi_busy) return false; wifi_held = h; return true; }
int ls_wifi_scan_cached(ls_wifi_scan_ap_t *o, int n, int64_t *seen) { *seen = scan_seen; return 0; }
esp_err_t fake_send(uint32_t id, const uint8_t *d, size_t n) { return id == LS_C6SDR_TO_C6 ? ESP_OK : ESP_FAIL; }
esp_err_t fake_register(uint32_t id, void (*cb)(uint32_t, const uint8_t *, size_t, void *), void *c) { return ESP_OK; }
void ls_c6_sdr_rx(const void *d, size_t n) {}
void ls_c6_sdr_tick(void) {}
bool ls_c6_sdr_pausing(void) { return held; }
void ls_c6_sdr_status(ls_c6_sdr_status_t *o) { memset(o, 0, sizeof(*o)); }
ls_radio_err_t ls_c6_sdr_memory(ls_c6sdr_memory_t *o) { return LS_RADIO_ERR_UNAVAILABLE; }
ls_radio_err_t ls_c6_sdr_confirm(void) { return LS_RADIO_OK; }
void ls_c6_sdr_init(const ls_c6_sdr_board_t *b) {}

static ls_c6_sdr_claim_t asked(char who[32]) { who[0] = 0; return claim(NULL, who); }

LS_CASE(what_cannot_wait_is_never_interrupted)
{
    char who[32];
    watcher = "DRONES";                                  /* a yes for this must not help against the rest */
    bool *const no[] = {&ota, &cast, &hotspot, &capture};
    for (int i = 0; i < 4; i++) {
        *no[i] = true;
        LS_EQ_INT(asked(who), LS_C6_SDR_NO);
        LS_CHECK(who[0]);
        *no[i] = false;
    }
    ble = "a Bluetooth connection";
    LS_EQ_INT(asked(who), LS_C6_SDR_NO);
    LS_CHECK(!strcmp(who, ble));
    ble = watcher = NULL;
    LS_EQ_INT(asked(who), LS_C6_SDR_FREE);
}
LS_CASE(whoever_listens_is_asked_about_by_name)
{
    char who[32];
    watcher = "Remote ID";
    LS_EQ_INT(asked(who), LS_C6_SDR_ASK);
    LS_CHECK(!strcmp(who, watcher));
    watcher = NULL;
    scanning = true;
    LS_EQ_INT(asked(who), LS_C6_SDR_ASK);
    scanning = false;
    scan_seen = esp_timer_get_time() - 5000000;          /* WARDRIVE on Wi-Fi alone */
    LS_EQ_INT(asked(who), LS_C6_SDR_ASK);
    scan_seen -= 60000000;
    LS_EQ_INT(asked(who), LS_C6_SDR_FREE);
    scan_seen = 0;
}
LS_CASE(a_joined_network_is_part_of_the_question)
{
    char who[32];
    joined = true;
    LS_EQ_INT(asked(who), LS_C6_SDR_ASK);
    LS_CHECK(!strcmp(who, "Wi-Fi, may drop for a moment"));
    watcher = "Remote ID";
    LS_EQ_INT(asked(who), LS_C6_SDR_ASK);
    LS_CHECK(!strcmp(who, "Remote ID, Wi-Fi may drop"));
    joined = false;
    watcher = NULL;
}
LS_CASE(all_hear_again_after)
{
    bool a, b, c;
    scanning = true;
    others_off(NULL);
    ble_link_receiver(&a, &b, &c);
    LS_CHECK(held && wifi_held && !b);
    others_on(NULL);
    ble_link_receiver(&a, &b, &c);
    LS_CHECK(!held && !wifi_held && b);
    scanning = false;
}

LS_CASE(scan_timeout_or_an_active_operation_cannot_lend)
{
    wifi_busy = true;
    LS_CHECK(!others_off(NULL));
    LS_CHECK(!held && !wifi_held);
    wifi_busy = false;
    stuck = scanning = true;
    LS_CHECK(!others_off(NULL));
    LS_CHECK(!held && !wifi_held);
    stuck = scanning = false;
}

static uint32_t trial_hz;
static bool trial_pause;
void cell_monitor_init(void) {}
bool cell_monitor_c6_trial(uint32_t hz, bool consent)
{
    if (!cell_c6_lte_hz(hz)) return false;
    trial_hz = hz;
    trial_pause = consent;
    return true;
}
bool cell_monitor_c6_trial_busy(void) { return trial_hz != 0; }
void cell_monitor_c6_trial_stop(void) { trial_hz = 0; }

LS_CASE(c6_trial_pauses_wireless_only_by_explicit_request)
{
    char *args[] = {"lte", "1960000", "pause"};
    char *end[] = {"lte", "stop"};
    ls_hosted_sdr_console(2, args);
    LS_EQ_INT(trial_hz, 1960000000u);
    LS_CHECK(!trial_pause);
    ls_hosted_sdr_console(2, end);
    LS_CHECK(!cell_monitor_c6_trial_busy());
    ls_hosted_sdr_console(3, args);
    LS_CHECK(trial_pause);
    ls_hosted_sdr_console(2, end);
    args[1] = "1960000junk";
    ls_hosted_sdr_console(3, args);
    LS_CHECK(!cell_monitor_c6_trial_busy());
    LS_CHECK(esp_rom_crc32_le(0, (const uint8_t *)"123456789", 9) == UINT32_C(0xcbf43926));
}
