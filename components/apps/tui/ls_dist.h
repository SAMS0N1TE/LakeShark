/* A distance in the unit the board is set to (SETTINGS > SYSTEM > Units):
   feet and miles, or metres and kilometres. */
#ifndef LS_DIST_H
#define LS_DIST_H
#include <stddef.h>
#include <stdio.h>
#include "core/ls_tz.h"

static inline void ls_dist_text_units(char *out, size_t n, double m, bool us)
{
    const double big = m / (us ? 1609.344 : 1000.0), small = us ? m * 3.28084 : m;
    if (small < 1000) snprintf(out, n, "%.0f %s", small, us ? "ft" : "m");
    else snprintf(out, n, big < 10 ? "%.1f %s" : "%.0f %s", big, us ? "mi" : "km");
}
static inline void ls_dist_text(char *out, size_t n, double m)
{
    ls_dist_text_units(out, n, m, ls_units_imperial());
}
/* A round length no longer than m, for a scale bar; its metres. */
static inline double ls_dist_round_units(double m, char *out, size_t n, bool us)
{
    const double unit = us ? (m >= 1609.344 ? 1609.344 : 0.3048) : (m >= 1000 ? 1000.0 : 1.0);
    double v = m / unit, p = 1;
    while (v >= 10) { v /= 10; p *= 10; }
    v = (v >= 5 ? 5 : v >= 2 ? 2 : 1) * p;
    snprintf(out, n, "%.0f %s", v, us ? (unit > 1 ? "mi" : "ft") : (unit > 1 ? "km" : "m"));
    return v * unit;
}
static inline double ls_dist_round(double m, char *out, size_t n)
{
    return ls_dist_round_units(m, out, n, ls_units_imperial());
}
#endif
