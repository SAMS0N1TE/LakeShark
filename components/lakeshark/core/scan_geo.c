#include "scan_geo.h"
#include <math.h>

bool scan_geo_ready(const scan_geo_t *s, int64_t now)
{
    return s && s->have_fix && now >= s->fix_us && now - s->fix_us <= 30000000;
}
/* A lost fix (a tunnel, a parking garage) keeps the last area for
   SCAN_GEO_HOLD_US instead of pausing the scan: the channels for where the
   board last was are still the best guess. */
bool scan_geo_held(const scan_geo_t *s, int64_t now)
{
    return s && s->have_fix && now >= s->fix_us && now - s->fix_us <= SCAN_GEO_HOLD_US;
}
bool scan_geo_admits(const scan_geo_t *s, int i, int64_t now)
{
    return i >= 0 && i < SCAN_MAX_CHANNELS && scan_geo_held(s, now) &&
           ((s->eligible[i / 64] >> (i % 64)) & 1);
}
void scan_geo_update(scan_geo_t *s, const scan_channel_t *c, int count,
                     bool valid, double lat, double lon, int64_t fix, int64_t now)
{
    if (!s || !c || count < 0 || count > SCAN_MAX_CHANNELS) return;
    if (!valid || !isfinite(lat) || !isfinite(lon) || fabs(lat) > 90 || fabs(lon) > 180 ||
        fix <= 0 || fix > now || now - fix > 5000000) return;
    const double rad = 0.017453292519943295;

    bool fresh = scan_geo_ready(s, now);
    for (int i = 0; i < count; ++i) {
        bool previous = (s->eligible[i / 64] >> (i % 64)) & 1;
        s->eligible[i / 64] &= ~(UINT64_C(1) << (i % 64));
        /* No place (0, 0, radius 0): a channel for everywhere (weather,
           national calling). A place with no radius: the default circle. */
        uint32_t radius = c[i].radius_m;
        if (!radius) {
            if (!c[i].lat_e7 && !c[i].lon_e7) { s->eligible[i / 64] |= UINT64_C(1) << (i % 64); continue; }
            radius = SCAN_GEO_DEFAULT_RADIUS_M;
        }
        double a = lat * rad, b = c[i].lat_e7 * 1e-7 * rad;
        double d = (lon - c[i].lon_e7 * 1e-7) * rad;
        double h = sin((a-b)/2) * sin((a-b)/2) + cos(a)*cos(b)*sin(d/2)*sin(d/2);
        h = fmax(0, fmin(1, h));
        double distance = 12742000.0 * asin(sqrt(h));
        double margin = fresh && previous ? fmax(1000, radius * .1) : 0;
        if (distance <= radius + margin) s->eligible[i / 64] |= UINT64_C(1) << (i % 64);
    }
    for (int i = count; i < SCAN_MAX_CHANNELS; ++i)
        s->eligible[i / 64] &= ~(UINT64_C(1) << (i % 64));
    s->fix_us = fix;
    s->have_fix = true;
}
