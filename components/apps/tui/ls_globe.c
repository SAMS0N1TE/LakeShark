/* The globe: see ls_globe.h. */
#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_globe.h"
#ifdef ESP_PLATFORM
#include "ls_board.h"
#endif

#include "esp_attr.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/stat.h>

#include "ls_map_ink.h"
#include "ls_psram_room.h"
#include "ls_map.h"
#include "ls_splash_world.h"
#include "ls_tui_ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_cold.h"
#if __has_include("freertos/idf_additions.h")
#include "freertos/idf_additions.h"
#endif

/* A character cell is about 0.87 as wide per dot as it is tall per dot
   (two dots across, three down, in a cell about 1:1.75): y is squeezed by
   this so the globe comes out round. */
#define DOT_ASPECT 0.87f
#define GRID_STEP  30      /* graticule, degrees  */
#define FILL_ROWS  8       /* fill rows redone per frame */
#define MAX_CELLS  (160 * 100)
/* Half-degree samples of the same polygons used for hits and close views. */
#define LAND_W 720
#define LAND_H 360
#define LAND_STEP 50 /* hundredths of a degree */
#define EAST_ASIA 0x4000
#define SHADE_SPARSE 0x10

typedef struct {
    char     code[8], name[32];
    uint8_t  level, ink, shade;
    bool     sampled;        /* has land samples (itself or, a country, its states) */
    uint16_t country;       /* parent index + 1, or own index + 1 */
    int16_t  bb[4];          /* west south east north, deg*100 */
    uint32_t ring0;
    uint16_t nring;
    float    clat, clon;     /* centre: mean of its points, longitude as an angle */
} region_t;
typedef struct { uint32_t p0, n; int16_t bb[4]; } ring_t;   /* bb: west south east north */
typedef struct { float sl, cl, sx, cx; } trig_t;   /* sin/cos lat, sin/cos lon */

typedef struct {
    region_t *reg; ring_t *ring; int16_t *pt; trig_t *trig; int16_t *proj;
    uint32_t nreg, nring, npt;
    uint16_t *land;
} bundle_t;

static bundle_t s_b;                 /* in use by the UI */
static bundle_t s_next;              /* handed over by the loader */
static unsigned s_gen;               /* bumped with each bundle swap and refill: the flat view redraws */
/* Mailbox: -1 busy, 0 idle, 1 loaded, 2 failed, 3 absent, 4 unchanged. */
static int s_state;
static atomic_int s_next_ready;
static bool s_loading, s_check_shapes;
static char s_path[96];
static long s_loaded_size, s_check_size, s_next_size;
static time_t s_loaded_time, s_next_time;
static char s_loaded_path[sizeof(s_path)];

/* view: drawn (eases) and target */
static float s_lat = 38.5f, s_lon = -96.0f, s_zoom = 1.0f;
static float s_tlat = 38.5f, s_tlon = -96.0f, s_tzoom = 1.0f;
static bool  s_proj_ok;
static float s_plat = 999, s_plon, s_pzoom;
static int   s_pw, s_ph;

/* last draw, for hits */
static tui_rect s_area;
static float s_R, s_cx, s_cy;

/* per-cell region (index+1, 0 none) for fills, filled a few rows a frame */
static uint16_t *s_cellreg;
static int s_fill_row, s_fill_w, s_fill_h;
/* Rows below s_fill_row are current; the rest still hold the last view's
   regions, drawn until redone. False: nothing worth drawing yet. */
static bool s_fill_valid;
static struct {
    uint16_t *dot;
    size_t capacity;
    int w, h, rows, selected;
    float lat, lon, zoom;
    bool exact;
} s_cover;
static void fill_forget(void);

static void rough_free(void);
static void bundle_free(bundle_t *b)
{
    heap_caps_free(b->reg); heap_caps_free(b->ring); heap_caps_free(b->pt);
    heap_caps_free(b->trig); heap_caps_free(b->proj); heap_caps_free(b->land);
    memset(b, 0, sizeof(*b));
}

static void *ps(size_t n) { return heap_caps_calloc(1, n ? n : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static int16_t  i16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }

static bool parse(const uint8_t *d, size_t n, bundle_t *b)
{
    if (n < 20 || memcmp(d, "LSOUT1\0\0", 8)) return false;
    const uint32_t nr = u32(d + 8), ng = u32(d + 12), np = u32(d + 16);
    const size_t need = 20 + (size_t)nr * 58 + (size_t)ng * 8 + (size_t)np * 4;   /* region rows are 58 bytes */
    if (nr > 4096 || ng > 65536 || np > 400000 || need > n) return false;
    b->reg = ps(nr * sizeof(region_t)); b->ring = ps(ng * sizeof(ring_t));
    b->pt = ps(np * 4); b->trig = ps(np * sizeof(trig_t)); b->proj = ps(np * 4);
    if (!b->reg || !b->ring || !b->pt || !b->trig || !b->proj) return false;
    const uint8_t *p = d + 20;
    for (uint32_t i = 0; i < nr; i++, p += 58) {
        region_t *r = &b->reg[i];
        memcpy(r->code, p, 8); r->code[7] = 0;
        r->level = p[8];
        for (int k = 0; k < 4; k++) r->bb[k] = i16(p + 10 + 2 * k);
        r->ring0 = u32(p + 18); r->nring = (uint16_t)(p[22] | p[23] << 8);
        memcpy(r->name, p + 26, 32); r->name[31] = 0;
        if (r->ring0 + r->nring > ng) return false;
    }
    for (uint32_t i = 0; i < ng; i++, p += 8) {
        b->ring[i].p0 = u32(p); b->ring[i].n = u32(p + 4);
        if (b->ring[i].p0 + b->ring[i].n > np) return false;
    }
    memcpy(b->pt, p, np * 4);
    /* Each ring's box: a point outside it gets no crossings from the ring
       (or an even number, which leaves the parity alone), so in_region
       skips islands and holes far from the point. */
    for (uint32_t i = 0; i < ng; i++) {
        ring_t *g = &b->ring[i];
        int16_t bb[4] = { INT16_MAX, INT16_MAX, INT16_MIN, INT16_MIN };
        for (uint32_t j = 0; j < g->n; j++) {
            const int16_t x = b->pt[2 * (g->p0 + j)], y = b->pt[2 * (g->p0 + j) + 1];
            if (x < bb[0]) bb[0] = x;
            if (y < bb[1]) bb[1] = y;
            if (x > bb[2]) bb[2] = x;
            if (y > bb[3]) bb[3] = y;
        }
        memcpy(g->bb, bb, sizeof(bb));
    }
    for (uint32_t i = 0; i < nr; i++) {
        /* Alaska's box runs -180..180 across the date line: average the
           longitude as an angle, not as a number. */
        region_t *r = &b->reg[i];
        double sx = 0, cx = 0, sy = 0; uint32_t cnt = 0;
        for (uint32_t k = 0; k < r->nring; k++) {
            const ring_t *g = &b->ring[r->ring0 + k];
            for (uint32_t j = 0; j < g->n; j++) {
                const double lo = b->pt[2 * (g->p0 + j)] * 0.01 * M_PI / 180.0;
                sx += sin(lo); cx += cos(lo); sy += b->pt[2 * (g->p0 + j) + 1] * 0.01; cnt++;
            }
        }
        r->clat = cnt ? (float)(sy / cnt) : 0; r->clon = (float)(atan2(sx, cx) * 180.0 / M_PI);
    }
    for (uint32_t i = 0; i < np; i++) {
        const float lon = b->pt[2 * i] * 0.01f * (float)M_PI / 180.0f;
        const float lat = b->pt[2 * i + 1] * 0.01f * (float)M_PI / 180.0f;
        b->trig[i] = (trig_t){ sinf(lat), cosf(lat), sinf(lon), cosf(lon) };
    }
    b->nreg = nr; b->nring = ng; b->npt = np;
    return true;
}

/* Rasterize by parity across all rings, including holes. Admin shapes
   replace samples only inside their country so they cannot extend a coast. */
static void build_land(bundle_t *b)
{
    b->land = ps(LAND_W * LAND_H * sizeof(*b->land));
    if (!b->land) return;
    for (unsigned level = 0; level <= 1; level++)
        for (uint32_t i = 0; i < b->nreg; i++) {
            const region_t *r = &b->reg[i];
            if (r->level != level || !r->country) continue;
            const int first = (r->bb[1] + 9000) / LAND_STEP;
            const int end = (r->bb[3] + 9000) / LAND_STEP + 1;
            const int west = (r->bb[0] + 18000) / LAND_STEP;
            const int east = (r->bb[2] + 18000) / LAND_STEP + 1;
            if (first < 0 || end > LAND_H + 1 || west < 0 || east > LAND_W + 1) continue;
            for (int y = first; y < end && y < LAND_H; y++) {
                uint8_t cross[LAND_W + 1] = {0};
                const int lat = y * LAND_STEP - 9000 + LAND_STEP / 2;
                for (uint32_t k = 0; k < r->nring; k++) {
                    const ring_t *g = &b->ring[r->ring0 + k];
                    const int16_t *p = b->pt + 2 * g->p0;
                    for (uint32_t a = 0, z = g->n - 1; a < g->n; z = a++) {
                        const int ya = p[2 * a + 1], yz = p[2 * z + 1];
                        if ((ya > lat) == (yz > lat)) continue;
                        const int xa = p[2 * a], xz = p[2 * z];
                        const int den = yz - ya;
                        const int64_t num = (int64_t)(xa + 18000 - LAND_STEP / 2) * den +
                                            (int64_t)(xz - xa) * (lat - ya);
                        /* First sample on or east of the crossing (ceil). */
                        const int step = den * LAND_STEP;
                        const int at = (int)(num / step + (num % step != 0 && (num > 0) == (step > 0)));
                        if (at >= 0 && at <= LAND_W) cross[at] ^= 1;
                    }
                }
                uint16_t *row = b->land + y * LAND_W;
                bool inside = false;
                for (int x = west; x < east && x < LAND_W; x++) {
                    inside ^= cross[x] != 0;
                    if (!inside) continue;
                    if (!level || (row[x] && b->reg[(row[x] & ~EAST_ASIA) - 1].country == r->country)) {
                        uint16_t id = (uint16_t)(i + 1);
                        /* Split Russia at the Urals for geographic continent colours. */
                        if (b->reg[r->country - 1].code[0] == 'R' &&
                            b->reg[r->country - 1].code[1] == 'U' &&
                            x * LAND_STEP - 18000 + LAND_STEP / 2 >= 5900 + (lat - 5500) / 5) id |= EAST_ASIA;
                        row[x] = id;
                        b->reg[i].sampled = true;
                        b->reg[r->country - 1].sampled = true;
                    }
                }
            }
        }
}

static unsigned sample_country(const bundle_t *b, unsigned sample)
{
    const unsigned id = sample & ~EAST_ASIA;
    return id ? b->reg[id - 1].country : 0;
}

/* Build the border graph from the land samples, then colour the countries
   with the fewest shades left first. Intensity and dot density produce
   four shades within each continent's hue. */
static void shade_countries(bundle_t *b)
{
    if (!b->land || !b->nreg) return;
    const size_t stride = (b->nreg + 7) / 8;
    uint8_t *borders = ps(b->nreg * stride);
    struct { uint16_t neighbors; uint8_t taken; } *country = ps(b->nreg * sizeof(*country));
    if (!borders || !country) {
        heap_caps_free(borders);
        heap_caps_free(country);
        return;
    }

    for (int y = 0; y < LAND_H; y++)
        for (int x = 0; x < LAND_W; x++) {
            const uint16_t *p = b->land + y * LAND_W + x;
            const unsigned a = sample_country(b, *p);
            if (!a) continue;
            const unsigned neighbors[] = {
                sample_country(b, x + 1 < LAND_W ? p[1] : p[1 - LAND_W]),
                y + 1 < LAND_H ? sample_country(b, p[LAND_W]) : 0
            };
            for (unsigned k = 0; k < sizeof(neighbors) / sizeof(*neighbors); k++) {
                const unsigned other = neighbors[k];
                if (!other || a == other) continue;
                const unsigned i = a - 1, j = other - 1;
                uint8_t *edge = borders + i * stride + j / 8;
                const uint8_t bit = 1u << (j % 8);
                if (*edge & bit) continue;
                *edge |= bit;
                borders[j * stride + i / 8] |= 1u << (i % 8);
                country[i].neighbors++;
                country[j].neighbors++;
            }
        }

    unsigned remaining = 0;
    for (uint32_t i = 0; i < b->nreg; i++) {
        if (b->reg[i].level) continue;
        b->reg[i].shade = UINT8_MAX;
        remaining++;
    }
    while (remaining--) {
        unsigned pick = 0;
        int most_taken = -1;
        for (uint32_t i = 0; i < b->nreg; i++) {
            if (b->reg[i].shade != UINT8_MAX) continue;
            const int taken = __builtin_popcount((unsigned)country[i].taken);
            if (taken > most_taken || (taken == most_taken && country[i].neighbors > country[pick].neighbors)) {
                pick = i;
                most_taken = taken;
            }
        }
        const unsigned available = 0x0f & ~country[pick].taken;
        unsigned shade = pick & 1;
        if (available && !(available & (1u << shade))) shade = (unsigned)__builtin_ctz(available);
        b->reg[pick].shade = (uint8_t)shade;
        const uint8_t *row = borders + pick * stride;
        for (uint32_t i = 0; i < b->nreg; i++)
            if (row[i / 8] & (1u << (i % 8))) country[i].taken |= 1u << shade;
    }
    heap_caps_free(borders);
    heap_caps_free(country);
}

static const char *TAG = "globe";
static int64_t s_retry_us;

/* The world this image carries, for a card without the file: the same outlines
   as steps (bench/maps/pack_outlines.py). NULL where the image has none. */
#if defined(ESP_PLATFORM) && LS_HAS_EMBEDDED_COAST
extern const uint8_t coast_start[] asm("_binary_coast_lsp_start"), coast_end[] asm("_binary_coast_lsp_end");
static const uint8_t *packed(size_t *n) { *n = (size_t)(coast_end - coast_start); return coast_start; }
#elif !defined(ESP_PLATFORM)
static const uint8_t *packed(size_t *n)
{
    static uint8_t *d;
    static size_t len;
    const char *path = getenv("LSSIM_COAST");
    FILE *f = !d && path ? fopen(path, "rb") : NULL;
    if (f) { d = malloc(512 * 1024); len = d ? fread(d, 1, 512 * 1024, f) : 0; fclose(f); }
    *n = len;
    return d;
}
#else
static const uint8_t *packed(size_t *n) { *n = 0; return NULL; }
#endif

/* Steps back to an LSOUT1 file in PSRAM, so one parser checks both. */
LS_COLD static uint8_t *unpack(const uint8_t *p, size_t n, size_t *size)
{
    if (!p || n < 20 || memcmp(p, "LSOUTP1", 8)) return NULL;
    const uint8_t *const end = p + n;
    const uint32_t nr = u32(p + 8), ng = u32(p + 12), np = u32(p + 16);
    if (nr > 4096 || ng > 65536 || np > 400000) return NULL;
    *size = 20 + (size_t)nr * 58 + (size_t)ng * 8 + (size_t)np * 4;
    uint8_t *const d = ps(*size);
    if (!d) return NULL;
    memcpy(d, p, 20);
    memcpy(d, "LSOUT1\0\0", 8);
    p += 20;
    uint8_t *q = d + 20;
    uint32_t ring = 0, pt = 0;
    for (uint32_t i = 0; i < nr; i++, q += 58) {
        for (int k = 0; p < end && *p; k++, p++) if (k < 7) q[k] = *p;
        if (end - p < 13) goto bad;
        p++;
        q[8] = *p++;
        memcpy(q + 10, p, 8); p += 8;
        memcpy(q + 18, &ring, 4);
        memcpy(q + 22, p, 2);
        ring += (uint32_t)(p[0] | p[1] << 8); p += 2;
        for (int k = 0; p < end && *p; k++, p++) if (k < 31) q[26 + k] = *p;
        if (p++ >= end) goto bad;
    }
    if (ring != ng || (size_t)(end - p) < 2 * (size_t)ng) goto bad;
    const uint8_t *len = p;
    p += 2 * ng;
    uint8_t *xy = q + 8 * ng;
    for (uint32_t i = 0; i < ng; i++, len += 2, q += 8) {
        const uint32_t c = (uint32_t)(len[0] | len[1] << 8);
        if (pt + c > np) goto bad;
        memcpy(q, &pt, 4); memcpy(q + 4, &c, 4);
        pt += c;
        int32_t at[2] = { 0, 0 };
        for (uint32_t k = 0; k < 2 * c; k++, xy += 2) {
            uint32_t v = 0;
            int sh = 0;
            do {
                if (p >= end || sh > 21) goto bad;
                v |= (uint32_t)(*p & 127) << sh;
                sh += 7;
            } while (*p++ & 128);
            at[k & 1] += (int32_t)(v >> 1) ^ -(int32_t)(v & 1);
            const int16_t o = (int16_t)at[k & 1];
            memcpy(xy, &o, 2);
        }
    }
    if (pt == np) return d;
bad:
    heap_caps_free(d);
    return NULL;
}

static void merc_table(void);
static void load_work(void)
{
    (void)atomic_load_explicit(&s_next_ready, memory_order_acquire);
    merc_table();
    struct stat st;
    size_t pn;
    const uint8_t *const own = packed(&pn);
    const bool card = stat(s_path, &st) == 0;
    if (!card && (s_check_shapes || !own)) { atomic_store_explicit(&s_next_ready, 3, memory_order_release); return; }
    if (!card) st.st_size = 0;
    if (s_check_shapes && st.st_size == s_check_size && st.st_mtime == s_loaded_time) { atomic_store_explicit(&s_next_ready, 4, memory_order_release); return; }
    bundle_t b = {0};
    bool ok = false;
    const char *why = "cannot open";
    FILE *f = card ? fopen(s_path, "rb") : NULL;
    if (f) {
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        uint8_t *d = n > 0 && n < 4 * 1024 * 1024 ? ps((size_t)n) : NULL;
        why = d ? "short read" : "no memory for the file";
        if (d && fread(d, 1, (size_t)n, f) == (size_t)n) {
            ok = parse(d, (size_t)n, &b);
            why = "not an LSOUT1 file";
            if (ok) { s_next_size = n; s_next_time = st.st_mtime; }
        }
        heap_caps_free(d);
        fclose(f);
    }
    if (!ok && own && !s_check_shapes) {     /* the card's file, if any, is asked for again once its size changes */
        bundle_free(&b);
        memset(&b, 0, sizeof(b));
        size_t un = 0;
        uint8_t *d = unpack(own, pn, &un);
        ok = d && parse(d, un, &b);
        why = "the packed outlines do not open";
        heap_caps_free(d);
        s_next_size = st.st_size;
        s_next_time = 0;
    }
    if (ok) {
        for (uint32_t i = 0; i < b.nreg; i++) {
            region_t *r = &b.reg[i];
            if (!r->level) r->country = (uint16_t)(i + 1);
            else for (uint32_t j = 0; j < b.nreg; j++)
                if (!b.reg[j].level && !strncmp(b.reg[j].code, r->code, 2)) {
                    r->country = (uint16_t)(j + 1);
                    break;
                }
        }
        build_land(&b);
        shade_countries(&b);
    }
    if (ok) ESP_LOGI(TAG, "%u regions, %u rings, %u points", (unsigned)b.nreg, (unsigned)b.nring, (unsigned)b.npt);
    else ESP_LOGW(TAG, "%s: %s", s_path, why);
    if (ok) s_next = b;
    else bundle_free(&b);
    atomic_store_explicit(&s_next_ready, ok ? 1 : 2, memory_order_release);
}
LS_COLD static void loader(void *arg) { (void)arg; load_work(); vTaskDeleteWithCaps(NULL); }

/* A cold outline pack may take seconds to parse. Never queue the first
   catalog picture behind it. Only a changed file needs a loader task. */
void ls_globe_worker_step(void)
{
    int pending = -1;
    if (!atomic_compare_exchange_strong(&s_next_ready, &pending, -2)) return;
    struct stat st = {0};
    size_t pn;
    if (stat(s_path, &st) != 0 && (s_check_shapes || !packed(&pn))) atomic_store(&s_next_ready, 3);
    else if (s_check_shapes && st.st_size == s_check_size && st.st_mtime == s_loaded_time)
        atomic_store(&s_next_ready, 4);
    else if (xTaskCreatePinnedToCoreWithCaps(loader, "globe_load", 6144, NULL, 2, NULL, tskNO_AFFINITY,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        atomic_store(&s_next_ready, 2);
}

int ls_globe_state(void) { return s_state; }
bool ls_globe_has_shapes(void) { return s_b.nreg > 0; }

static uint32_t s_used_ms;           /* last drawn or asked; UI task */
static TaskHandle_t s_ui;
static atomic_bool s_asked;          /* another task needs the room */
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static atomic_uint s_away_ms;        /* until then they stay away; 0: they may come */
static bool away(void)
{
    const uint32_t until = atomic_load(&s_away_ms);
    return until && (int32_t)(until - now_ms()) > 0;
}
void ls_globe_away(unsigned ms) { atomic_store(&s_away_ms, ms ? (now_ms() + ms) | 1u : 0); }
size_t ls_globe_bytes(void)
{
    if (s_b.nreg) return s_b.nreg * sizeof(*s_b.reg) + s_b.nring * sizeof(*s_b.ring) + LAND_W * LAND_H * sizeof(*s_b.land) +
                         (size_t)s_b.npt * (4 * sizeof(int16_t) + sizeof(trig_t));
    return atomic_load(&s_next_ready) != 0;
}

/* UI task. A load that is still running keeps its memory until it is done;
   the result goes the same way if nobody has come for it by then. */
LS_COLD static bool drop(void)
{
    const int ready = atomic_load_explicit(&s_next_ready, memory_order_acquire);
    if (!s_b.nreg && ready != 1) return ready >= 0;
    if (ready == 1) {
        bundle_free(&s_next);
        s_loading = false;
        atomic_store_explicit(&s_next_ready, 0, memory_order_release);
    }
    bundle_free(&s_b);
    s_loaded_size = 0; s_state = LS_GLOBE_LOADING;      /* what the next load says until it is back */
    s_proj_ok = false; fill_forget(); s_gen++;
    return ready >= 0;
}
void ls_globe_poll(bool keep)
{
    s_ui = xTaskGetCurrentTaskHandle();
    if (keep) s_used_ms = now_ms();
    if (away() || ls_keep_over(now_ms(), s_used_ms, atomic_load(&s_asked))) (void)drop();
    atomic_store(&s_asked, false);
}
LS_COLD bool ls_globe_give_back(int wait_ms)
{
    if (!s_ui || xTaskGetCurrentTaskHandle() == s_ui) return drop();
    atomic_store(&s_asked, true);
    for (int t = 0; atomic_load(&s_asked); t += 10) {
        if (t >= wait_ms) return false;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return !ls_globe_has_shapes();
}

LS_COLD int ls_globe_load(const char *path)
{
#ifndef ESP_PLATFORM
    if (!path) path = getenv("LSSIM_OUTLINES");   /* lssim: the outlines from the host */
#endif
    s_used_ms = now_ms();
    const int ready = atomic_load_explicit(&s_next_ready, memory_order_acquire);
    if (ready > 0) {           /* consume the loader's complete result on the UI task */
        if (ready == 1) {
            bundle_free(&s_b); s_b = s_next; memset(&s_next, 0, sizeof(s_next));
            rough_free();
            s_loaded_size = s_next_size;
            s_loaded_time = s_next_time;
            memcpy(s_loaded_path, s_path, sizeof(s_path));
            s_state = LS_GLOBE_READY; s_proj_ok = false; fill_forget(); s_gen++;
        } else if (ready == 2) {
            s_state = s_b.nreg ? LS_GLOBE_READY : LS_GLOBE_FAILED;
            s_retry_us = esp_timer_get_time() + 15000000;
        } else if (ready == 3 && !s_b.nreg) s_state = LS_GLOBE_NONE;
        s_loading = false;
        atomic_store_explicit(&s_next_ready, 0, memory_order_release);
    }
    if (s_loading || away()) return s_state;
    /* Probe the card on the loader, at most once every two seconds. */
    static int64_t s_stat_us;
    const int64_t now = esp_timer_get_time();
    if (now < s_retry_us) return s_state;
    if (s_stat_us && now - s_stat_us < 2000000) return s_state;
    s_stat_us = now;
    snprintf(s_path, sizeof(s_path), "%s", path ? path : LS_GLOBE_PATH);
    s_check_shapes = s_b.nreg != 0 && !strcmp(s_loaded_path, s_path); s_check_size = s_loaded_size;
    s_loading = true;
    if (!s_b.nreg) s_state = LS_GLOBE_LOADING;
    atomic_store_explicit(&s_next_ready, -1, memory_order_release);
#ifdef LS_TILES_HOST
    load_work();                  /* lssim: no tasks run, load in place */
    return ls_globe_load(path);
#endif
    if (!ls_map_worker_active()) ls_globe_worker_step();
    return s_state;
}

void ls_globe_target(float lat, float lon, float zoom)
{
    if (lat > 85) lat = 85;
    if (lat < -85) lat = -85;
    while (lon > 180) lon -= 360;
    while (lon < -180) lon += 360;
    s_tlat = lat; s_tlon = lon; s_tzoom = zoom < 1.0f ? 1.0f : zoom > 40.0f ? 40.0f : zoom;
}
void ls_globe_view(float *lat, float *lon, float *zoom)
{
    if (lat) *lat = s_tlat;
    if (lon) *lon = s_tlon;
    if (zoom) *zoom = s_tzoom;
}
/* A finger grabbed the globe when the view was at lat0/lon0 and has moved
   (dcol, drow) cells since: the place under it follows it, at the scale of
   the last draw (2 x 3 dots a cell). No easing: the view is the finger's. */
void ls_globe_drag(float lat0, float lon0, int dcol, int drow)
{
    if (s_R <= 0) return;
    float cl = cosf(lat0 * (float)M_PI / 180.0f);
    if (cl < 0.2f) cl = 0.2f;
    const float k = 180.0f / (float)M_PI / s_R;          /* degrees a dot, at the centre */
    ls_globe_target(lat0 + (float)drow * 3.0f * k / DOT_ASPECT, lon0 - (float)dcol * 2.0f * k / cl, s_tzoom);
    s_lat = s_tlat; s_lon = s_tlon; s_zoom = s_tzoom;
}
bool ls_globe_moving(void)
{
    float dl = s_tlon - s_lon;
    if (dl > 180) dl -= 360;
    if (dl < -180) dl += 360;
    return fabsf(s_tlat - s_lat) > 0.05f || fabsf(dl) > 0.05f || fabsf(s_tzoom - s_zoom) > 0.01f;
}
/* Redo the fills from the top, still drawing the old ones meanwhile. */
void ls_globe_refill(void) { s_fill_row = 0; s_gen++; }
/* The boot splash's one degree world, for a globe with no outlines yet: a
   continent a byte, held only until the outlines arrive. */
static uint8_t *s_rough;
static bool rough_ready(void)
{
    if (!s_rough && (s_rough = ps(LS_SPLASH_WORLD_W * LS_SPLASH_WORLD_H_))) ls_splash_world_unpack(s_rough);
    return s_rough != NULL;
}
static void rough_free(void) { heap_caps_free(s_rough); s_rough = NULL; }

/* Forget the fills: they name regions of a bundle that is gone. */
static void fill_forget(void) { s_fill_row = 0; s_fill_valid = false; s_cover.h = 0; }

/* One step of easing toward the target: a quarter of the way each frame,
   along the short way round. */
static void ease(void)
{
    float dl = s_tlon - s_lon;
    if (dl > 180) dl -= 360;
    if (dl < -180) dl += 360;
    if (!ls_globe_moving()) { s_lat = s_tlat; s_lon = s_tlon; s_zoom = s_tzoom; return; }
    s_lat += (s_tlat - s_lat) * 0.3f;
    s_lon += dl * 0.3f;
    if (s_lon > 180) s_lon -= 360;
    if (s_lon < -180) s_lon += 360;
    s_zoom += (s_tzoom - s_zoom) * 0.3f;
}

typedef struct { float sl0, cl0, sx0, cx0; } center_t;

static bool project(const center_t *c, float sl, float cl, float sx, float cx, float *x, float *y)
{
    const float cdl = cx * c->cx0 + sx * c->sx0;          /* cos(lon-lon0) */
    const float sdl = sx * c->cx0 - cx * c->sx0;          /* sin(lon-lon0) */
    const float cosc = c->sl0 * sl + c->cl0 * cl * cdl;
    if (cosc < 0.0f) return false;
    *x = s_cx + s_R * cl * sdl;
    *y = s_cy - s_R * DOT_ASPECT * (c->cl0 * sl - c->sl0 * cl * cdl);
    return true;
}

static center_t center_now(void)
{
    const float la = s_lat * (float)M_PI / 180.0f, lo = s_lon * (float)M_PI / 180.0f;
    return (center_t){ sinf(la), cosf(la), sinf(lo), cosf(lo) };
}

/* Screen dot back to lat/lon (degrees); false off the globe. */
static bool inverse_dot(center_t c, float px, float py, float *lat, float *dl)
{
    const float x = (px - s_cx) / s_R, y = (s_cy - py) / (s_R * DOT_ASPECT);
    const float rho = sqrtf(x * x + y * y);
    if (rho > 1.0f) return false;
    if (rho < 1e-6f) { *lat = s_lat; *dl = 0; return true; }
    const float cc = asinf(rho), sc = sinf(cc), cs = cosf(cc);
    *lat = asinf(cs * c.sl0 + y * sc * c.cl0 / rho) * 180.0f / (float)M_PI;
    *dl = atan2f(x * sc, rho * c.cl0 * cs - y * c.sl0 * sc) * 180.0f / (float)M_PI;
    return true;
}

static float longitude(float dl)
{
    float lon = s_lon + dl;
    if (lon > 180) lon -= 360;
    if (lon < -180) lon += 360;
    return lon;
}

static bool in_region_xy(const region_t *r, int16_t qx, int16_t qy)
{
    if (qx < r->bb[0] || qx > r->bb[2] || qy < r->bb[1] || qy > r->bb[3]) return false;
    bool in = false;
    for (uint32_t k = 0; k < r->nring; k++) {
        const ring_t *g = &s_b.ring[r->ring0 + k];
        if (qx < g->bb[0] || qy < g->bb[1] || qx > g->bb[2] || qy > g->bb[3]) continue;
        const int16_t *p = &s_b.pt[2 * g->p0];
        for (uint32_t i = 0, j = g->n - 1; i < g->n; j = i++) {
            const int xi = p[2 * i], yi = p[2 * i + 1], xj = p[2 * j], yj = p[2 * j + 1];
            if ((yi > qy) != (yj > qy) &&
                qx < (float)(xj - xi) * (qy - yi) / (float)(yj - yi) + xi) in = !in;
        }
    }
    return in;
}

static bool in_region(const region_t *r, float lat, float lon)
{
    return in_region_xy(r, (int16_t)lrintf(lon * 100), (int16_t)lrintf(lat * 100));
}

/* in_region for a whole row of points at one latitude: the edges crossing
   it, found once, as the x at which each crosses (in_region's own
   arithmetic). A point at qx is inside when an odd number lie right of it.
   Returns the count, or -1 when there are more than cap. */
static int row_crossings(const region_t *r, int16_t qy, float *xs, int cap)
{
    int n = 0;
    for (uint32_t k = 0; k < r->nring; k++) {
        const ring_t *g = &s_b.ring[r->ring0 + k];
        if (qy < g->bb[1] || qy > g->bb[3]) continue;
        const int16_t *p = &s_b.pt[2 * g->p0];
        for (uint32_t i = 0, j = g->n - 1; i < g->n; j = i++) {
            const int xi = p[2 * i], yi = p[2 * i + 1], xj = p[2 * j], yj = p[2 * j + 1];
            if ((yi > qy) == (yj > qy)) continue;
            if (n >= cap) return -1;
            xs[n++] = (float)(xj - xi) * (qy - yi) / (float)(yj - yi) + xi;
        }
    }
    return n;
}
static bool row_inside(const float *xs, int n, int16_t qx)
{
    bool in = false;
    for (int i = 0; i < n; i++) if (qx < xs[i]) in = !in;
    return in;
}

static int find_region(float lat, float lon, int level)
{
    const int16_t qx = (int16_t)lrintf(lon * 100), qy = (int16_t)lrintf(lat * 100);
    for (uint32_t i = 0; i < s_b.nreg; i++)
        if (s_b.reg[i].level == level && in_region_xy(&s_b.reg[i], qx, qy)) return (int)i;
    return -1;
}

static void draw_ring(const ring_t *g, uint8_t attr, uint8_t prio)
{
    int px = 0, py = 0; bool have = false;
    for (uint32_t i = 0; i < g->n; i++) {
        const int16_t x = s_b.proj[2 * (g->p0 + i)], y = s_b.proj[2 * (g->p0 + i) + 1];
        if (x == INT16_MIN) { have = false; continue; }
        if (have && (x != px || y != py)) ls_ink_line(px, py, x, y, attr, prio, 0);
        px = x; py = y; have = true;
    }
}

static unsigned land_sample(int row, int col)
{
    if (row < 0) row = 0;
    if (row >= LAND_H) row = LAND_H - 1;
    if (col < 0) col += LAND_W;
    if (col >= LAND_W) col -= LAND_W;
    return s_b.land[row * LAND_W + col];
}

/* A close view, exactly: the polygons decide only where the four land
   samples around the dot disagree. Every dot tested against every
   country's outline took over 200 ms a frame entering a country, and
   the view redid it on each frame of the zoom. */
static unsigned exact_sample(float lat, float lon, int selected)
{
    const float fy = (lat + 90.0f) * 2.0f - 0.5f, fx = (lon + 180.0f) * 2.0f - 0.5f;
    const int y0 = (int)floorf(fy), x0 = (int)floorf(fx);
    const unsigned s[4] = { land_sample(y0, x0), land_sample(y0, x0 + 1),
                            land_sample(y0 + 1, x0), land_sample(y0 + 1, x0 + 1) };
    const bool same = s[0] == s[1] && s[0] == s[2] && s[0] == s[3];
    if (selected > 0) {
        const region_t *r = &s_b.reg[selected - 1];
        /* Inside a sampled selection the samples agree on it; a selection
           too small for any sample is tested wherever its box reaches. */
        if (!same || !r->sampled) {
            if (in_region(r, lat, lon)) return (unsigned)selected;
        }
    }
    if (same) return s[0];
    unsigned tried[4];
    int n = 0;
    for (int k = 0; k < 4; k++) {
        const unsigned id = s[k] & ~EAST_ASIA;
        if (!id) continue;
        const unsigned country = s_b.reg[id - 1].country;
        bool seen = false;
        for (int j = 0; j < n; j++) seen |= tried[j] == country;
        if (seen || !country) continue;
        tried[n++] = country;
        if (in_region(&s_b.reg[country - 1], lat, lon)) return s[k];
    }
    return 0;
}

static unsigned coverage_at(float lat, float lon, int selected, bool exact)
{
    if (lon >= 180.0f) lon -= 360.0f;
    if (lon < -180.0f) lon += 360.0f;
    if (!s_b.nreg) {
        int row = (int)(90.0f - lat), col = (int)(lon + 180.0f);
        if (row >= LS_SPLASH_WORLD_H_) row = LS_SPLASH_WORLD_H_ - 1;
        return s_rough[row * LS_SPLASH_WORLD_W + (col < LS_SPLASH_WORLD_W ? col : 0)];
    }
    if (s_b.land && !exact) {
        int row = (int)((lat + 90.0f) * 2.0f);
        if (row >= LAND_H) row = LAND_H - 1;
        int col = (int)((lon + 180.0f) * 2.0f);
        return s_b.land[row * LAND_W + (col < LAND_W ? col : 0)];
    }
    if (s_b.land) return exact_sample(lat, lon, selected);
    if (selected > 0 && in_region(&s_b.reg[selected - 1], lat, lon)) return (unsigned)selected;
    return (unsigned)(find_region(lat, lon, 0) + 1);
}

static void sample_coverage(tui_rect a, const center_t *c, int selected)
{
    const size_t need = (size_t)a.w * a.h * 8;
    if (need > s_cover.capacity) {
        uint16_t *dots = ps(need * sizeof(*dots));
        if (!dots) return;
        heap_caps_free(s_cover.dot);
        s_cover.dot = dots;
        s_cover.capacity = need;
        s_cover.h = 0;
    }
    /* Close views are exact only once the globe is still: while it eases
       or is dragged, every frame draws the whole view from the samples. */
    const bool exact = s_b.nreg && (!s_b.land || (s_zoom >= 2.6f && !ls_globe_moving()));
    const bool changed = s_cover.w != a.w || s_cover.h != a.h || s_cover.selected != selected;
    const bool moved = s_cover.lat != s_lat || s_cover.lon != s_lon || s_cover.zoom != s_zoom;
    if (changed || moved || s_cover.exact != exact) {
        if (changed) memset(s_cover.dot, 0, need * sizeof(*s_cover.dot));
        s_cover.w = a.w; s_cover.h = a.h; s_cover.selected = selected;
        s_cover.lat = s_lat; s_cover.lon = s_lon; s_cover.zoom = s_zoom;
        s_cover.rows = 0; s_cover.exact = exact;
    }
    const int w = a.w * 2, h = a.h * 4;
    const float dx = 1.0f / s_R, dy = 0.75f / (s_R * DOT_ASPECT);
    /* Sampled views draw whole; exact rows go on for 8 ms a frame. */
    const int64_t until = esp_timer_get_time() + 8000;
    for (; s_cover.rows < h; s_cover.rows++) {
        if (exact && s_cover.rows && (s_cover.rows & 3) == 0 && esp_timer_get_time() > until) break;
        uint16_t *row = s_cover.dot + s_cover.rows * w;
        const float y = (h * 0.5f - s_cover.rows - 0.5f) * dy;
        /* Two dots per cell put the meridian exactly between columns.
           Mirror the projection, then sample the land on each side. */
        for (int col = 0; col < a.w; col++) {
            const int other = w - 1 - col;
            const float x = (col + 0.5f - s_cx) * dx;
            const float z2 = 1.0f - x * x - y * y;
            if (z2 < 0.0f) { row[col] = row[other] = 0; continue; }
            const float z = sqrtf(z2);
            const float sin_lat = y * c->cl0 + z * c->sl0;
            const float lat = asinf(fmaxf(-1.0f, fminf(1.0f, sin_lat))) * (180.0f / (float)M_PI);
            const float dl = atan2f(x, z * c->cl0 - y * c->sl0) * (180.0f / (float)M_PI);
            row[col] = (uint16_t)coverage_at(lat, s_lon + dl, selected, exact);
            row[other] = (uint16_t)coverage_at(lat, s_lon - dl, selected, exact);
        }
    }
}

static uint8_t coverage_ink(unsigned sample, bool world)
{
    const unsigned id = sample & ~EAST_ASIA;
    if (!id) return 0;
    if (!s_b.nreg) {
        static const uint8_t HUE[8] = { 0, TUI_GREEN, TUI_RED, TUI_MAGENTA, TUI_BLUE, TUI_YELLOW, TUI_CYAN, TUI_WHITE };
        return HUE[id & 7];
    }
    const region_t *r = &s_b.reg[id - 1];
    if (r->country) r = &s_b.reg[r->country - 1];
    uint8_t ink = r->ink;
    if (world) return sample & EAST_ASIA ? TUI_RED : ink;
    if (r->shade & 1) ink |= TUI_BRIGHT;
    if (r->shade & 2) ink |= SHADE_SPARSE;
    return ink;
}

static unsigned cover_group(unsigned sample, bool world)
{
    return world ? coverage_ink(sample, true) : sample_country(&s_b, sample);
}

static void draw_coverage(tui_surface *sf, tui_rect a, const center_t *c, ls_globe_fill_fn fill,
                          void *ctx, const char *selected, bool world)
{
    int pick = 0;
    for (uint32_t i = 0; i < s_b.nreg; i++) {
        region_t *r = &s_b.reg[i];
        if (!r->level || !r->country) r->ink = fill ? fill(r->code, ctx) & 7 : TUI_WHITE;
        if (selected && !strcmp(r->code, selected)) pick = (int)i + 1;
    }
    if ((s_b.nreg || rough_ready()) && a.w * a.h <= MAX_CELLS) sample_coverage(a, c, pick);

    /* Use the globe's ink canvas for the limb, and land masks above it. */
    if (s_zoom < 1.5f && ls_ink_begin_braille(a)) {
        ls_ink_ellipse((int)s_cx, a.h * 2, (int)s_R, (int)(s_R * DOT_ASPECT / 0.75f),
                       TUI_ATTR(TUI_BLUE, TUI_BLACK), 1, 0);
        ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    }
    if (s_cover.w != a.w || s_cover.h != a.h) return;

    const int w = a.w * 2, h = a.h * 4;
    const bool pick_country = pick && !s_b.reg[pick - 1].level;
    static const uint8_t bit[4][2] = {{1, 8}, {2, 16}, {4, 32}, {64, 128}};
    for (int row = 0; row < a.h; row++)
        for (int col = 0; col < a.w; col++) {
            uint8_t mask = 0, focused = 0;
            uint8_t votes[32] = {0}, best = 0;
            bool coast = false;
            for (int dy = 0; dy < 4; dy++)
                for (int dx = 0; dx < 2; dx++) {
                    const int x = col * 2 + dx, y = row * 4 + dy;
                    const uint16_t *p = s_cover.dot + y * w + x;
                    const unsigned sample = *p, id = sample & ~EAST_ASIA;
                    if (!id) continue;
                    const uint8_t ink = coverage_ink(sample, world);
                    const unsigned group = world ? ink : s_b.reg[id - 1].country;
                    const unsigned right = x + 1 < w ? cover_group(p[1], world) : group;
                    const unsigned below = y + 1 < h && y + 1 != s_cover.rows ?
                                           cover_group(p[w], world) : group;
                    const bool lit = id == (unsigned)pick || (pick_country && group == (unsigned)pick);
                    /* One dot on one side: the cut never consumes a full cell. */
                    if (!lit && ((right && right != group) || (below && below != group))) continue;
                    const uint8_t dot = bit[dy][dx];
                    mask |= dot;
                    if (++votes[ink] > votes[best]) best = ink;
                    if (lit) focused |= dot;
                    if (world && (!right || !below || (x && !p[-1]) ||
                                  (y && y != s_cover.rows && !p[-w]))) coast = true;
                }
            if (!mask) continue;
            /* A character can show one colour. Use the most common shade. */
            uint8_t hue = TUI_ATTR_FG(best);
            if (coast) hue |= TUI_BRIGHT;
            if (focused) {
                hue = TUI_WHITE | TUI_BRIGHT;
                mask = focused;
            } else if ((best & SHADE_SPARSE) && mask == 0xff)
                mask = (row + col) & 1 ? 0xbd : 0xdb;
            ls_tui_put_glass(sf, a, a.x + col, a.y + row, (uint16_t)(0x2800 | mask),
                             TUI_ATTR(hue, TUI_BLACK));
        }
}

void ls_globe_draw(tui_surface *sf, tui_rect a, ls_globe_fill_fn fill, void *ctx,
                   const char *selected, ls_globe_mode mode)
{
    ls_globe_load(NULL);
    s_area = a;
    if (a.w < 8 || a.h < 4) return;
    ease();
    const int wd = a.w * 2, hd = a.h * 3;
    float r = wd / 2.0f, rv = hd / 2.0f / DOT_ASPECT;
    s_R = (r < rv ? r : rv) * 0.94f * s_zoom;
    s_cx = wd / 2.0f; s_cy = hd / 2.0f;
    const center_t c = center_now();
    if (mode != LS_GLOBE_PACKS || !s_b.nreg) {
        draw_coverage(sf, a, &c, fill, ctx, selected, mode == LS_GLOBE_WORLD || !s_b.nreg);
        return;
    }
    const bool admin = s_zoom >= 1.8f;

    const bool moved = !s_proj_ok || s_plat != s_lat || s_plon != s_lon || s_pzoom != s_zoom ||
                       s_pw != a.w || s_ph != a.h;
    if (moved && s_b.nreg) {
        for (uint32_t i = 0; i < s_b.npt; i++) {
            const trig_t *t = &s_b.trig[i];
            float x, y;
            if (project(&c, t->sl, t->cl, t->sx, t->cx, &x, &y) &&
                x > -2000 && x < 2000 && y > -2000 && y < 2000) {
                s_b.proj[2 * i] = (int16_t)lrintf(x); s_b.proj[2 * i + 1] = (int16_t)lrintf(y);
            } else s_b.proj[2 * i] = INT16_MIN;
        }
        s_plat = s_lat; s_plon = s_lon; s_pzoom = s_zoom; s_pw = a.w; s_ph = a.h;
        s_proj_ok = true;
        ls_globe_refill();
    }

    /* Fills: a few rows a frame, moving or not, over the last view's. Worked
       out only once the view was still and wiped on every move, the colours
       went blank on every tap and pan and painted back in from the top: the
       page flashed. Now they lag a moving view by a few frames instead. */
    if (!s_cellreg) s_cellreg = ps(MAX_CELLS * sizeof(uint16_t));
    if (s_cellreg && a.w * a.h <= MAX_CELLS && s_b.nreg) {
        if (s_fill_w != a.w || s_fill_h != a.h) {
            s_fill_w = a.w; s_fill_h = a.h; s_fill_row = 0; s_fill_valid = false;
        }
        for (int n = 0; n < FILL_ROWS && s_fill_row < a.h; n++, s_fill_row++) {
            uint16_t *row = s_cellreg + s_fill_row * a.w;
            for (int col = 0; col < (a.w + 1) / 2; col++) {
                const int other = a.w - 1 - col;
                float lat, dl;
                if (!inverse_dot(c, col * 2 + 1.0f, s_fill_row * 3 + 1.5f, &lat, &dl)) {
                    row[col] = row[other] = 0;
                    continue;
                }
                row[col] = (uint16_t)(find_region(lat, longitude(dl), 1) + 1);
                if (other != col) row[other] = (uint16_t)(find_region(lat, longitude(-dl), 1) + 1);
            }
        }
        if (s_fill_row >= a.h) s_fill_valid = true;
    }

    if (!ls_ink_begin(a)) return;
    /* the limb and a graticule, faint */
    ls_ink_ellipse((int)s_cx, (int)s_cy, (int)s_R, (int)(s_R * DOT_ASPECT), LS_FAINT_FG, 1, -3);
    for (int lo = -180; lo < 180; lo += GRID_STEP)
        for (int la = -80; la <= 80; la += 4) {
            const float fl = la * (float)M_PI / 180.0f, fo = lo * (float)M_PI / 180.0f;
            float x, y;
            if (project(&c, sinf(fl), cosf(fl), sinf(fo), cosf(fo), &x, &y)) ls_ink_dot((int)x, (int)y, LS_FAINT_FG, 1);
        }
    for (int la = -60; la <= 60; la += GRID_STEP)
        for (int lo = -180; lo < 180; lo += 4) {
            const float fl = la * (float)M_PI / 180.0f, fo = lo * (float)M_PI / 180.0f;
            float x, y;
            if (project(&c, sinf(fl), cosf(fl), sinf(fo), cosf(fo), &x, &y)) ls_ink_dot((int)x, (int)y, LS_FAINT_FG, 1);
        }
    /* Fills: a dot texture in each region's colour, with denser selection. */
    int asked = -1;                       /* neighbours are one region: ask for its colour once a run */
    uint8_t hue = 0;
    if (s_cellreg && fill && a.w * a.h <= MAX_CELLS)
        for (int row = 0; row < (s_fill_valid ? a.h : s_fill_row) && row < a.h; row++)
            for (int col = 0; col < a.w; col++) {
                const int reg = s_cellreg[row * a.w + col] - 1;
                if (reg < 0) continue;
                const region_t *rg = &s_b.reg[reg];
                if (reg != asked) { hue = fill(rg->code, ctx); asked = reg; }
                if (!hue) continue;
                const bool sel = selected && !strcmp(selected, rg->code);
                const uint8_t at = TUI_ATTR(sel ? TUI_WHITE | TUI_BRIGHT : hue | TUI_BRIGHT, TUI_BLACK);
                const int dense = sel || hue == TUI_GREEN ? 4 : hue == TUI_YELLOW ? 3 : 2;
                static const int8_t DX[4] = {0, 1, 1, 0}, DY[4] = {0, 1, 2, 2};
                /* The ink canvas renders priorities above three as blocks. */
                const int prio = sel ? 4 : 1;
                for (int k = 0; k < dense; k++)
                    ls_ink_dot(col * 2 + DX[(k + row) & 3], row * 3 + DY[k], at, prio);
            }
    if (s_b.nreg) {
        const uint8_t country = TUI_ATTR(TUI_CYAN, TUI_BLACK);
        const uint8_t state = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
        const uint8_t pick = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
        int sel = -1;
        for (uint32_t i = 0; i < s_b.nreg; i++) {
            const region_t *rg = &s_b.reg[i];
            if (selected && !strcmp(selected, rg->code)) sel = (int)i;
            /* States only once they are big enough to read. */
            if (rg->level == 1 && !admin) continue;
            const uint8_t at = rg->level ? state : country;
            for (uint32_t k = 0; k < rg->nring; k++)
                draw_ring(&s_b.ring[rg->ring0 + k], at, rg->level ? 3 : 2);
        }
        if (sel >= 0)
            for (uint32_t k = 0; k < s_b.reg[sel].nring; k++)
                draw_ring(&s_b.ring[s_b.reg[sel].ring0 + k], pick, 5);
    }
    ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
}

int ls_globe_hit(int col, int row, char code[8], float *plat, float *plon)
{
    if (!tui_rect_contains(s_area, col, row) || s_R <= 0) return -1;
    float lat, lon;
    float dl;
    if (!inverse_dot(center_now(), (col - s_area.x) * 2 + 1.0f, (row - s_area.y) * 3 + 1.5f, &lat, &dl)) return -1;
    lon = longitude(dl);
    if (plat) *plat = lat;
    if (plon) *plon = lon;
    for (int level = 1; level >= 0; level--) {
        const int r = find_region(lat, lon, level);
        if (r >= 0) { if (code) snprintf(code, 8, "%s", s_b.reg[r].code); return level; }
    }
    return -1;
}

bool ls_globe_region(const char *code, char *name, int cap, float *lat, float *lon)
{
    s_used_ms = now_ms();
    for (uint32_t i = 0; i < s_b.nreg; i++) {
        const region_t *r = &s_b.reg[i];
        if (strcmp(r->code, code)) continue;
        if (name) snprintf(name, (size_t)cap, "%s", r->name);
        if (lat) *lat = r->clat;
        if (lon) *lon = r->clon;
        return true;
    }
    return false;
}

/* ---- FLAT -----------------------------------------------------------------
   The same outlines laid flat in Web Mercator, for MAP where the card has no
   tiles: a graticule, countries and states, and the regions the caller fills
   (the ones on the card) stippled and named, so a way can be found to them.
   Drawn into a cell cache when the view changes and copied out otherwise:
   projecting every outline point is too much to do every frame. */
static tui_cell *s_flat;
static int s_flat_w, s_flat_h;
static double s_flat_ppx, s_flat_ppy;
static double s_flat_lat = 999, s_flat_lon;
static unsigned s_flat_z, s_flat_gen;

static double flat_merc(double lat)
{
    if (lat > 85.05) lat = 85.05;
    if (lat < -85.05) lat = -85.05;
    const double r = lat * M_PI / 180.0;
    return 0.5 - log(tan(M_PI / 4 + r / 2)) / (2 * M_PI);
}
/* merc(lat) - 0.5 for every hundredth of a degree from -90 to 90. The
   outline points are stored in hundredths, so the flat view looks their y up
   instead of working log(tan()) out per point in software doubles: at z8
   that was 458 ms of a MAP frame. Built once by the loader, off the UI. */
#define MERC_N 18001
static float *s_merc;
static void merc_table(void)
{
    if (__atomic_load_n(&s_merc, __ATOMIC_ACQUIRE)) return;
    float *t = ls_mem_plain(heap_caps_malloc(MERC_N * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!t) return;
    for (int i = 0; i < MERC_N; i++) t[i] = (float)(flat_merc((i - 9000) * 0.01) - 0.5);
    __atomic_store_n(&s_merc, t, __ATOMIC_RELEASE);
}

/* World pixels to dots, relative to the view's centre, longitude wrapped to
   the copy of the world nearest it. */
typedef struct { double cwx, cwy, world, sx, sy; int wd, hd; } flat_view_t;
static void flat_xy(const flat_view_t *v, double lat, double lon, double *x, double *y)
{
    double wx = (lon + 180.0) / 360.0 * v->world;
    if (wx - v->cwx > v->world / 2) wx -= v->world;
    else if (v->cwx - wx > v->world / 2) wx += v->world;
    *x = (wx - v->cwx) / v->sx + v->wd / 2.0;
    *y = (flat_merc(lat) * v->world - v->cwy) / v->sy + v->hd / 2.0;
}
/* flat_xy for a stored point (hundredths of a degree), in floats through
   the table: the same place to well under a dot below z16. */
typedef struct { const float *m; float cl, cm, kx, ky, ox, oy; } flat_fast_t;
static void flat_fast(const flat_view_t *v, flat_fast_t *f)
{
    f->m = __atomic_load_n(&s_merc, __ATOMIC_ACQUIRE);
    f->cl = (float)((v->cwx / v->world * 360.0 - 180.0) * 100.0);
    f->cm = (float)(v->cwy / v->world - 0.5);
    f->kx = (float)(v->world / 36000.0 / v->sx);
    f->ky = (float)(v->world / v->sy);
    f->ox = (float)(v->wd / 2.0);
    f->oy = (float)(v->hd / 2.0);
}
static void flat_xy100(const flat_view_t *v, const flat_fast_t *f, int lat100, int lon100, double *x, double *y)
{
    if (!f->m) { flat_xy(v, lat100 * 0.01, lon100 * 0.01, x, y); return; }
    if (lat100 > 9000) lat100 = 9000; else if (lat100 < -9000) lat100 = -9000;
    float d = (float)lon100 - f->cl;
    if (d > 18000.f) d -= 36000.f; else if (d < -18000.f) d += 36000.f;
    *x = d * f->kx + f->ox;
    *y = (f->m[lat100 + 9000] - f->cm) * f->ky + f->oy;
}

static double flat_step(unsigned z)
{
    return z <= 1 ? 30 : z <= 3 ? 15 : z <= 4 ? 10 : z <= 5 ? 5 : z <= 6 ? 2 : z <= 8 ? 1 : z <= 10 ? 0.5 :
           z <= 11 ? 0.2 : z <= 12 ? 0.1 : z <= 13 ? 0.05 : z <= 14 ? 0.02 : 0.01;
}

/* The flat view is drawn from an app's draw() too, on what is left of the UI
   task's 8 KB. Its lines, names and figures each take a frame of their own,
   one after the other, and no figure goes through printf: a decimal there
   costs 1.9 KB, and it ran past the end in an app (2026-12-24). */
#define FLAT_PART static __attribute__((noinline))
typedef struct { double la0, lo0, la1, lo1; } flat_box_t;   /* the view's corners */
FLAT_PART void flat_box(const flat_view_t *v, flat_box_t *b)
{
    const double wx0 = v->cwx - v->wd / 2.0 * v->sx, wx1 = v->cwx + v->wd / 2.0 * v->sx;
    b->lo0 = wx0 / v->world * 360.0 - 180.0; b->lo1 = wx1 / v->world * 360.0 - 180.0;
    const double my0 = (v->cwy - v->hd / 2.0 * v->sy) / v->world, my1 = (v->cwy + v->hd / 2.0 * v->sy) / v->world;
    b->la0 = atan(sinh((0.5 - my1) * 2 * M_PI)) * 180.0 / M_PI; b->la1 = atan(sinh((0.5 - my0) * 2 * M_PI)) * 180.0 / M_PI;
}
/* "45N", "0.05W": what "%g%c" gives for a whole number of hundredths. */
static void flat_figure(char t[12], double deg, char plus, char minus)
{
    unsigned n = (unsigned)(fabs(deg) * 100 + 0.5), k = 0, whole = n / 100;
    char d[8]; int m = 0;
    do d[m++] = (char)('0' + whole % 10); while ((whole /= 10) && m < 7);
    while (m) t[k++] = d[--m];
    if (n % 100) { t[k++] = '.'; t[k++] = (char)('0' + n / 10 % 10); if (n % 10) t[k++] = (char)('0' + n % 10); }
    t[k++] = !n ? ' ' : deg > 0 ? plus : minus; t[k] = 0;
}

FLAT_PART void flat_lines(tui_surface *sf, tui_rect a, const flat_view_t *v, unsigned z, ls_globe_fill_fn fill, void *ctx)
{
    /* the graticule, faint, every `step` degrees */
    const double step = flat_step(z);
    flat_box_t b; flat_box(v, &b);
    const double la0 = b.la0, lo0 = b.lo0, la1 = b.la1, lo1 = b.lo1;
    const uint8_t grid = TUI_ATTR(TUI_BLUE, TUI_BLACK);
    for (double lo = floor(lo0 / step) * step; lo <= lo1 && lo - lo0 < 720; lo += step) {
        double x, y0, y1, d; flat_xy(v, la1 < 85 ? la1 : 85, lo, &x, &y0); flat_xy(v, la0 > -85 ? la0 : -85, lo, &d, &y1);
        ls_ink_line((int)x, (int)y0, (int)x, (int)y1, grid, 1, -3);
    }
    for (double la = floor(la0 / step) * step; la <= la1; la += step) {
        if (la < -85 || la > 85) continue;
        double x, y; flat_xy(v, la, v->cwx / v->world * 360.0 - 180.0, &x, &y);
        ls_ink_line(0, (int)y, v->wd - 1, (int)y, grid, 1, -3);
    }
    /* outlines: regions whose box meets the view, countries under states */
    const int16_t vw = (int16_t)(lo0 < -180 ? -18000 : lo0 * 100), ve = (int16_t)(lo1 > 180 ? 18000 : lo1 * 100);
    const int16_t vs = (int16_t)(la0 * 100), vn = (int16_t)(la1 * 100);
    const bool wraps = lo0 < -180 || lo1 > 180;
    flat_fast_t ff; flat_fast(v, &ff);
    for (int level = 0; level <= 1; level++)
        for (uint32_t i = 0; i < s_b.nreg; i++) {
            const region_t *r = &s_b.reg[i];
            if (r->level != level) continue;
            if (r->bb[3] < vs || r->bb[1] > vn) continue;
            if (!wraps && (r->bb[2] < vw || r->bb[0] > ve)) continue;
            const uint8_t f = fill && level == 1 ? fill(r->code, ctx) : 0;
            const uint8_t at = f ? TUI_ATTR(f | TUI_BRIGHT, TUI_BLACK) : TUI_ATTR(level ? TUI_CYAN : TUI_WHITE, TUI_BLACK);
            const uint8_t prio = f ? 4 : (uint8_t)(2 + level);
            for (uint32_t k = 0; k < r->nring; k++) {
                const ring_t *g = &s_b.ring[r->ring0 + k];
                /* a ring wholly outside the view has no line in it */
                if (g->bb[3] < vs || g->bb[1] > vn || (!wraps && (g->bb[2] < vw || g->bb[0] > ve))) continue;
                int px = 0, py = 0; bool have = false;
                for (uint32_t j = 0; j < g->n; j++) {
                    double x, y; flat_xy100(v, &ff, s_b.pt[2 * (g->p0 + j) + 1], s_b.pt[2 * (g->p0 + j)], &x, &y);
                    const int ix = (int)x, iy = (int)y;
                    if (have && abs(ix - px) > v->wd) { have = false; }   /* across the date line */
                    if (have && (ix != px || iy != py)) ls_ink_line(px, py, ix, iy, at, prio, 0);
                    px = ix; py = iy; have = true;
                }
            }
            /* a region on the card: a light dot grid over it, one dot every third
               cell across and every other row, so it reads as covered, not as lines */
            if (f) {
                double x0, y0, x1, y1;
                flat_xy(v, r->bb[3] * 0.01, r->bb[0] * 0.01, &x0, &y0); flat_xy(v, r->bb[1] * 0.01, r->bb[2] * 0.01, &x1, &y1);
                const int c0 = (int)x0 / 2 < 0 ? 0 : (int)x0 / 2, c1 = (int)x1 / 2 >= a.w ? a.w - 1 : (int)x1 / 2;
                const int r0 = (int)y0 / 4 < 0 ? 0 : (int)y0 / 4, r1 = (int)y1 / 4 >= a.h ? a.h - 1 : (int)y1 / 4;
                /* Every dot of a row is at one latitude: the region's edges
                   are crossed once a row, not once a dot. Per dot, a whole
                   state under a z8 view cost most of a 465 ms frame. */
                static EXT_RAM_BSS_ATTR float xs[512];
                for (int row = r0; row <= r1 && (r1 - r0) * (c1 - c0) < 4000; row++) {
                    if (row % 2) continue;
                    const double my = (v->cwy + ((row * 4 + 2) - v->hd / 2.0) * v->sy) / v->world;
                    const float la = (float)(atan(sinh((0.5 - my) * 2 * M_PI)) * 180.0 / M_PI);
                    const int16_t qy = (int16_t)lrintf(la * 100);
                    if (qy < r->bb[1] || qy > r->bb[3]) continue;
                    const int nx = row_crossings(r, qy, xs, (int)(sizeof xs / sizeof xs[0]));
                    for (int col = c0; col <= c1; col++) {
                        if ((col + row) % 3) continue;
                        const double wx = v->cwx + ((col * 2 + 1) - v->wd / 2.0) * v->sx;
                        float lo = (float)(wx / v->world * 360.0 - 180.0);
                        if (lo < -180) lo += 360; else if (lo > 180) lo -= 360;
                        const int16_t qx = (int16_t)lrintf(lo * 100);
                        const bool in = nx < 0 ? in_region(r, la, lo)
                                      : qx >= r->bb[0] && qx <= r->bb[2] && row_inside(xs, nx, qx);
                        if (in) ls_ink_dot(col * 2, row * 4 + 2, TUI_ATTR(f, TUI_BLACK), 1);
                    }
                }
            }
        }
    ls_ink_flush_cache(sf);
}

/* names: regions on the card always, countries while they are big enough */
FLAT_PART void flat_names(tui_surface *sf, tui_rect a, const flat_view_t *v, ls_globe_fill_fn fill, void *ctx)
{
    flat_fast_t ff; flat_fast(v, &ff);
    for (uint32_t i = 0; i < s_b.nreg; i++) {
        const region_t *r = &s_b.reg[i];
        const uint8_t f = fill && r->level == 1 ? fill(r->code, ctx) : 0;
        double x0, y0, x1, y1;
        flat_xy100(v, &ff, r->bb[3], r->bb[0], &x0, &y0); flat_xy100(v, &ff, r->bb[1], r->bb[2], &x1, &y1);
        const double wcells = (x1 - x0) / 2;
        const char *name = f ? (strncmp(r->code, "US-", 3) ? r->code : r->code + 3) : r->name;
        const int len = (int)strlen(name);
        if (!f && (r->level != 0 || wcells < len + 4 || r->bb[2] - r->bb[0] > 30000)) continue;
        double cx, cy; flat_xy100(v, &ff, (int)lrintf(r->clat * 100), (int)lrintf(r->clon * 100), &cx, &cy);
        const int col = a.x + (int)cx / 2 - len / 2, row = a.y + (int)cy / 4;
        if (row < a.y || row >= a.y + a.h || col < a.x || col + len > a.x + a.w) continue;
        tui_put_str(sf, a, col, row, name, f ? TUI_ATTR(TUI_BLACK, f | TUI_BRIGHT) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
}

/* figures for the graticule on the left and top edges */
FLAT_PART void flat_figures(tui_surface *sf, tui_rect a, const flat_view_t *v, unsigned z)
{
    const double step = flat_step(z);
    flat_box_t b; flat_box(v, &b);
    const double la0 = b.la0, lo0 = b.lo0, la1 = b.la1, lo1 = b.lo1;
    char t[12];
    for (double la = floor(la0 / step) * step; la <= la1; la += step) {
        if (la < -85 || la > 85) continue;
        double x, y; flat_xy(v, la, lo0, &x, &y);
        flat_figure(t, la, 'N', 'S');
        const int row = a.y + (int)y / 4;
        if (row > a.y && row < a.y + a.h - 1) tui_put_str(sf, a, a.x, row, t, LS_ATTR_FAINT);
    }
    for (double lo = floor(lo0 / step) * step; lo <= lo1 && lo - lo0 < 720; lo += step) {
        double x, y; flat_xy(v, la1, lo, &x, &y);
        double l = fmod(lo + 540.0, 360.0) - 180.0;
        flat_figure(t, l, 'E', 'W');
        const int col = a.x + (int)x / 2 + 1;
        if (col > a.x + 4 && col + (int)strlen(t) < a.x + a.w) tui_put_str(sf, a, col, a.y, t, LS_ATTR_FAINT);
    }
}

static void flat_render(tui_surface *sf, tui_rect a, const flat_view_t *v, unsigned z, ls_globe_fill_fn fill, void *ctx)
{
    if (!ls_ink_begin_braille(a)) return;
    flat_lines(sf, a, v, z, fill, ctx);
    flat_names(sf, a, v, fill, ctx);
    flat_figures(sf, a, v, z);
}

void ls_globe_flat_release(void)
{
    ls_map_buffer_release(LS_MAP_OUTLINE);
    s_flat = NULL;
}

static bool flat_cache(tui_surface *sf, tui_rect a, double lat, double lon, unsigned z, double ppx, double ppy,
                       ls_globe_fill_fn fill, void *ctx, const uint8_t *mask)
{
    ls_globe_load(NULL);
    /* without outlines on the card the graticule alone still gives a way around */
    if (a.w < 8 || a.h < 4 || ppx < 1 || ppy < 1) return false;
    if (!s_flat || s_flat_w != a.w || s_flat_h != a.h) {
        tui_cell *next = ls_map_buffer(LS_MAP_OUTLINE, (size_t)a.w * a.h * sizeof(tui_cell));
        if (!next) return false;
        ls_map_buffer_return(s_flat);
        s_flat = next;
        s_flat_w = a.w; s_flat_h = a.h; s_flat_lat = 999;
    }
    a = tui_rect_intersect(a, tui_surface_rect(sf));
    if (a.w != s_flat_w || a.h != s_flat_h) return false;
    const bool same = s_flat_lat == lat && s_flat_lon == lon && s_flat_z == z && s_flat_ppx == ppx &&
                      s_flat_ppy == ppy && s_flat_gen == s_gen;
    if (!same) {
        for (int i = 0; i < a.h * a.w; i++) s_flat[i] = (tui_cell){ ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK) };
        tui_surface cache = { .w = a.w, .h = a.h, .back = s_flat };
        const double world = 256.0 * ldexp(1.0, (int)z);
        const flat_view_t v = { (lon + 180.0) / 360.0 * world, flat_merc(lat) * world, world,
                                ppx / 2.0, ppy / 4.0, a.w * 2, a.h * 4 };
        const int64_t t0 = esp_timer_get_time();
        flat_render(&cache, tui_surface_rect(&cache), &v, z, fill, ctx);
        const int64_t ms = (esp_timer_get_time() - t0) / 1000;
        if (ms >= 50) ESP_LOGW(TAG, "outlines took %lld ms at z%u", (long long)ms, z);
        s_flat_lat = lat; s_flat_lon = lon; s_flat_z = z; s_flat_ppx = ppx; s_flat_ppy = ppy; s_flat_gen = s_gen;
    }
    for (int r = 0; r < a.h; r++) {
        tui_cell *out = sf->back + (a.y + r) * sf->w + a.x;
        if (!mask) memcpy(out, &s_flat[r * a.w], (size_t)a.w * sizeof(tui_cell));
        else for (int c = 0; c < a.w; c++) {
            const int i = r * a.w + c;
            if (mask[i >> 3] & (1u << (i & 7))) out[c] = s_flat[i];
        }
    }
    return true;
}

bool ls_globe_flat(tui_surface *sf, tui_rect a, double lat, double lon, unsigned z, double ppx, double ppy,
                   ls_globe_fill_fn fill, void *ctx)
{
    return flat_cache(sf, a, lat, lon, z, ppx, ppy, fill, ctx, NULL);
}

/* ls_globe_flat for the outlines under a moving map: a full draw costs
   ~340 ms on a Nano zoomed out (most of the world's points, the dot grid over
   states on the card), and drawing it every pan or zoom frame held the UI and
   every click behind it. While the view keeps changing, the last outlines are
   moved by whole cells to follow a pan (a zoom gets none for the moment); a
   view still for 250 ms is drawn properly, once. */
static bool flat_lazy(tui_surface *sf, tui_rect a, double lat, double lon, unsigned z, double ppx, double ppy, bool full_ok,
                      ls_globe_fill_fn fill, void *ctx, const uint8_t *mask)
{
    static double req_lat = 999, req_lon;
    static unsigned req_z;
    static int64_t req_us;
    const int64_t now = esp_timer_get_time();
    if (lat != req_lat || lon != req_lon || z != req_z) { req_lat = lat; req_lon = lon; req_z = z; req_us = now; }
    const tui_rect c = tui_rect_intersect(a, tui_surface_rect(sf));
    const bool cached = s_flat && s_flat_w == a.w && s_flat_h == a.h && c.w == a.w && c.h == a.h && s_flat_lat != 999 &&
                        s_flat_ppx == ppx && s_flat_ppy == ppy && s_flat_gen == s_gen;
    const bool same = cached && s_flat_lat == lat && s_flat_lon == lon && s_flat_z == z;
    if (same || (full_ok && now - req_us >= 250000)) return flat_cache(sf, a, lat, lon, z, ppx, ppy, fill, ctx, mask);
    if (!cached || s_flat_z != z) return false;
    const double world = 256.0 * ldexp(1.0, (int)z);
    const int dc = (int)llround((remainder(lon - s_flat_lon, 360.0) / 360.0 * world) / ppx);
    const int dr = (int)llround(((flat_merc(lat) - flat_merc(s_flat_lat)) * world) / ppy);
    const tui_cell blank = { ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK) };
    for (int r = 0; r < a.h; r++) {
        tui_cell *out = &sf->back[(a.y + r) * sf->w + a.x];
        const int sr = r + dr;
        for (int col = 0; col < a.w; col++) {
            const int i = r * a.w + col;
            if (mask && !(mask[i >> 3] & (1u << (i & 7)))) continue;
            const int sc = col + dc;
            out[col] = sr >= 0 && sr < a.h && sc >= 0 && sc < a.w ? s_flat[sr * a.w + sc] : blank;
        }
    }
    return true;
}

bool ls_globe_flat_lazy(tui_surface *sf, tui_rect a, double lat, double lon, unsigned z, double ppx, double ppy, bool full_ok,
                        ls_globe_fill_fn fill, void *ctx)
{
    return flat_lazy(sf, a, lat, lon, z, ppx, ppy, full_ok, fill, ctx, NULL);
}

bool ls_globe_flat_under(tui_surface *sf, tui_rect a, double lat, double lon, unsigned z, double ppx, double ppy,
                         ls_globe_fill_fn fill, void *ctx, const uint8_t *mask)
{
    return flat_lazy(sf, a, lat, lon, z, ppx, ppy, true, fill, ctx, mask);
}

bool ls_globe_at(double lat, double lon, unsigned level, char code[8])
{
    s_used_ms = now_ms();
    for(uint32_t i=0;i<s_b.nreg;i++) {
        const region_t *r=&s_b.reg[i];
        if(r->level==level && in_region(r,(float)lat,(float)lon)) {
            snprintf(code,8,"%s",r->code);
            return true;
        }
    }
    return false;
}

bool ls_globe_nearest(double lat, double lon, ls_globe_fill_fn fill, void *ctx, char code[8], float *rlat, float *rlon,
                       bool *inside)
{
    if (!fill) return false;
    const double k = cos(lat * M_PI / 180.0);
    double best = 1e18; int bi = -1;
    for (uint32_t i = 0; i < s_b.nreg; i++) {
        const region_t *r = &s_b.reg[i];
        if (r->level != 1 || !fill(r->code, ctx)) continue;
        if (in_region(r, (float)lat, (float)lon)) { bi = (int)i; best = -1; break; }   /* standing in one */
        const double dla = r->clat - lat, dlo = (fmod(r->clon - lon + 540.0, 360.0) - 180.0) * k;
        const double d = dla * dla + dlo * dlo;
        if (d < best) { best = d; bi = (int)i; }
    }
    if (bi < 0) return false;
    snprintf(code, 8, "%s", s_b.reg[bi].code);
    *rlat = s_b.reg[bi].clat; *rlon = s_b.reg[bi].clon;
    if (inside) *inside = best < 0;
    return true;
}
