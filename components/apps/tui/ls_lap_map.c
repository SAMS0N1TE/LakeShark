/* API 2.17 lap_map_*: MAP's own picture in an app's rectangle. scr_map.c draws
   it (the preview ADS-B and NOTES use); here is the app's side, and going
   between its cells and coordinates, by the same projection. */
#include "../../../app-sdk/include/lakeshark_app.h"
#include "ls_lap_map.h"
#include "ls_lap_api.h"
#include "ls_lap_context.h"
#include "ls_geo.h"
#include "ls_map.h"
#include "ls_map_ink.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#if !defined(ESP_PLATFORM)               /* host targets without the MAP screen */
#pragma weak ls_map_preview_app
#pragma weak ls_map_preview_frame
#pragma weak ls_map_preview_leave
#pragma weak ls_map_get_center
#pragma weak ls_map_zoom
#pragma weak ls_map_zoom_limits
#pragma weak ls_map_last_good
#pragma weak ls_ink_line
#pragma weak ls_ink_flush
#pragma weak ls_geo_bearing_range
#define HERE (ls_map_preview_app != NULL)
#else
#define HERE true
#endif

static struct {
    unsigned holder;                     /* context + 1 whose map it is, 0 nobody */
    uint32_t frame;                      /* the draw it was made in */
    tui_rect r;                          /* in the app's cells */
    tui_rect area;                       /* the app's own, on the glass */
    double lat, lon, world, dx, dy;      /* the middle; the world in map pixels; a cell in them */
} M;

static double merc_y(double lat)
{
    lat = lat > 85.05 ? 85.05 : lat < -85.05 ? -85.05 : lat;
    const double r = lat * M_PI / 180.0;
    return (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0;
}
static bool place_ok(double lat, double lon) { return isfinite(lat) && isfinite(lon) && fabs(lat) <= 85 && fabs(lon) <= 180; }
static bool mine(void) { return ls_lap_api_inside() && M.holder == ls_lap_context_index() + 1 && M.world > 0; }
/* In cells of the map from its top left, fractions and all. */
static void project(double lat, double lon, double *x, double *y)
{
    double d = (lon - M.lon) / 360.0;
    d -= floor(d + 0.5);
    *x = M.r.w / 2.0 + d * M.world / M.dx;
    *y = M.r.h / 2.0 + (merc_y(lat) - merc_y(M.lat)) * M.world / M.dy;
}

int lap_map_draw(int x, int y, int w, int h, double lat, double lon, int zoom, unsigned flags, lap_map_view_t *view)
{
    tui_surface *sf;
    tui_rect a;
    if (!ls_lap_api_canvas(&sf, &a) || !place_ok(lat, lon) || zoom < 0 || zoom > 24 || (flags & ~LAP_MAP_NAMES) ||
        x < 0 || y < 0 || w < 4 || h < 2 || w > a.w || h > a.h || x > a.w - w || y > a.h - h) return LAP_RX_EINVAL;
    lap_map_view_t v = { .size = sizeof(v), .version = 1, .at = { lat, lon } };
    if (view) {
        if (!ls_lap_api_readable(view, sizeof(view->size)) || view->size < sizeof(v) || !ls_lap_api_readable(view, sizeof(v))) return LAP_RX_EINVAL;
    }
    if (!HERE) return LAP_RX_EUNSUPPORTED;
    const tui_rect r = tui_rect_make(a.x + x, a.y + y, w, h);
    const char *why = NULL;
    v.state = (uint8_t)ls_map_preview_app(sf, r, lat, lon, zoom, flags & LAP_MAP_NAMES, &why);
    int pw = 0, ph = 0, tile = 256, lo = 0, hi = 0;
    ls_map_preview_frame(r, &pw, &ph, &tile);
    ls_map_get_center(&v.at.lat, &v.at.lon);
    ls_map_zoom_limits(&lo, &hi);
    v.zoom = (uint8_t)ls_map_zoom(); v.zoom_min = (uint8_t)lo; v.zoom_max = (uint8_t)hi;
    M.holder = ls_lap_context_index() + 1;
    M.frame = ls_lap_api_frame();
    M.r = tui_rect_make(x, y, w, h);
    M.lat = v.at.lat; M.lon = v.at.lon;
    M.world = (double)tile * (double)(1u << v.zoom);
    M.dx = (double)pw / w; M.dy = (double)ph / h;
    const double m = 40075016.686 * cos(v.at.lat * M_PI / 180.0) / M.world;
    v.m_per_col = (float)(m * M.dx); v.m_per_row = (float)(m * M.dy);
    if (!v.state) snprintf(v.text, sizeof(v.text), "%s", why);
    if (view) *view = v;
    return v.state;
}
bool lap_map_cell(double lat, double lon, int *x, int *y)
{
    if (!mine() || !place_ok(lat, lon) || !ls_lap_api_readable(x, sizeof(*x)) || !ls_lap_api_readable(y, sizeof(*y))) return false;
    double fx, fy;
    project(lat, lon, &fx, &fy);
    if (!(fx >= 0 && fy >= 0 && fx < M.r.w && fy < M.r.h)) return false;
    *x = M.r.x + (int)fx; *y = M.r.y + (int)fy;
    return true;
}
bool lap_map_at(int x, int y, lap_geo_t *out)
{
    if (!mine() || !tui_rect_contains(M.r, x, y) || !ls_lap_api_readable(out, sizeof(*out))) return false;
    double nx = (M.lon + 180.0) / 360.0 + (x - M.r.x + 0.5 - M.r.w / 2.0) * M.dx / M.world;
    const double ny = merc_y(M.lat) + (y - M.r.y + 0.5 - M.r.h / 2.0) * M.dy / M.world;
    if (ny < 0 || ny > 1) return false;
    nx -= floor(nx);
    out->lon = nx * 360.0 - 180.0;
    out->lat = atan(sinh(M_PI * (1.0 - 2.0 * ny))) * 180.0 / M_PI;
    return true;
}

/* The lines go on the canvas the map was drawn with, so they cross without
   breaking each other: only while this draw's map is the newest. */
static bool canvas(void)
{
    tui_surface *sf;
    tui_rect a;
    return mine() && ls_lap_api_canvas(&sf, &a) && M.frame == ls_lap_api_frame();
}
static void show(void)
{
    tui_surface *sf;
    tui_rect a;
    if (ls_lap_api_canvas(&sf, &a)) ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
}
/* Clipped as numbers first: a leg may cross the map with both ends far off it. */
static void leg(double x0, double y0, double x1, double y1, uint8_t attr, int dash)
{
    const double dx = x1 - x0, dy = y1 - y0;
    const double p[] = { -dx, dx, -dy, dy }, q[] = { x0, M.r.w - 0.01 - x0, y0, M.r.h - 0.01 - y0 };
    double lo = 0, hi = 1;
    for (int k = 0; k < 4; k++) {
        if (fabs(p[k]) < 1e-9) { if (q[k] < 0) return; continue; }
        const double t = q[k] / p[k];
        if (p[k] < 0) lo = fmax(lo, t); else hi = fmin(hi, t);
    }
    if (lo > hi) return;
    ls_ink_line((int)((x0 + lo * dx) * 2), (int)((y0 + lo * dy) * 3), (int)((x0 + hi * dx) * 2), (int)((y0 + hi * dy) * 3), attr, 4, dash);
}
void lap_map_path(const lap_geo_t *at, int n, uint8_t attr, unsigned flags)
{
    if (!canvas() || n < 2 || n > 512 || !ls_lap_api_readable(at, (size_t)n * sizeof(*at))) return;
    double x = 0, y = 0;
    bool have = false;
    for (int i = 0; i < n; i++) {
        if (!place_ok(at[i].lat, at[i].lon)) { have = false; continue; }
        double nx, ny;
        project(at[i].lat, at[i].lon, &nx, &ny);
        if (have) leg(x, y, nx, ny, attr, flags & LAP_MAP_DASHED ? 3 : 0);
        x = nx; y = ny; have = true;
    }
    show();
}
void lap_map_ring(double lat, double lon, float radius_m, uint8_t attr, unsigned flags)
{
    if (!canvas() || !place_ok(lat, lon) || !(radius_m > 0 && radius_m < 5e6f)) return;
    const double cell = 40075016.686 * cos(lat * M_PI / 180.0) / M.world;
    const double rx = radius_m / cell / M.dx, ry = radius_m / cell / M.dy;
    double x, y;
    project(lat, lon, &x, &y);
    double px = x, py = y - ry;
    int steps = (int)(rx + ry) * 3;
    steps = steps < 24 ? 24 : steps > 360 ? 360 : steps;
    for (int i = 1; i <= steps; i++) {
        const double t = 2 * M_PI * i / steps, nx = x + rx * sin(t), ny = y - ry * cos(t);
        if (!(flags & LAP_MAP_DASHED) || (i & 3) < 2) leg(px, py, nx, ny, attr, 0);
        px = nx; py = ny;
    }
    show();
}

bool lap_map_last(lap_geo_t *at, int *zoom)
{
    double lat, lon;
    int z = 0;
    if (!ls_lap_api_inside() || !ls_lap_api_readable(at, sizeof(*at)) || (zoom && !ls_lap_api_readable(zoom, sizeof(*zoom))) ||
        !HERE || !ls_map_last_good(&lat, &lon, &z)) return false;
    *at = (lap_geo_t){ lat, lon };
    if (zoom) *zoom = z;
    return true;
}
double lap_geo_range(double lat0, double lon0, double lat1, double lon1, double *bearing)
{
    double b = 0, m = 0;
    if (!ls_lap_api_inside() || (bearing && !ls_lap_api_readable(bearing, sizeof(b)))) return 0;
#if !defined(ESP_PLATFORM)
    if (ls_geo_bearing_range)
#endif
    ls_geo_bearing_range(lat0, lon0, lat1, lon1, &b, &m);
    if (bearing) *bearing = b;
    return m;
}

/* The app was hidden or closed: MAP's tiles go, its view comes back. */
void ls_lap_map_end(void)
{
    if (!M.holder || M.holder != ls_lap_context_index() + 1) return;
    memset(&M, 0, sizeof(M));
    ls_map_preview_leave();
}
