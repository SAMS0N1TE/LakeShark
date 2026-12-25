#include "lap_drops.h"
#include <stdio.h>
#include <string.h>

static bool clocked(uint32_t t) { return t / 86400u >= LAP_DROPS_CLOCK; }
static lap_drop_t *newest(lap_drops_t *q) { return q->n ? &q->d[(q->head + LAP_DROPS_MAX - 1) % LAP_DROPS_MAX] : NULL; }
const lap_drop_t *lap_drops_at(const lap_drops_t *q, int back)
{
    return back < 0 || back >= q->n ? NULL : &q->d[(q->head + 2 * LAP_DROPS_MAX - 1 - back) % LAP_DROPS_MAX];
}
bool lap_drops_down(const lap_drops_t *q) { const lap_drop_t *d = lap_drops_at(q, 0); return d && d->open; }
static int blame(const lap_drops_t *q)
{
    int k = 1;
    for (int i = 1; i < LAP_DROPS_PARTS; i++) if (q->took[i] > q->took[k]) k = i;
    return k;
}
static void hours(lap_drops_t *q, uint32_t t, uint32_t dt, bool bad, int times)
{
    if (!clocked(t)) return;
    const uint32_t day = t / 86400u;
    const int hour = (int)(t % 86400u / 3600u);
    lap_week_look(&q->week, day, hour, dt * 1000u);
    if (bad) lap_week_hit(&q->week, day, hour, times, dt * 1000u);
}
int lap_drops_feed(lap_drops_t *q, uint32_t now, int part)
{
    if (part < 0 || part >= LAP_DROPS_PARTS) part = 0;
    uint32_t dt = q->last && now > q->last ? now - q->last : 0;
    if (dt > 30) { lap_drops_pause(q, q->last); dt = 0; }       /* nobody looked, or the clock was put right */
    q->last = now;
    q->watched_s += dt;
    lap_drop_t *d = newest(q);
    const bool open = d && d->open;
    int ev = 0;
    if (part) {
        if (!q->bad) { q->bad = now; memset(q->took, 0, sizeof(q->took)); }
        q->good = 0;
        q->took[part] = (uint16_t)(q->took[part] + (dt ? dt : 1) > 65535 ? 65535 : q->took[part] + (dt ? dt : 1));
        if (!open && now - q->bad >= (q->hold_s ? q->hold_s : 3u)) {
            d = &q->d[q->head];
            *d = (lap_drop_t){ .at = q->bad, .open = 1 };
            q->head = (uint16_t)((q->head + 1) % LAP_DROPS_MAX);
            if (q->n < LAP_DROPS_MAX) q->n++;
            hours(q, q->bad, 0, true, 1);
            ev = LAP_DROPS_DOWN;
        }
        if (d && d->open) { d->secs = now - d->at; d->part = (uint8_t)blame(q); }
    } else if (open) {
        if (!q->good) q->good = now;
        d->secs = q->good - d->at;
        if (now - q->good >= 2) { d->open = 0; q->bad = 0; ev = LAP_DROPS_UP; }
    } else q->bad = 0;
    hours(q, now, dt, newest(q) && newest(q)->open && part, 0);
    return ev;
}
void lap_drops_pause(lap_drops_t *q, uint32_t now)
{
    lap_drop_t *d = newest(q);
    if (d && d->open) { d->open = 0; if (!q->good && now > d->at) d->secs = now - d->at; }
    q->last = q->bad = q->good = 0;
}
void lap_drops_clear(lap_drops_t *q)
{
    const uint16_t hold = q->hold_s, skip = q->skip;
    memset(q, 0, sizeof(*q));
    q->hold_s = hold; q->skip = skip;
}
int lap_drops_sum(const lap_drops_t *q, uint32_t since, uint32_t *secs, int *part, int *its)
{
    uint32_t by[LAP_DROPS_PARTS] = { 0 };
    int of[LAP_DROPS_PARTS] = { 0 }, n = 0;
    *secs = 0; *part = 0; *its = 0;
    for (int i = 0; i < q->n; i++) {
        const lap_drop_t *d = lap_drops_at(q, i);
        if (d->at < since || !d->part || q->skip >> d->part & 1) continue;
        n++; *secs += d->secs;
        by[d->part % LAP_DROPS_PARTS] += d->secs; of[d->part % LAP_DROPS_PARTS]++;
    }
    for (int k = 1; k < LAP_DROPS_PARTS; k++) if (of[k] && (!*part || by[k] > by[*part])) *part = k;
    *its = of[*part];
    return n;
}
const char *lap_drops_text(char *out, int cap, uint32_t s)
{
    if (s < 60) snprintf(out, (size_t)cap, "%u s", (unsigned)s);
    else if (s < 600 && s % 60) snprintf(out, (size_t)cap, "%u min %u s", (unsigned)(s / 60), (unsigned)(s % 60));
    else if (s < 3600) snprintf(out, (size_t)cap, "%u min", (unsigned)(s / 60));
    else if (s < 86400) snprintf(out, (size_t)cap, "%u h %u min", (unsigned)(s / 3600), (unsigned)(s / 60 % 60));
    else snprintf(out, (size_t)cap, "%u days", (unsigned)(s / 86400));
    return out;
}
