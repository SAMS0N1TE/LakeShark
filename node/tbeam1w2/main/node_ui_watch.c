#include "node_ui_int.h"
#include "node_watch.h"
#include "node_pins.h"
#include "node_sound.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

static EXT_RAM_BSS_ATTR watch_row_t snapshot[WATCH_CAP];
static EXT_RAM_BSS_ATTR row_t rows[WATCH_CAP];
static int sel, top;
static uint32_t selected, detail_serial;

static int refresh(void)
{
    const int n = (int)watch_snapshot(snapshot, WATCH_CAP);
    for(int i = 1; i < n; i++) {
        const watch_row_t r = snapshot[i];
        int j = i;
        while(j > 0 && snapshot[j - 1].serial < r.serial) { snapshot[j] = snapshot[j - 1]; j--; }
        snapshot[j] = r;
    }
    for(int i = 0; i < n; i++) if(snapshot[i].serial == selected) { sel = i; break; }
    if(sel >= n) sel = n ? n - 1 : 0;
    return n;
}

/* Bearing is to the place it was heard. RSSI sets radius; angle has no
   meaning for a find without a separate, GPS-tagged hearing position. */
static void radar(int n, bool run)
{
    clear();
    header("WATCH", run ? "ON" : "OFF");
    enum { X = 26, Y = 33, R = 19 };
    circle(X, Y, R, true);
    circle(X, Y, 10, true);
    vline(X, Y - R - 2, Y - R + 3, true);
    hline(X - 2, X + 2, Y, true);
    vline(X, Y - 2, Y + 2, true);
    small(X - 1, 9, "N", true);
    int32_t lat, lon;
    const bool fix = gps_place(&lat, &lon);
    unsigned placed = 0;
    for(int i = 0; i < n && fix; i++) {
        const watch_row_t *r = &snapshot[i];
        if(!r->placed || gps_dist_m(lat / 1e6, lon / 1e6, r->place.lat / 1e6, r->place.lon / 1e6) < 8) continue;
        const double bearing = gps_bearing(lat / 1e6, lon / 1e6, r->place.lat / 1e6, r->place.lon / 1e6);
        const double angle = bearing * (3.141592653589793 / 180);
        int strength = -r->best - 35;
        if(strength < 0) strength = 0;
        if(strength > 60) strength = 60;
        const int radius = 5 + strength * (R - 6) / 60;
        const int x = X + (int)lround(radius * sin(angle)), y = Y - (int)lround(radius * cos(angle));
        fill(x - 2, y - 2, x + 2, y + 2, false);
        fill(x - 1, y - 1, x + 1, y + 1, true);
        placed++;
    }
    textf(52, 13, false, "%d FOUND", n);
    if(n) {
        smallf(52, 25, "%.10s %d DBM", watch_word(snapshot[0].found), snapshot[0].best);
        smallf(52, 34, "%u NO BEARING", (unsigned)n - placed);
    } else small(52, 25, run ? "WIFI + BLE" : "SCANNER STOPPED", true);
    const unsigned flags = cfg_watch();
    small(52, 44, !(flags & WATCH_ALERTS) ? "ALERTS OFF" :
          flags & WATCH_QUIET || pins_get(PR_BUZZER) < 0 || !sound_duty(cfg_sound()) ? "LED ONLY" : "LED + SOUND", true);
    hints("BACK", run ? "STOP" : "START", "FOUND");
}

void watchui_draw(bool found)
{
    const int n = refresh();
    const bool run = watch_running();
    if(!found) {
        radar(n, run);
        return;
    }
    if(!n) {
        clear();
        header("FOUND", "0");
        empty_note("NO FINDINGS YET", run ? "WATCH IS SCANNING" : "START WARDRIVE > WATCH");
        hints(NULL, NULL, "WATCH");
        return;
    }
    memset(rows, 0, (size_t)n * sizeof(*rows));
    for(int i = 0; i < n; i++) {
        const watch_row_t *r = &snapshot[i];
        snprintf(rows[i].label, sizeof(rows[i].label), "%s", watch_word(r->found));
        snprintf(rows[i].state, sizeof(rows[i].state), "%d", r->best);
        snprintf(rows[i].info, sizeof(rows[i].info), "%s%s", nc_label(r->id), r->hint ? " ?" : "");
    }
    selected = snapshot[sel].serial;
    list_draw("FOUND", NULL, rows, n, &sel, &top);
    strip(rows[sel].info, "OK INFO");
}

bool watchui_key(bool found, int key, uint32_t now)
{
    if(!found) {
        if(key == UI_OK) { ui_job(watch_running() ? "wd off" : "wd watch", now); return true; }
        if(key == UI_RIGHT) { ui_show_mode(MD_WFOUND, now); return true; }
        return false;
    }
    const int n = refresh();
    if(!n && key == UI_RIGHT) { ui_show_mode(MD_WDWATCH, now); return true; }
    if(!n) return false;
    if(key == UI_UP || key == UI_DOWN || key == UI_NEXT) {
        sel = (sel + (key == UI_UP ? n - 1 : 1)) % n;
        selected = snapshot[sel].serial;
        return true;
    }
    if(key == UI_OK) {
        detail_serial = snapshot[sel].serial;
        ui_go_info(IK_WFOUND, 0, now);
        return true;
    }
    return false;
}

/* Compact numbers get a solid dark field and a pixel of clearance. */
static void metric(int x, int y, const char *s)
{
    fill(x - 1, y - 1, x + small_w(s), y + 5, false);
    small(x, y, s, true);
}

bool watchui_detail(uint32_t now)
{
    const int n = refresh();
    const watch_row_t *r = NULL;
    for(int i = 0; i < n; i++) if(snapshot[i].serial == detail_serial) { r = &snapshot[i]; break; }
    if(!r) return false;
    clear();
    header(watch_word(r->found), r->radio == WATCH_WIFI ? "WIFI" : "BLE");
    small(3, 11, nc_label(r->id), true);
    const uint8_t *a = r->mac;
    smallf(3, 19, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
    char first[10], last[10], t[40];
    const uint32_t s = now / 1000;
    age_str(first, sizeof(first), s >= r->first ? (s - r->first) * 1000u : 0);
    age_str(last, sizeof(last), s >= r->last ? (s - r->last) * 1000u : 0);
    snprintf(t, sizeof(t), "FIRST %s   LAST %s", first, last);
    metric(3, 27, t);
    snprintf(t, sizeof(t), "COUNT %lu  BEST %d DBM", (unsigned long)r->count, r->best);
    metric(3, 35, t);
    if(r->placed) {
        snprintf(t, sizeof(t), "%+.5f %+.5f", r->place.lat / 1e6, r->place.lon / 1e6);
        metric(3, 43, t);
    }
    strip(r->hint ? "UNVERIFIED HINT" : NULL, NULL);
    return true;
}
