/* SPDX-License-Identifier: GPL-3.0-only
 * Viewport adapted from ZeroMesh zeromesh_map.c. The PMTiles reader itself
 * is shared with the P4 in components/pmtiles. */
#include "node_map_tiles.h"
#include "zeromesh_pmtiles.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "node.h"
#include "node_sd.h"
static portMUX_TYPE frame_lock = portMUX_INITIALIZER_UNLOCKED;
#define LOCK() portENTER_CRITICAL(&frame_lock)
#define UNLOCK() portEXIT_CRITICAL(&frame_lock)
#else
#define EXT_RAM_BSS_ATTR
#define LOCK() ((void)0)
#define UNLOCK() ((void)0)
#endif

static EXT_RAM_BSS_ATTR uint8_t tile[MAP_TILE_BYTES];
static EXT_RAM_BSS_ATTR map_ground_t staging, published;
static map_camera_t request;
static unsigned requested, completed;
static uint32_t requested_at;
static PmTiles *archive;
static const double pi = 3.14159265358979323846;

static int world_size(int z) { return MAP_TILE_PX << z; }

void map_camera_pan(map_camera_t *camera, int dx, int dy)
{
    const int world = world_size(camera->z);
    camera->x = (camera->x + dx) & (world - 1);
    camera->y += dy;
    if(camera->y < 0) camera->y = 0;
    if(camera->y >= world) camera->y = world - 1;
}

int map_world_dx(int x, int center, int z)
{
    const int half = world_size(z) / 2;
    return ((x - center + half) & (2 * half - 1)) - half;
}

map_camera_t map_camera(map_place_t location, int z)
{
    const int world = world_size(z);
    const double lat = fmax(-85.05112878, fmin(85.05112878, location.lat / 1e6));
    map_camera_t c = {
        .x = (int)lround((location.lon / 1e6 + 180) / 360 * world),
        .y = (int)lround((1 - asinh(tan(lat * pi / 180)) / pi) * world / 2),
        .z = z,
    };
    map_camera_pan(&c, 0, 0);
    return c;
}

double map_metres_per_pixel(map_camera_t camera)
{
    const int world = world_size(camera.z);
    const double y = pi * (1 - 2.0 * camera.y / world);
    return 40075016.686 / (world * cosh(y));
}

static bool same_camera(map_camera_t a, map_camera_t b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

static void draw_tiles(map_camera_t c)
{
    unsigned z = c.z;
    const unsigned min = pmtiles_min_zoom(archive);
    const unsigned max = pmtiles_max_zoom(archive);
    staging.status = MAP_NO_TILE;
    if(min > z || min > max) return;
    if(z > max) z = max;
    const int x0 = c.x - MAP_CX, y0 = c.y - MAP_CY;
    /* Overzoom lower layers when an archive ends early or omits a level. */
    for(;; z--) {
        const int tile_px = MAP_TILE_PX << (c.z - z);
        const int n = 1 << z;
        const int tx0 = x0 < 0 ? -1 : x0 / tile_px;
        const int tx1 = (x0 + MAP_W - 1) / tile_px;
        int ty0 = (y0 + MAP_TOP) / tile_px;
        int ty1 = (y0 + MAP_BOTTOM) / tile_px;
        if(ty0 < 0) ty0 = 0;
        if(ty1 >= n) ty1 = n - 1;
        for(int ty = ty0; ty <= ty1; ty++) {
            for(int tx = tx0; tx <= tx1; tx++) {
                size_t len;
                const int x = tx & (n - 1);
                if(!pmtiles_get_tile(archive, z, x, ty, tile, sizeof(tile), &len)) {
                    if(staging.status == MAP_NO_TILE && pmtiles_has_tile(archive, z, x, ty))
                        staging.status = MAP_BAD_FILE;
                    continue;
                }
                staging.status = MAP_READY;
                map_mvt_draw(&staging, tile, len, tx * tile_px - x0, ty * tile_px - y0, tile_px, c.z);
            }
        }
        if(staging.status == MAP_READY || z == min) break;
    }
}

void map_ground_service(void)
{
    LOCK();
    const unsigned serial = requested;
    const bool work = serial != completed;
    const map_camera_t camera = request;
    UNLOCK();
    if(!work) return;

    const char *path = MAP_SD_PATH;
#ifdef ESP_PLATFORM
    if(!sd_mounted() || !job_sd_begin()) return;
#else
    path = getenv("NODE_MAP_TILES");
#endif
    memset(&staging, 0, sizeof(staging));
    staging.camera = camera;
    staging.status = MAP_NO_FILE;
    if(!archive && path) {
        FILE *check = fopen(path, "rb");
        if(check) {
            fclose(check);
            staging.status = MAP_BAD_FILE;
            archive = pmtiles_open(path);
        }
    }
    if(archive) draw_tiles(camera);
#ifdef ESP_PLATFORM
    job_sd_end();
#endif
    LOCK();
    published = staging;
    completed = serial;
    UNLOCK();
}

void map_ground_close(void)
{
    pmtiles_close(archive);
    archive = NULL;
    LOCK();
    published.status = MAP_NO_SD;
    completed = requested;
    UNLOCK();
}

void map_ground_get(map_camera_t camera, uint32_t now, map_ground_t *out)
{
    LOCK();
    const bool retry = completed == requested && published.status != MAP_READY &&
                       published.status != MAP_NO_TILE && now - requested_at >= 3000;
    const bool notify = !same_camera(request, camera) || retry;
    if(notify) {
        request = camera;
        requested++;
        requested_at = now;
    }
    UNLOCK();
#ifdef ESP_PLATFORM
    if(notify) sd_map_wake();
#else
    map_ground_service();
#endif
    LOCK();
    *out = published;
    UNLOCK();
    if(out->status == MAP_READY && out->camera.z == camera.z) return;
    if(!same_camera(out->camera, camera)) out->status = MAP_LOADING;
#ifdef ESP_PLATFORM
    if(!sd_mounted()) out->status = MAP_NO_SD;
#endif
}
