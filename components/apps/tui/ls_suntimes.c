#include "ls_suntimes.h"
#include "ls_sun.h"

#include <math.h>
#include <stdlib.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double up(time_t t, double lat, double lon)
{
    ls_sun_t s;
    ls_sun_position(t, lat, lon, &s);
    return s.elevation;
}
/* Where the elevation passes `deg` between lo and hi; it is under it at lo. */
static time_t cross(time_t lo, time_t hi, double lat, double lon, double deg)
{
    while (llabs((long long)(hi - lo)) > 1) {
        const time_t mid = lo + (hi - lo) / 2;
        if (up(mid, lat, lon) < deg) lo = mid; else hi = mid;
    }
    return hi;
}

bool ls_suntimes(time_t utc, double lat, double lon, ls_suntimes_t *out)
{
    if (!out || !isfinite(lat) || !isfinite(lon) || fabs(lat) > 90 || fabs(lon) > 180) return false;
    /* The mean noon nearest to now, then the hill of the elevation around it. */
    const double local = (double)utc + lon * 240.0;
    const time_t mean = (time_t)(floor(local / 86400.0) * 86400.0 + 43200.0 - lon * 240.0);
    time_t a = mean - 2400, b = mean + 2400;
    while (b - a > 2) {
        const time_t m1 = a + (b - a) / 3, m2 = b - (b - a) / 3;
        if (up(m1, lat, lon) < up(m2, lat, lon)) a = m1; else b = m2;
    }
    out->noon = a + (b - a) / 2;
    out->noon_deg = (float)up(out->noon, lat, lon);
    /* ls_sun lifts by the refraction already, so only half the disc is left. */
    const double edge = -0.2667;
    const time_t before = out->noon - 43200, after = out->noon + 43200;
    out->rises = out->noon_deg > edge && up(before, lat, lon) < edge && up(after, lat, lon) < edge;
    out->rise = out->rises ? cross(before, out->noon, lat, lon, edge) : 0;
    out->set = out->rises ? cross(after, out->noon, lat, lon, edge) : 0;
    out->twilight = out->noon_deg > -6 && up(before, lat, lon) < -6 && up(after, lat, lon) < -6;
    out->dawn = out->twilight ? cross(before, out->noon, lat, lon, -6) : 0;
    out->dusk = out->twilight ? cross(after, out->noon, lat, lon, -6) : 0;
    return true;
}

float ls_moon_lit(time_t utc, float *age)
{
    /* The elongation, with its largest terms: right to about a percent. */
    const double d = (double)utc / 86400.0 + 2440587.5 - 2451545.0, r = M_PI / 180;
    const double el = 297.850 + 12.190749 * d, ms = (357.529 + 0.985600 * d) * r, mm = (134.963 + 13.064993 * d) * r;
    double e = el + 6.289 * sin(mm) - 2.100 * sin(ms) + 1.274 * sin(2 * el * r - mm) + 0.658 * sin(2 * el * r);
    e = fmod(e, 360);
    if (e < 0) e += 360;
    if (age) *age = (float)(e / 360 * 29.530589);
    return (float)((1 - cos(e * r)) / 2);
}
