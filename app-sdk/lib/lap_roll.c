#include "lap_roll.h"
#include <string.h>

enum { KNOWN = 1, NOW = 2 };            /* NOW: it answered in the look going on, or the last one */
static bool bit(const uint8_t b[3], int hour) { return b[hour >> 3] >> (hour & 7) & 1; }
static void set(uint8_t b[3], int hour) { b[hour >> 3] |= (uint8_t)(1u << (hour & 7)); }

void lap_roll_begin(lap_roll_t *r, uint32_t day, int hour, int minute)
{
    r->was_day = r->day; r->was_min = r->min;
    r->day = hour < 0 || hour > 23 ? 0 : day;
    r->min = (uint16_t)(r->day ? hour * 60 + minute : 0);
    r->seen = 0;
    for (int i = 0; i < r->n; i++) r->one[i].flags &= (uint8_t)~NOW;
    if (!r->day) return;
    const int k = (int)(r->day % LAP_WEEK_DAYS);
    if (r->days[k] != r->day) {                             /* the day four weeks ago makes room */
        r->days[k] = r->day;
        memset(r->looked[k], 0, 3);
        for (int i = 0; i < r->n; i++) memset(r->one[i].hours[k], 0, 3);
    }
}
static int place(const lap_roll_t *r, const uint8_t id[6])
{
    int lo = 0, hi = r->n;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (memcmp(r->one[mid].id, id, 6) < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}
int lap_roll_find(const lap_roll_t *r, const uint8_t id[6])
{
    const int i = place(r, id);
    return i < r->n && !memcmp(r->one[i].id, id, 6) ? i : -1;
}
void lap_roll_drop(lap_roll_t *r, int i)
{
    if (i < 0 || i >= r->n) return;
    if (r->one[i].flags & NOW) r->seen--;
    memmove(&r->one[i], &r->one[i + 1], (size_t)(r->n - i - 1) * sizeof(r->one[0]));
    r->n--;
}
static bool make_room(lap_roll_t *r)
{
    int out = -1;
    for (int i = 0; i < r->n; i++) {
        const lap_roll_one_t *o = &r->one[i];
        if (o->name[0] || o->flags & NOW) continue;
        if (out < 0 || o->last < r->one[out].last || (o->last == r->one[out].last && o->miss > r->one[out].miss)) out = i;
    }
    lap_roll_drop(r, out);
    return out >= 0;
}
int lap_roll_here(lap_roll_t *r, const uint8_t id[6])
{
    int i = lap_roll_find(r, id);
    if (i < 0) {
        if (r->n >= LAP_ROLL_MAX && !make_room(r)) return -1;
        i = place(r, id);
        memmove(&r->one[i + 1], &r->one[i], (size_t)(r->n - i) * sizeof(r->one[0]));
        memset(&r->one[i], 0, sizeof(r->one[i]));
        memcpy(r->one[i].id, id, 6);
        r->n++;
        r->one[i].flags = r->looks < LAP_ROLL_LEARN ? KNOWN : 0;
        r->one[i].first = r->day; r->one[i].first_min = r->min;
    }
    lap_roll_one_t *o = &r->one[i];
    if (!(o->flags & NOW)) {
        o->flags |= NOW; o->miss = 0; r->seen++;
        if (o->looks < 65535) o->looks++;
        if (r->day) { o->last = r->day; o->last_min = r->min; set(o->hours[r->day % LAP_WEEK_DAYS], r->min / 60); }
    }
    return i;
}
void lap_roll_end(lap_roll_t *r)
{
    r->looks++;
    for (int i = 0; i < r->n; i++) if (!(r->one[i].flags & NOW) && r->one[i].miss < 255) r->one[i].miss++;
    if (r->day) set(r->looked[r->day % LAP_WEEK_DAYS], r->min / 60);
}
bool lap_roll_answered(const lap_roll_t *r, int i) { return i >= 0 && i < r->n && r->one[i].flags & NOW; }
int lap_roll_state(const lap_roll_t *r, int i)
{
    if (i < 0 || i >= r->n) return LAP_ROLL_AWAY;
    return !(r->one[i].flags & KNOWN) ? LAP_ROLL_NEW : r->one[i].miss < 2 ? LAP_ROLL_HERE : LAP_ROLL_AWAY;
}
int lap_roll_count(const lap_roll_t *r, int state)
{
    int n = 0;
    for (int i = 0; i < r->n; i++) n += lap_roll_state(r, i) == state;
    return n;
}
void lap_roll_know(lap_roll_t *r, int i) { if (i >= 0 && i < r->n) r->one[i].flags |= KNOWN; }

int lap_roll_hour(const lap_roll_t *r, int i, int hour, int *of)
{
    int n = 0, yes = 0;
    for (int k = 0; k < LAP_WEEK_DAYS; k++) {
        if (!r->days[k] || r->day - r->days[k] >= LAP_WEEK_DAYS || !(bit(r->looked[k], hour) || bit(r->one[i].hours[k], hour))) continue;
        n++; yes += bit(r->one[i].hours[k], hour);
    }
    *of = n;
    return yes;
}
float lap_roll_crowd(const lap_roll_t *r, int hour)
{
    int sum = 0, of = 0;
    for (int k = 0; k < LAP_WEEK_DAYS; k++) {
        if (!r->days[k] || r->day - r->days[k] >= LAP_WEEK_DAYS || !bit(r->looked[k], hour)) continue;
        of++;
        for (int i = 0; i < r->n; i++) sum += bit(r->one[i].hours[k], hour);
    }
    return of ? (float)sum / (float)of : -1;
}
void lap_roll_week(const lap_roll_t *r, int i, lap_week_t *out)
{
    memset(out, 0, sizeof(*out));
    if (i < 0 || i >= r->n) return;
    for (int k = 0; k < LAP_WEEK_DAYS; k++) {
        if (!r->days[k]) continue;
        out->d[k].day = r->days[k];
        for (int h = 0; h < 24; h++) {
            const bool on = bit(r->one[i].hours[k], h);
            out->d[k].look_min[h] = on || bit(r->looked[k], h) ? 60 : 0;
            out->d[k].count[h] = on;
            out->d[k].air_s[h] = on ? 3600 : 0;
        }
    }
}
