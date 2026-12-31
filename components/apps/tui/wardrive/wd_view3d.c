/* WARDRIVE's 3D page (wd_view3d.h): the drive over the real map.

   The ground is MAP's own picture of the streets (ls_carto_map_pixels, the
   same worker and style source MAP uses), laid flat and seen from a camera
   that leans over it, rendered row by row: each screen row below the horizon
   meets the ground at one distance, so a row is one straight walk through
   the picture. On it: the route, coloured by how many new networks were
   found along each stretch; a small road sign at the kerb where each find
   was heard loudest, in the colour and shape of what it is, the loudest with
   their names; the board as an arrow. Tap a sign: its card, and (in a
   replay) every place the log heard it, coloured by signal. Drag pans, the keys under the view
   turn, tilt and zoom, FOLLOW rides behind the board.

   Nothing moves unless the drive, the camera or the picture did: a still
   view is not redrawn. */
#include "wd_view3d.h"
#include "wd_core.h"
#include "wd_names.h"
#include "wd_page.h"
#include "wd_feed.h"
#include "wd_replay.h"
#include "wd_atlas.h"
#include "../ls_tui.h"
#include "../ls_tui_ui.h"
#include "../ls_tui_touch.h"
#include "../ls_cartocore_map.h"
#include "../ls_dist.h"
#include "../ls_map_colours.h"
#include "../ls_trace.h"
#include "esp_timer.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_heap_caps.h"
#define V3_ALLOC(n) heap_caps_malloc((n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define V3_FREE(p) heap_caps_free(p)
#else
#define EXT_RAM_BSS_ATTR
#define V3_ALLOC(n) malloc(n)
#define V3_FREE(p) free(p)
#endif

#define PX_X 5                      /* render pixels a cell, across and down: about square on this font */
#define PX_Y 8
#define TEX 512                     /* the map picture, pixels a side: about three view-lengths of ground */
#define MAX_SIGNS 4096
#define DRAWN_SIGNS 700
#define MAX_DIST 250000.0f           /* metres: a long drive's whole route (a 3 h drive spans 120 km) */
#define DEG (3.14159265f / 180.0f)

typedef struct { float x, y, z; } v3;
static v3 vadd(v3 a, v3 b) { return (v3){ a.x + b.x, a.y + b.y, a.z + b.z }; }
static v3 vsub(v3 a, v3 b) { return (v3){ a.x - b.x, a.y - b.y, a.z - b.z }; }
static v3 vmul(v3 a, float k) { return (v3){ a.x * k, a.y * k, a.z * k }; }
static float vdot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static v3 vnorm(v3 a) { const float l = sqrtf(vdot(a, a)); return l > 1e-6f ? vmul(a, 1 / l) : a; }

/* ------------------------------------------------------------ state */

static uint16_t *s_img, *s_tex;
static int s_pw, s_ph;
static uint32_t s_img_serial, s_tex_serial;
static bool s_tex_have;
static double s_tex_lat, s_tex_lon;          /* the picture's centre */
static float s_tex_mpp;                       /* metres a picture pixel */
static uint32_t s_buffer_retry;
static bool s_tex_empty;
static unsigned s_map_lo = 5, s_map_hi = 16;

/* Camera: looks at (tx, tz), session metres (x east, z south), from `dist`
   metres away, `pitch` degrees above the ground, facing `yaw` (0 north). */
static float c_tx, c_tz, c_yaw, c_pitch = 48, c_dist = 420;
static bool c_init, c_follow = true;
/* Where the buttons send the camera; it glides there (about a third of a
   second), so a turn, a zoom or a change of view is a move, not a jump. */
static float g_yaw, g_pitch = 48, g_dist = 420, g_tx, g_tz;
static bool g_pan;                           /* the target is a place (FIT), not the board */
static uint32_t c_frame_ms;
/* The board as drawn: its last fix carried on along its speed and heading
   until the next one, so it moves every frame instead of fix to fix. */
static float b_x, b_z;
/* Street and place names in the map picture, at its pixels. */
static EXT_RAM_BSS_ATTR ls_carto_label s_lab[LS_CARTO_LABEL_MAX];
static int s_nlab;
static uint32_t s_lab_serial;
#define LAB_COLS (TEX / 4)                   /* the label grid the worker places names on */
#define LAB_ROWS (TEX / 8)
static const char *c_mode = "FOLLOW";
static unsigned st_us, st_dots;

/* The frame: basis and where it was last drawn from, to skip still frames. */
static v3 c_pos, c_f, c_r, c_u;
static float c_F, c_cx, c_cy;
static uint32_t s_sig;

/* Draw and hit-test a single copy of the drive. The logger's mutex is used
   for RAM copies only, and a busy logger leaves the previous scene on screen. */
static EXT_RAM_BSS_ATTR wd_stats_t s_drive;
static wd_dev_t *s_devs;
static wd_pt_t *s_trail;
static int s_nd, s_nt, s_dev_cap, s_trail_cap, s_need_devs, s_need_trail;
static uint32_t s_copy_ms, s_scene_serial, s_scene_retry;
static bool s_scene_ready, s_scene_short;

static const wd_dev_t *scene_dev(int i) { return i >= 0 && i < s_nd ? &s_devs[i] : NULL; }
static const wd_pt_t *scene_pt(int i) { return &s_trail[i]; }

static void scene_capture(uint32_t now)
{
    const bool may_alloc = (int32_t)(now - s_scene_retry) >= 0;
    const bool first_buffers = may_alloc && ((!s_dev_cap && s_need_devs) || (!s_trail_cap && s_need_trail));
    const bool copy = !s_scene_ready || first_buffers || now - s_copy_ms >= 125;
    if (copy && may_alloc && s_need_devs > s_dev_cap) {
        const int cap = s_need_devs + 128 < WD_CAP ? s_need_devs + 128 : WD_CAP;
        wd_dev_t *p = V3_ALLOC((size_t)cap * sizeof(*p));
        if (p) {
            if (s_nd) memcpy(p, s_devs, (size_t)s_nd * sizeof(*p));
            V3_FREE(s_devs); s_devs = p; s_dev_cap = cap;
        } else s_scene_retry = now + 2000;
    }
    if (copy && may_alloc && s_need_trail > s_trail_cap) {
        const int cap = s_need_trail + 256 < WD_TRAIL ? s_need_trail + 256 : WD_TRAIL;
        wd_pt_t *p = V3_ALLOC((size_t)cap * sizeof(*p));
        if (p) {
            if (s_nt) memcpy(p, s_trail, (size_t)s_nt * sizeof(*p));
            V3_FREE(s_trail); s_trail = p; s_trail_cap = cap;
        } else s_scene_retry = now + 2000;
    }
    if (!wd_try_lock()) return;
    const wd_stats_t *st = wd_stats();
    const bool reset = st->start_ms != s_drive.start_ms || st->replay != s_drive.replay ||
                       st->lat0 != s_drive.lat0 || st->lon0 != s_drive.lon0;
    const bool changed = st->running || st->running != s_drive.running || s_nd != wd_dev_count() || s_nt != wd_trail_count();
    if (reset) { s_nd = s_nt = 0; s_sig = 0; c_init = false; }
    s_drive = *st;
    if ((copy && (!s_scene_ready || changed)) || reset) {
        s_need_devs = wd_dev_count();
        s_need_trail = wd_trail_count();
        s_nd = s_need_devs < s_dev_cap ? s_need_devs : s_dev_cap;
        s_nt = s_need_trail < s_trail_cap ? s_need_trail : s_trail_cap;
        if (s_nd) memcpy(s_devs, wd_dev_at(0), (size_t)s_nd * sizeof(*s_devs));
        if (s_nt) memcpy(s_trail, wd_trail_at(s_need_trail - s_nt), (size_t)s_nt * sizeof(*s_trail));
        s_scene_short = s_nd != s_need_devs || s_nt != s_need_trail;
        s_scene_ready = true;
        s_copy_ms = now;
        s_scene_serial++;
    }
    wd_unlock();
}

/* What a tap can land on: last frame's plates and feet, render pixels. */
typedef struct { int16_t bx, by, tx, ty; uint16_t dev; } hit_t;
static EXT_RAM_BSS_ATTR hit_t s_hits[DRAWN_SIGNS];
static int s_nhits;
static int s_sel = -1;                       /* device index, -1 none */
static uint8_t s_sel_addr[6], s_sel_kind;
/* ATLAS: what a tap can land on is the atlas's marks (an index into
   wd_atlas_pins, checked by address before use) */
typedef struct { int16_t x, y; int32_t pin; } ahit_t;
#define ATLAS_HITS 6144
static EXT_RAM_BSS_ATTR ahit_t s_ahits[ATLAS_HITS];
static int s_nahits;
static int32_t s_asel = -1;
static uint8_t s_asel_addr[6];

/* SHOW: which finds stand there. */
enum { SH_ALL, SH_WIFI, SH_OPEN, SH_BT, SH_OTHER, SH_RADIO, SH_TARGET, SH_ATLAS, SH_N };
static int s_show;
_Static_assert(SH_N == WD3D_SHOWS, "wd_view3d.h counts them");
const char *const wd3d_show_names[WD3D_SHOWS] = { "ALL", "WI-FI", "OPEN", "BT", "CELL+UAS", "RF+AIR+LORA", "TARGETS", "ATLAS" };
static float wrap180(float d);

static tui_rect s_view;                      /* the image cells */

/* Drag. */
static bool d_on;
static int d_lx, d_ly;

/* ------------------------------------------------------------ colour */

static uint16_t rgb(int r, int g, int b) { return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)); }
static uint16_t mix(uint16_t a, uint16_t b, int k256)
{
    const int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31, br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
    return (uint16_t)((((ar * (256 - k256) + br * k256) >> 8) << 11) | (((ag * (256 - k256) + bg * k256) >> 8) << 5) |
                      ((ab * (256 - k256) + bb * k256) >> 8));
}

#define RGB24(r, g, b) ((uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))
static const uint32_t MAP_STYLE[7] = { LS_MAP_NIGHT(RGB24) };
static const uint32_t MAP_LIGHT[7] = { LS_MAP_PAPER(RGB24) };
#undef RGB24
static bool s_light;
/* How far the turn keys have swung the view from the heading while following. */
static float s_yaw_off;

static uint16_t kind_rgb(int kind, int sec)
{
    if (kind == WD_WIFI) {
        static const uint32_t W[WD_SECS] = { 0x30E060, 0xF0D030, 0xF0D030, 0x40D8F0, 0x5878FF };
        const uint32_t c = W[sec >= 0 && sec < WD_SECS ? sec : 3];
        return rgb(c >> 16, (c >> 8) & 255, c & 255);
    }
    switch (kind) {
    case WD_BLE: return rgb(230, 90, 240);
    case WD_CELL: return rgb(235, 235, 235);
    case WD_RF: return rgb(255, 170, 40);      /* sub-GHz: TPMS, sensors */
    case WD_AIR: return rgb(90, 200, 255);     /* aircraft */
    case WD_LORA: return rgb(90, 255, 150);    /* LoRa nodes */
    default: return rgb(255, 70, 60);          /* drones */
    }
}
/* a target (wd_sig / wd_track said what it is): red, whatever its kind.
   PEER only says who reported it, as in HUNT and wd_track. */
#define ALERT_TAGS ((uint16_t)~(WD_T_REGULAR | WD_T_NEWHERE | WD_T_PEER))

/* finds a minute along the route: dim blue none, then cyan, yellow, red */
static uint16_t rate_rgb(float per_min)
{
    if (per_min < 0.5f) return rgb(40, 70, 130);
    if (per_min < 4) return rgb(40, 200, 230);
    if (per_min < 12) return rgb(240, 210, 50);
    return rgb(255, 80, 60);
}

/* signal along a selected network's sightings: weak blue to strong white */
static uint16_t rssi_rgb(int rssi)
{
    const float f = fmaxf(0, fminf(1, (rssi + 95) / 55.0f));
    return f < 0.33f ? rgb(60, 90, 220) : f < 0.66f ? rgb(60, 220, 230) : f < 0.85f ? rgb(250, 230, 80) : rgb(255, 255, 255);
}

/* ------------------------------------------------------------ pixels */

static void px(int x, int y, uint16_t c)
{
    if ((unsigned)x < (unsigned)s_pw && (unsigned)y < (unsigned)s_ph) s_img[y * s_pw + x] = c;
}

static void line(int x0, int y0, int x1, int y1, uint16_t c, int w)
{
    /* Clipped to the picture first (Liang-Barsky). A segment that ends near
       the horizon projects thousands of pixels out, and stepping every one of
       them off screen was 25 ms of a following frame (the replay's route). */
    {
        const float fx = (float)x0, fy = (float)y0, ex = (float)(x1 - x0), ey = (float)(y1 - y0);
        const float p[4] = { -ex, ex, -ey, ey };
        const float q[4] = { fx + w, (float)(s_pw + w) - fx, fy + w, (float)(s_ph + w) - fy };
        float t0 = 0, t1 = 1;
        for (int i = 0; i < 4; i++) {
            if (p[i] == 0) { if (q[i] < 0) return; continue; }
            const float r = q[i] / p[i];
            if (p[i] < 0) { if (r > t1) return; if (r > t0) t0 = r; }
            else { if (r < t0) return; if (r < t1) t1 = r; }
        }
        if (t1 < 1) { x1 = (int)lroundf(fx + t1 * ex); y1 = (int)lroundf(fy + t1 * ey); }
        if (t0 > 0) { x0 = (int)lroundf(fx + t0 * ex); y0 = (int)lroundf(fy + t0 * ey); }
    }
    const int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (int guard = 0; guard < 4000; guard++) {
        for (int k = 0; k < w; k++) { px(x0 + (dx > -dy ? 0 : k), y0 + (dx > -dy ? k : 0), c); }
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void box(int x, int y, int r, uint16_t c)
{
    for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++) px(x + i, y + j, c);
}

/* ------------------------------------------------------------ camera */

static float focal_length(void) { return fminf(s_pw * 0.95f, s_ph * 1.5f); }

static void basis(void)
{
    const float cp = cosf(c_pitch * DEG), sp = sinf(c_pitch * DEG), sy = sinf(c_yaw * DEG), cy = cosf(c_yaw * DEG);
    /* forward on the ground: north is -z */
    const v3 fwd = { sy, 0, -cy };
    const v3 tgt = { c_tx, 0, c_tz };
    c_pos = vadd(vsub(tgt, vmul(fwd, c_dist * cp)), (v3){ 0, c_dist * sp, 0 });
    c_f = vnorm(vsub(tgt, c_pos));
    /* right from the heading, not from f: looking straight down f has no
       sideways part and the old cross product was zero (a frame of noise) */
    c_r = (v3){ cy, 0, sy };
    c_u = (v3){ c_r.y * c_f.z - c_r.z * c_f.y, c_r.z * c_f.x - c_r.x * c_f.z, c_r.x * c_f.y - c_r.y * c_f.x };
    c_F = focal_length();
    c_cx = s_pw / 2.0f;
    c_cy = s_ph * (c_pitch > 80 ? 0.5f : 0.56f);
}

static bool project(float x, float y, float z, float *sx, float *sy, float *depth)
{
    const v3 d = { x - c_pos.x, y - c_pos.y, z - c_pos.z };
    const float zc = vdot(d, c_f);
    if (zc < 1) return false;
    *sx = c_cx + c_F * vdot(d, c_r) / zc;
    *sy = c_cy - c_F * vdot(d, c_u) / zc;
    if (depth) *depth = zc;
    return true;
}

/* ------------------------------------------------------------ the ground */

static void local_of(double lat, double lon, float *x, float *z)
{
    double dl = lon - s_drive.lon0;
    if (dl > 180) dl -= 360;
    else if (dl < -180) dl += 360;
    *x = (float)(dl * s_drive.m_lon);
    *z = (float)((s_drive.lat0 - lat) * s_drive.m_lat);
}

/* Asks the map worker for the streets around the camera's target: the
   centre snapped to a quarter of the picture, so following the board does
   not ask for a new picture every frame. */
static void ground_request(const wd_stats_t *st)
{
    if (!st->origin || !s_tex) return;
    const float want_mpp = c_dist * 3.0f / TEX;   /* fine near the camera; the far rows go to fog past it */
    const double lat_t = st->lat0 - c_tz / st->m_lat;
    const double cl = cos(lat_t * 3.14159265 / 180);
    int z = (int)floor(log2(156543.03 * cl / want_mpp));
    /* never past the deepest zoom the installed maps have (the US cells stop
       at 16): CHASE asked for 18 and never got a picture */
    unsigned lo, hi;
    if (ls_carto_map_limits(&lo, &hi) && hi >= 9) { s_map_lo = lo < 3 ? 3 : lo; s_map_hi = hi; }
    z = z < (int)s_map_lo ? (int)s_map_lo : z > (int)s_map_hi ? (int)s_map_hi : z;
    /* Far out, the downloaded cells are the costly way to draw it: one
       picture over a whole drive opened and decoded a dozen of them at once,
       held the map worker for seconds and starved the board (the screen
       flashed blue). Their national overview draws that view in one go. */
    const unsigned cells_lo = ls_carto_map_cells_lo();
    if (cells_lo > 3 && z < (int)cells_lo + 2) z = (int)cells_lo - 1;
    /* The grid the centre snaps to is fixed per zoom: sized at the drive's
       origin, not at the camera's latitude. That latitude moves every frame
       while the board drives north or south, so a snap sized by it moved too,
       the snapped centre changed in its last bits every frame, the 0.4 s hold
       below never passed, and the picture stayed where the drive had been
       (blank ground while following; only a pause brought the map back). */
    const float mpp = (float)(156543.03 * cos(st->lat0 * 3.14159265 / 180) / (1 << z));
    /* a new picture only once the view has moved a third of this one: the
       worker renders each in a fraction of a second, but not every frame */
    const float snap = TEX * mpp / 3;
    /* centred ahead of the target, where the camera looks: behind it the
       view sees little ground, ahead it sees the most */
    const float ahead = c_pitch >= 85 ? 0 : TEX * mpp * 0.22f;
    const float ax = c_tx + sinf(c_yaw * DEG) * ahead, az = c_tz - cosf(c_yaw * DEG) * ahead;
    const float sx = roundf(ax / snap) * snap, sz = roundf(az / snap) * snap;
    double lat = st->lat0 - sz / st->m_lat, lon = st->lon0 + sx / st->m_lon;
    unsigned uz = (unsigned)z;
    /* While the camera glides (a zoom, FIT ALL, a turn) the wanted picture
       changes every frame: asking for each one kept the worker rendering
       pictures nobody would see. Ask only once the want has held still for
       0.4 s; until then keep the picture already asked for. */
    {
        static double c_lat, c_lon, r_lat, r_lon;
        static unsigned c_z, r_z;
        static uint32_t c_since;
        static bool r_have;
        const uint32_t real = (uint32_t)(esp_timer_get_time() / 1000);
        if (lat != c_lat || lon != c_lon || uz != c_z) { c_lat = lat; c_lon = lon; c_z = uz; c_since = real; }
        if (!r_have || !s_tex_have || real - c_since >= 400) { r_lat = c_lat; r_lon = c_lon; r_z = c_z; r_have = true; }
        lat = r_lat; lon = r_lon; uz = r_z;
    }
    /* A worker publication can own the try-lock. Submit again next frame if
       the style setter skipped this one. An identical style leaves the request intact. */
    ls_carto_map_pixel_style(s_light ? MAP_LIGHT : MAP_STYLE, 35);
    double plat = lat, plon = lon;
    unsigned pz = uz;
    if (ls_carto_map_prepare(&plat, &plon, &pz)) uz = pz;
    double flat, flon;
    unsigned fz;
    const uint32_t was = s_tex_serial;
    if (ls_carto_map_pixels(lat, lon, uz, TEX, TEX, LAB_COLS, LAB_ROWS, true, s_tex, &s_tex_serial, &flat, &flon, &fz)) {
        if (s_tex_serial != was) {
            s_tex_have = ls_carto_map_picture_has_tiles();
            s_tex_empty = !s_tex_have;
            s_tex_lat = flat; s_tex_lon = flon;
            s_tex_mpp = (float)(156543.03 * cos(flat * 3.14159265 / 180) / (1 << fz));
        }
    }
    /* the names that go with this picture */
    if (s_tex_have && s_lab_serial != s_tex_serial) {
        /* A regional name can be at the end of the worker's list. Keep the
           whole list and convert the anchors in place to texture pixels. */
        s_nlab = (int)ls_carto_map_labels_held(s_lab, LS_CARTO_LABEL_MAX, LAB_COLS, LAB_ROWS);
        for (int i = 0; i < s_nlab; i++) {
            ls_carto_label *l = &s_lab[i];
            l->x = (int16_t)(l->x * 4 + (int)strlen(l->text) * 2);
            l->y = (int16_t)(l->y * 8 + 4);
            l->text[27] = 0;
        }
        s_lab_serial = s_tex_serial;
    }
}

/* Row by row: where each row meets the ground, walked across in a line. */
static void ground_draw(void)
{
    const uint16_t sky_top = s_light ? rgb(120, 160, 205) : rgb(2, 4, 10), sky_low = s_light ? rgb(214, 226, 238) : rgb(12, 26, 48),
                   fog = s_light ? rgb(226, 228, 226) : rgb(8, 14, 24);
    const uint16_t grid_line = s_light ? rgb(170, 175, 182) : rgb(24, 44, 76), grid_fill = s_light ? rgb(230, 228, 222) : rgb(6, 10, 16);
    float tex_x0 = 0, tex_z0 = 0;
    if (s_tex_have) local_of(s_tex_lat, s_tex_lon, &tex_x0, &tex_z0);
    const float inv = s_tex_have && s_tex_mpp > 0 ? 1.0f / s_tex_mpp : 0;
    const float far = c_dist * 4.5f;
    for (int y = 0; y < s_ph; y++) {
        uint16_t *row = s_img + (size_t)y * s_pw;
        const float vs = (c_cy - y) / c_F;
        const v3 base = vadd(c_f, vmul(c_u, vs));     /* ray at u_s = 0 */
        if (base.y >= -0.004f) {
            const uint16_t c = mix(sky_top, sky_low, (int)(255 * fminf(1, (float)y / (c_cy > 1 ? c_cy : 1))));
            for (int x = 0; x < s_pw; x++) row[x] = c;
            continue;
        }
        const float t = -c_pos.y / base.y;          /* distance along the ray to the ground */
        const v3 g0 = vadd(c_pos, vmul(base, t));
        /* across the row: G = g0 + us * t * r, us = (x - cx) / F */
        const float kx = t * c_r.x / c_F, kz = t * c_r.z / c_F;
        float gx = g0.x - c_cx * kx, gz = g0.z - c_cx * kz;
        const int fade = (int)(255 * fminf(1, fmaxf(0, (t - far * 0.45f) / (far * 0.55f))));
        if (fade >= 255) { for (int x = 0; x < s_pw; x++) row[x] = fog; continue; }   /* all fog: nothing to look up */
        if (inv > 0) {
            /* The texel steps linearly across a row: 16.16 fixed point, one add
               a pixel, where two float multiplies and two floors were half of a
               following frame. (An arithmetic shift floors, as floorf did.) */
            int64_t u = (int64_t)floorf(((gx - tex_x0) * inv + TEX / 2) * 65536.0f);
            int64_t v = (int64_t)floorf(((gz - tex_z0) * inv + TEX / 2) * 65536.0f);
            const int64_t du = (int64_t)(kx * inv * 65536.0f), dv = (int64_t)(kz * inv * 65536.0f);
            for (int x = 0; x < s_pw; x++, u += du, v += dv) {
                const int tx = (int)(u >> 16), tz = (int)(v >> 16);
                const uint16_t c = (unsigned)tx < TEX && (unsigned)tz < TEX ? s_tex[tz * TEX + tx] : fog;
                row[x] = fade ? mix(c, fog, fade) : c;
            }
            continue;
        }
        /* no map here: a 100 m grid on the ground */
        const float frac = 65536.0f / 100.0f;
        const unsigned edge = (unsigned)fminf(32768, t / c_F * 1.5f * frac);
        uint32_t u = (uint32_t)(int64_t)floorf(gx * frac), v = (uint32_t)(int64_t)floorf(gz * frac);
        const uint32_t du = (uint32_t)(int32_t)lroundf(kx * frac), dv = (uint32_t)(int32_t)lroundf(kz * frac);
        const uint16_t filled = fade ? mix(grid_fill, fog, fade) : grid_fill;
        const uint16_t marked = fade ? mix(grid_line, fog, fade) : grid_line;
        for (int x = 0; x < s_pw; x++, u += du, v += dv) {
            const unsigned mx = u & 65535u, mz = v & 65535u;
            row[x] = mx < edge || mx > 65535u - edge || mz < edge || mz > 65535u - edge ? marked : filled;
        }
    }
}

/* ------------------------------------------------------------ the drive */

static bool shown(const wd_dev_t *e)
{
    switch (s_show) {
    case SH_WIFI: return e->kind == WD_WIFI;
    case SH_OPEN: return e->kind == WD_WIFI && wd_sec_class(e->auth) == WD_SEC_OPEN;
    case SH_BT: return e->kind == WD_BLE;
    case SH_OTHER: return e->kind == WD_CELL || e->kind == WD_DRONE;
    case SH_RADIO: return e->kind == WD_RF || e->kind == WD_AIR || e->kind == WD_LORA;
    case SH_TARGET: return (e->tags & ALERT_TAGS) != 0;
    default: return true;
    }
}

/* Finds a minute around each moment of the drive, from when each device was
   first heard, in 15 s bins. */
#define BINS 1024
static EXT_RAM_BSS_ATTR uint16_t s_bins[BINS];
static uint32_t s_bin_ms;

static void rate_bins(const wd_stats_t *st)
{
    const uint32_t span = (st->running ? st->scan_ms : st->stop_ms) - st->start_ms;
    uint32_t bin_ms = 15000;
    while (span / bin_ms >= BINS) bin_ms *= 2;
    static uint32_t serial;
    if (serial == s_scene_serial && s_bin_ms == bin_ms) return;
    serial = s_scene_serial;
    s_bin_ms = bin_ms;
    memset(s_bins, 0, sizeof(s_bins));
    for (int i = 0; i < s_nd; i++) {
        const wd_dev_t *e = scene_dev(i);
        const uint32_t b = (e->first_ms - st->start_ms) / s_bin_ms;
        if (b < BINS && s_bins[b] < 65535) s_bins[b]++;
    }
}

static float rate_at(const wd_stats_t *st, uint32_t ms)
{
    const uint32_t b = (ms - st->start_ms) / s_bin_ms;
    if (b >= BINS) return 0;
    const unsigned n = s_bins[b] + (b ? s_bins[b - 1] : 0) / 2 + (b + 1 < BINS ? s_bins[b + 1] : 0) / 2;
    return n * 60000.0f / (s_bin_ms * 2);
}

/* A replay's whole route, ahead of the playback too: faint, under the
   coloured part already driven. */
static float r_px, r_py;
static bool r_have;
static void ahead_point(double lat, double lon, uint32_t secs, void *ctx)
{
    (void)secs; (void)ctx;
    float x, z, sx, sy;
    local_of(lat, lon, &x, &z);
    if (!project(x, 0.5f, z, &sx, &sy, NULL)) { r_have = false; return; }
    if (r_have) line((int)r_px, (int)r_py, (int)sx, (int)sy, rgb(110, 118, 130), 1);
    r_px = sx; r_py = sy; r_have = true;
}

/* The replay's route in local metres, made once a replay: converting every
   fix of a long drive (double maths, in software on this core) each frame was
   23 ms of a following frame. Made again when the replay or the session's
   origin changes. */
static float *s_rt;                          /* x, z a point */
static int s_rt_n, s_rt_cap;
static char s_rt_name[WD_REPLAY_NAME];
static unsigned s_rt_pts, s_rt_rows;
static double s_rt_lat0, s_rt_lon0;
static void rt_count(double lat, double lon, uint32_t secs, void *ctx) { (void)lat; (void)lon; (void)secs; (*(int *)ctx)++; }
static void rt_point(double lat, double lon, uint32_t secs, void *ctx)
{
    (void)secs; (void)ctx;
    if (s_rt_n < s_rt_cap) { local_of(lat, lon, &s_rt[2 * s_rt_n], &s_rt[2 * s_rt_n + 1]); s_rt_n++; }
}
static void rt_free(void) { V3_FREE(s_rt); s_rt = NULL; s_rt_n = s_rt_cap = 0; s_rt_name[0] = 0; }
static bool rt_ready(const wd_stats_t *st)
{
    wd_replay_info_t ri;
    wd_replay_info(&ri);
    if (s_rt && ri.points == s_rt_pts && ri.rows == s_rt_rows && !strcmp(ri.name, s_rt_name) &&
        st->lat0 == s_rt_lat0 && st->lon0 == s_rt_lon0)
        return true;
    rt_free();
    int n = 0;
    wd_replay_track(rt_count, &n);
    if (n <= 0) return false;
    s_rt = V3_ALLOC((size_t)n * 2 * sizeof(float));
    if (!s_rt) return false;
    s_rt_cap = n;
    wd_replay_track(rt_point, NULL);
    snprintf(s_rt_name, sizeof(s_rt_name), "%s", ri.name);
    s_rt_pts = ri.points; s_rt_rows = ri.rows;
    s_rt_lat0 = st->lat0; s_rt_lon0 = st->lon0;
    return true;
}

static void route_draw(const wd_stats_t *st)
{
    if (wd_replay_on()) {
        r_have = false;
        if (rt_ready(st)) {
            const uint16_t ink = rgb(110, 118, 130);
            for (int i = 0; i < s_rt_n; i++) {
                float sx, sy;
                if (!project(s_rt[2 * i], 0.5f, s_rt[2 * i + 1], &sx, &sy, NULL)) { r_have = false; continue; }
                if (r_have) line((int)r_px, (int)r_py, (int)sx, (int)sy, ink, 1);
                r_px = sx; r_py = sy; r_have = true;
            }
        } else wd_replay_track(ahead_point, NULL);
    } else if (s_rt) rt_free();
    const int nt = s_nt;
    /* wider far out, with a dark edge, so the drive reads over any map */
    const int w = c_dist > 1400 ? 3 : 2;
    const uint16_t edge = rgb(0, 0, 0);
    float px0 = 0, py0 = 0;
    bool have = false;
    for (int pass = 0; pass < 2; pass++) {
        have = false;
        for (int i = 0; i < nt; i++) {
            const wd_pt_t *p = scene_pt(i);
            float sx, sy, d;
            if (!project(p->x, 0.5f, p->z, &sx, &sy, &d)) { have = false; continue; }
            if (have) {
                if (pass == 0) line((int)px0 - 1, (int)py0 - 1, (int)sx - 1, (int)sy - 1, edge, w + 2);
                else line((int)px0, (int)py0, (int)sx, (int)sy, rate_rgb(rate_at(st, p->ms)), d < c_dist * 1.2f ? w : w - 1);
            }
            px0 = sx; py0 = sy; have = true;
        }
    }
}

typedef struct { float d; uint16_t i, slot; } order_t;
static EXT_RAM_BSS_ATTR order_t s_order[MAX_SIGNS];
static int by_far(const void *a, const void *b)
{
    const float x = ((const order_t *)a)->d, y = ((const order_t *)b)->d;
    return x > y ? -1 : x < y;
}

/* Far out a sign per find is a hedge: they are counted in squares of ground
   instead, one patch per square as wide as its count asks, in the colour of
   what most of it is, a target's red rim round it, its count in it; a tap
   says in words what stands there. */
#define AGG_N 24
typedef struct { float x, z; uint16_t n, k[WD_KINDS], open, alert; } agg_t;
/* Close in, one piece of ground carries one sign, its loudest find's; the
   others there are studs at the kerb. */
typedef struct { uint32_t key; uint16_t i; int16_t rank; } patch_t;
#define PATCH_N 1024
static EXT_RAM_BSS_ATTR union { agg_t agg[AGG_N * AGG_N]; patch_t patch[PATCH_N]; } s_ground;
typedef struct { float x, z; int16_t sx, sy; uint16_t n; uint8_t kind; } agg_lab_t;
#define AGG_LABELS 40
static EXT_RAM_BSS_ATTR agg_lab_t s_agg_lab[AGG_LABELS];
static int s_nagg_lab;
static bool s_agg_on;
/* The patch a tap picked, by a place in it, and what stands there in words. */
static bool s_patch;
static float s_patch_x, s_patch_z;
static EXT_RAM_BSS_ATTR char s_patch_text[72];

static void patches_draw(void)
{
    agg_t *const s_agg = s_ground.agg;
    memset(&s_ground, 0, sizeof(s_ground));
    /* squares pinned to the ground, their size a power of two metres, so a
       pan or a small zoom does not regroup the networks (patches kept changing
       colour and size while panning) */
    const float cell = exp2f(roundf(log2f(c_dist / 9.0f)));
    const float x0 = (floorf(c_tx / cell) - AGG_N / 2) * cell, z0 = (floorf(c_tz / cell) - AGG_N / 2) * cell;
    const int n = s_nd;
    for (int i = 0; i < n; i++) {
        const wd_dev_t *e = scene_dev(i);
        if (!(e->flags & WD_F_PLACED) || !shown(e)) continue;
        const int gx = (int)floorf((e->x - x0) / cell), gz = (int)floorf((e->z - z0) / cell);
        if (gx < 0 || gz < 0 || gx >= AGG_N || gz >= AGG_N) continue;
        agg_t *a = &s_agg[gz * AGG_N + gx];
        a->x += e->x; a->z += e->z;
        a->n++;
        if (e->kind < WD_KINDS) a->k[e->kind]++;
        if (e->tags & ALERT_TAGS) a->alert++;
        if (e->kind == WD_WIFI && wd_sec_class(e->auth) == WD_SEC_OPEN) a->open++;
    }
    /* far to near: rows away from the camera first */
    order_t *o = s_order;
    int m = 0;
    for (int i = 0; i < AGG_N * AGG_N; i++) {
        agg_t *a = &s_agg[i];
        if (!a->n) continue;
        a->x /= a->n; a->z /= a->n;
        const v3 d = { a->x - c_pos.x, -c_pos.y, a->z - c_pos.z };
        const float zc = vdot(d, c_f);
        if (zc < 1) continue;
        o[m++] = (order_t){ zc, (uint16_t)i, 0 };
    }
    qsort(o, (size_t)m, sizeof(o[0]), by_far);
    s_nagg_lab = 0;
    s_patch_text[0] = 0;
    const int pick = s_patch ? (int)floorf((s_patch_z - z0) / cell) * AGG_N + (int)floorf((s_patch_x - x0) / cell) : -1;
    const float slant = sinf(c_pitch * DEG);
    for (int k = 0; k < m; k++) {
        const agg_t *a = &s_agg[o[k].i];
        /* a fixed scale, not the biggest one in view: a patch keeps its size
           whatever else comes into the picture (its whole square at 60 finds) */
        float bx, by;
        if (!project(a->x, 0, a->z, &bx, &by, NULL)) continue;
        int best = 0;
        for (int j = 1; j < WD_KINDS; j++) if (a->k[j] > a->k[best]) best = j;
        const uint16_t c = best == WD_WIFI && a->open * 3 > a->n ? kind_rgb(WD_WIFI, WD_SEC_OPEN) : kind_rgb(best, WD_SEC_WPA2);
        const int rx = (int)fmaxf(2, cell * 0.5f * fminf(1, sqrtf(a->n / 60.0f)) * c_F / o[k].d), ry = (int)fmaxf(1, rx * slant);
        const uint16_t rim = o[k].i == pick ? rgb(255, 255, 255) : a->alert ? rgb(255, 40, 40) : c;
        for (int j = -ry; j <= ry; j++) {
            const int half = (int)(rx * sqrtf(1 - (float)(j * j) / (float)(ry * ry + 1)));
            for (int i = -half; i <= half; i++) {
                const int x = (int)bx + i, y = (int)by + j;
                if ((unsigned)x < (unsigned)s_pw && (unsigned)y < (unsigned)s_ph)
                    s_img[y * s_pw + x] = i == -half || i == half || j == -ry || j == ry ? rim : mix(c, s_img[y * s_pw + x], 110);
            }
        }
        if (o[k].i == pick) {
            /* targets first, then the kinds, as many whole ones as the view is wide */
            for (int j = -1; j < WD_KINDS; j++) {
                char one[32] = "";
                if (j < 0) { if (a->alert) snprintf(one, sizeof(one), " %u TARGET%s ", a->alert, a->alert == 1 ? "" : "S"); }
                else if (a->k[j]) snprintf(one, sizeof(one), j == WD_WIFI && a->open ? " %u %s (%u OPEN) " : " %u %s ", a->k[j], wd_kind_short(j), a->open);
                if (strlen(s_patch_text) + strlen(one) < sizeof(s_patch_text) && (int)(strlen(s_patch_text) + strlen(one)) <= s_view.w)
                    strcat(s_patch_text, one);
            }
        }
        /* its count, where there is room for one */
        if (s_nagg_lab < AGG_LABELS && 2 * rx > (a->n > 99 ? 3 : 2) * PX_X && 2 * ry > PX_Y)
            s_agg_lab[s_nagg_lab++] = (agg_lab_t){ a->x, a->z, (int16_t)bx, (int16_t)by, a->n, (uint8_t)best };
    }
    st_dots = (unsigned)m;
}

/* A sign's plate, by what it is: Wi-Fi a square with its arcs, Bluetooth a
   diamond with its rune, a cell a triangle, a drone a cross; r pixels from
   the centre. The picture on it only where there is room to read it. */
static void on_plate(int x, int y, const uint8_t rows[7], uint16_t ink)
{
    for (int j = 0; j < 7; j++) for (int i = 0; i < 7; i++) if (rows[j] & (0x40 >> i)) px(x - 3 + i, y - 3 + j, ink);
}
static void head(int x, int y, int kind, int r, uint16_t c, uint16_t rim)
{
    switch (kind) {
    case WD_BLE:
        for (int j = -r - 1; j <= r + 1; j++) for (int i = -r - 1; i <= r + 1; i++) {
            const int d = abs(i) + abs(j);
            if (d <= r + 1) px(x + i, y + j, d == r + 1 ? rim : c);
        }
        if (r >= 5) on_plate(x, y, (const uint8_t[7]){ 0x08, 0x0C, 0x2A, 0x1C, 0x2A, 0x0C, 0x08 }, rgb(30, 0, 40));
        break;
    case WD_CELL:
        for (int j = 0; j <= r * 2; j++) for (int i = -j / 2; i <= j / 2; i++)
            px(x + i, y - r + j, j == r * 2 || i == -j / 2 || i == j / 2 ? rim : c);
        break;
    case WD_DRONE:
        for (int k = -r - 1; k <= r + 1; k++) { box(x + k, y + k, 0, c); box(x + k, y - k, 0, c); px(x + k, y + k + 1, rim); }
        break;
    case WD_RF:                     /* a ring: a tyre's sensor, a remote */
        for (int j = -r - 1; j <= r + 1; j++) for (int i = -r - 1; i <= r + 1; i++) {
            const int d2 = i * i + j * j, o = (r + 1) * (r + 1), n = (r - 1) * (r - 1);
            if (d2 <= o) px(x + i, y + j, d2 > r * r || (d2 < n && d2 > 1) ? rim : c);
        }
        break;
    case WD_AIR:                    /* wings and a body */
        for (int k = -r - 1; k <= r + 1; k++) { px(x + k, y, c); px(x + k, y + 1, rim); }
        for (int k = -r; k <= r; k++) { px(x, y + k, c); px(x + 1, y + k, rim); }
        for (int k = -r / 2; k <= r / 2; k++) px(x + k, y + r, c);
        break;
    case WD_LORA:                   /* a mast with two bars */
        for (int k = -r - 1; k <= r + 1; k++) { px(x, y + k, c); px(x + 1, y + k, rim); }
        for (int k = -r; k <= r; k++) { px(x + k, y - r, c); px(x + k / 2, y, c); }
        break;
    default:
        for (int j = -r - 1; j <= r + 1; j++) for (int i = -r - 1; i <= r + 1; i++)
            px(x + i, y + j, abs(i) == r + 1 || abs(j) == r + 1 ? rim : c);
        if (r >= 4) on_plate(x, y, (const uint8_t[7]){ 0x3E, 0x41, 0x1C, 0x22, 0x08, 0x08, 0x00 }, rgb(0, 20, 30));
    }
}

/* Names beside the loudest signs, loudest first: what it is, its name, its
   signal. A find without a name gets none, unless it is a target. */
#define TAGS 8
typedef struct { int16_t sx, sy, rank; uint8_t kind, sec, r; char text[22]; } tag_t;
static EXT_RAM_BSS_ATTR tag_t s_tag[TAGS];
static int s_ntag;

/* Where each sign stands. A find belongs where it was heard loudest, so while
   the car closes on it every louder reading moves it to the car: drawn there
   at once, the signs near the car hopped forward with it and new ones popped
   up whole. The drawn place glides to the heard one (about a third of a
   second) and a new sign grows out of the ground (half a second). Only the
   drawing moves; the drive's data is unchanged.
   `kerb` is the way to the kerb there, 256 steps a turn: the right-hand one,
   seen the way the car drove. Which side of the road the find is on, one pass
   does not tell, so none is shown on the left. */
typedef struct { float x, z; uint32_t key, born : 24, kerb : 8; } disp_t;
static EXT_RAM_BSS_ATTR disp_t s_disp[MAX_SIGNS];
static uint32_t s_disp_session, s_disp_real;
static float s_disp_k;

static void disp_frame(void)
{
    const uint32_t real = (uint32_t)(esp_timer_get_time() / 1000);
    const uint32_t session = s_drive.start_ms;
    if (session != s_disp_session) { memset(s_disp, 0, sizeof(s_disp)); s_disp_session = session; }
    const float dt = s_disp_real ? (float)(real - s_disp_real) / 1000.0f : 1.0f;
    s_disp_real = real;
    s_disp_k = dt >= 1.0f ? 1.0f : 1.0f - expf(-dt / 0.12f);
}
/* The way to the right-hand kerb where `e` stands, from the piece of the
   drive nearest to it while it was heard. */
static uint8_t kerb_of(const wd_dev_t *e)
{
    const int n = s_nt;
    if (n < 2) return 0;
    int lo = 0, hi = n - 1;
    while (lo < hi) { const int mid = (lo + hi) / 2; if (scene_pt(mid)->ms < e->first_ms) lo = mid + 1; else hi = mid; }
    int at = lo;
    float best = 1e30f;
    for (int i = lo ? lo - 1 : 0; i < n && i < lo + 32; i++) {
        const wd_pt_t *p = scene_pt(i);
        const float d = (p->x - e->x) * (p->x - e->x) + (p->z - e->z) * (p->z - e->z);
        if (d < best) { best = d; at = i; }
        if (p->ms > e->last_ms) break;
    }
    const wd_pt_t *a = scene_pt(at ? at - 1 : 0), *b = scene_pt(at + 1 < n ? at + 1 : n - 1);
    return (uint8_t)lroundf(atan2f(b->x - a->x, -(b->z - a->z)) * (128 / 3.14159265f));
}
static void disp_step(int i, const wd_dev_t *e)
{
    disp_t *d = &s_disp[i];
    const uint32_t key = ((uint32_t)e->addr[2] << 24 | (uint32_t)e->addr[3] << 16 | (uint32_t)e->addr[4] << 8 | e->addr[5]) | 1u;
    const float dx = e->x - d->x, dz = e->z - d->z, far = dx * dx + dz * dz;
    if (d->key != key) { *d = (disp_t){ e->x, e->z, key, s_disp_real & 0xFFFFFF, kerb_of(e) }; return; }
    if (far < 0.01f) return;
    if (far > 4) d->kerb = kerb_of(e);
    if (far > 4.0e6f) { d->x = e->x; d->z = e->z; }         /* over 2 km: a seek, not a glide */
    else { d->x += dx * s_disp_k; d->z += dz * s_disp_k; }
}
/* Its foot on the ground: at the kerb, up to six metres along it by its
   address so a dozen heard at one stop do not stand inside each other. What
   says its own place (an aircraft, a drone) or is a node far off stands on it. */
static void foot(int i, const wd_dev_t *e, float *x, float *z)
{
    *x = s_disp[i].x; *z = s_disp[i].z;
    if (e->kind == WD_AIR || e->kind == WD_DRONE || e->kind == WD_LORA) return;
    const uint32_t h = (uint32_t)(e->addr[5] | e->addr[4] << 8 | e->addr[3] << 16) * 2654435761u;
    const float a = s_disp[i].kerb * (3.14159265f / 128), side = fmaxf(7, 7 * c_dist / c_F), on = (float)(h >> 28) * 0.8f - 6;
    *x += cosf(a) * side + sinf(a) * on;
    *z += sinf(a) * side - cosf(a) * on;
}
static float disp_grow(int i)
{
    const uint32_t age = (s_disp_real - s_disp[i].born) & 0xFFFFFF;
    return age < 500 ? 0.15f + 0.85f * (float)age / 500.0f : 1.0f;
}

/* ------------------------------------------------------------ SHOW ATLAS */

/* Everything the atlas holds instead of this drive's networks: each place
   cell ever driven laid on the ground, tinted by how many runs went through
   it, and every device in the atlas a mark where it was heard best (a short
   stem when it was heard on more than one drive). The places come in
   lat/lon; they are turned into session metres once (doubles are slow here)
   and kept until the session's origin, the cells or the devices change. The
   devices are read off the card by the worker (wd_atlas_pins), so they join
   a second or two after the cells. */
typedef struct { float x, z; int32_t src; uint8_t kind, drives; } apin_t;
typedef struct { float x0, z0, x1, z1; uint16_t visits; } acel_t;
static apin_t *s_ap;
static acel_t *s_ac;
static int s_nap, s_nac;
static const void *s_ap_src;
static int s_ap_srcn;
static uint32_t s_ac_key;
static double s_a_lat0, s_a_lon0;          /* the origin both were made at */
static bool s_fit_atlas;                    /* frame it once both are in */
static float a_lx = 1e30f, a_hx = -1e30f, a_lz = 1e30f, a_hz = -1e30f;

static void atlas_free(void)
{
    V3_FREE(s_ap); s_ap = NULL; s_nap = 0; s_ap_src = NULL; s_ap_srcn = 0;
    V3_FREE(s_ac); s_ac = NULL; s_nac = 0; s_ac_key = 0;
    s_nahits = 0; s_asel = -1;
}

typedef struct { int n; int32_t x0, x1, y0, y1; } a_ext_t;
static void ac_count(int32_t cx, int32_t cy, uint16_t visits, uint8_t mask, void *v)
{
    (void)visits; (void)mask;
    a_ext_t *e = v;
    if (!e->n++) { e->x0 = e->x1 = cx; e->y0 = e->y1 = cy; return; }
    if (cx < e->x0) e->x0 = cx;
    if (cx > e->x1) e->x1 = cx;
    if (cy < e->y0) e->y0 = cy;
    if (cy > e->y1) e->y1 = cy;
}
static void ac_put(int32_t cx, int32_t cy, uint16_t visits, uint8_t mask, void *v)
{
    (void)mask; (void)v;
    if (!s_ac) return;
    acel_t *c = &s_ac[s_nac++];
    wd_local(cy / WD_ATLAS_CELL_DEG, cx / WD_ATLAS_CELL_DEG, &c->x0, &c->z0);
    wd_local((cy + 1) / WD_ATLAS_CELL_DEG, (cx + 1) / WD_ATLAS_CELL_DEG, &c->x1, &c->z1);
    c->visits = visits;
    a_lx = fminf(a_lx, fminf(c->x0, c->x1)); a_hx = fmaxf(a_hx, fmaxf(c->x0, c->x1));
    a_lz = fminf(a_lz, fminf(c->z0, c->z1)); a_hz = fmaxf(a_hz, fmaxf(c->z0, c->z1));
}

/* Under wd_lock. */
static void atlas_ready(void)
{
    const wd_atlas_pin_t *pin;
    double ext[4];
    const int np = wd_atlas_pins(&pin, ext);
    if (np == 0) { wd_atlas_pins_want(); (void)wd_feed_spawn(); }    /* SHOW reached ATLAS: read them */
    const uint32_t key = wd_atlas_cell_count();
    a_ext_t e = { 0, 0, 0, 0, 0 };
    if (key != s_ac_key || !wd_stats()->origin) wd_atlas_cells_each(ac_count, &e);
    /* nothing has given the session a place: the middle of the atlas */
    if (!wd_stats()->origin) {
        if (np > 0) wd_view_origin((ext[0] + ext[1]) / 2, (ext[2] + ext[3]) / 2);
        else if (e.n) wd_view_origin((e.y0 + e.y1 + 1) / (2 * WD_ATLAS_CELL_DEG), (e.x0 + e.x1 + 1) / (2 * WD_ATLAS_CELL_DEG));
        else return;
    }
    const wd_stats_t *st = wd_stats();
    const bool moved = st->lat0 != s_a_lat0 || st->lon0 != s_a_lon0;
    if (moved) { s_a_lat0 = st->lat0; s_a_lon0 = st->lon0; s_ac_key = 0; s_ap_src = NULL; }
    if (key && key != s_ac_key) {
        if (!e.n) wd_atlas_cells_each(ac_count, &e);
        V3_FREE(s_ac);
        s_ac = e.n ? V3_ALLOC(sizeof(acel_t) * (size_t)e.n) : NULL;
        s_nac = 0;
        a_lx = a_lz = 1e30f; a_hx = a_hz = -1e30f;
        if (s_ac) wd_atlas_cells_each(ac_put, NULL);
        s_ac_key = key;
        s_sig = 0;
    }
    if (np > 0 && (pin != s_ap_src || np != s_ap_srcn)) {
        V3_FREE(s_ap);
        s_ap = V3_ALLOC(sizeof(apin_t) * (size_t)np);
        s_nap = 0;
        s_ap_src = pin; s_ap_srcn = np;
        s_sig = 0;
    }
    /* Placed a few thousand a frame: 14,684 at once (LR atlas) held one
       frame for 58-126 ms under the lock. They join over a few frames. */
    if (s_ap && np > 0 && pin == s_ap_src && s_nap < np) {
        const int64_t until = esp_timer_get_time() + 6000;
        while (s_nap < np) {
            const int i = s_nap;
            apin_t *a = &s_ap[i];
            wd_local(pin[i].lat * 1e-7, pin[i].lon * 1e-7, &a->x, &a->z);
            a->kind = pin[i].kind; a->drives = pin[i].drives; a->src = i;
            s_nap++;
            if (!(s_nap & 255) && esp_timer_get_time() > until) break;
        }
        s_sig = 0;
    }
}

/* runs through a place: 1 deep blue, 2 cyan, 3-4 green, 5-8 yellow, 9+ red */
static uint16_t runs_rgb(int v)
{
    return v >= 9 ? rgb(255, 80, 60) : v >= 5 ? rgb(240, 210, 50) : v >= 3 ? rgb(60, 220, 110) : v >= 2 ? rgb(40, 200, 230) : rgb(50, 90, 200);
}

/* Each cell's square on the ground, filled with its colour over the map
   (a third of it, so the streets read through). */
static void atlas_cells_draw(void)
{
    const float far = c_dist * 4.5f;
    for (int i = 0; i < s_nac; i++) {
        const acel_t *c = &s_ac[i];
        float sx[4], sy[4], d;
        const float cx[4] = { c->x0, c->x1, c->x1, c->x0 }, cz[4] = { c->z0, c->z0, c->z1, c->z1 };
        bool ok = true;
        for (int k = 0; k < 4 && ok; k++) ok = project(cx[k], 0, cz[k], &sx[k], &sy[k], &d) && d < far;
        if (!ok) continue;
        float lx = sx[0], hx = sx[0], ly = sy[0], hy = sy[0];
        for (int k = 1; k < 4; k++) { lx = fminf(lx, sx[k]); hx = fmaxf(hx, sx[k]); ly = fminf(ly, sy[k]); hy = fmaxf(hy, sy[k]); }
        if (hx < 0 || hy < 0 || lx >= s_pw || ly >= s_ph) continue;
        const uint16_t col = runs_rgb(c->visits);
        /* a cell is ~170 m: at FIT ALL it is under a pixel, and one pixel
           under the route line read as no atlas at all (LR/SX 11-27) */
        if (hx - lx < 3 && hy - ly < 3) { box((int)((lx + hx) / 2), (int)((ly + hy) / 2), 1, col); continue; }
        /* the screen quad is convex: inside when on the same side of all four edges */
        const float sgn = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]) >= 0 ? 1.0f : -1.0f;
        const int y0 = (int)fmaxf(0, ly), y1 = (int)fminf(s_ph - 1, hy), x0 = (int)fmaxf(0, lx), x1 = (int)fminf(s_pw - 1, hx);
        for (int y = y0; y <= y1; y++) {
            uint16_t *row = s_img + (size_t)y * s_pw;
            for (int x = x0; x <= x1; x++) {
                bool in = true;
                for (int k = 0; k < 4 && in; k++) {
                    const int j = (k + 1) & 3;
                    in = sgn * ((sx[j] - sx[k]) * (y - sy[k]) - (sy[j] - sy[k]) * (x - sx[k])) >= 0;
                }
                if (in) row[x] = mix(row[x], col, 90);
            }
        }
    }
}

static void atlas_pins_draw(void)
{
    const bool far = c_dist > 1400;
    const uint16_t black = rgb(0, 0, 0);
    const float stem = c_dist * 0.05f;
    int m = 0;
    s_nahits = 0;
    int sel_x = -1, sel_y = -1;
    for (int i = 0; i < s_nap; i++) {
        const apin_t *a = &s_ap[i];
        float bx, by;
        if (!project(a->x, 0, a->z, &bx, &by, NULL) || bx < 0 || by < 0 || bx >= s_pw || by >= s_ph) continue;
        const uint16_t c = kind_rgb(a->kind, WD_SEC_WPA2);
        const bool reg = a->drives >= 2;
        m++;
        if (s_nahits < ATLAS_HITS) s_ahits[s_nahits++] = (ahit_t){ (int16_t)bx, (int16_t)by, a->src };
        if (a->src == s_asel) { sel_x = (int)bx; sel_y = (int)by; }
        /* far away a dimmed single pixel vanished on the panel: a 2 px dot,
           3x3 bright for a device heard on more than one drive */
        if (far) {
            if (reg) box((int)bx, (int)by, 1, c);
            else { const uint16_t d = mix(c, black, 50); px((int)bx, (int)by, d); px((int)bx + 1, (int)by, d); px((int)bx, (int)by + 1, d); px((int)bx + 1, (int)by + 1, d); }
            continue;
        }
        if (!reg) { box((int)bx, (int)by, 1, mix(c, black, 60)); continue; }
        float tx, ty;
        if (!project(a->x, stem * (0.4f + 0.6f * fminf(1, a->drives / 8.0f)), a->z, &tx, &ty, NULL)) continue;
        line((int)bx, (int)by, (int)tx, (int)ty, mix(c, black, 80), 1);
        box((int)tx, (int)ty, 1, c);
    }
    /* the tapped one: a white ring round it, on top of the rest */
    if (sel_x >= 0) {
        const uint16_t w = rgb(255, 255, 255);
        for (int k = -4; k <= 4; k++) { px(sel_x + k, sel_y - 4, w); px(sel_x + k, sel_y + 4, w); px(sel_x - 4, sel_y + k, w); px(sel_x + 4, sel_y + k, w); }
    }
    st_dots = (unsigned)m;
}

static int cmp_float(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

/* The atlas in view, from above at a slant, north up. An atlas is often
   places far apart (home, a trip 1700 km away: SX 11-27): their box put the
   camera at its zoom limit over the empty middle with nothing on screen. So
   frame the main cluster: around the median cell, every cell within reach. */
static void atlas_fit(void)
{
    if (a_lx > a_hx) return;
    float lx = a_lx, hx = a_hx, lz = a_lz, hz = a_hz;
    float *t = s_nac > 0 ? V3_ALLOC(sizeof(float) * (size_t)s_nac * 2) : NULL;
    if (t) {
        float *zs = t + s_nac;
        for (int i = 0; i < s_nac; i++) { t[i] = (s_ac[i].x0 + s_ac[i].x1) / 2; zs[i] = (s_ac[i].z0 + s_ac[i].z1) / 2; }
        qsort(t, (size_t)s_nac, sizeof(float), cmp_float);
        qsort(zs, (size_t)s_nac, sizeof(float), cmp_float);
        const float mx = t[s_nac / 2], mz = zs[s_nac / 2], reach = MAX_DIST * 0.5f;
        lx = lz = 1e30f; hx = hz = -1e30f;
        for (int i = 0; i < s_nac; i++) {
            const acel_t *c = &s_ac[i];
            const float cx = (c->x0 + c->x1) / 2, cz = (c->z0 + c->z1) / 2;
            if (fabsf(cx - mx) > reach || fabsf(cz - mz) > reach) continue;
            lx = fminf(lx, fminf(c->x0, c->x1)); hx = fmaxf(hx, fmaxf(c->x0, c->x1));
            lz = fminf(lz, fminf(c->z0, c->z1)); hz = fmaxf(hz, fmaxf(c->z0, c->z1));
        }
        V3_FREE(t);
        if (lx > hx) { lx = a_lx; hx = a_hx; lz = a_lz; hz = a_hz; }
    }
    const float span = fmaxf(fmaxf((hx - lx) * 1.15f, (hz - lz) * 1.25f), 400.0f);
    c_follow = false; g_pan = true;
    g_tx = (lx + hx) / 2; g_tz = (lz + hz) / 2;
    g_yaw = c_yaw + wrap180(0 - c_yaw);
    g_pitch = 55;
    g_dist = fminf(MAX_DIST, span);
}

void wd3d_show_atlas(void) { s_show = SH_ATLAS; s_fit_atlas = true; c_follow = false; s_sig = 0; }
bool wd3d_atlas(void) { return s_show == SH_ATLAS; }

static void signs_draw(void)
{
    s_ntag = 0;
    if (s_show == SH_ATLAS) { s_nhits = 0; atlas_pins_draw(); return; }
    if (s_agg_on) { s_nhits = 0; return; }
    disp_frame();
    const int n = s_nd;
    int m = 0;
    for (int i = 0; i < n && i < MAX_SIGNS; i++) {
        const wd_dev_t *e = scene_dev(i);
        if (!(e->flags & WD_F_PLACED) || (!shown(e) && i != s_sel)) continue;
        disp_step(i, e);
        float sx, sy, zc;                               /* its foot is worked out only for what is in view */
        if (!project(s_disp[i].x, 0, s_disp[i].z, &sx, &sy, &zc) || sx < -40 || sx > s_pw + 40 || sy < -10 || sy > s_ph + 70) continue;
        s_order[m++] = (order_t){ zc, (uint16_t)i, 0 };
    }
    /* the nearest few hundred, drawn far to near */
    qsort(s_order, (size_t)m, sizeof(s_order[0]), by_far);
    if (m > DRAWN_SIGNS) {
        memmove(s_order, s_order + (m - DRAWN_SIGNS), DRAWN_SIGNS * sizeof(s_order[0]));
        m = DRAWN_SIGNS;
    }
    /* who gets the sign: the loudest on each piece of ground, a target before
       any other, the picked one always. The pieces are pinned to the ground,
       about a plate wide, so following the car does not swap them. */
    patch_t *const pt = s_ground.patch;
    memset(pt, 0, sizeof(s_ground.patch));
    const float cell = exp2f(ceilf(log2f(13 * c_dist / c_F)));
    for (int k = 0; k < m; k++) {
        const wd_dev_t *e = scene_dev(s_order[k].i);
        const uint32_t key = ((uint32_t)(int32_t)floorf(e->x / cell) << 16 | ((uint32_t)(int32_t)floorf(e->z / cell) & 0xFFFF)) + 1;
        const int rank = e->rssi + ((e->tags & ALERT_TAGS) ? 300 : 0) + (s_order[k].i == s_sel ? 600 : 0);
        uint32_t h = (key * 2654435761u) >> 22;
        while (pt[h].key && pt[h].key != key) h = (h + 1) % PATCH_N;
        if (!pt[h].key || rank > pt[h].rank) pt[h] = (patch_t){ key, s_order[k].i, (int16_t)rank };
        s_order[k].slot = (uint16_t)h;
    }
    s_nhits = 0;
    const uint16_t black = rgb(0, 0, 0), steel = s_light ? rgb(70, 74, 82) : rgb(150, 156, 166);
    for (int k = 0; k < m; k++) {
        const int di = s_order[k].i;
        const wd_dev_t *e = scene_dev(di);
        const float zc = s_order[k].d, scale = c_dist / zc;
        const bool sel = di == s_sel, target = (e->tags & ALERT_TAGS) != 0;
        const int sec = e->kind == WD_WIFI ? wd_sec_class(e->auth) : 0;
        const uint16_t full = sel ? rgb(255, 255, 255) : target ? rgb(255, 40, 40) : kind_rgb(e->kind, sec);
        /* faint ones darker, so the loud ones stand out */
        const uint16_t c = sel || target ? full : mix(full, black, e->rssi >= -65 ? 0 : e->rssi >= -82 ? 50 : 110);
        float x, z, bx, by, tx, ty;
        foot(di, e, &x, &z);
        if (!project(x, 0, z, &bx, &by, NULL)) continue;
        const int fx = (int)bx, fy = (int)by;
        const patch_t *const own_patch = &pt[s_order[k].slot];
        const bool sign = (own_patch->i == di && scale > 0.42f) || target || sel;
        if (!sign || !project(x, (e->kind == WD_AIR ? 0 : 15) * c_dist / c_F * disp_grow(di), z, &tx, &ty, NULL)) {
            box(fx, fy, scale > 0.8f ? 1 : 0, c);          /* a stud at the kerb */
            s_hits[s_nhits++] = (hit_t){ (int16_t)fx, (int16_t)fy, (int16_t)fx, (int16_t)fy, (uint16_t)di };
            continue;
        }
        const int r = (int)fmaxf(2, fminf(7, 4 * scale + 0.5f + (e->rssi >= -60 || target) + sel));
        if ((target && scale > 0.6f) || sel) {              /* a ring on the ground round a target */
            const float R = r * 2.4f, Ry = fmaxf(1, R * sinf(c_pitch * DEG));
            for (int t = 0; t < 40; t++) px(fx + (int)(cosf(t * 0.15708f) * R), fy + (int)(sinf(t * 0.15708f) * Ry), full);
        }
        /* the foot, the post, the plate */
        line(fx - 1, fy, fx + 2, fy, c, 1);
        line(fx - 1, fy - 1, (int)tx - 1, (int)ty, black, 1);
        line(fx + (r > 3 ? 2 : 1), fy - 1, (int)tx + (r > 3 ? 2 : 1), (int)ty, black, 1);
        line(fx, fy, (int)tx, (int)ty, steel, r > 3 ? 2 : 1);
        head((int)tx, (int)ty, e->kind, r, c, sel ? rgb(255, 230, 80) : black);
        s_hits[s_nhits++] = (hit_t){ (int16_t)fx, (int16_t)fy, (int16_t)tx, (int16_t)ty, (uint16_t)di };
        /* its name, if it is among the loudest here */
        char lb[LS_BLE_NAMES_LEN];
        const char *own = WD_DEV_LABEL(e, lb, NULL);       /* its name, else who made it */
        const int rank = own_patch->i == di ? own_patch->rank : e->rssi + 300;
        if ((!own && !target && !sel) || scale < 0.6f || tx < 0 || tx >= s_pw || ty < 0 || ty >= s_ph) continue;
        if (s_ntag == TAGS && s_tag[TAGS - 1].rank >= rank) continue;
        int at = s_ntag < TAGS ? s_ntag++ : TAGS - 1;
        for (; at > 0 && s_tag[at - 1].rank < rank; at--) s_tag[at] = s_tag[at - 1];
        tag_t *t = &s_tag[at];
        *t = (tag_t){ .sx = (int16_t)tx, .sy = (int16_t)ty, .r = (uint8_t)(r > 4 ? r : 4), .rank = (int16_t)rank, .kind = e->kind, .sec = (uint8_t)sec };
        char nm[16];
        if (own) snprintf(nm, sizeof(nm), "%.13s", own);
        else snprintf(nm, sizeof(nm), "%s%02x:%02x", e->kind == WD_WIFI ? "hidden " : "", e->addr[4], e->addr[5]);
        if (target) snprintf(t->text, sizeof(t->text), "! %s %s", wd_tag_word(e->tags & ALERT_TAGS), nm);
        else snprintf(t->text, sizeof(t->text), "%c %s %d", e->kind < WD_KINDS ? "WBCDRAL"[e->kind] : '?', nm, e->rssi);
    }
    st_dots = (unsigned)m;
}

static void sighting(double lat, double lon, int rssi, void *ctx)
{
    (void)ctx;
    float x, z, sx, sy;
    local_of(lat, lon, &x, &z);
    if (project(x, 0.5f, z, &sx, &sy, NULL)) box((int)sx, (int)sy, 1, rssi_rgb(rssi));
}

/* The car: the same size on the screen at any zoom, a filled arrow along
   its heading inside a white ring, outlined in black so it shows over any
   map, and a short line down to where it is on the ground. */
static int s_car_x = -99, s_car_y = -99;      /* where it stands in the picture, or off it */
static char s_car_edge;
static void board_draw(const wd_stats_t *st)
{
    s_car_x = s_car_y = -99;
    s_car_edge = 0;
    if (!st->origin || (!st->fix_ms && !st->wifi_fix)) return;
    const float h = (st->heading >= 0 ? st->heading : c_yaw) * DEG;
    float gx, gy, hx, hy, ux, uy;
    if (!project(b_x, 0, b_z, &gx, &gy, NULL)) { s_car_edge = 'v'; return; }
    if (gx < 10 || gx >= s_pw - 10 || gy < 10 || gy >= s_ph - 10) {
        s_car_edge = gx < 10 ? '<' : gx >= s_pw - 10 ? '>' : gy < 10 ? '^' : 'v';
        return;
    }
    /* the heading as seen on screen: project a point a little ahead */
    const float step = fmaxf(2, c_dist * 0.02f);
    if (!project(b_x + sinf(h) * step, 0, b_z - cosf(h) * step, &hx, &hy, NULL)) { hx = gx; hy = gy - 1; }
    float dx = hx - gx, dy = hy - gy;
    const float l = sqrtf(dx * dx + dy * dy);
    if (l < 1e-3f) { dx = 0; dy = -1; } else { dx /= l; dy /= l; }
    /* lift the marker a little off the ground so the arrow is not flattened */
    const float lift = c_dist * 0.04f;
    if (!project(b_x, lift, b_z, &ux, &uy, NULL)) { ux = gx; uy = gy; }
    const uint16_t white = rgb(255, 255, 255), red = rgb(255, 64, 48), black = rgb(0, 0, 0);
    line((int)gx, (int)gy, (int)ux, (int)uy, white, 1);
    s_car_x = (int)ux; s_car_y = (int)uy;
    const int R = 9;
    for (int t = 0; t < 48; t++) {
        const float a = t * 0.1309f;
        px((int)(ux + cosf(a) * (R + 1)), (int)(uy + sinf(a) * (R + 1)), black);
        px((int)(ux + cosf(a) * R), (int)(uy + sinf(a) * R), white);
    }
    if (st->heading < 0) { box((int)ux, (int)uy, 3, white); return; }
    /* the arrow: tip ahead, two corners behind, filled */
    const float tx = ux + dx * 7, ty = uy + dy * 7;
    const float lx = ux - dx * 5 - dy * 5, ly = uy - dy * 5 + dx * 5;
    const float rx = ux - dx * 5 + dy * 5, ry = uy - dy * 5 - dx * 5;
    for (float f = 0; f <= 1.0f; f += 0.08f) {
        line((int)tx, (int)ty, (int)(lx + (rx - lx) * f), (int)(ly + (ry - ly) * f), red, 1);
    }
    line((int)tx, (int)ty, (int)lx, (int)ly, white, 1);
    line((int)tx, (int)ty, (int)rx, (int)ry, white, 1);
}

/* ------------------------------------------------------------ camera follow */

static float wrap180(float d) { while (d > 180) d -= 360; while (d < -180) d += 360; return d; }

/* A camera value for the "has the view changed" signature, rounded so a
   glide's last tiny steps do not redraw. Through a signed int: a negative
   float cast straight to uint32_t is undefined, and this core makes it 0, so
   the view did not redraw while the yaw was below zero (half the turns: the
   image froze while the names moved, then jumped) or while the board was
   west or north of where the drive began. */
static uint32_t sq(float f)
{
    if (!(f > -2e9f)) f = -2e9f;
    if (f > 2e9f) f = 2e9f;
    return (uint32_t)(int32_t)f;
}

static float glide(float cur, float want, float k) { return cur + (want - cur) * k; }

static void follow(const wd_stats_t *st, uint32_t now)
{
    /* the camera moves on the real clock: a paused replay (its clock stopped)
       froze every glide, FIT ALL included */
    const uint32_t real = (uint32_t)(esp_timer_get_time() / 1000);
    const float dt = c_frame_ms && real > c_frame_ms ? fminf(0.3f, (real - c_frame_ms) / 1000.0f) : 0;
    c_frame_ms = real;
    if (!st->origin) return;
    /* the board between fixes: on along its speed and heading, at most a
       second and a half past the last one (no further guessing than that) */
    float bx = st->x, bz = st->z;
    if (st->running && st->fix_ms && now > st->fix_ms && st->speed > 1.0f && st->heading >= 0) {
        const float ahead = fminf(1.5f, (now - st->fix_ms) / 1000.0f) * st->speed;
        bx += sinf(st->heading * DEG) * ahead;
        bz -= cosf(st->heading * DEG) * ahead;
    }
    if (!c_init) {
        c_tx = g_tx = b_x = bx; c_tz = g_tz = b_z = bz;
        c_yaw = g_yaw = st->heading >= 0 ? st->heading : 0;
        g_pitch = c_pitch; g_dist = c_dist;
        c_init = true;
    }
    /* the drawn board eases onto that, so a fix that lands a little off
       does not make it hop */
    const float kb = fminf(1, dt * 8.0f);
    b_x = glide(b_x, bx, kb); b_z = glide(b_z, bz, kb);
    if (c_follow) {
        g_pan = false;
        g_tx = b_x; g_tz = b_z;
        /* close in the view turns with the car; far out it stays north up, an overview that does not spin */
        if (st->speed > 2 && st->heading >= 0 && g_dist <= 1400) g_yaw = c_yaw + wrap180(st->heading + s_yaw_off - c_yaw);
    }
    c_mode = c_follow ? (c_pitch < 20 ? "CHASE" : "FOLLOW") : c_pitch >= 89 ? "TOP" : g_pan ? "FIT" : "FREE";
    /* everything glides toward where it was sent */
    const float k = fminf(1, dt * 6.0f), ky = fminf(1, dt * (c_follow ? 2.0f : 6.0f));
    const float kt = c_follow ? fminf(1, dt * 5.0f) : k;
    c_tx = glide(c_tx, g_tx, kt);
    c_tz = glide(c_tz, g_tz, kt);
    c_yaw = wrap180(c_yaw + wrap180(g_yaw - c_yaw) * ky);
    c_pitch = glide(c_pitch, g_pitch, k);
    c_dist = c_dist * powf(g_dist / c_dist, k);
    if (fabsf(c_dist - g_dist) < 0.5f) c_dist = g_dist;
    if (fabsf(c_pitch - g_pitch) < 0.05f) c_pitch = g_pitch;
}

/* A finger dragged on the view moves the ground under it. */
static void drag(uint32_t now)
{
    (void)now;
    int x, y, x0, y0;
    int64_t since;
    if (!ls_tui_touch_px(&x, &y, &x0, &y0, &since)) { d_on = false; return; }
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    const int col = x0 / (cw > 0 ? cw : 10), row = y0 / (ch > 0 ? ch : 17);
    if (!d_on) {
        if (col < s_view.x || col >= s_view.x + s_view.w || row < s_view.y || row >= s_view.y + s_view.h) return;
        d_on = true; d_lx = x; d_ly = y;
        return;
    }
    const int dx = x - d_lx, dy = y - d_ly;
    if (!dx && !dy) return;
    d_lx = x; d_ly = y;
    /* grid pixels to render pixels, then to metres at the target */
    const float rx = dx * (float)PX_X / cw, ry = dy * (float)PX_Y / ch;
    const float m = c_dist / c_F;
    const float sy = sinf(c_yaw * DEG), cy = cosf(c_yaw * DEG);
    const float right_x = cy, right_z = sy, fwd_x = sy, fwd_z = -cy;
    const float sp = fmaxf(0.35f, sinf(c_pitch * DEG));
    c_tx -= (rx * right_x - ry / sp * fwd_x) * m;
    c_tz -= (rx * right_z - ry / sp * fwd_z) * m;
    g_tx = c_tx; g_tz = c_tz;                  /* a finger moves the view at once */
    c_follow = false; g_pan = false;
}

/* ------------------------------------------------------------ the page */

static bool buffers(int pw, int ph)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (pw != s_pw || ph != s_ph) {
        ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
        V3_FREE(s_img); s_img = NULL;
        s_pw = pw; s_ph = ph; s_sig = 0; s_buffer_retry = now;
    }
    if ((!s_img || !s_tex) && (int32_t)(now - s_buffer_retry) >= 0) {
        if (!s_img) s_img = V3_ALLOC((size_t)pw * ph * sizeof(*s_img));
        if (s_img && !s_tex) s_tex = V3_ALLOC((size_t)TEX * TEX * sizeof(*s_tex));
        s_buffer_retry = now + 2000;
    }
    return s_img != NULL;
}

void wd3d_leave(void)
{
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    V3_FREE(s_img); s_img = NULL;
    V3_FREE(s_tex); s_tex = NULL;
    rt_free();
    atlas_free();
    V3_FREE(s_devs); s_devs = NULL; s_nd = s_dev_cap = s_need_devs = 0;
    V3_FREE(s_trail); s_trail = NULL; s_nt = s_trail_cap = s_need_trail = 0;
    s_drive = (wd_stats_t){0}; s_scene_ready = s_scene_short = false;
    s_scene_retry = (uint32_t)(esp_timer_get_time() / 1000);
    s_tex_have = s_tex_empty = false; s_tex_serial = s_lab_serial = 0; s_nlab = 0;
    s_map_lo = 5; s_map_hi = 16;
    s_pw = s_ph = 0;
    ls_carto_map_leave();
    c_init = false;
    d_on = false;
}

static void put(tui_surface *sf, tui_rect a, int x, int y, const char *s, uint8_t at)
{
    if (y >= a.y && y < a.y + a.h) tui_put_str(sf, a, x, y, s, at);
}

/* The selected network's card, top left over the view. */
static int card(tui_surface *sf, tui_rect a, int sightings)
{
    if (s_sel < 0 || s_sel >= s_nd) return 0;
    const wd_dev_t *e = scene_dev(s_sel);
    if (memcmp(e->addr, s_sel_addr, 6) || e->kind != s_sel_kind) { s_sel = -1; return 0; }
    char l[6][56], lb[LS_BLE_NAMES_LEN], at[24], distance[16];
    const char *own = WD_DEV_LABEL(e, lb, NULL);
    snprintf(l[0], sizeof(l[0]), " %.30s ", own ? own : e->kind == WD_WIFI ? "<hidden>" : "(no name)");
    if (s_drive.fix_ms || s_drive.wifi_fix)
        ls_dist_text_units(distance, sizeof(distance), hypotf(e->x - b_x, e->z - b_z), wd_units_mph());
    else snprintf(distance, sizeof(distance), "dist --");
    const char *known = e->tags & WD_T_NEWHERE ? "NEW HERE" :
                        (e->flags & WD_F_KNOWN) || (e->tags & WD_T_REGULAR) ? "KNOWN" : "HISTORY --";
    snprintf(l[1], sizeof(l[1]), " %s  %d dBm  %s  %s ", wd_kind_short(e->kind), e->rssi, distance, known);
    const char *address = wd_addr_text(at, sizeof(at), e->kind, e->addr);
    if (e->kind == WD_WIFI && e->channel)
        snprintf(l[2], sizeof(l[2]), " %s  %s ch %u ", address, wd_auth_short(e->auth), (unsigned)e->channel);
    else snprintf(l[2], sizeof(l[2]), " %s  %s ", address, e->kind == WD_WIFI ? wd_auth_short(e->auth) : "");
    snprintf(l[3], sizeof(l[3]), " Heard %lux  %s ", (unsigned long)e->seen, wd_tag_word(e->tags & ALERT_TAGS));
    snprintf(l[4], sizeof(l[4]), " %.5f, %.5f ", e->lat, e->lon);
    snprintf(l[5], sizeof(l[5]), " %d places in the log (dots) ", sightings);
    const uint8_t hue = e->kind == WD_WIFI ? TUI_GREEN : e->kind == WD_BLE ? TUI_MAGENTA : TUI_WHITE;
    put(sf, a, a.x, a.y + 1, l[0], TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT));
    const int rows = sightings > 0 ? 6 : 5;
    for (int i = 1; i < rows; i++) put(sf, a, a.x, a.y + 1 + i, l[i], TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    return rows;
}

/* What the view's cells hold already. A text goes where its whole box fits
   with a cell of air at both ends, or nowhere: never a cut one. */
enum { NCOL = 168, NROW = 80 };                 /* the widest view, a desk window, and the tallest */
static EXT_RAM_BSS_ATTR uint8_t s_used[NCOL][NROW];
static bool text_box(tui_rect a, int cc, int rr, int len)
{
    if (rr < 1 || rr >= a.h - 1 || rr >= NROW || cc < 0 || cc + len > a.w || cc + len > NCOL) return false;
    for (int k = cc > 0 ? cc - 1 : 0; k <= cc + len && k < NCOL; k++) if (s_used[k][rr]) return false;
    for (int k = 0; k < len; k++) s_used[cc + k][rr] = 1;
    return true;
}

/* The map's names where they lie on the ground, near ones first, none on
   top of another; drawn as glass so the map shows round the letters. */
static void names(tui_surface *sf, tui_rect a, int card_rows)
{
    memset(s_used, 0, sizeof(s_used));
    for (int c = 0; c < NCOL; c++) {
        for (int y = 1; y <= card_rows && c < 40; y++) s_used[c][y] = 1;
        if (a.h >= 2 && a.h - 2 < NROW) s_used[c][a.h - 2] = 1;
        if (s_agg_on && c < (int)strlen(s_patch_text)) s_used[c][1] = 1;
    }
    /* no text on a sign's plate, nor on the board */
    for (int i = -1; i < s_nhits; i++) {
        const int x = i < 0 ? s_car_x : s_hits[i].tx, y = i < 0 ? s_car_y : s_hits[i].ty, rx = i < 0 ? 10 : 7, ry = i < 0 ? 10 : 7;
        if (i >= 0 && y >= s_hits[i].by) continue;                      /* a stud */
        for (int c = (x - rx) / PX_X; c <= (x + rx) / PX_X; c++)
            for (int v = (y - ry) / PX_Y; v <= (y + ry) / PX_Y; v++)
                if (c >= 0 && c < NCOL && v >= 0 && v < NROW) s_used[c][v] = 1;
    }
    /* the signs' names first, the loudest before the rest: they are what the view is for */
    static const uint8_t TAG_HUE[WD_KINDS] = { TUI_GREEN, TUI_MAGENTA, TUI_WHITE, TUI_RED, TUI_YELLOW, TUI_CYAN, TUI_GREEN };
    for (int i = 0; i < s_ntag; i++) {
        const tag_t *t = &s_tag[i];
        const int len = (int)strlen(t->text), at = t->sy / PX_Y, right = (t->sx + t->r) / PX_X + 2, left = (t->sx - t->r) / PX_X - 1 - len;
        /* beside its plate, else a row or two over or under it, else on the left */
        const struct { int8_t row; int16_t col; } TRY[] = { { 0, right }, { -1, right }, { 1, right }, { -2, right - 1 }, { 0, left } };
        int k = 0;
        while (k < 5 && !text_box(a, TRY[k].col, at + TRY[k].row, len)) k++;
        if (k == 5) continue;
        const int row = a.y + at + TRY[k].row, col = a.x + TRY[k].col;
        uint8_t hue = TAG_HUE[t->kind < WD_KINDS ? t->kind : 0];
        if (t->text[0] == '!') hue = TUI_RED;          /* a target */
        else if (t->kind == WD_WIFI) hue = t->sec == WD_SEC_OPEN ? TUI_GREEN : t->sec <= WD_SEC_WPA ? TUI_YELLOW : t->sec == WD_SEC_WPA3 ? TUI_BLUE : TUI_CYAN;
        put(sf, a, col, row, t->text, TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
        tui_put_char(sf, a, col, row, t->text[0], TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT));
    }
    /* the counts when the view is far out, the biggest first */
    for (int left = s_agg_on ? s_nagg_lab : 0; left > 0; left--) {
        int big = 0;
        for (int i = 1; i < left; i++) if (s_agg_lab[i].n > s_agg_lab[big].n) big = i;
        const agg_lab_t l = s_agg_lab[big];
        s_agg_lab[big] = s_agg_lab[left - 1];
        s_agg_lab[left - 1] = l;                        /* kept: a still view draws them again */
        char t[8];
        const int len = snprintf(t, sizeof(t), "%u", l.n);
        const int row = l.sy / PX_Y, col = (l.sx - len * PX_X / 2 + PX_X / 2) / PX_X;
        if (text_box(a, col, row, len))
            put(sf, a, a.x + col, a.y + row, t, TUI_ATTR(TUI_BLACK, (l.kind == WD_WIFI ? TUI_CYAN : TAG_HUE[l.kind]) | TUI_BRIGHT));
    }
    if (s_agg_on && s_patch_text[0]) {
        put(sf, a, a.x, a.y + 1, s_patch_text, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
    if (!s_tex_have) return;
    float tx0, tz0;
    local_of(s_tex_lat, s_tex_lon, &tx0, &tz0);
    int drawn = 0;
    for (int pass = 0; pass < 3 && drawn < 14; pass++)
        for (int i = 0; i < s_nlab && drawn < 14; i++) {
            const ls_carto_label *l = &s_lab[i];
            if (pass != (!l->label_class ? 0 : l->label_class <= 2 ? 1 : 2)) continue;
            if (!l->text[0] || !l->text[1]) continue;
            const float gx = tx0 + (l->x - TEX / 2) * s_tex_mpp, gz = tz0 + (l->y - TEX / 2) * s_tex_mpp;
            float sx, sy, d;
            if (!project(gx, 0, gz, &sx, &sy, &d) || d > c_dist * 3.2f) continue;
            const int len = (int)strlen(l->text);
            const int rr = (int)(sy / PX_Y), cc = (int)(sx / PX_X) - len / 2, row = a.y + rr, col = a.x + cc;
            /* street names keep a free row between them as well */
            bool clash = false;
            for (int k = 0; k < len && !clash; k++)
                if (cc + k >= 0 && cc + k < NCOL && ((rr > 0 && rr <= NROW && s_used[cc + k][rr - 1]) || (rr + 1 >= 0 && rr + 1 < NROW && s_used[cc + k][rr + 1]))) clash = true;
            if (clash || !text_box(a, cc, rr, len)) continue;
            /* names in ink on the light map, in white on the dark one */
            const uint8_t at = s_light ? TUI_ATTR(TUI_BLACK, TUI_BLACK)
                             : l->label_class <= 2 ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : TUI_ATTR(TUI_WHITE, TUI_BLACK);
            for (int k = 0; k < len; k++) ls_tui_put_glass(sf, a, col + k, row, (int16_t)(unsigned char)l->text[k], at);
            drawn++;
        }
}

static void map_hud(tui_surface *sf, tui_rect a)
{
    const char *message = NULL;
    if (s_drive.origin && !s_tex_have) {
        const char *status = ls_carto_map_status();
        if (!s_tex || ls_carto_map_short()) message = " MAP MEMORY LOW ";
        else if (s_tex_empty || !strcmp(status, "No map installed")) message = " NO MAP TILES ON CARD HERE ";
        else if (ls_carto_map_failed()) message = " MAP UNAVAILABLE ";
        else message = " LOADING MAP ";
    }
    if (s_scene_short && !message) message = " DRIVE VIEW MEMORY LOW ";
    if (message) put(sf, a, a.x, a.y, message, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    if (s_car_edge && (!message || a.w >= (int)strlen(message) + 7)) {
        char you[] = " YOU ? ";
        you[5] = s_car_edge;
        put(sf, a, a.x + a.w - 7, a.y, you, TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT));
    }
    if (!s_drive.origin) return;
    /* Measure the ground along the same screen row as the bar. */
    const int row = a.h - 2;
    const float ray_y = c_f.y + c_u.y * (c_cy - (row * PX_Y + PX_Y / 2)) / c_F;
    if (ray_y >= -0.004f) return;
    const float metres_per_cell = -c_pos.y * PX_X / (ray_y * c_F);
    char dist[16], bar[32];
    const double metres = ls_dist_round_units(14 * metres_per_cell, dist, sizeof(dist), wd_units_mph());
    const int cells = (int)lround(metres / metres_per_cell);
    if (cells < 2 || cells > 14) return;
    bar[0] = '+';
    memset(bar + 1, '-', (size_t)cells - 1);
    snprintf(bar + cells, sizeof(bar) - (size_t)cells, "+ %s ", dist);
    put(sf, a, a.x + a.w - (int)strlen(bar), a.y + row, bar, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
}

static void legend(tui_surface *sf, tui_rect a)
{
    /* the route's colours, bottom left over the view */
    const int y = a.y + a.h - 1;
    if (s_show == SH_ATLAS) {
        /* ATLAS: what the ground's colours count, and the devices in it */
        char t[24];
        put(sf, a, a.x, y, " runs ", TUI_ATTR(TUI_WHITE, TUI_BLACK));
        put(sf, a, a.x + 6, y, "1", TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK));
        put(sf, a, a.x + 8, y, "2", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        put(sf, a, a.x + 10, y, "3", TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        put(sf, a, a.x + 12, y, "5", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        put(sf, a, a.x + 14, y, "9+ ", TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        if (s_nap) snprintf(t, sizeof(t), " %d devices ", s_nap);
        else snprintf(t, sizeof(t), " reading devices ");
        put(sf, a, a.x + 18, y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        return;
    }
    put(sf, a, a.x, y, " new/min ", TUI_ATTR(TUI_WHITE, TUI_BLACK));
    put(sf, a, a.x + 9, y, "0", TUI_ATTR(TUI_BLUE, TUI_BLACK));
    put(sf, a, a.x + 11, y, "1-3", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    put(sf, a, a.x + 15, y, "4-11", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    put(sf, a, a.x + 20, y, "12+ ", TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
}

/* The tapped atlas mark's card, top left over the view. */
static void atlas_card(tui_surface *sf, tui_rect a)
{
    if (s_asel < 0 || !wd_try_lock()) return;
    const wd_atlas_pin_t *pin;
    wd_atlas_pin_t p;
    const int np = wd_atlas_pins(&pin, NULL);
    const bool ok = s_asel < np && !memcmp(pin[s_asel].addr, s_asel_addr, 6);
    if (ok) p = pin[s_asel];
    wd_unlock();
    if (!ok) { s_asel = -1; s_sig = 0; return; }
    char l[4][56];
    snprintf(l[0], sizeof(l[0]), " %.30s ", p.name[0] ? p.name : p.kind == WD_WIFI ? "<hidden>" : "(no name)");
    char at[24];
    snprintf(l[1], sizeof(l[1]), " %s  %s ", wd_addr_text(at, sizeof(at), p.kind, p.addr), wd_kind_short(p.kind));
    snprintf(l[2], sizeof(l[2]), " best %d dBm  on %u drive%s ", p.rssi, (unsigned)p.drives, p.drives == 1 ? "" : "s");
    snprintf(l[3], sizeof(l[3]), " %.5f, %.5f ", p.lat * 1e-7, p.lon * 1e-7);
    const uint8_t hue = p.kind == WD_WIFI ? TUI_GREEN : p.kind == WD_BLE ? TUI_MAGENTA : TUI_WHITE;
    put(sf, a, a.x, a.y + 1, l[0], TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT));
    for (int i = 1; i < 4; i++) put(sf, a, a.x, a.y + 1 + i, l[i], TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
}

bool wd3d_draw(tui_surface *sf, tui_rect a, uint32_t now)
{
    if (a.w < 16 || a.h < 6) return false;
    s_view = a;
    if (!buffers(s_view.w * PX_X, s_view.h * PX_Y)) return false;
    if (s_show == SH_ATLAS && wd_try_lock()) { atlas_ready(); wd_unlock(); }
    scene_capture((uint32_t)(esp_timer_get_time() / 1000));
    const wd_stats_t *st = &s_drive;
    follow(st, now);
    /* ATLAS framed once the camera is set up and the cells are in */
    if (s_fit_atlas && c_init && s_show == SH_ATLAS && s_nac) { s_fit_atlas = false; atlas_fit(); }
    drag(now);
    if (c_pitch > 89.5f) c_pitch = 89.5f;      /* straight down, as near as the maths allows */
    basis();
    ground_request(st);
    /* a still view is not redrawn */
    uint32_t sig = sq(c_tx * 7) ^ sq(c_tz * 13) << 3 ^ sq(c_yaw * 101) << 7 ^ sq(c_pitch * 3) << 11 ^
                   sq(c_dist) << 13 ^ s_tex_serial * 2654435761u ^ (uint32_t)s_nd << 17 ^
                   (uint32_t)s_nt * 40503u ^ (uint32_t)(s_sel + 2) << 21 ^ (uint32_t)s_show << 27 ^ sq(b_x * 4) ^ sq(b_z * 4) << 5 ^
                   (uint32_t)s_nap * 2246822519u ^ (uint32_t)s_nac << 9 ^ (uint32_t)(s_asel + 2) * 2654435769u ^
                   s_scene_serial * 3266489917u;
    static int sightings;
    /* where a slow frame's time went, in 'carto trace' (only slow ones) */
    const int64_t t0 = esp_timer_get_time();
    int64_t t_ground = 0, t_bins = 0, t_route = 0, t_marks = 0;
    if (sig != s_sig) {
        s_sig = sig;
        ground_draw();
        t_ground = esp_timer_get_time();
        rate_bins(st);
        if (s_show == SH_ATLAS) atlas_cells_draw();    /* on the ground, under the drive */
        t_bins = esp_timer_get_time();
        s_agg_on = c_dist > 1400 && s_show != SH_ATLAS;
        if (s_agg_on) patches_draw();                  /* under the drive too */
        route_draw(st);
        t_route = esp_timer_get_time();
        signs_draw();
        sightings = s_sel >= 0 && wd_replay_on() ? wd_replay_sightings(s_sel_addr, s_sel_kind, sighting, NULL) : 0;
        board_draw(st);
        t_marks = esp_timer_get_time();
        s_img_serial++;
    }
    for (int y = 0; y < s_view.h; y++)
        for (int x = 0; x < s_view.w; x++) tui_put_char(sf, s_view, s_view.x + x, s_view.y + y, LS_TUI_IMAGE_CELL, 0);
    ls_tui_image(s_view, s_img, s_pw, s_ph, s_img_serial);
    int card_rows = 0;
    if (s_show == SH_ATLAS) { atlas_card(sf, s_view); card_rows = s_asel >= 0 ? 4 : 0; }
    else card_rows = card(sf, s_view, sightings);
    names(sf, s_view, card_rows);
    map_hud(sf, s_view);
    legend(sf, s_view);
    const int64_t t_end = esp_timer_get_time();
    st_us = (unsigned)(t_end - t0);
    if (t_end - t0 > 30000 && t_ground) {
        ls_map_trace("3d ground|bins", (int32_t)((t_ground - t0) / 1000), (int32_t)((t_bins - t_ground) / 1000));
        ls_map_trace("3d route|marks", (int32_t)((t_route - t_bins) / 1000), (int32_t)((t_marks - t_route) / 1000));
        ls_map_trace("3d text|trail", (int32_t)((t_end - t_marks) / 1000), s_nt);
    }
    return true;
}

static void sel_none(void) { s_sel = -1; s_asel = -1; s_patch = false; s_sig = 0; }

/* The whole drive in view: the route and what was heard within a mile of it
   (one aircraft 40 miles off made the drive a dot), from above at a slant,
   north up. */
static float f_lx, f_hx, f_lz, f_hz;
static void fit_point(double lat, double lon, uint32_t secs, void *ctx)
{
    (void)secs; (void)ctx;
    float x, z;
    local_of(lat, lon, &x, &z);
    f_lx = fminf(f_lx, x); f_hx = fmaxf(f_hx, x); f_lz = fminf(f_lz, z); f_hz = fmaxf(f_hz, z);
}

static void fit_all(void)
{
    /* a replay: the whole drive, the part still to come included */
    f_lx = f_lz = 1e30f; f_hx = f_hz = -1e30f;
    if (wd_replay_on()) wd_replay_track(fit_point, NULL);
    float lx = f_lx, hx = f_hx, lz = f_lz, hz = f_hz;
    for (int i = 0; i < s_nt; i++) {
        const wd_pt_t *p = scene_pt(i);
        lx = fminf(lx, p->x); hx = fmaxf(hx, p->x); lz = fminf(lz, p->z); hz = fmaxf(hz, p->z);
    }
    const bool road = lx <= hx;
    const float l0 = lx - 1609, h0 = hx + 1609, l1 = lz - 1609, h1 = hz + 1609;
    for (int i = 0; i < s_nd; i++) {
        const wd_dev_t *e = scene_dev(i);
        if (!(e->flags & WD_F_PLACED) || (road && (e->x < l0 || e->x > h0 || e->z < l1 || e->z > h1))) continue;
        lx = fminf(lx, e->x); hx = fmaxf(hx, e->x); lz = fminf(lz, e->z); hz = fmaxf(hz, e->z);
    }
    if (lx > hx) return;
    /* The whole of it inside what one can see at a 62 degree slant: under the
       four rows an alert's card takes at the top, over the legend's row. The
       near edge is the wide one, the far edge the low one. */
    const float sp = 0.883f, cp = 0.469f, F = focal_length(), L = (hz - lz) * 0.54f, W = (hx - lx) * 0.54f;
    const float above = fmaxf(16, s_ph * 0.56f - 4.5f * PX_Y), below = fmaxf(16, s_ph * 0.44f - 1.5f * PX_Y);
    const float span = fmaxf(fmaxf(L * (sp * F / below + cp), L * (sp * F / above - cp)), fmaxf(W * F / (s_pw * 0.48f) + L * cp, 250));
    c_follow = false; g_pan = true;
    g_tx = (lx + hx) / 2; g_tz = (lz + hz) / 2;
    g_yaw = c_yaw + wrap180(0 - c_yaw);
    g_pitch = 62;
    g_dist = fminf(MAX_DIST, span);
}

void wd3d_act(int k)
{
    switch (k) {
    /* the view turns the way the arrow points: < swings the ground to the left */
    /* A turn keeps following: the camera stays on the board, swung that far
       from its heading (a turn used to drop FOLLOW, and the heading undid it). */
    case WD3D_LEFT: g_yaw += 30; s_yaw_off = wrap180(s_yaw_off + 30); break;
    case WD3D_RIGHT: g_yaw -= 30; s_yaw_off = wrap180(s_yaw_off - 30); break;
    case WD3D_TILT: g_pitch = g_pitch < 30 ? 48 : g_pitch < 60 ? 70 : g_pitch < 89 ? 89.5f : 25; break;
    case WD3D_UP: g_pitch = fminf(89.5f, g_pitch + 12); break;          /* toward straight down */
    case WD3D_DOWN: g_pitch = fmaxf(12, g_pitch - 12); break;           /* toward the horizon */
    case WD3D_LIGHT: s_light = !s_light; break;    /* the map comes back in the other palette */
    case WD3D_CHASE: g_pitch = 16; g_dist = 110; c_follow = true; s_yaw_off = 0; break;   /* low and close, behind the board */
    case WD3D_IN: g_dist = fmaxf(60, g_dist * 0.7f); break;
    case WD3D_OUT: g_dist = fminf(MAX_DIST, g_dist * 1.43f); break;
    case WD3D_FOLLOW: c_follow = !c_follow; if (!c_follow) { g_tx = c_tx; g_tz = c_tz; } break;
    case WD3D_FIT: if (s_show == SH_ATLAS) atlas_fit(); else fit_all(); break;
    case WD3D_SHOW:
        wd3d_show_set((s_show + 1) % SH_N);
        break;
    }
    s_sig = 0;
}
int wd3d_show(void) { return s_show; }
void wd3d_show_set(int v)
{
    if (v < 0 || v >= SH_N || v == s_show) return;
    if (s_show == SH_ATLAS) { atlas_free(); wd_atlas_pins_free(); }   /* its ~200 KB back */
    s_show = v;
    if (s_show == SH_ATLAS) s_fit_atlas = true;
    s_sig = 0;
}

bool wd3d_key(ls_tk_t k, char ch, uint32_t now)
{
    if (k == LS_TK_LEFT) { wd3d_act(WD3D_LEFT); return true; }
    if (k == LS_TK_RIGHT) { wd3d_act(WD3D_RIGHT); return true; }
    if (k == LS_TK_UP) { g_pitch = fminf(89.5f, g_pitch + 8); s_sig = 0; return true; }
    if (k == LS_TK_DOWN) { g_pitch = fmaxf(12, g_pitch - 8); s_sig = 0; return true; }
    if (ch == '+' || ch == '=') { wd3d_act(WD3D_IN); return true; }
    if (ch == '-' || ch == '_') { wd3d_act(WD3D_OUT); return true; }
    if (ch == 'f' || ch == 'F') { wd3d_act(WD3D_FOLLOW); return true; }
    if (ch == 't' || ch == 'T') { wd3d_act(WD3D_TILT); return true; }
    if (ch == 'v' || ch == 'V') { wd3d_act(WD3D_SHOW); return true; }
    if (ch == 'a' || ch == 'A') { wd3d_act(WD3D_FIT); return true; }
    if (ch == 'c' || ch == 'C') { wd3d_act(WD3D_CHASE); return true; }
    if (ch == 'l' || ch == 'L') { wd3d_act(WD3D_LIGHT); return true; }
    if (k == LS_TK_ESC && (s_sel >= 0 || s_asel >= 0 || (s_agg_on && s_patch))) { sel_none(); return true; }
    return false;
}

bool wd3d_tap(int col, int row, tui_rect a, uint32_t now)
{
    (void)a;
    if (col < s_view.x || col >= s_view.x + s_view.w || row < s_view.y || row >= s_view.y + s_view.h) return false;
    /* the sign nearest the tap: its plate or anywhere down its post */
    const int x = (col - s_view.x) * PX_X + PX_X / 2, y = (row - s_view.y) * PX_Y + PX_Y / 2;
    if (s_show == SH_ATLAS) {
        int32_t pick = -1;
        int pd = 16 * 16;
        for (int i = s_nahits - 1; i >= 0; i--) {
            const int dx = x - s_ahits[i].x, dy = y - s_ahits[i].y, d = dx * dx + dy * dy;
            if (d < pd) { pd = d; pick = s_ahits[i].pin; }
        }
        s_asel = -1;
        if (pick >= 0 && wd_try_lock()) {
            const wd_atlas_pin_t *pin;
            const int np = wd_atlas_pins(&pin, NULL);
            if (pick < np) { memcpy(s_asel_addr, pin[pick].addr, 6); s_asel = pick; }
            wd_unlock();
        }
        s_sel = -1;
        s_sig = 0;
        return true;                /* a miss on the view clears; it never reaches the router as a key */
    }
    if (s_agg_on) {                                     /* far out: the patch under the finger, a miss clears */
        int pd = 24 * 24;
        s_patch = false;
        for (int i = 0; i < s_nagg_lab; i++) {
            const int dx = x - s_agg_lab[i].sx, dy = y - s_agg_lab[i].sy, d = dx * dx + dy * dy;
            if (d < pd) { pd = d; s_patch = true; s_patch_x = s_agg_lab[i].x; s_patch_z = s_agg_lab[i].z; }
        }
        s_sig = 0;
        return true;
    }
    int best = -1, bd = 14 * 14;
    for (int i = s_nhits - 1; i >= 0; i--) {             /* nearest drawn last */
        const hit_t *h = &s_hits[i];
        const int ty = h->ty < h->by ? h->ty : h->by, by = h->ty < h->by ? h->by : h->ty;
        const int cy = y < ty ? ty : y > by ? by : y;
        const int dx = x - h->tx, dy = y - cy, d = dx * dx + dy * dy;
        if (d < bd) { bd = d; best = h->dev; }
    }
    /* a miss on the view clears the pick and stays here: an unanswered tap
       went to the router, which made the top third of the screen UP and
       tilted the camera (owner 11-27) */
    if (best < 0) { if (s_sel >= 0) sel_none(); return true; }
    s_sel = best;
    const wd_dev_t *e = scene_dev(best);
    memcpy(s_sel_addr, e->addr, 6);
    s_sel_kind = e->kind;
    s_sig = 0;
    return true;
}

const char *wd3d_mode(void) { return c_mode; }

const char *wd3d_label(int k, char *b, size_t n)
{
    switch (k) {
    case WD3D_LEFT: return "< TURN";
    case WD3D_RIGHT: return "TURN >";
    case WD3D_TILT:
        if (c_pitch >= 89) snprintf(b, n, "TOP");
        else snprintf(b, n, "TILT %.0f", (double)c_pitch);
        return b;
    case WD3D_IN: return "ZOOM +";
    case WD3D_OUT: return "ZOOM -";
    case WD3D_FOLLOW: return c_follow ? "FOLLOW" : "FREE";
    case WD3D_CHASE: return "CHASE";
    case WD3D_FIT: return "FIT ALL";
    case WD3D_SHOW: snprintf(b, n, "%s", wd3d_show_names[s_show]); return b;
    case WD3D_UP: return "TILT ^";
    case WD3D_DOWN: return "TILT v";
    case WD3D_LIGHT: return "LIGHT MAP";
    default: return "";
    }
}

bool wd3d_lit(int k)
{
    return (k == WD3D_FOLLOW && c_follow) || (k == WD3D_TILT && g_pitch >= 89) ||
           (k == WD3D_CHASE && g_pitch < 20 && c_follow) || (k == WD3D_SHOW && s_show != SH_ALL) ||
           (k == WD3D_FIT && g_pan && !c_follow) || (k == WD3D_LIGHT && s_light);
}
void wd3d_stats(unsigned *us, unsigned *dots) { *us = st_us; *dots = st_dots; }
