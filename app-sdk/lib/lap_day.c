#include "lap_day.h"
#include "lakeshark_app.h"
#include <stdio.h>

bool lap_day_metric(void)
{
    static uint32_t at;
    static bool known, metric;
    const uint32_t now = lap_millis();
    if (!known || now - at > 1000) {
        static lap_caps_t c;
        metric = !lap_caps(&c, sizeof(c)) && (c.display_flags & LAP_DISPLAY_METRIC);
        known = true; at = now;
    }
    return metric;
}
uint32_t lap_day_today(void)
{
    lap_time_t t;
    lap_time(&t);
    return t.year > 2024 ? (uint32_t)(t.year * 10000 + t.month * 100 + t.day) : 0;
}
const char *lap_day_write(char *out, size_t cap, uint32_t day, bool metric)
{
    static const char MON[12][4] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    const unsigned m = day / 100 % 100, d = day % 100;
    if (!cap) return "";
    if (m < 1 || m > 12 || d < 1 || d > 31) out[0] = 0;
    else if (metric) snprintf(out, cap, "%u %s", d, MON[m - 1]);
    else snprintf(out, cap, "%s %u", MON[m - 1], d);
    return out;
}
const char *lap_day_text(char *out, size_t cap, uint32_t day) { return lap_day_write(out, cap, day, lap_day_metric()); }
