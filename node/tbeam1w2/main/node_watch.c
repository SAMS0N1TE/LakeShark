#include "node_watch.h"
#include "node_map.h"
#include "node_ui_int.h"
#include "node_sd.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>

typedef struct { watch_row_t row; uint32_t day, sec; } event_t;
#define EVENTS 64
static EXT_RAM_BSS_ATTR watch_core_t core;
static EXT_RAM_BSS_ATTR event_t log_queue[EVENTS];
static EXT_RAM_BSS_ATTR watch_row_t notices[EVENTS];
static unsigned log_head, log_n, notice_head, notice_n, log_lost, notice_lost;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static bool running;

bool watch_running(void) { return __atomic_load_n(&running, __ATOMIC_ACQUIRE); }

void watch_set_running(bool on)
{
    portENTER_CRITICAL(&lock);
    if(running != on) watch_break_presence(&core);
    __atomic_store_n(&running, on, __ATOMIC_RELEASE);
    portEXIT_CRITICAL(&lock);
}

void watch_observe(nc_match_t m, const uint8_t mac[6], unsigned radio, unsigned type, int8_t rssi)
{
    if(!watch_running() || nc_category(m.id) == NC_OTHER) return;
    watch_place_t place;
    const bool fix = gps_place(&place.lat, &place.lon);
    event_t e = {0};
    bool save = false;
    portENTER_CRITICAL(&lock);
    if(running) {
        const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000);
        const unsigned k = watch_note(&core, m, mac, radio, type, rssi, now, fix ? &place : NULL,
                                      &e.row);
        save = k != 0;
        if(k & cfg_watch() & WATCH_ALERTS) {
            if(notice_n == EVENTS) notice_lost++;
            else { notices[(notice_head + notice_n) % EVENTS] = e.row; notice_n++; }
        }
    }
    portEXIT_CRITICAL(&lock);
    if(fix && e.row.found)
        map_observe(MAP_FIND, map_mac(mac) | (uint64_t)radio << 48, watch_word(e.row.found),
                    (map_place_t){place.lat, place.lon}, (uint32_t)(esp_timer_get_time() / 1000));
    if(!save) return;
    utc_now(&e.day, &e.sec);
    portENTER_CRITICAL(&lock);
    if(log_n == EVENTS) log_lost++;
    else { log_queue[(log_head + log_n) % EVENTS] = e; log_n++; }
    portEXIT_CRITICAL(&lock);
}

unsigned watch_snapshot(watch_row_t *out, unsigned cap)
{
    unsigned n = 0;
    portENTER_CRITICAL(&lock);
    for(unsigned i = 0; i < WATCH_CAP && n < cap; i++)
        if(core.track[i].row.found) out[n++] = core.track[i].row;
    portEXIT_CRITICAL(&lock);
    return n;
}

static const char *class_token(unsigned k)
{
    switch(k) {
    case WATCH_FLOCK: return "flock";
    case WATCH_POLICE: return "police";
    case WATCH_FOLLOW: return "tracker-follow";
    default: return "vehicle-repeat";
    }
}

static void mac_text(char out[18], const uint8_t *m)
{
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void place_text(char *out, size_t cap, const watch_row_t *r, const char *prefix)
{
    if(r->placed) snprintf(out, cap, "%s%.6f,%.6f", prefix, r->place.lat / 1e6, r->place.lon / 1e6);
    else snprintf(out, cap, "%s", *prefix ? "" : ",");
}

unsigned watch_take_notice(int8_t *best)
{
    watch_row_t r = {0};
    portENTER_CRITICAL(&lock);
    if(notice_n) {
        r = notices[notice_head];
        notice_head = (notice_head + 1) % EVENTS;
        notice_n--;
    }
    const unsigned lost = notice_lost;
    notice_lost = 0;
    portEXIT_CRITICAL(&lock);
    if(lost) node_emit("ER wd watch alert queue dropped=%u", lost);
    if(!r.found) return 0;
    char mac[18], place[48];
    mac_text(mac, r.mac);
    place_text(place, sizeof(place), &r, " pos=");
    node_emit("WA %s %s %s %s first=%lu last=%lu n=%lu best=%d%s%s", class_token(r.found),
              r.radio == WATCH_WIFI ? "wifi" : "ble", mac, nc_token(r.id), (unsigned long)r.first,
              (unsigned long)r.last, (unsigned long)r.count, r.best, r.hint ? " hint=unverified" : "", place);
    hw_watch_alert(r.found, (cfg_watch() & WATCH_QUIET) != 0);
    *best = r.best;
    return r.found;
}

void watch_sd_flush(void)
{
    if(!wd_radio_idle()) return;
    for(;;) {
        event_t e;
        portENTER_CRITICAL(&lock);
        const unsigned lost = log_lost;
        log_lost = 0;
        const bool queued = log_n != 0;
        if(queued) {
            e = log_queue[log_head];
            log_head = (log_head + 1) % EVENTS;
            log_n--;
        }
        portEXIT_CRITICAL(&lock);
        if(lost) node_emit("ER wd watch CSV queue dropped=%u", lost);
        if(!queued) return;
        const watch_row_t *r = &e.row;
        char mac[18], place[40], row[160];
        mac_text(mac, r->mac);
        place_text(place, sizeof(place), r, "");
        snprintf(row, sizeof(row), "%08lu,%lu,%s,%s,%s,%s,%lu,%lu,%lu,%d,%u,%s", (unsigned long)e.day,
                 (unsigned long)e.sec, class_token(r->found), r->radio == WATCH_WIFI ? "wifi" : "ble",
                 mac, nc_token(r->id), (unsigned long)r->first, (unsigned long)r->last,
                 (unsigned long)r->count, r->best, r->hint, place);
        sd_put_daily(SDF_WATCH, row);
    }
}
