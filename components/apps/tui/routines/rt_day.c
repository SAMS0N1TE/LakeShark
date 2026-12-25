/* See rt_day.h. A line is a letter, the time since start in tenths of a
   second, the event's fields, and a name or text last (to the end of line). */
#include "rt_day.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NO_ALT (-5000)                      /* an aircraft that did not say how high */
static const char LETTER[RT_EVENTS] = { 'L', 'B', 'W', 'D', 'N', 'F', 'P', 'C', 'A', 'O', 'Q', 'G', 'X', 'M', 'K', 'H', 'E', 'R', 'I' };

size_t rt_day_clock(rt_now_t now, bool start, char *out, size_t cap)
{
    const int n = snprintf(out, cap, "%c %lld %lld\n", start ? 'S' : 'T', (long long)(now.ms / 100), (long long)now.local_s);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

size_t rt_day_format(const rt_event_t *ev, int64_t ms, char *out, size_t cap)
{
    char mac[18], text[sizeof(ev->text)];
    int n = 0;
    if (ev->kind >= RT_EVENTS) return 0;
    snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", ev->mac[0], ev->mac[1], ev->mac[2], ev->mac[3], ev->mac[4], ev->mac[5]);
    snprintf(text, sizeof(text), "%s", ev->text);
    for (char *p = text; *p; p++) if ((unsigned char)*p < 32) *p = ' ';
    const char c = LETTER[ev->kind];
    const long long t = ms / 100;
    switch (ev->kind) {
    case RT_EV_LISTEN: n = snprintf(out, cap, "%c %lld %u\n", c, t, ev->cats); break;
    case RT_EV_BLE: case RT_EV_WIFI: n = snprintf(out, cap, "%c %lld %s %d %u %s\n", c, t, mac, ev->rssi, ev->cats, text); break;
    case RT_EV_DRONE: n = snprintf(out, cap, "%c %lld %u %u %s\n", c, t, (unsigned)ev->id, ev->cats, text); break;
    case RT_EV_LINK: case RT_EV_P25: n = snprintf(out, cap, "%c %lld %u %d %s\n", c, t, (unsigned)ev->id, ev->on, text); break;
    case RT_EV_FIX: n = snprintf(out, cap, "%c %lld %.5f %.5f %d\n", c, t, ev->lat, ev->lon, (int)(ev->kmh + 0.5f)); break;
    case RT_EV_BATT: n = snprintf(out, cap, "%c %lld %d %d\n", c, t, (int)ev->n, ev->on); break;
    case RT_EV_CARD: n = snprintf(out, cap, "%c %lld %d\n", c, t, ev->on); break;
    case RT_EV_SPACE: n = snprintf(out, cap, "%c %lld %d\n", c, t, (int)ev->n); break;
    case RT_EV_NODE: n = snprintf(out, cap, "%c %lld %d %s\n", c, t, (int)ev->n, text); break;
    case RT_EV_PRESS: n = snprintf(out, cap, "%c %lld %u %d %s\n", c, t, (unsigned)ev->id, (int)ev->n, text); break;
    case RT_EV_BOOT: n = snprintf(out, cap, "%c %lld\n", c, t); break;
    case RT_EV_AIR: n = snprintf(out, cap, "%c %lld %u %d %.4f %.4f %d %d %s\n", c, t, (unsigned)ev->id, ev->on, ev->lat, ev->lon, (int)ev->n, ev->high ? (int)ev->alt : NO_ALT, text); break;
    default: n = snprintf(out, cap, "%c %lld %s\n", c, t, text); break;     /* A G M: text only */
    }
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

/* The next number; false at the end or on a letter. */
static bool num(char **p, double *v)
{
    char *end;
    *v = strtod(*p, &end);
    if (end == *p || !(*v > -1e15 && *v < 1e15)) return false;
    *p = end;
    return true;
}
static bool whole(char **p, double lo, double hi, double *v) { return num(p, v) && *v >= lo && *v <= hi; }
static void rest(char *p, char *out, size_t cap)
{
    if (*p == ' ') p++;
    snprintf(out, cap, "%s", p);
}

bool rt_day_parse(const char *line, size_t len, int64_t *ms, rt_event_t *ev)
{
    char b[RT_DAY_LINE], *p = b + 1;
    double a, c, d, f, g, h;
    int k = 0;
    memset(ev, 0, sizeof(*ev));
    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) len--;
    if (len < 3 || len >= sizeof(b) || line[1] != ' ') return false;
    memcpy(b, line, len);
    b[len] = 0;
    while (k < RT_EVENTS && LETTER[k] != b[0]) k++;
    if (k == RT_EVENTS || !whole(&p, 0, 1e12, &a)) return false;
    *ms = (int64_t)a * 100;
    ev->kind = (uint8_t)k;
    switch (k) {
    case RT_EV_LISTEN: if (!whole(&p, 0, 255, &a)) return false; ev->cats = (uint8_t)a; return true;
    case RT_EV_BLE: case RT_EV_WIFI: {
        char mac[18];
        if (strlen(p) < 18) return false;
        memcpy(mac, p + 1, 17);
        mac[17] = 0;
        p += 18;
        if (!rt_mac(mac, ev->mac) || !whole(&p, -128, 127, &a) || !whole(&p, 0, 255, &c)) return false;
        ev->rssi = (int8_t)a; ev->cats = (uint8_t)c;
        rest(p, ev->text, sizeof(ev->text));
        return true;
    }
    case RT_EV_DRONE: if (!whole(&p, 0, 4294967295.0, &a) || !whole(&p, 0, 255, &c)) return false; ev->id = (uint32_t)a; ev->cats = (uint8_t)c; rest(p, ev->text, sizeof(ev->text)); return true;
    case RT_EV_LINK: case RT_EV_P25: if (!whole(&p, 0, 4294967295.0, &a) || !whole(&p, 0, 1, &c)) return false; ev->id = (uint32_t)a; ev->on = c != 0; rest(p, ev->text, sizeof(ev->text)); return true;
    case RT_EV_FIX: if (!whole(&p, -90, 90, &a) || !whole(&p, -180, 180, &c) || !whole(&p, 0, 5000, &d)) return false; ev->lat = a; ev->lon = c; ev->kmh = (float)d; return true;
    case RT_EV_BATT: if (!whole(&p, 0, 100, &a) || !whole(&p, 0, 1, &c)) return false; ev->n = (int32_t)a; ev->on = c != 0; return true;
    case RT_EV_CARD: if (!whole(&p, 0, 1, &a)) return false; ev->on = a != 0; return true;
    case RT_EV_SPACE: if (!whole(&p, 0, 1000, &a)) return false; ev->n = (int32_t)a; return true;
    case RT_EV_NODE: if (!whole(&p, 0, 2e9, &a)) return false; ev->n = (int32_t)a; rest(p, ev->text, sizeof(ev->text)); return true;
    case RT_EV_PRESS: if (!whole(&p, 0, 4294967295.0, &a) || !whole(&p, 8000, 11500, &c)) return false; ev->id = (uint32_t)a; ev->n = (int32_t)c; rest(p, ev->text, sizeof(ev->text)); return true;
    case RT_EV_BOOT: return true;
    case RT_EV_AIR:
        if (!whole(&p, 0, 4294967295.0, &a) || !whole(&p, 0, 1, &c) || !whole(&p, -90, 90, &d) || !whole(&p, -180, 180, &f) || !whole(&p, 0, 7777, &g) || !whole(&p, NO_ALT, 200000, &h)) return false;
        if (h > NO_ALT) { ev->high = true; ev->alt = (int32_t)h; }
        ev->id = (uint32_t)a; ev->on = c != 0; ev->lat = d; ev->lon = f; ev->n = (int32_t)g;
        rest(p, ev->text, sizeof(ev->text));
        return true;
    default: rest(p, ev->text, sizeof(ev->text)); return true;
    }
}

/* ---------------------------------------------------------------- replay -- */

void rt_replay_begin(rt_replay_t *r, rt_engine_t *e)
{
    memset(r, 0, sizeof(*r));
    r->e = e;
    r->now.ms = 1000;
    rt_engine_power(e, r->now, true);
}

/* Runs the engine's clock up to `ms`, a second at a time. */
static void run_to(rt_replay_t *r, int64_t ms)
{
    while (r->now.ms + 1000 <= ms) {
        r->now.ms += 1000;
        if (r->now.local_s) r->now.local_s++;
        r->total_s++;
        if (r->mask && r->now.ms <= r->mask_until) {
            const rt_event_t l = { .kind = RT_EV_LISTEN, .cats = r->mask };
            for (int s = 0; s < RT_SOURCES; s++) if (r->mask & (1 << s)) r->heard_s[s]++;
            rt_engine_event(r->e, r->now, &l);
        }
        if (r->now.ms <= r->gps_until) r->gps_s++;
        rt_engine_tick(r->e, r->now);
    }
}

void rt_replay_line(rt_replay_t *r, const char *line, size_t len)
{
    rt_event_t ev;
    int64_t ms;
    if (len >= 3 && (line[0] == 'S' || line[0] == 'T') && line[1] == ' ') {
        char b[48], *p = b + 1;
        double a, c;
        if (len >= sizeof(b)) { r->bad++; return; }
        memcpy(b, line, len);
        b[len] = 0;
        if (!whole(&p, 0, 1e12, &a) || !whole(&p, 0, 1e11, &c)) { r->bad++; return; }
        const int64_t t = (int64_t)a * 100, local = (int64_t)c;
        r->lines++;
        if (line[0] == 'S' || !r->started) {
            /* A restart: time off is time passed, but nothing was heard in it. */
            int64_t gap = r->started && local && r->now.local_s ? local - r->now.local_s : 1;
            if (gap < 1) gap = 1;
            if (gap > 86400) gap = 86400;
            r->mask = 0;
            r->gps_until = 0;
            if (r->started) { r->now.ms += gap * 1000; }
            r->base = r->now.ms - t;
            r->now.local_s = local;
            rt_engine_power(r->e, r->now, true);
        } else {
            run_to(r, t + r->base);
            r->now.local_s = local;
        }
        r->last_file_ms = t;
        r->started = true;
        if (local && !r->first_s) r->first_s = local;
        return;
    }
    if (!rt_day_parse(line, len, &ms, &ev)) { if (len && line[0] != '#') r->bad++; return; }
    if (!r->started) { r->started = true; r->base = r->now.ms - ms; }
    r->lines++;
    if (ms < r->last_file_ms) ms = r->last_file_ms;             /* never back in time */
    if (ms - r->last_file_ms > 86400000) { r->base -= ms - r->last_file_ms - 1000; }
    r->last_file_ms = ms;
    run_to(r, ms + r->base);
    if (ev.kind == RT_EV_LISTEN) { r->mask = ev.cats; r->mask_until = r->now.ms + 65000; }
    if (ev.kind == RT_EV_FIX) r->gps_until = r->now.ms + 65000;
    rt_engine_event(r->e, r->now, &ev);
}

void rt_replay_text(rt_replay_t *r, const char *text, size_t len)
{
    for (size_t at = 0; at < len;) {
        const char *nl = memchr(text + at, '\n', len - at);
        const size_t n = nl ? (size_t)(nl - text) - at : len - at;
        if (n) rt_replay_line(r, text + at, n);
        at += n + 1;
    }
}

void rt_replay_end(rt_replay_t *r)
{
    run_to(r, r->now.ms + 60000);           /* what was still waiting */
    r->last_s = r->now.local_s;
}
