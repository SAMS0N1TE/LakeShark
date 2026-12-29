/* See ls_map.h. The part neither vendored half has: which tiles a
   viewport covers and where each one lands. */
#include "ls_map.h"
#include "../../lakeshark/core/ls_mem_plain.h"

#include <math.h>
#include <stdatomic.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "carto/carto.h"
#include "carto/geom.h"
#include "carto/raster.h"
#include "carto/style.h"

#include "zeromesh_pmtiles.h"
#include "ls_maptiles.h"
#include "ls_cold.h"


/* Tile pixels. 256 is what the archives are cut at and what libcarto's
   default style is drawn for; asking for anything else scales the geometry
   and thickens the roads, which on a 10x17 cell grid is the difference
   between a legible map and a smear. */
/* How big a tile is drawn, which is now the caller's business. */

#define TILE_PX_NATURAL 256
static int s_tile_px = TILE_PX_NATURAL;

/* The arena. */

#define ARENA_BYTES (768u * 1024u)

static uint8_t *s_tile;
static uint32_t s_tile_cap;

/* What the cached frame was drawn for. Any difference and it is
   drawn again; no difference and the pixels stand. */

#define LABELS_MAX 64
EXT_RAM_BSS_ATTR static carto_label      s_labels[LABELS_MAX];
static carto_label_sink s_label_sink = { s_labels, LABELS_MAX, 0 };
/* A render draws into its own frame and names, and they become the shown
   ones only when it is done. Drawn into the shown frame, every pan and zoom
   blanked the map and repainted it a band of tiles at a time, the names
   dropping out with it, and again each time waiting tiles arrived. */
EXT_RAM_BSS_ATTR static carto_label      s_draw_labels[LABELS_MAX];
static carto_label_sink s_draw_sink = { s_draw_labels, LABELS_MAX, 0 };

/* Anything that frees what a part-drawn render points at has to
   abandon it first. Declared here because begin, end and open all come
   before the step machinery that defines it. */
static void step_abandon(void);

static uint32_t s_serial;
EXT_RAM_BSS_ATTR static carto_label s_history_labels[LABELS_MAX];

/* Single UI producer, single carto-idle consumer. READY freezes the two
   renderer buffers until the UI accepts or rolls back their pointer swap. */
typedef struct {
    double lat,lon;
    int zoom,w,h,tile;
    unsigned source;
    bool world,thin,online,fixed;
    char path[128];
} field_request;
static EXT_RAM_BSS_ATTR field_request wanted,job;
static EXT_RAM_BSS_ATTR struct {
    const uint16_t *front;
    double lat,lon;
    int z,lo,hi,source_z,n;
    unsigned serial;
    const char *why;
    ls_map_stats_t stats;
} field;
enum { FIELD_IDLE, FIELD_WORK, FIELD_READY, FIELD_DROP, FIELD_CANCEL };
static atomic_uint field_state;
static bool async_field,field_busy,s_external_view;
static unsigned opened_source;
#ifdef LS_CARTOCORE_HOST
static bool field_worker;
static void check_worker(void) {
    if(async_field && !field_worker && getenv("LSSIM_FIELD_GUARD")) abort();
}
#else
#define check_worker() ((void)0)
#endif
bool ls_map_worker_active(void) { return async_field; }
static void field_drop(void) {
    field.front=NULL;field.n=0;field.why=NULL;field_busy=false;
    field.lo=0;field.hi=22;
    wanted.source++;wanted.w=wanted.h=0;
    atomic_store(&field_state,FIELD_DROP);
}

/* See the note in ls_map_begin: the frame is in PSRAM and internal RAM has
   been measured and ruled out. Kept as a getter so the console readout does
   not have to assume it. */
bool ls_map_frame_is_internal(void) { return false; }

static int  s_tz_used;      /* the zoom the last render actually fetched */

uint32_t ls_map_render_serial(void) { return async_field?field.serial:s_serial; }

static bool s_front_ok;
/* The names of the frame ls_map_render hands back: the finished one, or
   until there is one, the render under way as it collects them. */
int ls_map_labels(const carto_label **out)
{
    if(async_field) { if(out) *out=s_history_labels;return field.n; }
    if (!s_front_ok) { if (out) *out = s_draw_labels; return s_draw_sink.n; }
    if (out) *out = s_labels;
    return s_label_sink.n;
}

static bool   s_cache_valid;
static double s_cache_lat, s_cache_lon;
static int    s_cache_zoom, s_cache_w, s_cache_h;

static uint16_t   *s_pixels;      /* the shown frame */
static uint16_t   *s_draw;        /* the one a render is drawing */
/* s_front_ok (above): s_pixels holds a finished render... */
static double      s_front_lat, s_front_lon;
static int         s_front_zoom;  /* ...of this view */
static uint8_t    *s_arena_buf;
static int         s_w, s_h;

static PmTiles    *s_pm;

/* The world source: no archive, tiles off the card's cache or the network. */
static bool     s_world;
static uint32_t s_world_serial;     /* ls_maptiles_serial() as the frame began */
static int64_t  s_world_drawn_us;
static int      s_waiting;
#define WORLD_TILE_MAX (768u * 1024u)
#define SRC_ON (s_pm || s_world)
static int src_zmin(void) { return s_pm ? pmtiles_min_zoom(s_pm) : 0; }
static int src_zmax(void) { return s_pm ? pmtiles_max_zoom(s_pm) : LS_MAPTILES_MAXZ; }
/* The tiles a pan did not move off the screen. */

/* Six megabytes, and the size is the whole difference between this working and not. */

/* THE BUDGET BUYS TILES NOW, NOT SLOTS OF THE WORST TILE'S SIZE. */

#define TILE_CACHE_BUDGET (6u * 1024u * 1024u)
#define TILE_CACHE_MAX    256
/* PSRAM the cache never takes the board below (the radio apps need it). */
#define LS_MAP_PSRAM_FLOOR (3u * 1024u * 1024u)

typedef struct {
    uint8_t *buf;
    uint32_t cap;       /* allocated, 0 for a slot that holds nothing */
    uint32_t len;       /* bytes held */
    uint8_t  z;
    uint32_t x, y;
    uint32_t used;      /* the clock reading when it was last wanted */
    bool     valid;
} tile_slot_t;

/* IN PSRAM, and this was missed first time round.

   Raising the slot count from 32 to 256 put a 32-byte record per slot into
   internal .bss - eight kilobytes on a board whose free internal heap is
   twenty-four, and measured: it fell from 27.7 kB to 24.2 kB across the
   change. The table is touched only from the render path, which is a task
   and never an ISR, so it belongs in the memory this store already spends. */
EXT_RAM_BSS_ATTR static tile_slot_t s_tc[TILE_CACHE_MAX];
static int         s_tc_n;        /* slots currently holding a tile */
static uint32_t    s_tc_bytes;    /* allocated across all of them */
static uint32_t    s_tc_budget = TILE_CACHE_BUDGET;
static uint32_t    s_tc_clock;
static uint32_t    s_tc_hits, s_tc_misses, s_tc_absent;

static void tile_cache_free(void)
{
    for (int i = 0; i < TILE_CACHE_MAX; i++) {
        heap_caps_free(s_tc[i].buf);
        s_tc[i].buf = NULL;
        s_tc[i].cap = 0;
        s_tc[i].valid = false;
        s_tc[i].len = 0;
    }
    s_tc_n = 0;
    s_tc_bytes = 0;
    s_tc_hits = s_tc_misses = s_tc_absent = 0;
}

void ls_map_set_cache_budget(uint32_t bytes)
{
    s_tc_budget = bytes;
    tile_cache_free();
}

/* Nothing to take up front any more - the store fills as tiles arrive. Kept
   as the one place that knows a new archive invalidates everything. */
static void tile_cache_begin(void)
{
    tile_cache_free();
}

static tile_slot_t *tile_cache_find(uint8_t z, uint32_t x, uint32_t y)
{
    for (int i = 0; i < TILE_CACHE_MAX; i++)
        if (s_tc[i].valid && s_tc[i].z == z && s_tc[i].x == x && s_tc[i].y == y)
            return &s_tc[i];
    return NULL;
}

/* The occupied slot wanted longest ago. NULL when the store is empty, which
   is the one case where nothing can be freed to make room. */
static tile_slot_t *tile_cache_oldest(void)
{
    tile_slot_t *worst = NULL;
    for (int i = 0; i < TILE_CACHE_MAX; i++) {
        if (!s_tc[i].valid) continue;
        if (!worst || s_tc[i].used < worst->used) worst = &s_tc[i];
    }
    return worst;
}

static void tile_cache_drop(tile_slot_t *t)
{
    if (!t || !t->cap) return;
    s_tc_bytes -= t->cap;
    if (t->valid) s_tc_n--;
    heap_caps_free(t->buf);
    t->buf = NULL;
    t->cap = 0;
    t->len = 0;
    t->valid = false;
}

static void tile_cache_put(uint8_t z, uint32_t x, uint32_t y,
                           const uint8_t *bytes, uint32_t len)
{
    if (!len || len > s_tc_budget) return;

    while (s_tc_bytes + len > s_tc_budget) {
        tile_slot_t *victim = tile_cache_oldest();
        if (!victim) return;               /* nothing left to give */
        tile_cache_drop(victim);
    }
#ifdef ESP_PLATFORM
    /* The budget is a ceiling, not a claim: the rest of the board keeps
       LS_MAP_PSRAM_FLOOR. Older tiles go first; with none left this one is
       drawn and not kept. */
    while (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < (size_t)len + LS_MAP_PSRAM_FLOOR) {
        tile_slot_t *victim = tile_cache_oldest();
        if (!victim) return;
        tile_cache_drop(victim);
    }
#endif

    tile_slot_t *slot = NULL;
    for (int i = 0; i < TILE_CACHE_MAX; i++)
        if (!s_tc[i].valid) { slot = &s_tc[i]; break; }

    if (!slot) {
        slot = tile_cache_oldest();
        if (!slot) return;
        tile_cache_drop(slot);
    }
    if (slot->cap) tile_cache_drop(slot);

    slot->buf = ls_mem_plain(heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    /* A failure here costs time and not correctness - the caller already
       holds the bytes in the scratch buffer and renders from there. */
    if (!slot->buf) return;

    memcpy(slot->buf, bytes, len);
    slot->cap = len;
    slot->len = len;
    slot->z = z; slot->x = x; slot->y = y;
    slot->used = ++s_tc_clock;
    slot->valid = true;
    s_tc_bytes += len;
    s_tc_n++;
}

/* A tile's bytes, from the store or from the card.

   Returns false the same way pmtiles_get_tile does - the archive does not
   have it - so the caller cannot tell a miss from an absence and does not
   have to. A tile that is absent is NOT cached: absence is cheap to
   rediscover and caching it would spend a slot on nothing. */
static bool tile_bytes(uint8_t z, uint32_t x, uint32_t y,
                       const uint8_t **out, size_t *out_len, bool want, bool *empty)
{
    check_worker();
    if (empty) *empty = false;
    tile_slot_t *hit = tile_cache_find(z, x, y);
    if (hit) {
        hit->used = ++s_tc_clock;
        *out = hit->buf;
        *out_len = hit->len;
        s_tc_hits++;
        return true;
    }
    /* Through the scratch buffer, always. The store cannot size a
       slot before the length is known, and the render happens from here
       either way - what the store keeps is a copy. */
    size_t len = 0;
    if (s_world) {
        const ls_mt_result r = ls_maptiles_get(z, x, y, s_tile, s_tile_cap, &len, want && (!async_field || job.online));
        if (r == LS_MT_WAIT) s_waiting++;
        if (r == LS_MT_EMPTY && empty) *empty = true;
        if (r != LS_MT_HAVE || !len) { s_tc_absent++; return false; }
    } else if (!s_pm || !pmtiles_get_tile(s_pm, z, x, y, s_tile, s_tile_cap, &len) || !len) {
        s_tc_absent++;
        return false;
    }

    s_tc_misses++;

    tile_cache_put(z, x, y, s_tile, (uint32_t)len);
    *out = s_tile;
    *out_len = len;
    return true;
}

void ls_map_tile_cache_stats(int *slots, uint32_t *hits, uint32_t *misses,
                             uint32_t *absent)
{
    if (slots)  *slots = s_tc_n;
    if (hits)   *hits = s_tc_hits;
    if (misses) *misses = s_tc_misses;
    if (absent) *absent = s_tc_absent;
}

void ls_map_tile_cache_bytes(uint32_t *held, uint32_t *budget)
{
    if (held)   *held = s_tc_bytes;
    if (budget) *budget = s_tc_budget;
}

static char        s_path[128];
static const char *s_open_error;
static const char *s_why = "no map archive loaded";

static double s_lat = 40.7580, s_lon = -73.9855;   /* until told otherwise */
static int    s_zoom = 12;
static unsigned s_center_serial;                   /* counts every centring this boot */

/* The last view that drew a tile, so "take me back" always has an
   answer. Seeded with the compiled default, Times Square: a public place, and
   a better guess than nothing on a fresh card. */
static double s_good_lat = 40.7580, s_good_lon = -73.9855;
static int    s_good_zoom = 12;
static bool   s_have_good;

static ls_map_stats_t s_st;
static uint16_t *s_history_pixels;

static int s_history_n;
static double s_history_lat, s_history_lon;
static int s_history_zoom;
static bool s_history_valid;
static ls_map_stats_t s_history_stats;

static void history_free(void)
{
    heap_caps_free(s_history_pixels);
    s_history_pixels = NULL;
    s_history_valid = false;
}

/* Set only by a begin that asked PSRAM for memory and was refused. */
static bool s_alloc_failed;

/* ------------------------------------------------------------ lifetime -- */

static void field_end(void)
{
    history_free();
    s_cache_valid = false;
    step_abandon();
    tile_cache_free();
    if (s_pm) { pmtiles_close(s_pm); s_pm = NULL; }
    s_world = false;
    heap_caps_free(s_pixels);   s_pixels = NULL;
    heap_caps_free(s_draw);     s_draw = NULL;
    s_front_ok = false;
    heap_caps_free(s_arena_buf); s_arena_buf = NULL;
    heap_caps_free(s_tile); s_tile = NULL; s_tile_cap = 0;
    s_w = s_h = 0;
    s_why = "no map archive loaded";
}

/* MAP is closing: give back the tile store and the pan history (megabytes
   on a busy view). The frame, arena and source stay, so coming back is a
   re-read of tiles from the card, not a fresh start. */
void ls_map_trim(void)
{
    if(async_field) { if(!s_external_view) field_drop();return; }
    history_free();
    s_cache_valid = false;
    step_abandon();     /* a render in progress may hold cached tiles */
    tile_cache_free();
}

/* CartoCore borrows the geographic view, without allocating a libcarto framebuffer. */

void ls_map_external_view(int w,int h) {
    if(async_field) {
        if(!s_external_view) ls_map_end();
        s_external_view=true;wanted.w=w;wanted.h=h;return;
    }
    if(!s_external_view || SRC_ON) ls_map_end();
    s_external_view=true;s_w=w;s_h=h;
}
static bool field_begin(int px_w, int px_h)
{
    check_worker();
    if (px_w <= 0 || px_h <= 0) return false;
    if (s_pixels && px_w == s_w && px_h == s_h) return true;
    history_free();
    s_cache_valid = false;

    /* A resize frees the frame and the arena, and a render in progress holds a carto context inside that arena and a framebuffer descriptor pointing at those pixels. */

    step_abandon();

    heap_caps_free(s_pixels);
    heap_caps_free(s_draw);
    heap_caps_free(s_arena_buf);
    s_pixels = NULL;
    s_draw = NULL;
    s_front_ok = false;
    s_arena_buf = NULL;

    /* PSRAM, and internal RAM is NOT an option. */

    const size_t px = (size_t)px_w * (size_t)px_h * sizeof(uint16_t);
    s_pixels = ls_mem_plain(heap_caps_malloc(px, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    s_draw = ls_mem_plain(heap_caps_malloc(px, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    s_arena_buf = ls_mem_plain(heap_caps_malloc(ARENA_BYTES,
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_pixels || !s_draw || !s_arena_buf) {
        heap_caps_free(s_pixels);   s_pixels = NULL;
        heap_caps_free(s_draw);     s_draw = NULL;
        heap_caps_free(s_arena_buf); s_arena_buf = NULL;
        s_w = s_h = 0;
        s_alloc_failed = true;
        s_why = "no PSRAM for the map";
        return false;
    }

    s_w = px_w;
    s_h = px_h;
    s_alloc_failed = false;
    memset(s_pixels, 0, px);
    memset(s_draw, 0, px);
    if (!SRC_ON) s_why = "no map archive loaded";
    return true;
}

static void field_set_tile_px(int px)
{
    if (px < 16) px = 16;
    if (px > TILE_PX_NATURAL) px = TILE_PX_NATURAL;
    if (px == s_tile_px) return;
    step_abandon();
    history_free();
    s_tile_px = px;
    s_cache_valid = false;
    s_front_ok = false;         /* drawn at the old scale: not a picture of any view now */
}

int ls_map_tile_px(void) { return async_field?wanted.tile:s_tile_px; }

/* Hairline roads for the line look: one pixel, two for the biggest roads
   once zoomed in. The frame is a third of the panel's pixels across, so a
   default-width road is a bar on the glass. */
static bool s_thin;
static void field_set_thin(bool thin)
{
    if (thin == s_thin) return;
    s_thin = thin;
    step_abandon();
    history_free();
    s_cache_valid = false;
}

const char *ls_map_check_archive(const char *path)
{
    if (!path || !*path) return "choose a map from MAPS";
    FILE *f = fopen(path, "rb");
    if (!f) return "map file not found; check the SD card";
    uint8_t h[127];
    const size_t n = fread(h, 1, sizeof(h), f);
    fclose(f);
    if (n != sizeof(h) || memcmp(h, "PMTiles", 7)) return "not a PMTiles archive";
    if (h[7] != 3) return "requires PMTiles version 3";
    if (h[99] != 1) return "requires vector tiles (MVT), not images";
    if (h[97] != 1 || h[98] != 1) return "compressed map; export uncompressed MVT";
    if (h[100] > h[101] || h[101] > 22) return "unsupported map zoom range";
    return NULL;
}

const char *ls_map_open_error(void) { return async_field?field.why:s_open_error; }
const char *ls_map_archive(void) { return async_field?(wanted.path[0]?wanted.path:NULL):(s_pm?s_path:NULL); }

static bool field_open(const char *path)
{
    check_worker();
    s_open_error = ls_map_check_archive(path);
    if (s_open_error) {
        if (!s_pm) s_why = s_open_error;
        return false;
    }
    PmTiles *next = pmtiles_open(path);
    if (!next) {
        s_open_error = "cannot open map; check file and free memory";
        if (!s_pm) s_why = s_open_error;
        return false;
    }
    const size_t cap = pmtiles_max_tile_len(next);
    uint8_t *tile = cap ? heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (!tile) {
        pmtiles_close(next);
        s_open_error = cap ? "no memory for this map's tiles" : "map contains no readable tiles";
        if (!s_pm) s_why = s_open_error;
        return false;
    }
    history_free();
    /* A different archive means the tiles a render was part way
       through are the wrong tiles. */
    step_abandon();
    tile_cache_free();
    if (s_pm) { pmtiles_close(s_pm); s_pm = NULL; }
    heap_caps_free(s_tile); s_tile = NULL; s_tile_cap = 0;
    /* The render cache is keyed on the VIEW, which cannot see that the tiles
       under it were replaced. Opening a different archive is the one change
       that key misses, so it is dropped by hand here. */
    s_cache_valid = false;

    s_pm = next;
    s_world = false;
    s_have_good = false;

    snprintf(s_path, sizeof(s_path), "%s", path);

    s_tile_cap = cap;
    s_tile = tile;
    /* The store holds this archive's tiles, so it is emptied when
       another one is opened. It takes no memory until a tile arrives. */
    tile_cache_begin();

    if(async_field) { s_why=NULL;return true; }
    const int zmin = pmtiles_min_zoom(s_pm), zmax = pmtiles_max_zoom(s_pm);
    if (s_zoom < zmin) s_zoom = zmin;
    if (s_zoom > zmax) s_zoom = zmax;

    s_why = NULL;
    return true;
}

static bool field_open_world(void)
{
    check_worker();
    if (s_world && s_tile) return true;
    uint8_t *tile = heap_caps_malloc(WORLD_TILE_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tile) {
        s_open_error = "no memory for map tiles";
        if (!SRC_ON) s_why = s_open_error;
        return false;
    }
    history_free();
    step_abandon();
    tile_cache_free();
    if (s_pm) { pmtiles_close(s_pm); s_pm = NULL; }
    heap_caps_free(s_tile);
    s_tile = tile;
    s_tile_cap = WORLD_TILE_MAX;
    s_world = true;
    s_cache_valid = false;
    s_have_good = false;
    s_path[0] = 0;
    s_open_error = NULL;
    s_why = NULL;
    if (!async_field && s_zoom < 0) s_zoom = 0;
    return true;
}

bool ls_map_world(void) { return async_field?wanted.world:s_world; }

const char *ls_map_status(void)
{
    /* An outline or CartoCore pane has no FIELD frame to report on. */
    if(s_external_view) return NULL;
    if(async_field) return field.why;
    /* Not started is not out of memory. */

    if (!s_pixels) return s_alloc_failed ? "no PSRAM for the map"
                                         : "the map has not been started";
    return s_why;
}

/* ------------------------------------------------------------ viewport -- */

/* Which of the five things drew this pixel. */

static uint16_t s_ink_rgb[5];
static bool     s_ink_ready;

static void ink_table(void)
{
    if (s_ink_ready) return;
    carto_style st;
    carto_style_default(&st);
    s_ink_rgb[LS_MAP_GROUND]   = carto_rgb565(st.bg);
    s_ink_rgb[LS_MAP_WATER]    = carto_rgb565(st.water);
    s_ink_rgb[LS_MAP_PARK]     = carto_rgb565(st.park);
    s_ink_rgb[LS_MAP_BUILDING] = carto_rgb565(st.building);
    s_ink_rgb[LS_MAP_ROAD]     = carto_rgb565(st.road_color);
    s_ink_ready = true;
}

/* Nearly every pixel is exactly one of the five, so ask that first. */

static inline ls_map_ink_t classify_exact(uint16_t px)
{
    /* Ordered by how much of a frame each one covers: the background is most
       of it, then water and parks, and roads are a few pixels wide. */
    if (px == s_ink_rgb[LS_MAP_GROUND])   return LS_MAP_GROUND;
    if (px == s_ink_rgb[LS_MAP_WATER])    return LS_MAP_WATER;
    if (px == s_ink_rgb[LS_MAP_PARK])     return LS_MAP_PARK;
    if (px == s_ink_rgb[LS_MAP_BUILDING]) return LS_MAP_BUILDING;
    if (px == s_ink_rgb[LS_MAP_ROAD])     return LS_MAP_ROAD;
    return (ls_map_ink_t)-1;              /* not one of them: search for it */
}

static ls_map_ink_t classify_near(uint16_t px)
{

    const int r = (px >> 11) & 0x1F, g = (px >> 5) & 0x3F, b = px & 0x1F;
    int best = LS_MAP_GROUND, best_d = 1 << 30;
    for (int i = 0; i < 5; i++) {
        const uint16_t c = s_ink_rgb[i];
        const int dr = r - ((c >> 11) & 0x1F);
        const int dg = g - ((c >> 5) & 0x3F);
        const int db = b - (c & 0x1F);
        const int d = dr * dr + dg * dg + db * db;
        if (d < best_d) { best_d = d; best = i; }
    }
    return (ls_map_ink_t)best;
}

ls_map_ink_t ls_map_classify(uint16_t px)
{
    ink_table();
    const ls_map_ink_t k = classify_exact(px);
    return (k == (ls_map_ink_t)-1) ? classify_near(px) : k;
}

/* A whole row at a time, because the caller wants a whole row.

   Thirty-six thousand calls across a translation unit boundary is thirty-six
   thousand function calls the compiler cannot see through, on top of an
   ink_table() guard checked thirty-six thousand times. Handing over the row
   costs one call, hoists the guard out, and leaves the loop somewhere the
   optimiser can do something with it. */
void ls_map_classify_row(const uint16_t *px, uint8_t *out, int n)
{
    if (!px || !out || n <= 0) return;
    ink_table();

    const uint16_t g0 = s_ink_rgb[LS_MAP_GROUND];
    const uint16_t w0 = s_ink_rgb[LS_MAP_WATER];
    const uint16_t p0 = s_ink_rgb[LS_MAP_PARK];
    const uint16_t b0 = s_ink_rgb[LS_MAP_BUILDING];
    const uint16_t r0 = s_ink_rgb[LS_MAP_ROAD];

    for (int i = 0; i < n; i++) {
        const uint16_t v = px[i];
        if      (v == g0) out[i] = LS_MAP_GROUND;
        else if (v == w0) out[i] = LS_MAP_WATER;
        else if (v == p0) out[i] = LS_MAP_PARK;
        else if (v == b0) out[i] = LS_MAP_BUILDING;
        else if (v == r0) out[i] = LS_MAP_ROAD;
        else              out[i] = (uint8_t)classify_near(v);
    }
}

static bool s_follow;
static bool s_follow_first;
static int64_t s_follow_stamp;

void ls_map_follow_set(bool enabled)
{
    s_follow = enabled;
    s_follow_first = enabled;
    s_follow_stamp = 0;
}
bool ls_map_following(void) { return s_follow; }

void ls_map_follow_fix(bool valid, double lat, double lon, int64_t stamp, int64_t now)
{
    if (!s_follow || !valid || !isfinite(lat) || !isfinite(lon) ||
        lat < -85 || lat > 85 || lon < -180 || lon > 180 ||
        stamp <= 0 || now < stamp || now - stamp > 10000000 ||
        stamp == s_follow_stamp) return;
    /* The way the board is going, from the fixes themselves: kept even while a
       render is busy, so the next recentre knows it. */
    static double v_lat, v_lon, m_lat, m_lon;
    static int64_t v_stamp;
    if (v_stamp && stamp > v_stamp && stamp - v_stamp <= 10000000) {
        const double dn = (lat - v_lat) * 111320.0, de = (lon - v_lon) * 111320.0 * cos(lat * M_PI / 180.0);
        if (hypot(dn, de) >= 3.0) {      /* past GPS jitter: a real move */
            m_lat = lat - v_lat; m_lon = lon - v_lon;
            v_lat = lat; v_lon = lon; v_stamp = stamp;
        }
        if (stamp - v_stamp > 5000000) m_lat = m_lon = 0;   /* standing still */
    } else { v_lat = lat; v_lon = lon; v_stamp = stamp; m_lat = m_lon = 0; }
    if (ls_map_render_busy()) return;
    s_follow_stamp = stamp;
    const double world = ldexp(1.0, s_zoom) * ls_map_tile_px();
    double dx = carto_lon_to_norm(lon) - carto_lon_to_norm(s_lon);
    if (dx > 0.5) dx -= 1;
    if (dx < -0.5) dx += 1;
    const double dy = carto_lat_to_norm(lat) - carto_lat_to_norm(s_lat);
    /* Let the marker move within the central third. Recentring every frame
       would repeatedly discard unfinished tile work during a drive. Moving, the
       new centre goes ahead of the marker by most of that third: the road ahead
       is on screen and the marker crosses the whole third before the next jump. */
    const int w=async_field?wanted.w:s_w, h=async_field?wanted.h:s_h;
    if (s_follow_first || fabs(dx * world) > w / 6.0 || fabs(dy * world) > h / 6.0) {
        double c_lat = lat, c_lon = lon;
        if (m_lat || m_lon) {
            const double mx = carto_lon_to_norm(lon) - carto_lon_to_norm(lon - m_lon);
            const double my = carto_lat_to_norm(lat) - carto_lat_to_norm(lat - m_lat);
            const double n = hypot(mx, my) * world;              /* pixels for the last move */
            const double lead = (w<h?w:h) / 7.0;   /* pixels ahead */
            if (n > 0.5) { c_lat += m_lat * lead / n; c_lon += m_lon * lead / n; }
        }
        ls_map_center(c_lat, c_lon);
        s_follow_first = false;
    }
}

LS_COLD void ls_map_center(double lat, double lon)
{
    if (!isfinite(lat) || !isfinite(lon)) return;
    /* Freshness/unset is validated by callers; explicit saved 0,0 is valid. */
    if (lat >  85.0) lat =  85.0;
    if (lat < -85.0) lat = -85.0;
    while (lon >  180.0) lon -= 360.0;
    while (lon < -180.0) lon += 360.0;
    s_lat = lat;
    s_lon = lon;
    s_center_serial++;
}

bool ls_map_placed(void) { return s_center_serial != 0; }
unsigned ls_map_center_serial(void) { return s_center_serial; }

bool ls_map_last_good(double *lat, double *lon, int *zoom)
{
    if (lat)  *lat  = s_good_lat;
    if (lon)  *lon  = s_good_lon;
    if (zoom) *zoom = s_good_zoom;
    return s_have_good;
}

bool ls_map_go_last_good(void)
{
    s_lat = s_good_lat;
    s_lon = s_good_lon;
    s_zoom = s_good_zoom;
    return s_have_good;
}

void ls_map_get_center(double *lat, double *lon)
{
    if (lat) *lat = s_lat;
    if (lon) *lon = s_lon;
}

int ls_map_zoom(void) { return s_zoom; }

void ls_map_zoom_limits(int *lo, int *hi)
{
    if(async_field) {
        if(lo) *lo=field.lo;
        if(hi) *hi=field.hi<19?field.hi+3:22;
        return;
    }
    const int max_source = !s_external_view && SRC_ON ? src_zmax() : 22;
    if (lo) *lo = !s_external_view && SRC_ON ? src_zmin() : 0;
    if (hi) *hi = max_source < 19 ? max_source + 3 : 22;
}

LS_COLD void ls_map_zoom_by(int dz)
{
    int z = s_zoom + dz, lo, hi;
    ls_map_zoom_limits(&lo, &hi);
    if (z < lo) z = lo;
    if (z > hi) z = hi;
    if (z != s_zoom) ls_map_trace("zoom", s_zoom, z);
    s_zoom = z;
}

/* The map's last moments, for 'carto trace': zooms, pans and each stage
   after them (request, render, picture, the feed to a desk), newest last, so
   a slow or stuck change shows where its time went. */
#define MAP_TRACE_N 192
EXT_RAM_BSS_ATTR static struct { int64_t us; const char *what; int32_t a, b; } s_trace[MAP_TRACE_N];
static unsigned s_trace_n;

void ls_map_trace_reset(void) { __atomic_store_n(&s_trace_n, 0, __ATOMIC_RELEASE); }

void ls_map_trace(const char *what, int32_t a, int32_t b)
{
    const unsigned i = __atomic_fetch_add(&s_trace_n, 1, __ATOMIC_ACQ_REL) % MAP_TRACE_N;
    s_trace[i].us = esp_timer_get_time(); s_trace[i].what = what; s_trace[i].a = a; s_trace[i].b = b;
}

void ls_map_trace_dump(void)
{
    const unsigned total = __atomic_load_n(&s_trace_n, __ATOMIC_ACQUIRE);
    const unsigned n = total < MAP_TRACE_N ? total : MAP_TRACE_N, first = total - n;
    if (!n) { printf("trace: empty (zoom or pan the map first)\n"); return; }
    const int64_t now = esp_timer_get_time();
    for (unsigned k = 0; k < n; k++) {
        const unsigned i = (first + k) % MAP_TRACE_N;
        printf("trace %9.1f ms ago  %-13s %ld %ld\n", (double)(now - s_trace[i].us) / 1000.0,
               s_trace[i].what, (long)s_trace[i].a, (long)s_trace[i].b);
    }
    printf("trace: %u marks of %u\n", n, total);
    ls_map_trace_reset();
}

/* See ls_map.h. The same projection ls_map_pan uses, because a
   second copy of it is a second chance to be off by a tile. */
static bool tile_at(int z, double lat, double lon, uint32_t *tx, uint32_t *ty)
{
    if (z < 0 || z > 22) return false;
    const double n = ldexp(1.0, z);
    double fx = carto_lon_to_norm(lon);
    double fy = carto_lat_to_norm(lat);
    /* Off the top or bottom of the projection is not a tile at any zoom.
       Web Mercator stops at about 85 degrees and a caller may hand over
       anything. */
    if (!(fy >= 0.0) || fy > 1.0) return false;
    while (fx > 1.0) fx -= 1.0;
    while (fx < 0.0) fx += 1.0;
    double x = fx * n, y = fy * n;
    const double last = n - 1.0;
    if (x > last) x = last;
    if (y > last) y = last;
    *tx = (uint32_t)x;
    *ty = (uint32_t)y;
    return true;
}

/* How far the search may wander, and why it is bounded at all. */

#define ZOOM_SEARCH_SPAN 3

static int field_covering(double lat,double lon,int zoom)
{
    if (s_world) return zoom > LS_MAPTILES_MAXZ ? LS_MAPTILES_MAXZ : zoom;
    if (!s_pm) return -1;
    const int zmin = pmtiles_min_zoom(s_pm);
    const int zmax = pmtiles_max_zoom(s_pm);
    uint32_t tx = 0, ty = 0;

    if (zoom >= zmin && zoom <= zmax &&
        tile_at(zoom, lat, lon, &tx, &ty) &&
        pmtiles_has_tile(s_pm, (uint8_t)zoom, tx, ty))
        return zoom;

    const int lo = (zoom - ZOOM_SEARCH_SPAN) > zmin
                 ? (zoom - ZOOM_SEARCH_SPAN) : zmin;
    const int hi = (zoom + ZOOM_SEARCH_SPAN) < zmax
                 ? (zoom + ZOOM_SEARCH_SPAN) : zmax;

    for (int z = zoom - 1; z >= lo; z--)
        if (tile_at(z, lat, lon, &tx, &ty) &&
            pmtiles_has_tile(s_pm, (uint8_t)z, tx, ty))
            return z;

    for (int z = zoom + 1; z <= hi; z++)
        if (tile_at(z, lat, lon, &tx, &ty) &&
            pmtiles_has_tile(s_pm, (uint8_t)z, tx, ty))
            return z;

    return -1;
}

int ls_map_zoom_covering(double lat,double lon)
{
    if(async_field) return field.front ? field.source_z : -1;
    return field_covering(lat,lon,s_zoom);
}

LS_COLD void ls_map_pan(double dx_px, double dy_px)
{
    if (!dx_px && !dy_px) return;
    ls_map_trace("pan", (int32_t)dx_px, (int32_t)dy_px);
    ls_map_follow_set(false);

    const double world = ldexp(1.0, s_zoom) * (double)ls_map_tile_px();
    double nx = carto_lon_to_norm(s_lon) * world + (double)dx_px;
    double ny = carto_lat_to_norm(s_lat) * world + (double)dy_px;

    if (ny < 0) ny = 0;
    if (ny > world) ny = world;

    double fx = nx / world;
    double fy = ny / world;
    while (fx > 1.0) fx -= 1.0;
    while (fx < 0.0) fx += 1.0;

    s_lon = fx * 360.0 - 180.0;
    s_lat = atan(sinh(M_PI * (1.0 - 2.0 * fy))) * 180.0 / M_PI;
}

/* -------------------------------------------------------------- render -- */

void ls_map_stats(ls_map_stats_t *out) { if (out) *out = async_field?field.stats:s_st; }

void ls_map_zoom_range(int *lo, int *hi)
{
    if(async_field) { if(lo) *lo=field.lo;if(hi) *hi=field.hi;return; }
    if (lo) *lo = !s_external_view && SRC_ON ? src_zmin() : 0;
    if (hi) *hi = SRC_ON ? src_zmax() : 0;
}

int ls_map_source_zoom(void) { return async_field?field.source_z:s_tz_used; }

/* A render spread over frames, because it cannot be made short. */

#define STEP_BUDGET_US 12000   /* of a 40 ms frame, leaving room for the rest */

static int s_step_budget_us = STEP_BUDGET_US;
static int s_step_max_tiles;          /* 0: no count limit, time governs */

void ls_map_set_step_limit(int budget_us, int max_tiles)
{
    s_step_budget_us = (budget_us > 0) ? budget_us : STEP_BUDGET_US;
    s_step_max_tiles = (max_tiles > 0) ? max_tiles : 0;
}

static bool             s_step_on;
static carto_ctx       *s_step_ctx;
static carto_arena      s_step_arena;
static carto_framebuffer s_step_fb;
static carto_style      s_step_style;
static ls_map_stats_t   s_step_st;
static int64_t          s_step_t0;
static int              s_step_tx0, s_step_tx1, s_step_ty0, s_step_ty1;
static int              s_step_x, s_step_y;      /* where the walk is up to */
static int              s_step_tz;
static double           s_step_lat, s_step_lon;  /* the view being drawn for */
static int              s_step_zoom, s_step_w, s_step_h;

static void step_abandon(void)
{
    if (s_step_ctx) carto_end(s_step_ctx);
    s_step_ctx = NULL;
    s_step_on = false;
}

/* The visible frame already follows the gesture. Spend the next tile
   budget on the current view, even if its predecessor overlaps it. */
static bool step_useful(double lat,double lon,int zoom)
{
    return s_step_on && s_step_zoom==zoom && s_step_w==s_w && s_step_h==s_h &&
           s_step_lat==lat && s_step_lon==lon;
}

static const uint16_t *shown_frame(void) { return s_front_ok ? s_pixels : s_draw; }

bool ls_map_render_busy(void) { return async_field?field_busy:s_step_on; }

bool ls_map_render_view(double *lat, double *lon, int *zoom)
{
    if(async_field) {
        if(!field.front) return false;
        *lat=field.lat;*lon=field.lon;*zoom=field.z;return true;
    }
    if (s_front_ok) { *lat = s_front_lat; *lon = s_front_lon; *zoom = s_front_zoom; return true; }
    if (s_step_on) { *lat = s_step_lat; *lon = s_step_lon; *zoom = s_step_zoom; return true; }
    return false;
}
/* 'carto trace': how much of the frame shown a first render has not drawn
   yet, per mille (after the first, the finished frame is what is shown). */
int ls_map_render_unfinished(void)
{
    if(async_field) return !field.front && field_busy?1000:0;
    if (!s_step_on || s_front_ok) return 0;
    const int total = (s_step_tx1 - s_step_tx0 + 1) * (s_step_ty1 - s_step_ty0 + 1);
    const int done = (int)s_step_st.tiles_wanted;
    return total > 0 && done < total ? (total - done) * 1000 / total : 0;
}

/* One step of a render: as many tiles as the budget allows, then hand back
   whatever the frame holds. */
static const uint16_t *step_render(void)
{
    const int64_t deadline = esp_timer_get_time() + s_step_budget_us;
    const int n = 1 << s_step_tz;
    int done_here = 0;

    while (s_step_y <= s_step_ty1) {
        if (s_step_y < 0 || s_step_y >= n) { s_step_y++; s_step_x = s_step_tx0; continue; }

        while (s_step_x <= s_step_tx1) {
            const int tx = s_step_x++;
            /* Longitude wraps, latitude does not. */
            int wx = tx % n;
            if (wx < 0) wx += n;

            s_step_st.tiles_wanted++;

            size_t len = 0;
            const uint8_t *bytes = NULL;
            const int64_t tf = esp_timer_get_time();
            bool empty = false;
            const bool got = tile_bytes((uint8_t)s_step_tz, (uint32_t)wx,
                                        (uint32_t)s_step_y, &bytes, &len, true, &empty);
            /* Not here yet (or never, offline): the nearest coarser tile the
               card has stands in for it, inside this tile's square only. */
            if (!got && !empty && s_world) {
                for (int k = 1; k <= 5 && k <= s_step_tz; k++) {
                    if (!tile_bytes((uint8_t)(s_step_tz - k), (uint32_t)wx >> k,
                                    (uint32_t)s_step_y >> k, &bytes, &len, false, NULL)) continue;
                    /* An arithmetic shift, so a tile left of the antimeridian
                       keeps its unwrapped place. */
                    if (carto_render_tile_under(s_step_ctx, bytes, len, tx >> k, s_step_y >> k,
                                                k, tx, s_step_y) >= 0) s_step_st.tiles_under++;
                    break;
                }
            }
            s_step_st.fetch_us += (uint32_t)(esp_timer_get_time() - tf);
            if (got && len) {
                /* tx, not wx: the renderer places the tile against the world
                   origin, and at the antimeridian the unwrapped index is the
                   one that lands in the frame. */
                const int64_t tr = esp_timer_get_time();
                const int rc = carto_render_tile(s_step_ctx, bytes, len,
                                                 tx, s_step_y, s_step_tz);
                s_step_st.raster_us += (uint32_t)(esp_timer_get_time() - tr);
                if (rc >= 0) s_step_st.tiles_drawn++;
            }

            /* The first picture there is is shown as it fills, every few
               tiles; after that the finished one stands until the next is. */

            if (!s_front_ok && (s_step_st.tiles_wanted & 3) == 0) { s_serial++; ls_map_trace("world part", (int32_t)s_step_st.tiles_wanted, 0); }

            /* Whichever limit runs out first. See ls_map_set_step_limit for
               why there are two. */
            done_here++;
            if (s_step_max_tiles && done_here >= s_step_max_tiles)
                return shown_frame();
            if (esp_timer_get_time() >= deadline) return shown_frame();
        }
        s_step_y++;
        s_step_x = s_step_tx0;
    }

    /* Done. Close the context, publish, and let the cache take over. */
    carto_end(s_step_ctx);
    s_step_ctx = NULL;
    s_step_on = false;

    s_step_st.arena_peak = (uint32_t)carto_arena_peak(&s_step_arena);
    s_step_st.scratch_peak = carto_scratch_peak();
    s_step_st.render_us = (uint32_t)(esp_timer_get_time() - s_step_t0);
    ls_map_trace("world drawn", (int32_t)(s_step_st.render_us / 1000), (int32_t)s_step_st.tiles_drawn);
    s_step_st.tiles_waiting = s_waiting;
    s_st = s_step_st;
    s_world_drawn_us = esp_timer_get_time();
    s_why = (s_st.tiles_drawn || s_st.tiles_under) ? NULL
          : !s_world ? "no tiles here at this zoom"
          : s_waiting ? "loading map tiles"
          : ls_maptiles_online() ? "no map data here" : ls_maptiles_offline_why();
    /* Remember a view that worked. See ls_map.h. The view is the one this
       render was for, which the map may have moved on from since. */
    if (!async_field && s_st.tiles_drawn > 0) {
        s_good_lat = s_step_lat;
        s_good_lon = s_step_lon;
        s_good_zoom = s_step_zoom;
        s_have_good = true;
    }

    /* The finished frame and its names become the shown ones. */
    uint16_t *done = s_draw;
    s_draw = s_pixels;
    s_pixels = done;
    memcpy(s_labels, s_draw_labels, (size_t)s_draw_sink.n * sizeof(s_labels[0]));
    s_label_sink.n = s_draw_sink.n;
    s_front_ok = true;
    s_front_lat = s_step_lat; s_front_lon = s_step_lon; s_front_zoom = s_step_zoom;

    s_serial++;
    s_cache_valid = true;
    s_cache_lat = s_step_lat; s_cache_lon = s_step_lon;
    s_cache_zoom = s_step_zoom; s_cache_w = s_step_w; s_cache_h = s_step_h;
    return s_pixels;
}

static const uint16_t *field_render(int *w,int *h,double lat,double lon,int zoom)
{
    check_worker();
    if (w) *w = s_w;
    if (h) *h = s_h;
    if (!s_pixels || !SRC_ON || !s_tile) return NULL;

    /* A zoom left by another view (CartoCore goes to 22, an archive may stop
       at 12) is held to what this source draws: the tile scale below is a
       shift by the difference, and a shift by a negative or huge count hung
       the render. */
    {
        int lo, hi;
        lo=src_zmin();hi=src_zmax();hi=hi<19?hi+3:22;
        if (zoom < lo) zoom = lo;
        if (zoom > hi) zoom = hi;
    }

    if(!async_field) s_zoom=zoom;
    /* Tiles that were on their way when this frame was drawn: draw it again
       once they are all in, or every few seconds while they keep coming. */
    if (s_world && s_cache_valid && s_st.tiles_waiting) {
        const int64_t since = esp_timer_get_time() - s_world_drawn_us;
        bool again = since > 12000000;
        if (!again && ls_maptiles_serial() != s_world_serial && since > 400000) {
            ls_maptiles_stats_t q;
            ls_maptiles_stats(&q);
            again = !q.queued || since > 2500000;
        }
        if (again) { s_cache_valid = false; s_history_valid = false; }
    }
    /* Drop a render that is no use any more BEFORE anything else, including
       before the cache is consulted. */

    if (s_step_on && !step_useful(lat,lon,zoom)) step_abandon();

    if (s_cache_valid && s_cache_lat == lat && s_cache_lon == lon &&
        s_cache_zoom == zoom && s_cache_w == s_w && s_cache_h == s_h)
        return s_pixels;

    /* A render already under way for this view, or one near it, carries on. */
    if (s_step_on) return step_render();

    /* Keep one completed view for returning from a pan or zoom. */
    /* Allow inverse-Mercator roundoff after panning back. */
    if (s_history_valid && fabs(s_history_lat - lat) < 1e-12 && fabs(s_history_lon - lon) < 1e-12 &&
        s_history_zoom == zoom) {
        const int64_t restored_at = esp_timer_get_time();
        uint16_t *old = s_pixels;
        s_pixels = s_history_pixels;
        s_history_pixels = old;
        for (int i = 0; i < LABELS_MAX; i++) {
            carto_label label = s_labels[i];
            s_labels[i] = s_history_labels[i];
            s_history_labels[i] = label;
        }
        const int old_n = s_label_sink.n;
        s_label_sink.n = s_history_n;
        s_history_n = old_n;
        const ls_map_stats_t old_stats = s_st;
        s_st = s_history_stats;
        s_history_stats = old_stats;
        s_st.fetch_us = s_st.raster_us = s_st.render_us = 0;
        s_history_valid = s_cache_valid;
        s_history_lat = s_cache_lat;
        s_history_lon = s_cache_lon;
        s_history_zoom = s_cache_zoom;
        s_cache_lat = lat; s_cache_lon = lon;
        s_cache_zoom = zoom; s_cache_w = s_w; s_cache_h = s_h;
        s_cache_valid = true;
        s_front_ok = true;
        s_front_lat = lat; s_front_lon = lon; s_front_zoom = zoom;
        s_tz_used = zoom > src_zmax() ? src_zmax() : zoom;
        s_why = s_st.tiles_drawn ? NULL : "no tiles here at this zoom";
        if (s_st.tiles_drawn) {
            s_good_lat = lat; s_good_lon = lon;
            s_good_zoom = zoom; s_have_good = true;
        }
        s_serial++;
        s_st.render_us = (uint32_t)(esp_timer_get_time() - restored_at);
        ls_map_trace("world restore", zoom, 0);
        return s_pixels;
    }
    if (!async_field && s_cache_valid) {
        const size_t bytes = (size_t)s_w * s_h * sizeof(uint16_t);
        if (!s_history_pixels && bytes <= 512u * 1024u)
            s_history_pixels = ls_mem_plain(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (s_history_pixels) {
            memcpy(s_history_pixels, s_pixels, bytes);
            memcpy(s_history_labels, s_labels, sizeof(s_labels));
            s_history_n = s_label_sink.n;
            s_history_lat = s_cache_lat; s_history_lon = s_cache_lon;
            s_history_zoom = s_cache_zoom;
            s_history_stats = s_st;
            s_history_valid = true;
        }
    }
    s_cache_valid = false;

    /* ---- a new render starts here ---------------------------------- */

    memset(&s_step_st, 0, sizeof(s_step_st));
    s_step_t0 = esp_timer_get_time();
    carto_scratch_peak_reset();

    carto_fb_init(&s_step_fb, s_w, s_h, CARTO_FMT_RGB565, (uint8_t *)s_draw);
    carto_arena_init(&s_step_arena, s_arena_buf, ARENA_BYTES);
    carto_style_default(&s_step_style);
    if (s_thin) {
        static const uint8_t thin[CARTO_ROAD_PRIO_MAX + 1] = { 0, 1, 1, 1, 1, 1, 1, 2, 2, 3, 4 };
        memcpy(s_step_style.road_width, thin, sizeof(thin));
        s_step_style.water_outline = true;
    }

    /* Keep native tiles at every available level. Beyond the archive maximum,
       magnify its finest vectors, bounded to 8x. This adds no map detail. */
    s_step_tz = zoom > src_zmax() ? src_zmax() : zoom;
    if (s_step_tz < src_zmin()) s_step_tz = src_zmin();
    if (s_world) {
        s_world_serial = ls_maptiles_serial();
        s_waiting = 0;
        ls_maptiles_forget();
    }
    s_tz_used = s_step_tz;

    carto_viewport vp;
    memset(&vp, 0, sizeof(vp));
    vp.lat = lat;
    vp.lon = lon;
    vp.zoom = s_step_tz;
    vp.fb_w = s_w;
    vp.fb_h = s_h;
    vp.tile_px = zoom >= s_step_tz ? s_tile_px * (1 << (zoom - s_step_tz)) : s_tile_px;

    /* carto_begin clears the frame to the background and computes the world
       origin; every tile below is placed against that same origin, which is
       what makes the seams line up. */
    s_step_ctx = carto_begin(&s_step_arena, &s_step_fb, &vp, &s_step_style);
    if (!s_step_ctx) {
        s_why = "no memory to draw the map";
        return NULL;
    }

    /* Names are collected across the whole frame and not per tile: a place
       belongs to the view, not to whichever tile happened to carry it. */
    s_draw_sink.n = 0;
    carto_set_label_sink(s_step_ctx, &s_draw_sink);

    /* Which tiles the frame touches. The origin is the world pixel at the
       frame's top left, so the range is that divided by the tile size,
       inclusive at both ends - a frame wider than a tile touches at least
       two, and a pan almost always leaves part of the frame in a neighbour.
       Drawing only the centre tile is what left a growing band of background
       down one edge and read as a rendering fault. */
    const double tp = (double)vp.tile_px;
    const double world = ldexp(1.0, s_step_tz) * tp;
    const double ox = carto_lon_to_norm(lon) * world - s_w / 2.0;
    const double oy = carto_lat_to_norm(lat) * world - s_h / 2.0;

    s_step_tx0 = (int)floor(ox / tp);
    s_step_ty0 = (int)floor(oy / tp);
    s_step_tx1 = (int)floor((ox + s_w - 1) / tp);
    s_step_ty1 = (int)floor((oy + s_h - 1) / tp);
    s_step_x = s_step_tx0;
    s_step_y = s_step_ty0;

    /* The view this render belongs to, so a pan can tell it is stale. */
    s_step_lat = lat; s_step_lon = lon;
    s_step_zoom = zoom; s_step_w = s_w; s_step_h = s_h;
    s_step_on = true;
    ls_map_trace("world render", zoom, (s_step_tx1 - s_step_tx0 + 1) * (s_step_ty1 - s_step_ty0 + 1));

    return step_render();
}

#define MAP_DIR "/sdcard/maps"
static bool find_archive(char *out, size_t cap)
{
    DIR *d = opendir(MAP_DIR);
    if (!d) return false;

    bool found = false;
    const struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const size_t n = strlen(e->d_name);
        if (n < 9) continue;
        if (strcasecmp(e->d_name + n - 8, ".pmtiles") != 0) continue;
        char path[128];
        if (n + sizeof(MAP_DIR) + 1 > sizeof(path)) continue;
        snprintf(path, sizeof(path), "%s/%.*s", MAP_DIR, (int)n, e->d_name);
        if (strlen(path) >= cap || ls_map_check_archive(path)) continue;
        if (!found || strcasecmp(path, out) < 0) {
            snprintf(out, cap, "%s", path);
            found = true;
        }
    }
    closedir(d);
    return found;
}

static void archive_view(const char *path,field_request *r)
{
    if (field_covering(r->lat,r->lon,r->zoom) < 0) {
        FILE *f = fopen(path, "rb");
        uint8_t h[127];
        if (f) {
            if (fread(h, 1, sizeof(h), f) == sizeof(h)) {
                const uint32_t x = (uint32_t)h[119] | (uint32_t)h[120] << 8 |
                    (uint32_t)h[121] << 16 | (uint32_t)h[122] << 24;
                const uint32_t y = (uint32_t)h[123] | (uint32_t)h[124] << 8 |
                    (uint32_t)h[125] << 16 | (uint32_t)h[126] << 24;
                if(x || y) {            /* all zero: the file does not say where it is */
                    r->lat=(int32_t)y/1e7;r->lon=(int32_t)x/1e7;
                    r->zoom=h[118];
                }
            }
            fclose(f);
        }
    }
}


void ls_map_worker_start(void)
{
    if(async_field) return;
    wanted.tile=s_tile_px;wanted.thin=s_thin;wanted.world=s_world;
    if(s_pm) strcpy(wanted.path,s_path);
    field.hi=22;
    async_field=true;
}

void ls_map_end(void)
{
    if(!async_field) { field_end();return; }
    field_drop();wanted.path[0]=0;wanted.world=false;
}

bool ls_map_begin(int w,int h)
{
    s_external_view=false;
    if(!async_field) return field_begin(w,h);
    if(wanted.w!=w || wanted.h!=h) { field.front=NULL;field.n=0; }
    wanted.w=w;wanted.h=h;
    return w>0 && h>0;
}

void ls_map_set_tile_px(int px)
{
    if(async_field) wanted.tile=px<16?16:px>TILE_PX_NATURAL?TILE_PX_NATURAL:px;
    else field_set_tile_px(px);
}

void ls_map_set_thin(bool thin)
{
    if(async_field) wanted.thin=thin;
    else field_set_thin(thin);
}

bool ls_map_open(const char *path)
{
    if(!async_field) return field_open(path);
    if(!path || strlen(path)>=sizeof(wanted.path)) return false;
    field_drop();wanted.world=false;
    if(path!=wanted.path) strcpy(wanted.path,path);
    return true;
}

bool ls_map_open_default(void)
{
    if(async_field) return ls_map_open(wanted.path);
    char path[128];
    if(!find_archive(path,sizeof(path))) {
        s_open_error="no compatible map found; choose MAPS";
        return false;
    }
    if(!field_open(path)) return false;
    field_request r={.lat=s_lat,.lon=s_lon,.zoom=s_zoom};
    archive_view(path,&r);
    ls_map_center(r.lat,r.lon);ls_map_zoom_by(r.zoom-s_zoom);
    return true;
}

bool ls_map_open_world(void) { return ls_map_world_request(true); }
bool ls_map_world_request(bool online)
{
    if(!async_field) return field_open_world();
    if(!wanted.world || wanted.online!=online) { field_drop();wanted.world=true;wanted.online=online;wanted.path[0]=0; }
    return true;
}

/* UI scratch is leased until replaced or explicitly returned. Only the
   worker allocates or reclaims it. A resize keeps the old lease usable. */
typedef struct scratch {
    struct scratch *next;
    size_t size;
} scratch;
typedef struct {
    atomic_size_t need;
    _Atomic(scratch *) ready;
    scratch *live;
} map_buffer;
static EXT_RAM_BSS_ATTR map_buffer buffers[LS_MAP_BUFFERS];
static _Atomic(scratch *) returned;

/* Single returning task. The only possible concurrent modification is
   carto-idle emptying the list, so one retry with a null tail suffices. */
void ls_map_buffer_return(void *ptr)
{
    if(!ptr) return;
    scratch *p=(scratch *)ptr-1;
    if(!async_field) { heap_caps_free(p);return; }
    p->next=atomic_load(&returned);
    if(!atomic_compare_exchange_strong(&returned,&p->next,p)) atomic_store(&returned,p);
}

static scratch *scratch_new(size_t bytes)
{
    check_worker();
    scratch *p=heap_caps_malloc(sizeof(*p)+bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(p) p->size=bytes;
    return p;
}

static atomic_uint wanted_ms;           /* when a page last asked in vain: one that closed asks no more */
void *ls_map_buffer(unsigned slot,size_t bytes)
{
    map_buffer *b=&buffers[slot];
    scratch *p=async_field?atomic_exchange(&b->ready,NULL):scratch_new(bytes);
    if(!p || p->size!=bytes) {
        if(p) ls_map_buffer_return(p+1);
        atomic_store(&b->need,bytes);
        atomic_store(&wanted_ms,(unsigned)(esp_timer_get_time()/1000));
        return NULL;
    }
    atomic_store(&b->need,0);
    b->live=p;
    return p+1;
}

void ls_map_buffer_release(unsigned slot)
{
    map_buffer *b=&buffers[slot];
    atomic_store(&b->need,0);
    if(b->live) ls_map_buffer_return(b->live+1);
    b->live=NULL;
}

/* False: there is no piece long enough for a buffer that a page waits for. */
static bool service_buffers(void)
{
    bool all=true;
    scratch *p=atomic_exchange(&returned,NULL);
    while(p) { scratch *next=p->next;heap_caps_free(p);p=next; }
    for(unsigned i=0;i<LS_MAP_BUFFERS;i++) {
        map_buffer *b=&buffers[i];
        size_t bytes=atomic_load(&b->need);
        if(!bytes) { heap_caps_free(atomic_exchange(&b->ready,NULL));continue; }
        scratch *have=atomic_exchange(&b->ready,NULL);
        if(have && have->size!=bytes) { heap_caps_free(have);have=NULL; }   /* the board was turned meanwhile */
        if(!have) have=scratch_new(bytes);
        if(!have) all=false;
        atomic_store(&b->ready,have);
    }
    return all;
}

bool ls_map_buffers_now(void) { return service_buffers(); }
size_t ls_map_buffer_wants(unsigned slot)
{
    const size_t bytes=atomic_load(&buffers[slot].need);
    return bytes?bytes+sizeof(scratch):0;
}
void ls_map_buffer_put(unsigned slot,void *block,size_t bytes)
{
    scratch *b=block;*b=(scratch){.size=bytes-sizeof(*b)};
    heap_caps_free(atomic_exchange(&buffers[slot].ready,b));
}
void ls_map_buffers_drop(void)
{
    for(unsigned i=0;i<LS_MAP_BUFFERS;i++) heap_caps_free(atomic_exchange(&buffers[i].ready,NULL));
}
extern void ls_psram_ask(bool radio_too) __attribute__((weak));     /* ls_psram_room.h; not in every host build */
void ls_map_ask_room(void)
{
    static int64_t last;static unsigned tries;
    const int64_t now=esp_timer_get_time();
    if(last && now-last<3000000) return;
    tries=last && now-last<10000000?tries+1:1;last=now;
    if(ls_psram_ask) ls_psram_ask(tries>1);
}
static atomic_bool buffers_short;
bool ls_map_buffers_short(void) { return atomic_load(&buffers_short); }
static void watch_buffers(bool all)
{
    static int64_t since;
    const int64_t now=esp_timer_get_time();
    if(all || (unsigned)(now/1000)-atomic_load(&wanted_ms)>10000) { since=0;atomic_store(&buffers_short,false);return; }
    if(!since) since=now;
    if(now-since<300000) return;
    atomic_store(&buffers_short,true);
    ls_map_ask_room();
}

/* A map drawn for one given place (a note, an app) stays there when the archive
   does not reach it; only MAP goes to look at what the archive has. */
static bool s_fixed,view_due;
void ls_map_hold(bool on) { s_fixed=on; }

static double requested_lat,requested_lon;
static int requested_z;
static void field_step(void)
{
    watch_buffers(service_buffers());
    unsigned state=atomic_load(&field_state);
    if(state==FIELD_DROP) {
        field_end();
        atomic_store(&field_state,FIELD_IDLE);
        return;
    }
    if(state==FIELD_CANCEL) {
        step_abandon();
        atomic_compare_exchange_strong(&field_state,&state,FIELD_IDLE);
        return;
    }
    if(state!=FIELD_WORK) return;
    if(job.source!=opened_source) {
        opened_source=job.source;view_due=false;
        if(job.world) field_open_world();
        else if(!job.path[0] && !find_archive(job.path,sizeof(job.path)))
            s_why="no map archive loaded";
        else view_due=field_open(job.path);
    }
    if(view_due && !job.fixed) { view_due=false;archive_view(s_path,&job); }
    if(SRC_ON) {
        field_set_tile_px(job.tile);field_set_thin(job.thin);
        if(field_begin(job.w,job.h)) {
            field_render(NULL,NULL,job.lat,job.lon,job.zoom);
            if(s_step_on) return;
        }
    }
    if(!atomic_compare_exchange_strong(&field_state,&state,FIELD_READY) && state==FIELD_CANCEL)
        atomic_compare_exchange_strong(&field_state,&state,FIELD_READY);
}

void ls_map_worker_step(void)
{
#ifdef LS_CARTOCORE_HOST
    field_worker=true;
#endif
    field_step();
#ifdef LS_CARTOCORE_HOST
    field_worker=false;
    if(atomic_load(&field_state)==FIELD_READY && getenv("LSSIM_FIELD_GUARD"))
        puts(s_pm?"FIELD worker":"FIELD offline");
#endif
}

const uint16_t *ls_map_render(int *w,int *h)
{
    if(!async_field) return field_render(w,h,s_lat,s_lon,s_zoom);
    if(w) *w=wanted.w;
    if(h) *h=wanted.h;
    if(s_external_view || !wanted.w || !wanted.h) return NULL;
    unsigned state=atomic_load(&field_state);
    if(state==FIELD_WORK && (requested_lat!=s_lat || requested_lon!=s_lon || requested_z!=s_zoom)) {
        /* The worker may have swapped its back buffer just before this
           request. Let READY reconcile pointers in that case. */
        if(atomic_compare_exchange_strong(&field_state,&state,FIELD_CANCEL)) return field.front;
    }
    if(state==FIELD_READY) {
        bool same=job.source==wanted.source && job.w==wanted.w && job.h==wanted.h &&
            job.tile==wanted.tile && job.thin==wanted.thin &&
            requested_lat==s_lat && requested_lon==s_lon && requested_z==s_zoom;
        if(same) {
            field.why=s_why;field_busy=false;
            if(SRC_ON) {
                field.lo=src_zmin();field.hi=src_zmax();
                if(!wanted.path[0] && s_pm) strcpy(wanted.path,s_path);
            }
            if(s_front_ok && s_cache_valid && s_pixels) {
                field.front=s_pixels;field.serial=s_serial;
                field.lat=s_front_lat;field.lon=s_front_lon;field.z=s_front_zoom;
                field.source_z=s_tz_used;field.stats=s_st;
                field.n=s_label_sink.n;
                memcpy(s_history_labels,s_labels,field.n*sizeof(*s_labels));
                if(job.lat!=s_lat || job.lon!=s_lon) ls_map_center(job.lat,job.lon);
                s_zoom=field.z;
                if(s_st.tiles_drawn) {
                    s_good_lat=s_lat;s_good_lon=s_lon;s_good_zoom=s_zoom;s_have_good=true;
                }
            }
        } else if(field.front && field.front==s_draw) {
            /* The next raster must never overwrite a still-visible front. */
            s_draw=s_pixels;s_pixels=(uint16_t *)field.front;s_cache_valid=false;
        }
        atomic_store(&field_state,FIELD_IDLE);
        state=FIELD_IDLE;
    }
    if(state!=FIELD_IDLE) return field.front;
    const bool released=job.fixed && !s_fixed;
    bool moved=!field.front || field.lat!=s_lat || field.lon!=s_lon || field.z!=s_zoom ||
               wanted.tile!=job.tile || wanted.thin!=job.thin || released;
    if((moved || field.stats.tiles_waiting) && (released || !(field.why && !field.front))) {
        wanted.lat=requested_lat=s_lat;wanted.lon=requested_lon=s_lon;
        wanted.zoom=requested_z=s_zoom;wanted.fixed=s_fixed;
        job=wanted;
        field_busy=moved;
        atomic_store(&field_state,FIELD_WORK);
    }
    return field.front;
}
