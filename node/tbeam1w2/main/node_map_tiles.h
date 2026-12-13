#pragma once
#include "node_map.h"
#include <stddef.h>

enum {
    MAP_W = 128, MAP_H = 64, MAP_TOP = 9, MAP_BOTTOM = 52,
    MAP_CX = 64, MAP_CY = 31, MAP_TILE_PX = 256,
    MAP_MIN_Z = 10, MAP_MAX_Z = 16, MAP_LABELS = 12,
    MAP_TILE_BYTES = 128 * 1024
};

#define MAP_SD_PATH "/sd/node/map.pmtiles"

typedef struct { int x, y, z; } map_camera_t;  /* global pixels at z */
typedef struct {
    int16_t x, y;
    uint8_t priority;
    char text[24];
} map_label_t;
typedef struct {
    map_camera_t camera;
    uint8_t bits[MAP_H][MAP_W / 8];
    map_label_t labels[MAP_LABELS];
    unsigned count;
    enum { MAP_LOADING, MAP_NO_SD, MAP_NO_FILE, MAP_BAD_FILE, MAP_NO_TILE, MAP_READY } status;
} map_ground_t;

map_camera_t map_camera(map_place_t location, int z);
void map_camera_pan(map_camera_t *camera, int dx, int dy);
int map_world_dx(int x, int center, int z);
double map_metres_per_pixel(map_camera_t camera);

/* Requests coalesce. The SD task publishes a finished frame under a short lock. */
void map_ground_get(map_camera_t camera, uint32_t now, map_ground_t *out);
void map_ground_service(void);
void map_ground_close(void);

/* Rasterize a single tile. Coordinates are relative to the viewport. */
void map_mvt_draw(map_ground_t *ground, const uint8_t *data, size_t len,
                  int ox, int oy, int tile_px, int zoom);
void map_clip_line(int *x0, int *y0, int *x1, int *y1, bool *visible);
