#include "lap_alive.h"
#include <string.h>

enum { OPEN = 80, CLOSE = 50, NEAR_HZ = 15000000, LONE = -900 };

int lap_alive_list(lap_alive_t *k, lap_alive_now_t *now, const uint32_t *hz, int count) {
    if (count > LAP_ALIVE_MAX) count = LAP_ALIVE_MAX;
    if (count < 0) count = 0;
    if (k->n > LAP_ALIVE_MAX) memset(k, 0, sizeof(*k));
    /* first those that are gone, then there is always a free place to move one to */
    int kept = 0;
    for (int i = 0; i < (int)k->n; i++) {
        bool in = false;
        for (int j = 0; j < count && !in; j++) in = hz[j] == k->c[i].hz;
        if (in) { if (kept != i) k->c[kept] = k->c[i]; kept++; }
    }
    memset(&k->c[kept], 0, (size_t)(LAP_ALIVE_MAX - kept) * sizeof(k->c[0]));
    for (int j = 0; j < count; j++) {
        int i = j;
        while (i < LAP_ALIVE_MAX && k->c[i].hz != hz[j]) i++;
        const lap_alive_one_t was = k->c[j];
        if (i < LAP_ALIVE_MAX) { k->c[j] = k->c[i]; k->c[i] = was; continue; }
        if (was.hz) {
            int f = j + 1;
            while (f < LAP_ALIVE_MAX && k->c[f].hz) f++;
            if (f < LAP_ALIVE_MAX) k->c[f] = was;
        }
        memset(&k->c[j], 0, sizeof(k->c[j]));
        k->c[j].hz = hz[j];
    }
    k->n = (uint32_t)count;
    const uint32_t line = now->line_ms;
    memset(now, 0, sizeof(*now));
    now->line_ms = line ? line : 5000;
    for (int i = 0; i < LAP_ALIVE_MAX; i++) {
        now->c[i].level = now->c[i].base = now->c[i].low = INT16_MIN;
        memset(now->c[i].line, 255, LAP_ALIVE_LINE);
    }
    return count;
}
void lap_alive_level(lap_alive_now_t *n, int i, int t) {
    if (i < 0 || i >= LAP_ALIVE_MAX || t <= INT16_MIN || t > INT16_MAX) return;
    lap_alive_chan_t *c = &n->c[i];
    c->level = (int16_t)t;
    if (c->low == INT16_MIN || t < c->low) c->low = (int16_t)t;
}
static void today(lap_alive_t *k, uint32_t day) {
    if (!day || k->days[0] == day) return;
    /* a clock that went back: that day counts on in the newest place */
    if (day < k->days[0]) { k->days[0] = day; return; }
    memmove(&k->days[1], &k->days[0], sizeof(k->days) - sizeof(k->days[0]));
    memmove(&k->looked[1], &k->looked[0], sizeof(k->looked) - 3);
    k->days[0] = day;
    memset(k->looked[0], 0, 3);
    for (uint32_t i = 0; i < k->n; i++) {
        memmove(&k->c[i].hours[1], &k->c[i].hours[0], sizeof(k->c[i].hours) - 3);
        memset(k->c[i].hours[0], 0, 3);
    }
}
static int noise(const lap_alive_t *k, const lap_alive_now_t *n, int i, int from, int to) {
    static uint8_t bin[160];                    /* a dB each, from -160 */
    int near = 0;
    memset(bin, 0, sizeof(bin));
    for (int j = from; j < to; j++) {
        const uint32_t a = k->c[i].hz, b = k->c[j].hz;
        if (n->c[j].level == INT16_MIN || (a > b ? a - b : b - a) > NEAR_HZ) continue;
        int d = n->c[j].level / 10 + 160;
        d = d < 0 ? 0 : d > 159 ? 159 : d;
        if (bin[d] < 255) bin[d]++;
        near++;
    }
    if (near < 4) return n->c[i].low > LONE ? LONE : n->c[i].low;
    int left = near / 4, d = 0;
    while (d < 159 && (left -= bin[d]) >= 0) d++;
    return (d - 160) * 10;
}
void lap_alive_round(lap_alive_t *k, lap_alive_now_t *n, int from, int to, uint32_t ms, uint32_t day, int hour, int minute) {
    if (from < 0) from = 0;
    if (to > (int)k->n) to = (int)k->n;
    today(k, day);
    if (!n->turned_ms) n->turned_ms = ms;
    for (int turns = 0; ms - n->turned_ms >= n->line_ms; turns++) {
        if (turns > LAP_ALIVE_LINE) { n->turned_ms = ms; break; }
        n->turned_ms += n->line_ms;
        for (uint32_t i = 0; i < k->n; i++) {
            memmove(&n->c[i].line[1], &n->c[i].line[0], LAP_ALIVE_LINE - 1);
            n->c[i].line[0] = 255;
        }
    }
    const bool clock = day && hour >= 0 && hour < 24;
    if (clock) k->looked[0][hour / 8] |= (uint8_t)(1u << hour % 8);
    for (int i = from; i < to; i++) {
        lap_alive_chan_t *c = &n->c[i];
        lap_alive_one_t *o = &k->c[i];
        if (c->level == INT16_MIN) continue;
        c->base = (int16_t)noise(k, n, i, from, to);
        int over = c->level - c->base;
        if (over < 0) over = 0;
        const int db = over / 10 > 254 ? 254 : over / 10;
        if (c->line[0] == 255 || c->line[0] < db) c->line[0] = (uint8_t)db;
        const bool up = over >= (c->open ? CLOSE : OPEN), was = c->open;
        c->count = up ? (uint8_t)(c->count < 255 ? c->count + 1 : 255) : 0;
        c->open = up && (was || c->count >= (n->round_ms < 2500 ? 2 : 1));
        if (!c->open) continue;
        if (!was) { if (o->times < 65535) o->times++; }
        else {
            const uint32_t gone = ms - c->heard_ms;
            const uint32_t a = c->air_ms + (gone < 60000 ? gone : 0);
            o->air_s += a / 1000; c->air_ms = (uint16_t)(a % 1000);
        }
        c->heard_ms = ms ? ms : 1;
        if (clock) {
            o->day = day; o->min = (uint16_t)(hour * 60 + minute);
            o->hours[0][hour / 8] |= (uint8_t)(1u << hour % 8);
        }
    }
}
int lap_alive_over(const lap_alive_now_t *n, int i) {
    const lap_alive_chan_t *c = &n->c[i];
    return c->level == INT16_MIN || c->base == INT16_MIN ? -1 : c->level > c->base ? (c->level - c->base) / 10 : 0;
}
static bool any(const uint8_t b[3]) { return b[0] | b[1] | b[2]; }
int lap_alive_days(const lap_alive_t *k, int i) {
    int n = 0;
    for (int d = 0; d < LAP_ALIVE_DAYS; d++) n += any(k->c[i].hours[d]);
    return n;
}
int lap_alive_looked(const lap_alive_t *k) {
    int n = 0;
    for (int d = 0; d < LAP_ALIVE_DAYS; d++) n += any(k->looked[d]);
    return n;
}
bool lap_alive_is(const lap_alive_t *k, const lap_alive_now_t *n, int i) { return n->c[i].heard_ms || lap_alive_days(k, i) > 0; }
int lap_alive_hour(const lap_alive_t *k, int i, int back, int hour) {
    if (back < 0 || back >= LAP_ALIVE_DAYS || hour < 0 || hour > 23 || !(k->looked[back][hour / 8] >> hour % 8 & 1)) return -1;
    return k->c[i].hours[back][hour / 8] >> hour % 8 & 1;
}
