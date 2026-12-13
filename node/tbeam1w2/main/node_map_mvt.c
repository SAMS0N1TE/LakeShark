/* SPDX-License-Identifier: GPL-3.0-only
 * Adapted from ZeroMesh zeromesh_mvtlabel.c and lib/carto/mvt.c (CartoTUI).
 * Decode the layer dictionaries and packed geometry once. Stream segments
 * into the 1-bit viewport and collect a bounded set of point labels. */
#include "node_map_tiles.h"
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

typedef struct { const uint8_t *p; size_t n; } bytes_t;
typedef struct { unsigned num, wire; uint64_t value; bytes_t bytes; } field_t;
enum layer_kind { SKIP, ROAD, WATER, COAST, PLACE, WATER_LABEL };
/* Large tiles have room for many unrelated values. Only names and classes
 * need the string contents. Indices stay valid across both layer passes. */
static EXT_RAM_BSS_ATTR bytes_t values[4096];

static bool varint(bytes_t *src, uint64_t *v)
{
    *v = 0;
    for(unsigned shift = 0; src->n && shift < 64; shift += 7) {
        const uint8_t b = *src->p++;
        src->n--;
        if(shift == 63 && b > 1) break;
        *v |= (uint64_t)(b & 127) << shift;
        if(!(b & 128)) return true;
    }
    src->n = 0;
    return false;
}

static bool field(bytes_t *src, field_t *f)
{
    uint64_t tag, n;
    if(!src->n || !varint(src, &tag) || tag < 8 || tag > UINT32_MAX) return false;
    *f = (field_t){.num = tag >> 3, .wire = tag & 7};
    switch(f->wire) {
    case 0: return varint(src, &f->value);
    case 1: n = 8; break;
    case 2: if(!varint(src, &n)) return false; break;
    case 5: n = 4; break;
    default: return false;
    }
    if(n > src->n) return false;
    f->bytes = (bytes_t){src->p, n};
    src->p += n;
    src->n -= n;
    return true;
}

static bool eq(bytes_t bytes, const char *s)
{
    return bytes.n == strlen(s) && !memcmp(bytes.p, s, bytes.n);
}

static enum layer_kind layer_kind(bytes_t name)
{
    static const struct { const char *name; enum layer_kind kind; } layers[] = {
        {"roads", ROAD}, {"transportation", ROAD}, {"streets", ROAD}, {"bridges", ROAD},
        {"water", WATER}, {"ocean", WATER}, {"lakes", WATER}, {"rivers", WATER},
        {"water_polygons", WATER}, {"water_lines", WATER}, {"waterway", WATER},
        {"coastline", COAST}, {"coastlines", COAST}, {"land", COAST}, {"land_polygons", COAST},
        {"place_labels", PLACE}, {"place", PLACE},
        {"water_polygons_labels", WATER_LABEL}, {"water_lines_labels", WATER_LABEL},
        {"water_name", WATER_LABEL},
    };
    for(unsigned i = 0; i < sizeof(layers) / sizeof(*layers); i++)
        if(eq(name, layers[i].name)) return layers[i].kind;
    return SKIP;
}

static int road_priority(bytes_t cls)
{
    static const struct { const char *name; int priority; } roads[] = {
        {"motorway", 10}, {"highway", 10}, {"trunk", 9}, {"primary", 8},
        {"secondary", 7}, {"tertiary", 6}, {"minor_road", 5}, {"residential", 4},
        {"unclassified", 4}, {"street", 4}, {"minor", 4}, {"service", 3},
        {"track", 2}, {"path", 2}, {"cycleway", 2}, {"footway", 2},
        {"rail", 0}, {"railway", 0}, {"transit", 0}, {"ferry", 0}, {"aerialway", 0},
    };
    if(cls.n > 5 && !memcmp(cls.p + cls.n - 5, "_link", 5)) cls.n -= 5;
    for(unsigned i = 0; i < sizeof(roads) / sizeof(*roads); i++)
        if(eq(cls, roads[i].name)) return roads[i].priority;
    return 4;
}

static int outcode(int x, int y)
{
    return (x < 0 ? 1 : x >= MAP_W ? 2 : 0) | (y < MAP_TOP ? 4 : y > MAP_BOTTOM ? 8 : 0);
}

void map_clip_line(int *x0, int *y0, int *x1, int *y1, bool *visible)
{
    *visible = false;
    for(;;) {
        const int a = outcode(*x0, *y0), b = outcode(*x1, *y1);
        if(!(a | b)) { *visible = true; return; }
        if(a & b) return;
        const int side = a ? a : b;
        const int64_t dx = *x1 - *x0, dy = *y1 - *y0;
        int x, y;
        if(side & 12) {
            y = side & 4 ? MAP_TOP : MAP_BOTTOM;
            x = *x0 + dx * (y - *y0) / dy;
        } else {
            x = side & 1 ? 0 : MAP_W - 1;
            y = *y0 + dy * (x - *x0) / dx;
        }
        if(a) { *x0 = x; *y0 = y; }
        else { *x1 = x; *y1 = y; }
    }
}

static void stroke(map_ground_t *g, int x0, int y0, int x1, int y1)
{
    bool visible;
    map_clip_line(&x0, &y0, &x1, &y1, &visible);
    if(!visible) return;
    const int dx = x0 < x1 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    const int dy = y0 < y1 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for(;;) {
        g->bits[y0][x0 / 8] |= 1u << (x0 % 8);
        if(x0 == x1 && y0 == y1) break;
        const int e = 2 * err;
        if(e >= dy) { err += dy; x0 += sx; }
        if(e <= dx) { err += dx; y0 += sy; }
    }
}

typedef struct { int x, y; } point_t;
typedef struct {
    map_ground_t *ground;
    int ox, oy, tile_px, zoom, extent;
    enum layer_kind kind;
} tile_t;

static point_t project(const tile_t *t, point_t p)
{
    return (point_t){t->ox + (int)((int64_t)p.x * t->tile_px / t->extent),
                     t->oy + (int)((int64_t)p.y * t->tile_px / t->extent)};
}

static void segment(const tile_t *t, point_t a, point_t b, bool polygon, bool major)
{
    /* Polygon rings may close on a tile or buffer edge. These are clipping
       edges in the source, not shorelines. Line layers keep boundary segments. */
    if(polygon && ((a.x == b.x && (a.x <= 0 || a.x >= t->extent)) ||
                   (a.y == b.y && (a.y <= 0 || a.y >= t->extent)))) return;
    a = project(t, a);
    b = project(t, b);
    stroke(t->ground, a.x, a.y, b.x, b.y);
    if(major && (a.x != b.x || a.y != b.y)) {
        const int dx = a.x - b.x, dy = a.y - b.y;
        const bool steep = (dy < 0 ? -dy : dy) > (dx < 0 ? -dx : dx);
        stroke(t->ground, a.x + steep, a.y + !steep, b.x + steep, b.y + !steep);
    }
}

static int32_t zigzag(uint32_t n) { return (int32_t)((n >> 1) ^ (0u - (n & 1))); }

static bool next_point(bytes_t *src, point_t *p, int extent)
{
    uint64_t x, y;
    if(!varint(src, &x) || !varint(src, &y) || x > UINT32_MAX || y > UINT32_MAX) return false;
    const int64_t px = (int64_t)p->x + zigzag(x), py = (int64_t)p->y + zigzag(y);
    if(px < -extent || px > 2 * extent || py < -extent || py > 2 * extent) return false;
    *p = (point_t){px, py};
    return true;
}

static int label_score(const map_label_t *l)
{
    const int dx = l->x - MAP_CX, dy = l->y - MAP_CY;
    return l->priority * 256 - (dx < 0 ? -dx : dx) - (dy < 0 ? -dy : dy);
}

static void label(const tile_t *t, point_t p, bytes_t name, bytes_t cls)
{
    if(!name.n || p.x < 0 || p.x >= t->extent || p.y < 0 || p.y >= t->extent) return;
    p = project(t, p);
    if(outcode(p.x, p.y)) return;
    map_label_t l = {.x = p.x, .y = p.y, .priority = t->kind == PLACE ? 2 : 1};
    if(eq(cls, "city") || eq(cls, "town")) l.priority = 3;
    if(eq(cls, "country") || eq(cls, "state") || eq(cls, "continent")) return;
    size_t n = 0;
    for(size_t i = 0; i < name.n && n + 1 < sizeof(l.text); i++) {
        const uint8_t c = name.p[i];
        if(c >= 32 && c < 127) l.text[n++] = (char)c;
    }
    if(!n) return;
    map_ground_t *g = t->ground;
    unsigned i = 0;
    for(; i < g->count; i++) {
        if(!strcmp(g->labels[i].text, l.text) && g->labels[i].priority == l.priority) {
            if(label_score(&l) <= label_score(&g->labels[i])) return;
            memmove(&g->labels[i], &g->labels[i + 1], (g->count - i - 1) * sizeof(l));
            g->count--;
            break;
        }
    }
    for(i = 0; i < g->count && label_score(&g->labels[i]) >= label_score(&l); i++) {}
    if(i == MAP_LABELS) return;
    if(g->count < MAP_LABELS) g->count++;
    memmove(&g->labels[i + 1], &g->labels[i], (g->count - i - 1) * sizeof(l));
    g->labels[i] = l;
}

static void feature(const tile_t *t, bytes_t src, int name_key, int class_key, unsigned nv)
{
    bytes_t tags = {0}, geom = {0}, name = {0}, cls = {0};
    unsigned type = 0;
    field_t f;
    while(field(&src, &f)) {
        if(f.num == 3 && f.wire == 0) type = f.value;
        if(f.num == 2 && f.wire == 2) tags = f.bytes;
        if(f.num == 4 && f.wire == 2) geom = f.bytes;
    }
    const bool labels = t->kind == PLACE || t->kind == WATER_LABEL;
    if(labels ? type != 1 : type != 2 && type != 3) return;
    uint64_t k, v;
    while(varint(&tags, &k) && varint(&tags, &v)) {
        if(v >= nv) continue;
        if(name_key >= 0 && k == (unsigned)name_key) name = values[v];
        if(class_key >= 0 && k == (unsigned)class_key) cls = values[v];
    }
    const int priority = t->kind == ROAD ? road_priority(cls) : 0;
    if(t->kind == ROAD && (priority == 0 || priority < 16 - t->zoom)) return;
    const bool major = priority >= 7;
    point_t p = {0}, start = {0};
    bool have_start = false;
    uint64_t cmd;
    while(varint(&geom, &cmd)) {
        const unsigned op = cmd & 7;
        const uint64_t n = cmd >> 3;
        if(op == 7 && n == 1 && type == 3 && have_start) {
            segment(t, p, start, true, major);
            have_start = false;
            continue;
        }
        if(!n || n > geom.n / 2 || (op != 1 && (op != 2 || !have_start || labels))) return;
        for(unsigned i = 0; i < n; i++) {
            const point_t prev = p;
            if(!next_point(&geom, &p, t->extent)) return;
            if(labels) label(t, p, name, cls);
            else if(op == 1) { start = p; have_start = true; }
            else segment(t, prev, p, type == 3, major);
        }
    }
}

static void layer(tile_t t, bytes_t src)
{
    bytes_t fields = src;
    field_t f;
    unsigned nv = 0;
    int key = 0, name_key = -1, class_key = -1;
    while(field(&fields, &f)) {
        if(f.num == 1 && f.wire == 2) t.kind = layer_kind(f.bytes);
        if(f.num == 5 && f.wire == 0 && f.value > 0 && f.value <= 65536) t.extent = f.value;
        if(f.num == 3 && f.wire == 2) {
            if(eq(f.bytes, "name")) name_key = key;
            if(class_key < 0 && (eq(f.bytes, "class") || eq(f.bytes, "kind") ||
                                 eq(f.bytes, "pmap:kind"))) class_key = key;
            key++;
        }
        if(f.num == 4 && f.wire == 2 && nv < sizeof(values) / sizeof(*values)) {
            bytes_t value = f.bytes;
            field_t member;
            values[nv] = (bytes_t){0};
            while(field(&value, &member)) if(member.num == 1 && member.wire == 2) {
                values[nv] = member.bytes;
                break;
            }
            nv++;
        }
    }
    if(t.kind == SKIP) return;
    while(field(&src, &f))
        if(f.num == 2 && f.wire == 2) feature(&t, f.bytes, name_key, class_key, nv);
}

void map_mvt_draw(map_ground_t *g, const uint8_t *data, size_t len,
                  int ox, int oy, int tile_px, int zoom)
{
    const tile_t t = {.ground = g, .ox = ox, .oy = oy, .tile_px = tile_px, .zoom = zoom, .extent = 4096};
    bytes_t tile = {data, len};
    field_t f;
    while(field(&tile, &f))
        if(f.num == 3 && f.wire == 2) layer(t, f.bytes);
}
