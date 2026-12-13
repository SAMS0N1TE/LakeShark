#pragma once
#include <stdbool.h>
#include <stdint.h>

enum map_kind { MAP_AP, MAP_BLE, MAP_FIND, MAP_METER, MAP_SENSOR, MAP_MESH, MAP_KIND_COUNT };
enum { MAP_PER_KIND = 16, MAP_TRACK = 48 };

typedef struct { int32_t lat, lon; } map_place_t;  /* millionths of a degree */
enum map_source { MAP_POSITION_NONE, MAP_POSITION_LAST, MAP_POSITION_HOME, MAP_POSITION_P4 };
typedef struct {
    uint64_t id;
    map_place_t place;
    uint32_t ms;
    char label[12];
    bool used;
} map_point_t;
typedef struct { map_place_t place; bool linked; } map_crumb_t;
typedef struct {
    map_point_t point[MAP_KIND_COUNT][MAP_PER_KIND];
    map_crumb_t track[MAP_TRACK];
    unsigned count;
    bool track_live;
    map_place_t center;
    enum map_source source;
    uint16_t fix_minute;         /* UTC minute of day, UINT16_MAX when unknown */
} map_view_t;

void map_observe(enum map_kind kind, uint64_t id, const char *label, map_place_t place, uint32_t ms);
void map_heard(enum map_kind kind, uint64_t id, const char *label, uint32_t ms);
uint64_t map_id(const char *s);
uint64_t map_mac(const uint8_t mac[6]);
void map_sensor_line(const char *line, uint32_t ms);
void map_fix(bool fix, map_place_t place, uint32_t ms, uint16_t utc_minute);
bool map_place_valid(map_place_t place);
void map_home_set(bool enabled, map_place_t place);
bool map_home_get(map_place_t *place);
void map_peer_set(map_place_t place);
void map_positions_init(void);
void map_positions_save(uint32_t now);
void map_snapshot(map_view_t *out);
void map_offset(map_place_t origin, map_place_t point, double *east, double *north);
