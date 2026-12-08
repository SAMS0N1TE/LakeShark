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
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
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
static TaskHandle_t wd_task_h;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
/* New-per-minute counters: ring of 6 x 10 s buckets. */
static uint16_t wf_bucket[6], bl_bucket[6];
static unsigned bucket_at;

static uint32_t now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000u); }
bool wd_on(void) { return wd_running; }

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
enum { K_NONE, K_FINDMY, K_TILE, K_SMARTTAG, K_CHIPOLO, K_FMDN, K_APPLE, K_MSFT, K_SAMSUNG, K_GOOGLE,
       K_FASTPAIR, K_BEACON, K_SENSOR, K_HID, K_AUDIO };
static const char *const kind_name[] = {"-", "findmy", "tile", "smarttag", "chipolo", "fmdn", "apple", "msft",
    "samsung", "google", "fastpair", "beacon", "sensor", "hid", "audio"};
static bool is_tracker(int k) { return k >= K_FINDMY && k <= K_FMDN; }

static int classify(const uint8_t *d, unsigned len, char *name, unsigned name_cap)
{
    int kind = K_NONE;
    name[0] = 0;
    for(unsigned i = 0; i + 1 < len;) {
        const unsigned l = d[i];
        if(!l || i + 1 + l > len) break;
        const uint8_t t = d[i + 1];
        const uint8_t *v = d + i + 2;
        const unsigned vl = l - 1;
        if((t == 0x09 || (t == 0x08 && !name[0])) && vl) {
            unsigned n = vl < name_cap - 1 ? vl : name_cap - 1;
            for(unsigned k = 0; k < n; k++) name[k] = (v[k] > 32 && v[k] < 127) ? (char)v[k] : '_';
            name[n] = 0;
        } else if(t == 0xFF && vl >= 2) {
            const unsigned co = v[0] | (v[1] << 8);
            if(co == 0x004C) {
                if(vl >= 3 && v[2] == 0x12) kind = K_FINDMY;
                else if(vl >= 3 && v[2] == 0x02) kind = kind ? kind : K_BEACON;
                else if(vl >= 3 && v[2] == 0x07) kind = kind ? kind : K_AUDIO;
                else if(!kind) kind = K_APPLE;
            } else if(co == 0x0006 && !kind) kind = K_MSFT;
            else if(co == 0x0075 && !kind) kind = K_SAMSUNG;
            else if(co == 0x00E0 && !kind) kind = K_GOOGLE;
        } else if((t == 0x16 || t == 0x02 || t == 0x03) && vl >= 2) {
            const unsigned step = t == 0x16 ? vl : 2;
            for(unsigned k = 0; k + 1 < vl; k += step) {
                const unsigned u = v[k] | (v[k + 1] << 8);
                if(u == 0xFEED || u == 0xFEEC) kind = K_TILE;
                else if(u == 0xFD5A) kind = K_SMARTTAG;
                else if(u == 0xFE33 || u == 0xFE65) kind = K_CHIPOLO;
                else if(u == 0xFEAA && t == 0x16 && vl >= 3 && (v[2] == 0x40 || v[2] == 0x41)) kind = K_FMDN;
                else if(u == 0xFE2C && !is_tracker(kind)) kind = K_FASTPAIR;
                else if((u == 0x181A || u == 0xFCD2 || u == 0x181B) && !kind) kind = K_SENSOR;
                else if(u == 0x1812 && !kind) kind = K_HID;
            }
        }
        i += l + 1;
    }
    return kind;
}

static void tracker_seen(const uint8_t *a, int kind, int8_t rssi)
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
    if(with_us >= 600 && t->n >= 20 && (!t->alert_s || s - t->alert_s >= 300)) {
        t->alert_s = s;
        char moved[24] = "";
        if(V.gps_fix && t->lat0 != 0) {
            const double dy = (V.lat - t->lat0) * 111320.0, dx = (V.lon - t->lon0) * 111320.0 * cos(V.lat * M_PI / 180);
            snprintf(moved, sizeof(moved), " moved=%.0f", sqrt(dx * dx + dy * dy));
        }
        node_emit("DT tracker %02x:%02x:%02x:%02x:%02x:%02x %s seen=%lum n=%lu rssi=%d%s", a[5], a[4], a[3], a[2],
                  a[1], a[0], kind_name[kind], (unsigned long)(with_us / 60), (unsigned long)t->n, rssi, moved);
        snprintf(V.tag_last, sizeof(V.tag_last), "%s %lum %d", kind_name[kind], (unsigned long)(with_us / 60), rssi);
    }
}

void scan_ble_advert(const uint8_t a[6], uint8_t atype, int8_t rssi, const uint8_t *data, unsigned len)
{
    if(!wd_running || !bl) return;
    char name[20];
    const int kind = classify(data, len, name, sizeof(name));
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
    if(is_tracker(kind)) tracker_seen(a, kind, rssi);
    if(!emit) return;
    if(name[0]) { strlcpy(V.bl_last, name, sizeof(V.bl_last)); V.bl_last_rssi = rssi; }
    node_emit("BL %02x:%02x:%02x:%02x:%02x:%02x %u %d %s %s", a[5], a[4], a[3], a[2], a[1], a[0], atype, rssi,
              kind_name[kind], name[0] ? name : "-");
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
    esp_netif_init();
    esp_err_t e = esp_event_loop_create_default();
    if(e && e != ESP_ERR_INVALID_STATE) return e;
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    e = esp_wifi_init(&cfg);
    if(!e) e = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if(!e) e = esp_wifi_set_mode(WIFI_MODE_STA);
    if(!e) e = esp_wifi_start();
    if(!e) esp_coex_preference_set(ESP_COEX_PREFER_BT); /* the P4 link first */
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
        if(!emit) continue;
        char ssid[33];
        unsigned k = 0;
        for(; k < 32 && r->ssid[k]; k++) ssid[k] = (r->ssid[k] >= 32 && r->ssid[k] < 127) ? (char)r->ssid[k] : '_';
        ssid[k] = 0;
        if(fresh) { strlcpy(V.wf_last, k ? ssid : "<hidden>", sizeof(V.wf_last)); V.wf_last_rssi = r->rssi; }
        node_emit("WF %02x:%02x:%02x:%02x:%02x:%02x %d %u %s %s", r->bssid[0], r->bssid[1], r->bssid[2],
                  r->bssid[3], r->bssid[4], r->bssid[5], r->rssi, r->primary, auth_name(r->authmode), ssid);
    }
}

static void wd_task(void *arg)
{
    (void)arg;
    static wifi_ap_record_t recs[64];
    uint32_t last_gp = 0;
    while(wd_running) {
        /* One channel per scan with a gap after each, default dwell times
         * (the Wi-Fi driver insists when BLE is on): the BLE link and the
         * observer keep their air time. */
        uint16_t ch[14] = {0};
        buckets_roll();
        for(uint8_t chan = 1; chan <= 13 && wd_running; chan++) {
            wifi_scan_config_t sc = {.channel = chan, .show_hidden = true, .scan_type = WIFI_SCAN_TYPE_ACTIVE};
            if(esp_wifi_scan_start(&sc, true) != ESP_OK) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
            uint16_t n = sizeof(recs) / sizeof(recs[0]);
            if(esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) n = 0;
            ch[chan - 1] = n;
            wd_records(recs, n);
            vTaskDelay(pdMS_TO_TICKS(link_up() ? 60 : 10));
        }
        memcpy(V.wf_ch, ch, sizeof(ch));
        V.wf_sweeps++;
        const uint32_t s = now_s();
        if(s - last_gp >= 5) {
            last_gp = s;
            if(V.gps_fix) node_emit("GP %.6f %.6f %.1f %u %.1f %s", V.lat, V.lon, V.alt, V.gps_sats, V.gps_hdop, V.utc);
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    esp_wifi_scan_stop();
    wd_task_h = NULL;
    vTaskDelete(NULL);
}

int wd_start(void)
{
    if(wd_running) return 0;
    if(!wf) wf = heap_caps_calloc(WF_MAX, sizeof(seen_t), MALLOC_CAP_SPIRAM);
    if(!bl) bl = heap_caps_calloc(BL_MAX, sizeof(seen_t), MALLOC_CAP_SPIRAM);
    if(!wf || !bl) return -1;
    int e = wifi_up();
    if(e) return e;
    wd_running = true;
    link_scan(true);
    if(xTaskCreatePinnedToCore(wd_task, "node_wd", 6144, NULL, 4, &wd_task_h, 0) != pdPASS) {
        wd_running = false;
        return -2;
    }
    return 0;
}

void wd_stop(void)
{
    wd_running = false;
    link_scan(false);
}

void scan_init(void) {}
