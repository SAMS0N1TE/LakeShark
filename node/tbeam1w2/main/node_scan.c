/* Wardrive helper: the S3's own Wi-Fi and BLE, beside whatever the LR2021 is
 * doing. The P4 keeps its radios on its own work and gets:
 *
 *   WF <bssid> <rssi> <ch> <auth> <ssid>      new AP, or seen again after 60 s
 *   BL <addr> <atype> <rssi> <kind> <name>     new BLE device, or again after 60 s
 *   DT tracker <addr> <kind> seen=<min> n=<sightings> rssi=<r> [moved=<m>]
 *                                              a tracker that stays with us
 *
 * Tracker kinds come from the advert itself: Apple Find My in separated mode
 * (type 0x12, the one an AirTag away from its owner sends), Tile, Samsung
 * SmartTag, Chipolo and Google's Find My Device network. Separated Find My
 * keys rotate daily, so the same address all drive long means the same tag. */
#include "node.h"
#include "node_map.h"
#include "node_sound.h"
#include "node_watch.h"
#include "napp_core.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_coexist.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define WF_MAX 2048
#define BL_MAX 1024
#define RE_EMIT_S 60

typedef struct { uint8_t a[6]; uint32_t first_s, last_s, emit_s; int8_t best; uint8_t used; } seen_t;
typedef struct {
    uint8_t a[6]; uint8_t used, kind;
    uint32_t first_s, last_s, alert_s, n;
    double lat0, lon0;
} tag_t;

static seen_t *wf, *bl;
static tag_t tags[32];
static volatile bool wd_running;
static bool wifi_ready;
static volatile bool wifi_active;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
/* New-per-minute counters: ring of 6 x 10 s buckets. */
static uint16_t wf_bucket[6], bl_bucket[6];
static unsigned bucket_at;

static uint32_t now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000u); }
bool wd_on(void) { return wd_running; }
bool wd_radio_idle(void) { return !wifi_active; }

static unsigned h6(const uint8_t *a)
{
    unsigned h = 2166136261u;
    for(int i = 0; i < 6; i++) h = (h ^ a[i]) * 16777619u;
    return h;
}

/* Open addressing; a full table forgets nothing important (counts saturate). */
static seen_t *lookup(seen_t *t, unsigned cap, const uint8_t *a, bool *fresh)
{
    unsigned i = h6(a) & (cap - 1);
    for(unsigned k = 0; k < 32; k++, i = (i + 1) & (cap - 1)) {
        if(!t[i].used) {
            memcpy(t[i].a, a, 6); t[i].used = 1; t[i].first_s = now_s(); t[i].emit_s = 0; t[i].best = -127;
            *fresh = true;
            return &t[i];
        }
        if(!memcmp(t[i].a, a, 6)) { *fresh = false; return &t[i]; }
    }
    return NULL;
}

static void buckets_roll(void)
{
    const unsigned b = (now_s() / 10) % 6;
    if(b != bucket_at) { bucket_at = b; wf_bucket[b] = 0; bl_bucket[b] = 0; }
    unsigned w = 0, l = 0;
    for(int i = 0; i < 6; i++) { w += wf_bucket[i]; l += bl_bucket[i]; }
    V.wf_new_min = w; V.bl_new_min = l;
}

/* ------------------------------------------------------------------ BLE */
static void list_note(wd_item_t *t, unsigned *n, const uint8_t a[6], const char *name, const char *auth, int8_t rssi,
                      nc_match_t m, uint8_t ch)
{
    const uint32_t s = now_s();
    int k = -1;
    for(unsigned i = 0; i < *n && k < 0; i++) if(!memcmp(t[i].a, a, 6)) k = (int)i;
    if(k < 0) {
        if(*n < WD_LIST) k = (int)(*n)++;
        else {
            for(unsigned i = 0; i < WD_LIST; i++) {
                if(nc_category(t[i].kind) == NC_TRACKER) continue;
                if(k < 0 || t[i].last_s < t[k].last_s) k = (int)i;
            }
            if(k < 0) k = 0;
            if(s - t[k].last_s < 20 && rssi < t[k].rssi) return;
        }
        memset(&t[k], 0, sizeof(t[k]));
        memcpy(t[k].a, a, 6);
        t[k].first_s = s;
        t[k].best = -127;
    }
    wd_item_t *e = &t[k];
    if(name && name[0]) strlcpy(e->name, name, sizeof(e->name));
    if(auth) strlcpy(e->auth, auth, sizeof(e->auth));
    e->rssi = rssi;
    if(rssi > e->best) e->best = rssi;
    if(nc_upgrade(e->kind, e->hint, m)) {
        e->kind = m.id;
        e->hint = m.hint;
    }
    e->ch = ch;
    if(e->n < 65535) e->n++;
    if(e->last_s != s || e->rh_n == 0) {
        if(e->rh_n < WD_RH) e->rh_n++;
        else memmove(e->rh, e->rh + 1, WD_RH - 1);
    }
    e->rh[e->rh_n - 1] = rssi;
    e->last_s = s;
}

static void tracker_seen(const uint8_t *a, int kind, int8_t rssi, bool notify)
{
    tag_t *t = NULL, *slot = NULL, *oldest = &tags[0];
    for(unsigned i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) {
        if(tags[i].used && !memcmp(tags[i].a, a, 6)) { t = &tags[i]; break; }
        if(!tags[i].used && !slot) slot = &tags[i];
        if(tags[i].last_s < oldest->last_s) oldest = &tags[i];
    }
    const uint32_t s = now_s();
    if(!t) {
        t = slot ? slot : oldest;
        memset(t, 0, sizeof(*t));
        memcpy(t->a, a, 6); t->used = 1; t->kind = (uint8_t)kind; t->first_s = s;
        t->lat0 = V.lat; t->lon0 = V.lon;
        V.tags++;
    }
    /* A gap over 10 minutes starts the count again: it was somewhere else. */
    if(t->last_s && s - t->last_s > 600) { t->first_s = s; t->n = 0; t->alert_s = 0; t->lat0 = V.lat; t->lon0 = V.lon; }
    t->last_s = s; t->n++;
    const uint32_t with_us = s - t->first_s;
    if(notify && with_us >= 600 && t->n >= 20 && (!t->alert_s || s - t->alert_s >= 300)) {
        t->alert_s = s;
        char moved[24] = "";
        if(V.gps_fix && t->lat0 != 0) {
            const double dy = (V.lat - t->lat0) * 111320.0, dx = (V.lon - t->lon0) * 111320.0 * cos(V.lat * M_PI / 180);
            snprintf(moved, sizeof(moved), " moved=%.0f", sqrt(dx * dx + dy * dy));
        }
        node_emit("DT tracker %02x:%02x:%02x:%02x:%02x:%02x %s seen=%lum n=%lu rssi=%d%s", a[5], a[4], a[3], a[2],
                  a[1], a[0], nc_token(kind), (unsigned long)(with_us / 60), (unsigned long)t->n, rssi, moved);
        snprintf(V.tag_last, sizeof(V.tag_last), "%s %lum %d", nc_token(kind), (unsigned long)(with_us / 60), rssi);
    }
}

void scan_ble_advert(const uint8_t a[6], uint8_t atype, int8_t rssi, const uint8_t *data, unsigned len)
{
    if(!wd_running || !bl) return;
    char name[20];
    const uint8_t ra[6] = {a[5], a[4], a[3], a[2], a[1], a[0]};
    const nc_match_t m = nc_ble(ra, (atype & 1) != 0, data, len, name, sizeof(name));
    bool fresh = false, emit = false;
    portENTER_CRITICAL(&mux);
    seen_t *e = lookup(bl, BL_MAX, a, &fresh);
    const uint32_t s = now_s();
    if(e) {
        if(fresh) { V.bl_devs++; bl_bucket[bucket_at]++; }
        if(rssi > e->best) e->best = rssi;
        e->last_s = s;
        if(fresh || s - e->emit_s >= RE_EMIT_S) { e->emit_s = s; emit = true; }
    }
    portEXIT_CRITICAL(&mux);
    if(nc_category(m.id) == NC_TRACKER && !m.hint && m.owner != NC_NEAR)
        tracker_seen(a, m.id, rssi, !watch_running());
    list_note(V.dev, &V.dev_n, ra, name, NULL, rssi, m, atype);
    watch_observe(m, ra, WATCH_BLE, atype, rssi);
    map_heard(MAP_BLE, map_mac(ra), name[0] ? name : nc_label(m.id), s * 1000u);
    if(!emit) return;
    if(name[0]) { strlcpy(V.bl_last, name, sizeof(V.bl_last)); V.bl_last_rssi = rssi; }
    node_emit("BL %02x:%02x:%02x:%02x:%02x:%02x %u %d %s %s", a[5], a[4], a[3], a[2], a[1], a[0], atype, rssi,
              nc_token(m.id), name[0] ? name : "-");
}

/* ------------------------------------------------------------------ Wi-Fi */
static const char *auth_name(wifi_auth_mode_t m)
{
    switch(m) {
    case WIFI_AUTH_OPEN: return "open";
    case WIFI_AUTH_WEP: return "wep";
    case WIFI_AUTH_WPA_PSK: return "wpa";
    case WIFI_AUTH_WPA2_PSK: return "wpa2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "wpa/2";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "wpa2e";
    case WIFI_AUTH_WPA3_PSK: return "wpa3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "wpa2/3";
    case WIFI_AUTH_WAPI_PSK: return "wapi";
    case WIFI_AUTH_OWE: return "owe";
    case WIFI_AUTH_WPA3_ENTERPRISE: return "wpa3e";
    default: return "other";
    }
}

static int wifi_up(void)
{
    if(wifi_ready) return 0;
    static bool netif_made;
    esp_err_t e;
    if(!netif_made) {   /* once: a second default STA netif would leak */
        esp_netif_init();
        e = esp_event_loop_create_default();
        if(e && e != ESP_ERR_INVALID_STATE) return e;
        if(!esp_netif_get_handle_from_ifkey("WIFI_STA_DEF")) esp_netif_create_default_wifi_sta();   /* the pad's Wi-Fi may have made it */
        netif_made = true;
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = 0;   /* Wardrive scan state belongs in RAM, including driver initialization. */
    e = esp_wifi_init(&cfg);
    if(!e) e = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if(!e) e = esp_wifi_set_mode(WIFI_MODE_STA);
    if(!e) e = esp_wifi_start();
    if(!e) esp_coex_preference_set(ESP_COEX_PREFER_BT); /* the P4 link first */
    if(!e) drones_wifi_hook();
    if(!e) wifi_ready = true;
    return e;
}

static void wd_records(const wifi_ap_record_t *recs, unsigned n)
{
    for(unsigned i = 0; i < n; i++) {
        const wifi_ap_record_t *r = &recs[i];
        bool fresh = false, emit = false;
        portENTER_CRITICAL(&mux);
        seen_t *e = lookup(wf, WF_MAX, r->bssid, &fresh);
        const uint32_t s = now_s();
        if(e) {
            if(fresh) { V.wf_aps++; wf_bucket[bucket_at]++; }
            if(r->rssi > e->best) e->best = r->rssi;
            e->last_s = s;
            if(fresh || s - e->emit_s >= RE_EMIT_S) { e->emit_s = s; emit = true; }
        }
        portEXIT_CRITICAL(&mux);
        char ssid[33];
        unsigned k = 0;
        for(; k < 32 && r->ssid[k]; k++) ssid[k] = (r->ssid[k] >= 32 && r->ssid[k] < 127) ? (char)r->ssid[k] : '_';
        ssid[k] = 0;
        const nc_match_t m = nc_wifi(r->bssid, ssid);
        list_note(V.ap, &V.ap_n, r->bssid, k ? ssid : "<hidden>", auth_name(r->authmode), r->rssi, m, r->primary);
        watch_observe(m, r->bssid, WATCH_WIFI, 0, r->rssi);
        map_heard(MAP_AP, map_mac(r->bssid), k ? ssid : "HIDDEN", s * 1000u);
        if(!emit) continue;
        if(fresh) { strlcpy(V.wf_last, k ? ssid : "<hidden>", sizeof(V.wf_last)); V.wf_last_rssi = r->rssi; }
        node_emit("WF %02x:%02x:%02x:%02x:%02x:%02x %d %u %s %s", r->bssid[0], r->bssid[1], r->bssid[2],
                  r->bssid[3], r->bssid[4], r->bssid[5], r->rssi, r->primary, auth_name(r->authmode), ssid);
    }
}

static void wd_task(void *arg)
{
    (void)arg;
    /* The driver copies the scan results to this array after RF completes. */
    static EXT_RAM_BSS_ATTR wifi_ap_record_t recs[64];
    uint32_t last_gp = 0;
    while(wd_running) {
        /* One channel per scan with a gap after each, default dwell times
         * (the Wi-Fi driver insists when BLE is on): the BLE link and the
         * observer keep their air time. */
        buckets_roll();
        for(uint8_t chan = 1; chan <= 13 && wd_running; chan++) {
            wifi_scan_config_t sc = {.channel = chan, .show_hidden = true, .scan_type = WIFI_SCAN_TYPE_PASSIVE};
            if(esp_wifi_scan_start(&sc, true) != ESP_OK) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
            uint16_t n = sizeof(recs) / sizeof(recs[0]);
            if(esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) n = 0;
            V.wf_ch[chan - 1] = n;
            wd_records(recs, n);
            vTaskDelay(pdMS_TO_TICKS(link_up() ? 60 : 10));
        }
        V.wf_sweeps++;
        const uint32_t s = now_s();
        if(s - last_gp >= 5) {
            last_gp = s;
            if(V.gps_fix) node_emit("GP %.6f %.6f %.1f %u %.1f %s", V.lat, V.lon, V.alt, V.gps_sats, V.gps_hdop, V.utc);
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    /* Wi-Fi off again: about 60 KB of internal RAM back (heap went 175k ->
     * 115k and stayed after a wardrive), and the S3's radio quiet for the
     * LR2021 jobs. */
    esp_wifi_scan_stop();
    esp_wifi_stop();
    esp_wifi_deinit();
    wifi_ready = false;
    wifi_active = false;
    vTaskDelete(NULL);
}

int wd_start(void)
{
    if(wd_running) return 0;
    /* A wd off a moment ago: let that task finish its scan and take Wi-Fi down. */
    for(int i = 0; i < 300 && wifi_active; i++) vTaskDelay(pdMS_TO_TICKS(10));
    if(wifi_active) return -3;
    if(!wf) wf = heap_caps_calloc(WF_MAX, sizeof(seen_t), MALLOC_CAP_SPIRAM);
    if(!bl) bl = heap_caps_calloc(BL_MAX, sizeof(seen_t), MALLOC_CAP_SPIRAM);
    if(!wf || !bl) return -1;
    int e = wifi_up();
    if(e) return e;
    wifi_active = wd_running = true;
    e = link_scan_for(SCAN_WD, true);
    if(e || xTaskCreatePinnedToCore(wd_task, "node_wd", 6144, NULL, 4, NULL, 0) != pdPASS) {
        wd_stop();
        esp_wifi_stop();
        esp_wifi_deinit();
        wifi_active = wifi_ready = false;
        return e ? e : -2;
    }
    hw_sound_event(SOUND_START);
    return 0;
}

void wd_stop(void)
{
    watch_set_running(false);
    const bool was_running = wd_running;
    wd_running = false;
    link_scan_for(SCAN_WD, false);
    if(was_running) hw_sound_event(SOUND_STOP);
}

void scan_init(void) {}

const char *napp_ble_signature(const uint8_t a[6], uint8_t type, const uint8_t *ad, unsigned len, bool *hint)
{
    const uint8_t mac[6] = {a[5], a[4], a[3], a[2], a[1], a[0]};
    const nc_match_t m = nc_ble(mac, (type & 1) != 0, ad, len, NULL, 0);
    if(hint) *hint = m.hint;
    return nc_category(m.id) == NC_OTHER || m.id == NC_GENERIC_SENSOR ? NULL : nc_label(m.id);
}
