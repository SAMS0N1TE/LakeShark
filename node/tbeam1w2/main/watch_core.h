#pragma once
#include "node_classify.h"

enum { WATCH_FLOCK = 1, WATCH_POLICE = 2, WATCH_FOLLOW = 4, WATCH_QUIET = 8,
       WATCH_REPEAT = 16, WATCH_ALERTS = 7 };
enum { WATCH_BLE, WATCH_WIFI };
#define WATCH_CAP 48

typedef struct { int32_t lat, lon; } watch_place_t;  /* millionths of a degree */
typedef struct {
    uint8_t mac[6], radio, type, id, found;
    bool hint, placed;
    int8_t best;
    uint32_t first, last, count, serial;
    watch_place_t place;
} watch_row_t;

typedef struct {
    watch_row_t row;
    uint32_t fixed_since, nofix_since;
    bool nofix, seen_near;
    uint8_t nsites;
    watch_place_t sites[3];
} watch_track_t;

typedef struct { watch_track_t track[WATCH_CAP]; uint32_t serial; } watch_core_t;

/* Returns a finding/event bit on the observation that qualifies. */
unsigned watch_note(watch_core_t *w, nc_match_t m, const uint8_t mac[6], unsigned radio,
                    unsigned type, int8_t rssi, uint32_t now, const watch_place_t *place,
                    watch_row_t *event);
void watch_break_presence(watch_core_t *w);
const char *watch_word(unsigned event);
