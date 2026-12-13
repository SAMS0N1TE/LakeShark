#include "node_ui_int.h"
#include "node_map.h"
#include "node_map_tiles.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

enum { LEFT = 1, RIGHT = W - 2, PAN_STEP = 16 };
static const char *const layers[] = {"ALL", "AP", "BLE", "WATCH", "METER", "SENSOR", "MESH"};
static const char marks[] = "ABWMSL";
static int zoom = 12, pan_x, pan_y;
static unsigned layer;
static bool adjust, live, positioned;
static enum map_source last_source;
static map_camera_t camera, anchor;
static EXT_RAM_BSS_ATTR map_view_t view;
static EXT_RAM_BSS_ATTR map_ground_t ground;

typedef struct { int x, y; } dot_t;
typedef struct { int x0, y0, x1, y1; } box_t;
typedef struct { dot_t dot; const map_point_t *point; char mark; } pin_t;
static EXT_RAM_BSS_ATTR pin_t pins[MAP_KIND_COUNT * MAP_PER_KIND];
static box_t taken[20];
static unsigned used;

static dot_t project(map_place_t place)
{
    const map_camera_t p = map_camera(place, zoom);
    return (dot_t){MAP_CX + map_world_dx(p.x, camera.x, zoom), MAP_CY + p.y - camera.y};
}

/* Clip before calling the pixel line primitive so old, distant fixes cost one segment. */
static void trail(dot_t a, dot_t b)
{
    bool visible;
    /* Breadcrumb steps across the antimeridian should take the short path. */
    b.x = a.x + map_world_dx(b.x, a.x, zoom);
    map_clip_line(&a.x, &a.y, &b.x, &b.y, &visible);
    if(visible) line(a.x, a.y, b.x, b.y, true);
}

static bool overlaps(box_t a, box_t b)
{
    return a.x0 <= b.x1 && a.x1 >= b.x0 && a.y0 <= b.y1 && a.y1 >= b.y0;
}

static box_t box(dot_t d, int r) { return (box_t){d.x - r, d.y - r, d.x + r, d.y + r}; }

static bool inside(box_t b)
{
    return b.x0 >= LEFT && b.x1 <= RIGHT && b.y0 >= MAP_TOP && b.y1 <= MAP_BOTTOM;
}

static bool blocked(box_t b)
{
    if(!inside(b) || used == sizeof(taken) / sizeof(*taken)) return true;
    for(unsigned i = 0; i < used; i++) if(overlaps(b, taken[i])) return true;
    return false;
}

static bool caption(int x, int y, const char *s)
{
    const box_t b = {x - 1, y - 1, x + small_w(s), y + 5};
    if(blocked(b)) return false;
    fill(b.x0, b.y0, b.x1, b.y1, false);
    small(x, y, s, true);
    taken[used++] = b;
    return true;
}

static void plot(box_t position)
{
    unsigned n = 0;
    bool near_labeled = false;
    for(unsigned k = 0; k < MAP_KIND_COUNT; k++) {
        if(layer && layer != k + 1) continue;
        for(unsigned i = 0; i < MAP_PER_KIND; i++) {
            const map_point_t *p = &view.point[k][i];
            if(!p->used) continue;
            const dot_t d = project(p->place);
            const box_t b = box(d, 3);
            if(!inside(b)) continue;
            pins[n++] = (pin_t){d, p, marks[k]};
        }
    }
    /* Newest first; collapse overlapping symbols and try both sides for the label. */
    for(unsigned i = 0; i < n && used < sizeof(taken) / sizeof(*taken); i++) {
        unsigned newest = i;
        for(unsigned j = i + 1; j < n; j++)
            if((int32_t)(pins[j].point->ms - pins[newest].point->ms) > 0) newest = j;
        const pin_t pin = pins[newest];
        pins[newest] = pins[i];
        const dot_t d = pin.dot;
        const box_t b = box(d, 4);
        const bool clash = blocked(b);
        if(clash) {
            if(!overlaps(b, position) || near_labeled) continue;
            /* Nearby observations share the fix pixel. Nudge the newest callout
               beside the own-position symbol without moving the observation. */
        } else {
            fill(b.x0 + 1, b.y0, b.x1 - 1, b.y1, false);
            circle(d.x, d.y, 3, true);
            px(d.x, d.y, true);
            taken[used++] = b;
        }
        if(used >= sizeof(taken) / sizeof(*taken)) break;
        char tag[15];
        snprintf(tag, sizeof(tag), "%c %.10s", pin.mark, pin.point->label);
        const int w = small_w(tag);
        const int offset = clash ? 9 : 6;
        for(unsigned side = 0; side < 2; side++) {
            const int x = side ? d.x - offset - w : d.x + offset;
            if(caption(x, d.y - 2, tag)) {
                if(clash) near_labeled = true;
                break;
            }
        }
    }
}

static bool basemap(uint32_t now, int *dx, int *dy)
{
    map_ground_get(camera, now, &ground);
    if(ground.status == MAP_READY) {
        *dx = map_world_dx(ground.camera.x, camera.x, zoom);
        *dy = ground.camera.y - camera.y;
        if(*dx > -32 && *dx < 32 && *dy > -24 && *dy < 24) {
            for(int y = MAP_TOP; y <= MAP_BOTTOM; y++) {
                if(y + *dy < MAP_TOP || y + *dy > MAP_BOTTOM) continue;
                for(int col = 0; col < W / 8; col++) {
                    unsigned bits = ground.bits[y][col];
                    for(int x = col * 8; bits; x++, bits >>= 1)
                        if(bits & 1) px(x + *dx, y + *dy, true);
                }
            }
            return true;
        }
        ground.status = MAP_LOADING;
    }
    static const char *const notes[] = {
        [MAP_LOADING] = "READING TILES", [MAP_NO_SD] = "INSERT MAP SD",
        [MAP_NO_FILE] = "ADD NODE/MAP.PMTILES", [MAP_BAD_FILE] = "REPACK MAP.PMTILES",
        [MAP_NO_TILE] = "OUTSIDE TILE COVERAGE",
    };
    const char *msg = notes[ground.status];
    if(ground.status == MAP_LOADING && job_current() != JOB_IDLE) msg = "TILES WHEN RADIO IDLE";
    caption((W - small_w(msg)) / 2, MAP_BOTTOM - 6, msg);
    return false;
}

static unsigned place_labels(int dx, int dy, unsigned first, unsigned limit)
{
    unsigned shown = 0;
    unsigned i = first;
    for(; i < ground.count && shown < limit; i++) {
        const map_label_t *l = &ground.labels[i];
        const int w = small_w(l->text), y = l->y + dy;
        int x = l->x + dx - w / 2;
        if(x < LEFT + 1) x = LEFT + 1;
        if(x + w > RIGHT) x = RIGHT - w;
        if(caption(x, y - 7, l->text) || caption(x, y + 3, l->text) ||
           caption(x, y - 2, l->text)) shown++;
    }
    return i;
}

static void draw_footer(void)
{
    fill(0, 54, W - 1, H - 1, true);
    static const unsigned metres[] = {5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000};
    const double mpp = map_metres_per_pixel(camera);
    unsigned i = 0;
    while(i + 1 < sizeof(metres) / sizeof(*metres) && metres[i + 1] <= mpp * 29) i++;
    int width = (int)lround(metres[i] / mpp);
    unsigned distance = metres[i];
    /* High latitudes can fit less than five metres in the longest bar. */
    if(width > 29) { width = 29; distance = (unsigned)lround(width * mpp); }
    hline(3, 3 + width, 61, false);
    vline(3, 57, 61, false);
    vline(3 + width, 57, 61, false);
    char scale[10], level[6];
    if(distance >= 1000) snprintf(scale, sizeof(scale), "%uKM", distance / 1000);
    else snprintf(scale, sizeof(scale), "%uM", distance);
    small(7 + width, 57, scale, false);
    snprintf(level, sizeof(level), "Z%u", (unsigned)zoom);
    small(52, 57, level, false);
    small(71, 57, live ? "<ZOOM>" : adjust ? "OK PAN" : "OK ZOOM", false);
    small(W - 3 - small_w(layers[layer]), 57, layers[layer], false);
}

void mapui_draw(uint32_t now)
{
    map_snapshot(&view);
    map_place_t fix;
    const bool was_live = live;
    live = gps_place(&fix.lat, &fix.lon);
    positioned = live || view.source != MAP_POSITION_NONE;
    if(was_live != live || last_source != view.source) {
        pan_x = pan_y = 0;
        adjust = false;
    }
    last_source = view.source;
    clear();
    char badge[16];
    const char *tag = live ? "GPS" : view.source == MAP_POSITION_LAST ? "LAST FIX" :
                      view.source == MAP_POSITION_HOME ? "HOME" : "P4";
    if(!positioned) {
        header("MAP", "NO POSITION");
        rframe(8, 15, 47, 46, true);
        line(9, 39, 20, 32, true);
        line(20, 32, 30, 41, true);
        line(30, 41, 45, 28, true);
        icon(23, 18, &IC_PIN, true);
        text(54, 20, "NO FIX YET", false);
        small(54, 34, "ADD A MAP HOME", true);
        hints(NULL, "MAP HOME", NULL);
        return;
    }
    if(!live && view.source == MAP_POSITION_LAST && view.fix_minute < 1440) {
        snprintf(badge, sizeof(badge), "LAST FIX %02u:%02u", view.fix_minute / 60, view.fix_minute % 60);
        tag = badge;
    }
    header("MAP", tag);
    anchor = camera = map_camera(live ? fix : view.center, zoom);
    map_camera_pan(&camera, pan_x, pan_y);
    const dot_t own = {MAP_CX + map_world_dx(anchor.x, camera.x, zoom), MAP_CY + anchor.y - camera.y};
    const box_t position = box(own, 6);
    const bool show_own = inside(position);
    used = 0;
    if(show_own) taken[used++] = position;
    int dx = 0, dy = 0;
    const bool have_ground = basemap(now, &dx, &dy);
    for(unsigned i = 1; i < view.count; i++)
        if(view.track[i].linked) trail(project(view.track[i - 1].place), project(view.track[i].place));
    const uint64_t course_at = gps_utc_at_us();
    if(live && view.count && view.track_live) trail(project(view.track[view.count - 1].place), own);
    /* The lead place name gets room before observations claim the ground. */
    if(ui_hold_now && !caption(2, MAP_TOP + 2, tag)) caption(2, MAP_BOTTOM - 6, tag);
    const unsigned next_label = have_ground ? place_labels(dx, dy, 0, 1) : 0;
    plot(show_own ? position : (box_t){-1, -1, -1, -1});
    if(show_own) {
        fill(own.x - 3, own.y - 3, own.x + 3, own.y + 3, false);
        circle(own.x, own.y, 2, true);
        if(live) px(own.x, own.y, true);
        if(live && course_at && now - (uint32_t)(course_at / 1000) < 5000 &&
           V.gps_kmh >= 2 && isfinite(V.gps_course)) {
            const double angle = V.gps_course * (3.141592653589793 / 180);
            trail(own, (dot_t){own.x + lround(6 * sin(angle)), own.y - lround(6 * cos(angle))});
        }
    }
    if(have_ground) place_labels(dx, dy, next_label, 2);
    draw_footer();
}

bool mapui_key(int key, uint32_t now)
{
    if(!positioned && key == UI_OK) { ui_go_mode(MD_MAP_HOME, now); return true; }
    if(!live && key == UI_OK) { adjust = !adjust; return true; }
    if(!live && !adjust && key >= UI_LEFT && key <= UI_DOWN) {
        map_camera_t c = camera;
        map_camera_pan(&c, key == UI_LEFT ? -PAN_STEP : key == UI_RIGHT ? PAN_STEP : 0,
                      key == UI_UP ? -PAN_STEP : key == UI_DOWN ? PAN_STEP : 0);
        pan_x = map_world_dx(c.x, anchor.x, zoom);
        pan_y = c.y - anchor.y;
        return true;
    }
    if(key == UI_LEFT || key == UI_RIGHT) {
        if(key == UI_LEFT && zoom > MAP_MIN_Z) { zoom--; pan_x /= 2; pan_y /= 2; }
        if(key == UI_RIGHT && zoom < MAP_MAX_Z) { zoom++; pan_x *= 2; pan_y *= 2; }
        return true;
    }
    if(key == UI_OK || key == UI_UP || key == UI_DOWN || key == UI_NEXT) {
        layer = (layer + (key == UI_UP ? MAP_KIND_COUNT : 1)) % (MAP_KIND_COUNT + 1);
        return true;
    }
    return false;
}

static unsigned home_choice;

void mapui_home_draw(void)
{
    map_place_t home;
    const bool saved = map_home_get(&home);
    if(home_choice > CFG_WP_N + 1) home_choice = 0;
    clear();
    header("MAP HOME", saved ? "SET" : "UNSET");
    if(saved) textf(2, 15, false, "%.5f %.5f", home.lat / 1e6, home.lon / 1e6);
    else small(2, 17, "FALLBACK POSITION FOR MAP", true);
    const char *choice = home_choice == 0 ? "CURRENT GPS" : home_choice == 1 ? "CLEAR HOME" :
                         CFG_WP[home_choice - 2].name;
    fill(1, 28, W - 2, 40, true);
    text(4, 31, choice, true);
    hints("PREV", "SET", "NEXT");
}

bool mapui_home_key(int key, uint32_t now)
{
    const unsigned n = CFG_WP_N + 2;
    if(key == UI_UP || key == UI_LEFT) home_choice = (home_choice + n - 1) % n;
    else if(key == UI_DOWN || key == UI_RIGHT || key == UI_NEXT) home_choice = (home_choice + 1) % n;
    else if(key == UI_OK) {
        map_place_t p = {0};
        if(home_choice == 0) {
            if(!gps_place(&p.lat, &p.lon)) { toast("NO GPS FIX", now); return true; }
        } else if(home_choice > 1 && home_choice < n) {
            const cfg_wpt_t *w = &CFG_WP[home_choice - 2];
            p = (map_place_t){w->lat, w->lon};
        }
        map_home_set(home_choice != 1, p);
        toast(home_choice == 1 ? "MAP HOME CLEARED" : "MAP HOME SET", now);
    } else return false;
    return true;
}
