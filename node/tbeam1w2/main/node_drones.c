/* DRONES: drone Remote ID (ASTM F3411) heard over BLE, and in Wi-Fi beacons
 * while WARDRIVE scans. LakeShark's decoder (components/rid) keeps the table:
 * 32 aircraft, each gone 60 s after its last message. Receive-only.
 *
 * Every BLE advert the observer hears goes to the decoder, whoever turned the
 * observer on (WARDRIVE, BUG HUNT or DRONES), so a drone heard during a
 * wardrive is in the table too. `drones on` keeps the observer on and
 * reports aircraft as RI lines; the OLED app reads the table directly.
 *
 * Not heard: Bluetooth 5 Long Range (coded PHY) extended adverts, which this
 * firmware's NimBLE build does not scan, and Wi-Fi NAN. Identities and
 * positions are what the aircraft says about itself; authentication pages
 * are shown, never verified. */
#include "node.h"
#include "node_ui_int.h"   /* gps_dist_m, gps_bearing */
#include "mesh_line.h"
#include "ls_rid.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static volatile bool listening;
static TaskHandle_t task_h;
static EXT_RAM_BSS_ATTR ls_rid_drone_t snap[LS_RID_MAX];
/* what was last reported, per table serial: an RI line again when the
 * aircraft moves or 10 s pass */
static struct { uint32_t serial; int64_t loc_us; int64_t at_us; } said[LS_RID_MAX];

bool drones_on(void) { return listening; }

void drones_ble(const uint8_t addr[6], uint8_t addr_type, int8_t rssi, const uint8_t *data, unsigned len)
{
    if(ls_rid_is_advert(data, len)) ls_rid_advert(addr, addr_type, rssi, data, len, esp_timer_get_time());
}

/* Wi-Fi driver task: a beacon's or probe response's vendor element */
static void wifi_ie(void *ctx, wifi_vendor_ie_type_t type, const uint8_t sa[6], const vendor_ie_data_t *ie, int rssi)
{
    (void)ctx;
    if(type != WIFI_VND_IE_TYPE_BEACON && type != WIFI_VND_IE_TYPE_PROBE_RESP) return;
    if(!ie || ie->element_id != 0xDD || ie->length < 6) return;
    if(ie->vendor_oui[0] != 0xFA || ie->vendor_oui[1] != 0x0B || ie->vendor_oui[2] != 0xBC || ie->vendor_oui_type != 0x0D)
        return;
    ls_rid_wifi(sa, rssi, ie->payload, (size_t)ie->length - 4, esp_timer_get_time());
}

void drones_wifi_hook(void) { esp_wifi_set_vendor_ie_cb(wifi_ie, NULL); }

static void say(const ls_rid_drone_t *d, int64_t now, bool detail)
{
    char t[200], id[41];
    /* one word: the ID is the aircraft's own text and may hold spaces */
    snprintf(id, sizeof(id), "%s", d->uas_id[0] ? d->uas_id : "-");
    for(char *c = id; *c; c++) if(*c == ' ') *c = '_';
    int n = snprintf(t, sizeof(t), "RI %02x:%02x:%02x:%02x:%02x:%02x %s %d %s st=%u age=%lu", d->mac[5], d->mac[4],
                     d->mac[3], d->mac[2], d->mac[1], d->mac[0], d->address_type == LS_RID_ADDR_WIFI ? "wifi" : "ble",
                     d->rssi, id, d->status, (unsigned long)((now - d->last_us) / 1000000));
#define ADD(...) do { if(n > 0 && n < (int)sizeof(t)) n += snprintf(t + n, sizeof(t) - (size_t)n, __VA_ARGS__); } while(0)
    if(d->position_valid && ls_rid_fresh(d, 1, now)) {
        ADD(" pos=%.6f,%.6f", d->lat, d->lon);
        if(V.gps_fix) {
            ADD(" d=%.0f brg=%.0f", gps_dist_m(V.lat, V.lon, d->lat, d->lon), gps_bearing(V.lat, V.lon, d->lat, d->lon));
        }
    }
    if(isfinite(d->geo_m)) ADD(" alt=%.1f", d->geo_m);
    if(isfinite(d->height_m)) ADD(" h=%.1f", d->height_m);
    if(isfinite(d->speed_mps)) ADD(" spd=%.2f", d->speed_mps);
    if(isfinite(d->track_deg)) ADD(" trk=%.0f", d->track_deg);
    if(d->operator_valid && ls_rid_fresh(d, 4, now)) ADD(" op=%.6f,%.6f", d->operator_lat, d->operator_lon);
    if(detail) {
        ADD(" ua=%u idt=%u msgs=%04x auth=%s", d->ua_type, d->id_type, d->messages, (d->messages & 4) ? "seen" : "none");
        if(d->operator_id[0]) { ADD(" opid="); for(const char *c = d->operator_id; *c; c++) ADD("%c", *c == ' ' ? '_' : *c); }
        if(d->self_id[0]) ADD(" self=%s", d->self_id);   /* free text, last on the line */
    }
#undef ADD
    node_emit("%s", t);
}

static void task(void *arg)
{
    (void)arg;
    while(listening) {
        const int64_t now = esp_timer_get_time();
        const size_t n = ls_rid_snapshot(snap, LS_RID_MAX, now);
        for(size_t i = 0; i < n; i++) {
            const ls_rid_drone_t *d = &snap[i];
            int k = -1, free_k = -1;
            for(int j = 0; j < LS_RID_MAX; j++) {
                if(said[j].serial == d->serial) { k = j; break; }
                if(free_k < 0 && !said[j].serial) free_k = j;
            }
            const bool fresh = k < 0;
            if(fresh) k = free_k >= 0 ? free_k : (int)(d->serial % LS_RID_MAX);
            if(fresh || d->location_us != said[k].loc_us || now - said[k].at_us >= 10000000LL) {
                if(!fresh && d->location_us != said[k].loc_us && now - said[k].at_us < 2000000LL) continue;
                said[k].serial = d->serial; said[k].loc_us = d->location_us; said[k].at_us = now;
                say(d, now, false);
            }
        }
        /* forget serials the table has dropped */
        for(int j = 0; j < LS_RID_MAX; j++) {
            if(!said[j].serial) continue;
            bool live = false;
            for(size_t i = 0; i < n && !live; i++) live = snap[i].serial == said[j].serial;
            if(!live) said[j].serial = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    task_h = NULL;
    vTaskDelete(NULL);
}

int drones_listen(bool on)
{
    if(on == listening) return 0;
    if(on) {
        listening = true;
        link_scan_for(SCAN_DR, true);
        if(!task_h && xTaskCreatePinnedToCore(task, "node_drones", 4096, NULL, 3, &task_h, 0) != pdPASS) {
            listening = false;
            link_scan_for(SCAN_DR, false);
            return -1;
        }
    } else {
        listening = false;
        link_scan_for(SCAN_DR, false);
    }
    return 0;
}

int drones_cmd(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "list";
    if(!strcmp(a, "on") || !strcmp(a, "off")) {
        if(drones_listen(a[1] == 'n')) { node_emit("ER drones: no task"); return 0; }
        node_emit("OK drones %s", a);
        return 0;
    }
    if(!strcmp(a, "clear")) { ls_rid_clear(); memset(said, 0, sizeof(said)); node_emit("OK drones clear"); return 0; }
    if(!strcmp(a, "inject") && argc > 2) {
        /* a complete BLE advert's bytes, as if heard from 00:00:00:00:00:01
         * at -50 dBm: for checking the path from table to screen in testing
         * without a transmitter */
        uint8_t ad[255];
        const int n = ml_unhex(ad, sizeof(ad), argv[2]);
        static const uint8_t mac[6] = {1, 0, 0, 0, 0, 0};
        if(n <= 0 || !ls_rid_advert(mac, 0, -50, ad, (size_t)n, esp_timer_get_time())) {
            node_emit("ER drones inject: not a Remote ID advert");
            return 0;
        }
        node_emit("OK drones inject");
        return 0;
    }
    const bool detail = !strcmp(a, "detail");
    if(!detail && strcmp(a, "list")) {
        node_emit("ER drones on|off|list|detail [n]|clear|inject <hex>");
        return 0;
    }
    const long pick = detail && argc > 2 ? strtol(argv[2], NULL, 10) : 0;
    const int64_t now = esp_timer_get_time();
    const size_t n = ls_rid_snapshot(snap, LS_RID_MAX, now);
    for(size_t i = 0; i < n; i++) if(!pick || (long)i + 1 == pick) say(&snap[i], now, detail);
    node_emit("DR %u %s", (unsigned)n, listening ? "on" : "off");
    return 0;
}
