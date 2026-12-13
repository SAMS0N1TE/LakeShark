#include "node_map.h"
#include "node.h"
#include <math.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
static portMUX_TYPE mutex = portMUX_INITIALIZER_UNLOCKED;
#define LOCK() portENTER_CRITICAL(&mutex)
#define UNLOCK() portEXIT_CRITICAL(&mutex)
#else
#define EXT_RAM_BSS_ATTR
#define LOCK() ((void)0)
#define UNLOCK() ((void)0)
#endif

static EXT_RAM_BSS_ATTR map_view_t map;
static unsigned head;
static uint32_t last_fix, last_crumb;
static bool linked;
typedef struct { map_place_t place; uint16_t minute, valid; } position_t;
static position_t latest, home, peer;

bool map_place_valid(map_place_t p)
{
    return p.lat >= -90000000 && p.lat <= 90000000 &&
           p.lon >= -180000000 && p.lon <= 180000000;
}

void map_observe(enum map_kind kind, uint64_t id, const char *label, map_place_t place, uint32_t ms)
{
    if((unsigned)kind >= MAP_KIND_COUNT || !map_place_valid(place)) return;
    LOCK();
    map_point_t *slot = &map.point[kind][0];
    for(unsigned i = 0; i < MAP_PER_KIND; i++) {
        map_point_t *p = &map.point[kind][i];
        if(p->used && p->id == id) { slot = p; break; }
        if(slot->used && (!p->used || (int32_t)(p->ms - slot->ms) < 0)) slot = p;
    }
    if(!slot->used || slot->id != id || (int32_t)(ms - slot->ms) >= 0) {
        *slot = (map_point_t){.id = id, .place = place, .ms = ms, .used = true};
        if(label) {
            size_t n = 0;
            while(n < sizeof(slot->label) - 1 && label[n]) { slot->label[n] = label[n]; n++; }
        }
    }
    UNLOCK();
}

void map_heard(enum map_kind kind, uint64_t id, const char *label, uint32_t ms)
{
    map_place_t place;
    if(gps_place(&place.lat, &place.lon)) map_observe(kind, id, label, place, ms);
}

uint64_t map_id(const char *s)
{
    uint64_t id = UINT64_C(14695981039346656037);
    for(; *s; s++) id = (id ^ (unsigned char)*s) * UINT64_C(1099511628211);
    return id;
}

uint64_t map_mac(const uint8_t mac[6])
{
    uint64_t id = 0;
    for(unsigned i = 0; i < 6; i++) id = (id << 8) | mac[i];
    return id;
}

/* Existing SENSORS app events carry a model and a decoded ID. Administrative
   S4 lines have no id= field. Keep installed SD apps working as-is. */
void map_sensor_line(const char *line, uint32_t ms)
{
    const char *model = strchr(line, ' ');
    if(!model || !model[1]) return;
    const bool meter = (model - line == 5 && !memcmp(line, "METER", 5));
    if(!meter && !((model - line == 4 && !memcmp(line, "TPMS", 4)) ||
                   (model - line == 6 && (!memcmp(line, "SENSOR", 6) || !memcmp(line, "REMOTE", 6))))) return;
    model++;
    const char *id = strstr(model, " id=");
    if(!id || id == model) return;
    const size_t n = strcspn(id + 4, " ");
    size_t key = (size_t)(id + 4 - model) + n;
    if(!strncmp(model + key, " ch=", 4)) key += 4 + strcspn(model + key + 4, " ");
    if(!n || key >= 64) return;
    char label[12], identity[64];
    const size_t m = (size_t)(id - model) < sizeof(label) - 1 ? (size_t)(id - model) : sizeof(label) - 1;
    memcpy(label, model, m);
    label[m] = '\0';
    memcpy(identity, model, key);
    identity[key] = '\0';
    map_heard(meter ? MAP_METER : MAP_SENSOR, map_id(identity), label, ms);
}

void map_fix(bool fix, map_place_t place, uint32_t ms, uint16_t utc_minute)
{
    LOCK();
    if(!fix || !map_place_valid(place)) linked = false;
    else {
        linked = linked && ms - last_fix < 5000;
        latest = (position_t){place, utc_minute, 1};
        const map_place_t prev = map.track[(head + MAP_TRACK - 1) % MAP_TRACK].place;
        if(!linked || (ms - last_crumb >= 5000 && (prev.lat != place.lat || prev.lon != place.lon))) {
            map.track[head] = (map_crumb_t){place, linked};
            head = (head + 1) % MAP_TRACK;
            if(map.count < MAP_TRACK) map.count++;
            last_crumb = ms;
        }
        last_fix = ms;
        linked = true;
    }
    UNLOCK();
}

void map_snapshot(map_view_t *out)
{
    LOCK();
    memcpy(out->point, map.point, sizeof(map.point));
    out->source = latest.valid ? MAP_POSITION_LAST : home.valid ? MAP_POSITION_HOME :
                  peer.valid ? MAP_POSITION_P4 : MAP_POSITION_NONE;
    out->center = latest.valid ? latest.place : home.valid ? home.place : peer.place;
    out->fix_minute = latest.minute;
    out->count = map.count;
    out->track_live = linked;
    const unsigned tail = (head + MAP_TRACK - map.count) % MAP_TRACK;
    const unsigned first = map.count < MAP_TRACK - tail ? map.count : MAP_TRACK - tail;
    memcpy(out->track, map.track + tail, first * sizeof(map.track[0]));
    memcpy(out->track + first, map.track, (map.count - first) * sizeof(map.track[0]));
    UNLOCK();
}

void map_home_set(bool enabled, map_place_t place)
{
    if(enabled && !map_place_valid(place)) return;
    LOCK();
    home = enabled ? (position_t){place, 0, 1} : (position_t){0};
    UNLOCK();
}

bool map_home_get(map_place_t *place)
{
    LOCK();
    *place = home.place;
    const bool valid = home.valid;
    UNLOCK();
    return valid;
}

void map_peer_set(map_place_t place)
{
    if(!map_place_valid(place)) return;
    LOCK();
    peer = (position_t){place, 0, 1};
    UNLOCK();
}

#ifdef ESP_PLATFORM
static position_t saved_fix, saved_home;

static position_t read_position(nvs_handle_t nv, const char *key)
{
    position_t p = {0};
    size_t len = sizeof(p);
    if(nvs_get_blob(nv, key, &p, &len) || len != sizeof(p) ||
       p.valid > 1 || !map_place_valid(p.place)) return (position_t){0};
    return p;
}

void map_positions_init(void)
{
    nvs_handle_t nv;
    if(nvs_open("nodeui", NVS_READONLY, &nv)) return;
    latest = saved_fix = read_position(nv, "map_fix");
    home = saved_home = read_position(nv, "map_home");
    nvs_close(nv);
}

/* Run on the command task during radio idle. A stationary receiver updates
 * its saved time every 15 min. Movement/loss can save at most once a minute. */
void map_positions_save(uint32_t now)
{
    static uint32_t previous;
    LOCK();
    const position_t fix = latest, base = home;
    const bool live = linked && now - last_fix < 5000;
    UNLOCK();
    const bool home_changed = memcmp(&base, &saved_home, sizeof(base)) != 0;
    const bool fix_changed = memcmp(&fix, &saved_fix, sizeof(fix)) != 0;
    bool save_fix = fix.valid && fix_changed && !saved_fix.valid;
    if(fix.valid && fix_changed && now - previous >= 60000) {
        double east, north;
        map_offset(saved_fix.place, fix.place, &east, &north);
        save_fix = !live || east * east + north * north >= 625 || now - previous >= 900000;
    }
    if((!home_changed && !save_fix) || !job_sd_begin()) return;
    nvs_handle_t nv;
    if(!nvs_open("nodeui", NVS_READWRITE, &nv)) {
        const bool wrote_home = home_changed && !nvs_set_blob(nv, "map_home", &base, sizeof(base));
        const bool wrote_fix = save_fix && !nvs_set_blob(nv, "map_fix", &fix, sizeof(fix));
        if((wrote_home || wrote_fix) && !nvs_commit(nv)) {
            if(wrote_home) saved_home = base;
            if(wrote_fix) { saved_fix = fix; previous = now; }
        }
        nvs_close(nv);
    }
    job_sd_end();
}
#endif

void map_offset(map_place_t origin, map_place_t point, double *east, double *north)
{
    int32_t dlon = point.lon - origin.lon;
    if(dlon > 180000000) dlon -= 360000000;
    if(dlon < -180000000) dlon += 360000000;
    *east = dlon * 0.111195 * cos(origin.lat * (3.141592653589793 / 180e6));
    *north = (point.lat - origin.lat) * 0.111195;
}
