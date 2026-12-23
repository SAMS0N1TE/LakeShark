/* See sonde_math.h. */
#include "sonde_math.h"

#include <math.h>
#include <string.h>

#define M_PER_DEG 111194.9
#define AIR_M     7640.0f        /* the height over which air thins by e */
#define LAYER_M   250.0f

static void step_of(const rs41_point_t *a, const rs41_point_t *b, float *north, float *east)
{
    const double dt = (double)(b->us - a->us) / 1e6;
    *north = (float)((b->lat - a->lat) * M_PER_DEG / dt);
    *east = (float)((b->lon - a->lon) * M_PER_DEG * cos(a->lat * 0.017453292519943295) / dt);
}

/* The wind at a height, from the climb's step that crossed it. */
static bool wind_at(const rs41_sonde_t *s, unsigned top, float alt, float *north, float *east)
{
    for (unsigned i = 1; i <= top; i++) {
        const rs41_point_t *a = &s->track[i - 1], *b = &s->track[i];
        if (b->us <= a->us || !(alt >= a->alt && alt < b->alt)) continue;
        step_of(a, b, north, east);
        return true;
    }
    return false;
}

void sonde_work(const rs41_sonde_t *s, float ground_m, sonde_math_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s->fix_us || !s->count) return;
    const float climb = s->report.climb, alt = (float)s->report.alt;
    out->phase = climb > 0.5f ? SONDE_CLIMBING : climb < -0.5f ? SONDE_FALLING : SONDE_LEVEL;

    /* Course: from a point at least 25 s back to the newest one. */
    const rs41_point_t *b = &s->track[s->count - 1];
    float north = 0, east = 0;
    for (unsigned i = s->count - 1; i-- > 0;) {
        if (b->us - s->track[i].us < 25000000 && i) continue;
        if (b->us <= s->track[i].us) break;
        step_of(&s->track[i], b, &north, &east);
        out->moving = true;
        out->mps = sqrtf(north * north + east * east);
        out->course = atan2f(east, north) * 57.29578f;
        if (out->course < 0) out->course += 360;
        break;
    }

    unsigned top = 0;
    for (unsigned i = 1; i < s->count; i++) if (s->track[i].alt > s->track[top].alt) top = i;
    if (s->track[top].alt > alt + 150 && climb < 0.5f) {
        out->burst = true;
        out->burst_m = s->track[top].alt;
        out->burst_us = s->track[top].us;
        out->burst_lat = s->track[top].lat;
        out->burst_lon = s->track[top].lon;
    }
    if (out->phase == SONDE_LEVEL && out->burst && alt < ground_m + 300) out->phase = SONDE_DOWN;

    if (out->phase != SONDE_FALLING || alt <= ground_m) return;
    const float sea = -climb * expf(-alt / (2 * AIR_M));     /* the rate it would have at sea level */
    if (sea < 0.5f || sea > 40) return;
    double lat = s->report.lat, lon = s->report.lon;
    float h = alt, t = 0;
    while (h > ground_m) {
        const float d = h - ground_m < LAYER_M ? h - ground_m : LAYER_M, mid = h - d / 2;
        const float dt = d / (sea * expf(mid / (2 * AIR_M)));
        float n = north, e = east;
        wind_at(s, top, mid, &n, &e);
        lat += n * dt / M_PER_DEG;
        lon += e * dt / (M_PER_DEG * cos(lat * 0.017453292519943295));
        t += dt;
        h -= d;
    }
    out->lands = true;
    out->land_lat = lat;
    out->land_lon = lon;
    out->land_s = t;
}
