/* ROUTINES on the board (rt_port.h): one low task that asks the services
   what they already know, and the hooks for adverts and the UI task. It
   starts a radio only for a rule that is on, only to listen, and leaves it
   alone while an app has the board's radio memory. */
#include "rt_port.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "apps/adsb/adsb_state.h"
#include "apps/fm/aprs_store.h"
#include "apps/fm/fm_state.h"
#include "apps/fm/same_store.h"
#include "core/ls_decoded.h"
#include "core/ls_nvs_safe.h"
#include "core/ls_time.h"
#include "core/ls_tz.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "../ls_app.h"
#include "ls_gauge.h"
#include "ls_location.h"
#include "../ls_lap_system.h"
#include "ls_mesh.h"
#include "../ls_notify.h"
#include "../ls_rid.h"
#include "../ls_rt_hook.h"
#include "../ls_saver.h"
#include "ls_sdcard.h"
#include "../ls_sweep_app.h"
#include "../ls_tui_screen.h"
#include "../../../../main/ls_wifi.h"
#include "../ls_wireless.h"
#include "apps/p25/p25_controls.h"
#include "apps/p25/p25_program.h"
#include "apps/p25/p25_state.h"
#include "rt_svc.h"

#define SCAN_MS    30000        /* a Wi-Fi scan this often, only for a rule that needs one */
#define SCAN_OLD   75000        /* no scan for this long: Wi-Fi is not being listened to */
#define P25_WAIT   25000

extern const ls_tui_screen_t ls_scr_home;

static SemaphoreHandle_t s_lock;

/* ------------------------------------------------------ clock, lock, files -- */

void rt_port_lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
void rt_port_unlock(void) { xSemaphoreGive(s_lock); }

static int64_t days(int y, int m, int d)
{
    y -= m <= 2;
    const int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return (int64_t)era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static volatile int32_t s_east;             /* seconds east of UTC, looked up by the task */
static void clock_tick(void)
{
    const time_t t = time(NULL);
    struct tm l;
    if (!ls_time_is_synced() || !ls_tz_local(t, &l)) return;
    s_east = (int32_t)(days(l.tm_year + 1900, l.tm_mon + 1, l.tm_mday) * 86400 + l.tm_hour * 3600 + l.tm_min * 60 + l.tm_sec - (int64_t)t);
}
rt_now_t rt_port_now(void)
{
    return (rt_now_t){ esp_timer_get_time() / 1000, ls_time_is_synced() ? (int64_t)time(NULL) + s_east : 0 };
}
bool rt_port_card(void) { return ls_sdcard_mounted(); }
bool rt_port_imperial(void) { return ls_units_imperial(); }
bool rt_port_h12(void) { return !ls_tz_24h(); }
bool rt_port_fix(double *lat, double *lon)
{
    ls_location_t l;
    ls_location_get(&l);
    if (!l.fix) return false;
    *lat = l.lat;
    *lon = l.lon;
    return true;
}

typedef struct { void (*fn)(void *); void *ctx; } files_t;
static esp_err_t files_job(void *ctx) { const files_t *f = ctx; f->fn(f->ctx); return ESP_OK; }
void rt_port_files(bool card, void (*fn)(void *), void *ctx)
{
    files_t f = { fn, ctx };
    if (card) fn(ctx);                      /* a card is fine from a PSRAM stack */
    else ls_nvs_run(files_job, &f, 0);
}

/* ------------------------------------------------------------- the UI task -- */

static char s_app[24] = "?";
static void ui_hook(void)
{
    const char *id = "";
    if (!ls_saver_on() && ls_tui_screen_current() != ls_tui_screen_index_of(&ls_scr_home)) {
        const ls_app_t *a = ls_app_current();
        id = a && a->id ? a->id : "";
    }
    if (strcmp(id, s_app)) {
        rt_event_t ev = { .kind = RT_EV_APP };
        snprintf(s_app, sizeof(s_app), "%s", id);
        snprintf(ev.text, sizeof(ev.text), "%s", s_app);
        rt_svc_event(&ev);
    }
    rt_svc_ui();
}
bool rt_port_app(const char *id) { return ls_app_by_id(id) && ls_app_open_id(id); }
bool rt_port_app_do(const char *app, const char *word) { return ls_lap_rule_send(app, word); }
void rt_port_home(void)
{
    const int home = ls_tui_screen_index_of(&ls_scr_home);
    if (home >= 0 && ls_tui_screen_current() != home) ls_tui_screen_show(home);
}
void rt_port_sound(bool ring, bool vibrate) { ls_notify_alert_hw(ring && ls_notify_ring(), vibrate && ls_notify_vibe()); }

/* ------------------------------------------------------------------- steps -- */

int rt_port_p25(const char *name, bool ask, char *why, size_t cap)
{
    static int64_t since;
    static bool asked;
    const int64_t now = esp_timer_get_time() / 1000;
    if (ask) { since = now; asked = false; }
    if (!p25_program_is_profile_name(name)) { snprintf(why, cap, "%.30s is not a P25 profile name", name); return -1; }
    const char *on = p25_program_active_name();
    if (asked && on && !strcmp(on, name)) return 1;
    if (!asked && p25_owner_active()) asked = p25_program_request_card_profile(name);
    if (now - since < P25_WAIT) return 0;
    snprintf(why, cap, asked ? "%.30s did not load" : "P25 did not start in time", name);
    return -1;
}

static struct { bool ours, was_on; uint8_t mask; } s_sweep;
void rt_port_sweep(int cats, bool on)
{
    ls_sweep_settings_t s;
    ls_sweep_settings_get(&s);
    if (on) {
        if (!s_sweep.ours) { s_sweep.ours = true; s_sweep.was_on = ls_sweep_running(); s_sweep.mask = s.enabled; }
        uint8_t want = s_sweep.was_on ? s_sweep.mask : 0;
        if (cats & (RT_CAT_CAMERA | RT_CAT_FLOCK)) want |= 1 << SW_CAMERA;
        if (cats & (RT_CAT_BODYCAM | RT_CAT_AXON | RT_CAT_POLICE)) want |= 1 << SW_BODYCAM;
        if (cats & RT_CAT_TRACKER) want |= 1 << SW_TRACKER;
        if (cats & RT_CAT_DRONE) want |= 1 << SW_DRONE;
        if (want != s.enabled) { s.enabled = want; ls_sweep_settings_set(&s); }
        ls_sweep_start(true);
        return;
    }
    if (cats < 0 && !s_sweep.ours) return;          /* routines going off: only what they started */
    if (!s_sweep.ours || !s_sweep.was_on || cats >= 0) ls_sweep_start(false);
    if (s_sweep.ours && s.enabled != s_sweep.mask) { s.enabled = s_sweep.mask; ls_sweep_settings_set(&s); }
    s_sweep.ours = false;
}

/* ------------------------------------------------------------ what listens -- */

#define RING 64
typedef struct { uint8_t addr[6], type, len; int8_t rssi; uint32_t ms; uint8_t data[62]; } adv_t;
static EXT_RAM_BSS_ATTR adv_t s_adv[RING];                  /* the advert task writes, ours reads */
static uint32_t s_head, s_tail;
static void advert_hook(const uint8_t addr[6], uint8_t type, int rssi, const uint8_t *data, size_t len, int64_t seen_us)
{
    const uint32_t h = s_head;
    if (h - __atomic_load_n(&s_tail, __ATOMIC_ACQUIRE) >= RING) return;     /* full: it sends again */
    adv_t *a = &s_adv[h % RING];
    memcpy(a->addr, addr, 6);
    a->type = type;
    a->rssi = (int8_t)(rssi < -127 ? -127 : rssi > 20 ? 20 : rssi);
    a->ms = (uint32_t)(seen_us / 1000);
    a->len = (uint8_t)(len > sizeof(a->data) ? sizeof(a->data) : len);
    memcpy(a->data, data, a->len);
    __atomic_store_n(&s_head, h + 1, __ATOMIC_RELEASE);
}
static void adverts(void)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    const uint32_t h = __atomic_load_n(&s_head, __ATOMIC_ACQUIRE);
    for (uint32_t t = s_tail; t != h; t++) {
        const adv_t *a = &s_adv[t % RING];
        rt_svc_advert(a->addr, a->type, a->rssi, a->data, a->len, esp_timer_get_time() / 1000 - (int32_t)(now - a->ms));
        __atomic_store_n(&s_tail, t + 1, __ATOMIC_RELEASE);
    }
}

static unsigned s_deaf;                     /* RT_N_ bits a rule needs that nothing hears */
static bool s_held;                         /* a radio left off for the app that has the board */
static EXT_RAM_BSS_ATTR ls_wireless_snapshot_t s_snap;
static EXT_RAM_BSS_ATTR ls_wifi_scan_ap_t s_ap[64];

/* Bluetooth and Wi-Fi: on for as long as a rule needs them. */
static uint8_t wireless(unsigned need, int64_t now)
{
    static int64_t scan_ms, seen_us, fresh_ms;
    static bool quiet;
    uint8_t listen = 0;
    ls_wireless_get(&s_snap);
    const bool busy = ls_tui_radio_claimed() != NULL;
    s_held = false;

    const bool ble = (need & (RT_N_BLE | RT_N_RID)) && s_snap.bt_available;
    if (ble && !ls_rt_hook.ble && busy && !s_snap.bt_running) s_held = true;
    else if (ble != ls_rt_hook.ble) {
        ls_rt_hook.ble = ble;
        ls_wireless_wake();
    }
    ls_sweep_transport_stats_t ts;
    ls_sweep_transport_stats(&ts);
    if (ts.scanning) listen |= 1 << RT_S_BLE | 1 << RT_S_RID;

    if (need & RT_N_WIFI && s_snap.wifi_available) {
        int64_t at = seen_us;
        const int n = ls_wifi_scan_cached(s_ap, 64, &at);
        if (n >= 0 && at != seen_us) {
            seen_us = at;
            fresh_ms = now;
            for (int i = 0; i < n; i++) rt_svc_ap(s_ap[i].bssid, s_ap[i].ssid, s_ap[i].rssi);
        }
        if (now - scan_ms >= SCAN_MS && !s_snap.busy) {
            if (busy && !s_snap.wifi_running) s_held = true;
            else {
                quiet = ls_rt_hook.quiet_scan = true;
                scan_ms = now;
                ls_wireless_request(LS_WIRELESS_SCAN, NULL, NULL);
            }
        }
        if (fresh_ms && now - fresh_ms < SCAN_OLD) listen |= 1 << RT_S_WIFI;
    }
    /* Everybody else's scans stay as they were. */
    if (quiet && !s_snap.busy && now - scan_ms > 2000) quiet = ls_rt_hook.quiet_scan = false;
    return listen;
}

static void aircraft(int64_t now_us)
{
    if (adsb_state_replay()) return;        /* an old log is nothing to act on */
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        const adsb_aircraft_t *a = adsb_state_get(i);
        if (!a || !a->active || now_us - a->last_seen_us > 6000000) continue;
        rt_event_t ev = { .kind = RT_EV_AIR, .id = a->icao, .on = a->pos_valid, .lat = a->lat, .lon = a->lon,
                          .high = a->altitude_valid, .alt = a->altitude };
        const int sq = adsb_state_squawk(i);
        ev.n = sq > 0 ? sq : 0;
        snprintf(ev.text, sizeof(ev.text), "%.8s", a->callsign);
        rt_svc_event(&ev);
    }
}

/* Remote ID drones, off the same Bluetooth adverts. */
static void drones(int64_t now_us)
{
    static EXT_RAM_BSS_ATTR ls_rid_drone_t d[8];
    const size_t n = ls_rid_snapshot(d, 8, now_us);
    for (size_t i = 0; i < n; i++) {
        if (now_us - d[i].last_us > 5000000) continue;
        rt_event_t ev = { .kind = RT_EV_DRONE, .id = d[i].serial, .cats = RT_CAT_DRONE };
        snprintf(ev.text, sizeof(ev.text), "%.40s", d[i].uas_id);
        rt_svc_event(&ev);
    }
}

/* What other parts of the firmware have collected, when a rule asks. Only
   lists in memory are read: none of these turns a receiver on. */
typedef struct { uint64_t total, left; } space_t;
static void space_job(void *arg)
{
    space_t *s = arg;
    if (!ls_sdcard_size(&s->total, &s->left)) s->total = 0;
}
static bool fm_hears(int mode)
{
    const char *radio = ls_tui_radio_claimed();
    return radio && !strcmp(radio, "FM") && FM.mode == mode;
}
static void collected(unsigned need, int64_t now)
{
    static int64_t mesh_ms, card_ms, press_ms;
    if (need & RT_N_NODE) {
        if (ls_mesh_running() && now - mesh_ms >= 5000) {
            static ls_mesh_peer_t p;
            static uint32_t mesh_top;
            mesh_ms = now;
            /* Newest first, so the look ends at the ones it knew: each asks the
               mesh task. */
            const uint32_t known = mesh_top;
            for (int i = 0; i < RT_MESH && ls_mesh_peer_at(i, &p) && (!known || p.last_heard >= known); i++) {
                uint32_t id;
                if (p.last_heard > mesh_top) mesh_top = p.last_heard;
                memcpy(&id, p.pub_key, sizeof(id));
                rt_svc_node(id | 1u, p.name, p.last_heard);
            }
        }
        if (!ls_mesh_running()) s_deaf |= RT_N_NODE;
    }
    if (need & RT_N_MESH && !ls_mesh_running()) s_deaf |= RT_N_MESH;
    if (need & RT_N_PAGE && !fm_hears(FM_MODE_POCSAG) && !fm_hears(FM_MODE_FLEX)) s_deaf |= RT_N_PAGE;
    if (need & RT_N_WX) {
        static EXT_RAM_BSS_ATTR same_alert_t a;
        same_options_t o;
        same_options_get(&o);
        rt_svc_alert(same_store_get(0, &a) ? &a : NULL, &o);
        if (!fm_hears(FM_MODE_SAME)) s_deaf |= RT_N_WX;
    }
    if (need & RT_N_PRESS) {
        static EXT_RAM_BSS_ATTR aprs_packet_t p[APRS_STATIONS];
        if (now - press_ms >= 10000) {
            double lat = 0, lon = 0;
            const bool fix = rt_port_fix(&lat, &lon);
            const int64_t us = esp_timer_get_time();
            press_ms = now;
            rt_svc_press(p, aprs_store_snapshot(p, APRS_STATIONS, us), fix, lat, lon, us);
        }
        if (!fm_hears(FM_MODE_APRS)) s_deaf |= RT_N_PRESS;
    }
    if (need & RT_N_SPACE && rt_port_card() && (!card_ms || now - card_ms >= 300000)) {
        space_t s = { 0 };
        card_ms = now;
        rt_port_files(true, space_job, &s);
        if (s.total) rt_svc_event(&(rt_event_t){ .kind = RT_EV_SPACE, .n = (int32_t)(s.left * 1000 / s.total) });
    }
    if (!rt_port_card()) card_ms = 0;
}

/* Once a second while routines are on. */
static void sense(int64_t now)
{
    static int batt = -1, card = -1, joined = -1;
    static char ssid[33];
    static int64_t fix_ms;
    static bool emergency;
    const unsigned need = rt_svc_needs();
    const int64_t now_us = esp_timer_get_time();
    uint8_t listen = wireless(need, now);

    ls_gauge_t g;
    if (ls_gauge_get(&g) && g.present) {
        const int is = g.percent * 2 + (g.charging || g.plugged);
        if (is != batt) {
            batt = is;
            rt_svc_event(&(rt_event_t){ .kind = RT_EV_BATT, .n = g.percent, .on = is & 1 });
        }
    }
    if (rt_port_card() != card) {
        card = rt_port_card();
        rt_svc_event(&(rt_event_t){ .kind = RT_EV_CARD, .on = card });
    }
    ls_wifi_link_status_t l;
    ls_wifi_link_status(&l);
    if (l.connected != joined || (l.connected && strcmp(ssid, l.ssid))) {
        rt_event_t ev = { .kind = RT_EV_LINK, .on = l.connected };
        joined = l.connected;
        snprintf(ssid, sizeof(ssid), "%s", l.ssid);
        snprintf(ev.text, sizeof(ev.text), "%s", l.connected ? l.ssid : "");
        rt_svc_event(&ev);
    }
    s_deaf = 0;
    if (need & RT_N_GPS) {
        ls_location_t loc;
        ls_location_want();
        ls_location_get(&loc);
        if (loc.fix && now - fix_ms >= 2000) {
            static double la, lo;
            static int64_t at;
            rt_event_t ev = { .kind = RT_EV_FIX, .lat = loc.lat, .lon = loc.lon };
            /* Speed from fixes at least 4 s apart; the last one holds between. */
            static float kmh;
            if (at && now - at >= 4000) kmh = (float)(rt_far_m(la, lo, loc.lat, loc.lon) / (double)(now - at) * 3600.0);
            if (!at || now - at >= 4000) { la = loc.lat; lo = loc.lon; if (at && now - at > 60000) kmh = 0; at = now; }
            ev.kmh = kmh < 3 ? 0 : kmh;
            fix_ms = now;
            rt_svc_event(&ev);
        }
        if (!loc.fix) s_deaf |= RT_N_GPS;
    }
    if (listen & 1 << RT_S_RID && need & RT_N_RID) drones(now_us);
    if (need & RT_N_AIR) {
        aircraft(now_us);
        const char *radio = ls_tui_radio_claimed();
        if (radio && !strcmp(radio, "ADS-B")) listen |= 1 << RT_S_AIR;
        else s_deaf |= RT_N_AIR;
    }
    if (need & RT_N_P25) {
        const bool e = p25_owner_active() && P25.p25_lcw_emergency;
        if (e && !emergency) rt_svc_event(&(rt_event_t){ .kind = RT_EV_P25, .on = true });
        emergency = e;
        if (!p25_owner_active()) s_deaf |= RT_N_P25;
    }
    collected(need, now);
    if (need & (RT_N_BLE | RT_N_RID) && !(listen & 1 << RT_S_BLE)) s_deaf |= RT_N_BLE;
    if (need & RT_N_WIFI && !(listen & 1 << RT_S_WIFI)) s_deaf |= RT_N_WIFI;
    rt_svc_event(&(rt_event_t){ .kind = RT_EV_LISTEN, .cats = listen });
}

void rt_port_trouble(unsigned needs, char *out, size_t cap)
{
    const unsigned d = needs & s_deaf;
    out[0] = 0;
    if (s_held && d & (RT_N_BLE | RT_N_WIFI)) snprintf(out, cap, "%s waits: the open app has the radios", d & RT_N_BLE ? "Bluetooth" : "Wi-Fi");
    else if (d & RT_N_BLE) snprintf(out, cap, "%s", s_snap.bt_available ? "Bluetooth is starting" : "Bluetooth isn't available");
    else if (d & RT_N_WIFI) snprintf(out, cap, "%s", s_snap.wifi_available ? "Wi-Fi: waiting for the first scan" : "Wi-Fi isn't available");
    else if (d & RT_N_GPS) snprintf(out, cap, "%s", ls_location_enabled() ? "GPS has no fix yet" : "GPS is off in SETTINGS");
    else if (d & RT_N_AIR) snprintf(out, cap, "Aircraft rules need ADS-B open");
    else if (d & RT_N_P25) snprintf(out, cap, "P25 rules need P25 open");
    else if (d & (RT_N_NODE | RT_N_MESH)) snprintf(out, cap, "Mesh rules need the mesh running");
    else if (d & RT_N_PAGE) snprintf(out, cap, "Page rules need FM on a pager channel");
    else if (d & RT_N_WX) snprintf(out, cap, "Weather alerts need FM on the weather channel");
    else if (d & RT_N_PRESS) snprintf(out, cap, "Air pressure needs FM on APRS");
}

static void task(void *arg)
{
    static ls_decoded_t d;
    int reader = -1;
    int64_t next = 0;
    (void)arg;
    while (esp_timer_get_time() < 8000000) vTaskDelay(pdMS_TO_TICKS(500));      /* boot settles first */
    clock_tick();
    for (;;) {
        const int64_t now = esp_timer_get_time() / 1000;
        const bool on = rt_svc_on();
        if (on && reader < 0) reader = ls_decoded_open(LS_DECODED_P25 | LS_DECODED_PAGE | LS_DECODED_MESH);
        if (!on && reader >= 0) { ls_decoded_close(reader); reader = -1; }
        while (reader >= 0 && ls_decoded_next(reader, &d, NULL)) {
            rt_event_t ev;
            if (rt_feed_decoded(&d, &ev)) rt_svc_event(&ev);
        }
        if (on) adverts();
        else __atomic_store_n(&s_tail, __atomic_load_n(&s_head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
        if (now >= next) {
            next = now + 1000;
            clock_tick();
            if (on) sense(now);
            else if (ls_rt_hook.ble) { ls_rt_hook.ble = ls_rt_hook.quiet_scan = false; ls_wireless_wake(); }
        }
        rt_svc_tick();
        vTaskDelay(pdMS_TO_TICKS(on ? 100 : 250));
    }
}

void rt_port_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock || xTaskCreateWithCaps(task, "routines", 8192, NULL, 2, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return;
    ls_rt_hook.advert = advert_hook;
    ls_rt_hook.ui = ui_hook;
    ls_rt_hook.said = rt_svc_said;
}
