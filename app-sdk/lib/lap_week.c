#include "lap_week.h"
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <string.h>

uint32_t lap_week_day(int y, int m, int d)
{
    if (m <= 2) { y--; m += 12; }
    return (uint32_t)(365 * y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + d - 719469);
}
void lap_week_date(uint32_t day, int *year, int *month, int *mday)
{
    int n = (int)day + 719468;
    const int era = n / 146097;
    n -= era * 146097;
    const int yoe = (n - n / 1460 + n / 36524 - n / 146096) / 365, doy = n - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *mday = doy - (153 * mp + 2) / 5 + 1;
    *month = mp < 10 ? mp + 3 : mp - 9;
    *year = yoe + era * 400 + (*month <= 2);
}
int lap_week_weekday(uint32_t day) { return (int)((day + 3) % 7); }

static lap_week_day_t *place(lap_week_t *w, uint32_t day, int hour)
{
    if (hour < 0 || hour > 23 || !day) return NULL;
    lap_week_day_t *d = &w->d[day % LAP_WEEK_DAYS];
    if (d->day != day) { memset(d, 0, sizeof(*d)); d->day = day; w->look_ms = w->air_ms = 0; }
    return d;
}
void lap_week_look(lap_week_t *w, uint32_t day, int hour, uint32_t ms)
{
    lap_week_day_t *d = place(w, day, hour);
    if (!d) return;
    w->look_ms += ms;
    while (w->look_ms >= 60000) { w->look_ms -= 60000; if (d->look_min[hour] < 60) d->look_min[hour]++; }
}
void lap_week_hit(lap_week_t *w, uint32_t day, int hour, int times, uint32_t ms)
{
    lap_week_day_t *d = place(w, day, hour);
    if (!d) return;
    d->count[hour] = (uint8_t)(d->count[hour] + times > 255 ? 255 : d->count[hour] + times);
    w->air_ms += ms;
    while (w->air_ms >= 1000) { w->air_ms -= 1000; if (d->air_s[hour] < 3600) d->air_s[hour]++; }
}
const lap_week_day_t *lap_week_at(const lap_week_t *w, uint32_t day)
{
    const lap_week_day_t *d = &w->d[day % LAP_WEEK_DAYS];
    return day && d->day == day ? d : NULL;
}
static bool had(const lap_week_t *w, uint32_t day, int hour)
{
    if (hour < 0) { hour = 23; day--; }
    if (hour > 23) { hour = 0; day++; }
    const lap_week_day_t *d = lap_week_at(w, day);
    return d && (d->count[hour] || d->air_s[hour]);
}
int lap_week_is(const lap_week_t *w, uint32_t day, int hour, int *seen, int *of)
{
    int n = 0, yes = 0, wn = 0, wyes = 0;
    for (int back = 1; back < LAP_WEEK_DAYS; back++) {
        const lap_week_day_t *d = lap_week_at(w, day - (uint32_t)back);
        if (!d || hour < 0 || hour > 23) continue;
        bool there = had(w, d->day, hour) || had(w, d->day, hour - 1);
        /* yesterday's 23 h must not take today's 0 h for a habit */
        if (!there && !(back == 1 && hour == 23)) there = had(w, d->day, hour + 1);
        if (d->look_min[hour] < 30 && !there) continue;
        n++; yes += there;
        if (back % 7 == 0) { wn++; wyes += there; }
    }
    *seen = yes; *of = n;
    if (n < LAP_WEEK_ENOUGH) return LAP_WEEK_LEARNING;
    if (!yes) return LAP_WEEK_NEW;
    if (wn >= 3 && !wyes) { *seen = 0; *of = wn; return LAP_WEEK_NEW_DAY; }
    return yes * 4 < n ? LAP_WEEK_RARE : LAP_WEEK_USUAL;
}
int lap_week_next(const lap_week_t *w, uint32_t day, int hour, int *seen, int *of)
{
    for (int i = 1; i <= 24; i++) {
        const int at = (hour + i) % 24;
        int n = 0, yes = 0;
        for (int back = 1; back < LAP_WEEK_DAYS; back++) {
            const lap_week_day_t *d = lap_week_at(w, day - (uint32_t)back);
            const bool on = d && (d->count[at] || d->air_s[at]);
            if (!d || (d->look_min[at] < 30 && !on)) continue;
            n++; yes += on;
        }
        if (n >= LAP_WEEK_ENOUGH && yes * 2 >= n) { *seen = yes; *of = n; return at; }
    }
    return -1;
}
int lap_week_learned(const lap_week_t *w, uint32_t day)
{
    int n = 0;
    for (int back = 0; back < LAP_WEEK_DAYS; back++) {
        const lap_week_day_t *d = lap_week_at(w, day - (uint32_t)back);
        bool any = false;
        for (int h = 0; d && h < 24; h++) any |= d->look_min[h] >= 30;
        n += any;
    }
    return n;
}

/* ---- the picture ---- */

static const char DAY[7][4] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
static bool is_new(const lap_week_t *w, uint32_t day, int hour)
{
    const lap_week_day_t *d = lap_week_at(w, day);
    int a, b;
    return d && d->count[hour] && lap_week_is(w, day, hour, &a, &b) >= LAP_WEEK_NEW;
}
static void cell(int x, int y, int cw, char c, uint8_t hue, bool pick)
{
    if (pick) { hue = LAP_ATTR(LAP_BLACK, LAP_WHITE); if (c == ' ') c = '?'; }
    for (int i = 0; i < cw; i++) lap_put_cell(x + i, y, c, hue);
}
static uint8_t heat(int s)              /* seconds on the air in the hour */
{
    static const uint8_t HUE[] = { LAP_CYAN, LAP_CYAN | LAP_BRIGHT, LAP_GREEN | LAP_BRIGHT, LAP_YELLOW | LAP_BRIGHT, LAP_WHITE };
    return LAP_ATTR(HUE[s < 10 ? 0 : s < 60 ? 1 : s < 300 ? 2 : s < 1200 ? 3 : 4], LAP_BLACK);
}
static int first;                       /* the weekday on top */
void lap_week_begin(int weekday) { first = weekday < 0 || weekday > 6 ? 0 : weekday; }
uint32_t lap_week_row_day(uint32_t day, int row) { return day - (uint32_t)((lap_week_weekday(day) - row + 7) % 7); }
void lap_week_draw(const lap_week_t *w, int x, int y, int cw, uint32_t day, int pick)
{
    for (int k = 0; k < 7; k++) {
        const int r = (k + first) % 7, at = y + k;
        const uint32_t last = lap_week_row_day(day, r);
        lap_put_str(x, at, DAY[r], last == day ? LAP_UI_TEXT : LAP_UI_DIM);
        for (int h = 0; h < 24; h++) {
            int n = 0, yes = 0, air = 0;
            for (int back = 0; back < LAP_WEEK_DAYS; back += 7) {
                const lap_week_day_t *d = lap_week_at(w, last - (uint32_t)back);
                if (!d || (!d->look_min[h] && !d->count[h])) continue;
                n++; air += d->air_s[h];
                yes += d->count[h] || d->air_s[h];
            }
            const char c = !n ? ' ' : !yes ? '.' : yes * 3 <= n ? '-' : yes * 3 <= n * 2 ? '=' : '#';
            const bool nw = is_new(w, last, h);
            cell(x + 4 + h * cw, at, cw, nw ? '!' : c, nw ? LAP_ATTR(LAP_RED | LAP_BRIGHT, LAP_BLACK) : !yes ? LAP_ATTR(LAP_BLUE, LAP_BLACK) : heat(air / n),
                 pick == r * 24 + h);
        }
    }
}
void lap_week_dates(const lap_week_t *w, int x, int y, int rows, int cw, uint32_t day, int pick)
{
    for (int r = 0; r < rows; r++) {
        const uint32_t at = day - (uint32_t)r;
        const lap_week_day_t *d = r < LAP_WEEK_DAYS ? lap_week_at(w, at) : NULL;
        int yy, mm, dd;
        char t[12];
        lap_week_date(at, &yy, &mm, &dd);
        snprintf(t, sizeof(t), "%.1s%2d", DAY[lap_week_weekday(at)], dd);
        lap_put_str(x, y + r, t, r ? LAP_UI_DIM : LAP_UI_TEXT);
        for (int h = 0; h < 24; h++) {
            const int air = d ? d->air_s[h] : 0;
            const bool on = d && (d->count[h] || air), nw = on && is_new(w, at, h);
            const char c = !d || (!d->look_min[h] && !on) ? ' ' : !on ? '.' : air < 10 ? '-' : air < 60 ? '=' : '#';
            cell(x + 4 + h * cw, y + r, cw, nw ? '!' : c, nw ? LAP_ATTR(LAP_RED | LAP_BRIGHT, LAP_BLACK) : on ? heat(air) : LAP_ATTR(LAP_BLUE, LAP_BLACK), pick == r * 24 + h);
        }
    }
}
void lap_week_axis(int x, int y, int cw, int hour, uint8_t attr)
{
    char t[12];
    for (int h = 0; h < 24; h += cw > 1 ? 3 : 6) {
        if (hour >= h - (h > 9 && cw < 2) && (hour - h) * cw < 3 && hour >= 0) continue;     /* now stands here */
        snprintf(t, sizeof(t), "%d", h);
        lap_put_str(x + 4 + h * cw, y, t, attr);
    }
    if (hour >= 0 && hour < 24) cell(x + 4 + hour * cw, y, cw, '^', LAP_UI_VALUE, false);
}
int lap_week_touch(int x, int y, int rows, int cw, int col, int row)
{
    const int h = col - x - 4;
    if (row < y || row >= y + rows || h < 0 || h >= 24 * cw) return -1;
    return (rows == 7 ? (row - y + first) % 7 : row - y) * 24 + h / cw;
}
