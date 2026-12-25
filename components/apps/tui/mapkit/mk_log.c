#include "mk_log.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define M_PER_E6 0.111195               /* metres a millionth of a degree of latitude */

int mk_log_find(const mk_log *l, uint8_t kind, uint8_t sub, uint64_t id)
{
    for (int i = 0; i < l->things; i++)
        if (l->thing[i].id == id && l->thing[i].kind == kind && l->thing[i].sub == sub) return i;
    return -1;
}

static void keep(mk_log *l, int i, uint32_t t)
{
    mk_thing *p = &l->thing[i];
    p->before = p->kept;
    p->kept = (mk_fix){ t, p->lat, p->lon, p->value, p->level, (uint16_t)i, p->gen };
    l->fix[l->head % MK_FIXES] = p->kept;
    l->head++;
    if (p->fixes < 2) p->fixes++;
}

/* Metres between where the last two kept fixes say it should be and is. */
static double off_line(const mk_thing *p, uint32_t t)
{
    double k = 0;
    if (p->fixes > 1 && p->kept.t > p->before.t) k = (double)(t - p->kept.t) / (p->kept.t - p->before.t);
    const double squeeze = cos(p->lat * 1e-6 * M_PI / 180);
    const double dy = p->lat - p->kept.lat - k * (p->kept.lat - p->before.lat);
    const double dx = remainder(p->lon - p->kept.lon - k * remainder(p->kept.lon - p->before.lon, 360e6), 360e6) * squeeze;
    return hypot(dx, dy) * M_PER_E6;
}

int mk_log_put(mk_log *l, uint8_t kind, uint8_t sub, uint64_t id, const char *name, uint32_t t,
               double lat, double lon, int value, int level)
{
    if (!(fabs(lat) <= 90 && fabs(lon) <= 180) || (!lat && !lon)) return -1;
    /* They come in the same order every time: look at the next one first. */
    int i = -1;
    for (int k = 0; k < l->things; k++) {
        const int at = (l->at + k) % l->things;
        const mk_thing *q = &l->thing[at];
        if (q->id == id && q->kind == kind && q->sub == sub) { i = at; l->at = at + 1; break; }
    }
    mk_thing *p;
    const bool is_new = i < 0;
    if (is_new) {
        if (l->things < MK_THINGS) i = l->things++;
        else {
            i = 0;
            for (int k = 1; k < MK_THINGS; k++) if (l->thing[k].last < l->thing[i].last) i = k;
        }
        p = &l->thing[i];
        const uint16_t gen = p->gen + 1;
        memset(p, 0, sizeof *p);
        p->gen = gen ? gen : 1;
        p->id = id; p->kind = kind; p->sub = sub; p->first = t;
    } else {
        p = &l->thing[i];
        if (t <= p->last) return i;
    }
    if (name && name[0]) {
        strncpy(p->name, name, MK_NAME - 1);
        p->name[MK_NAME - 1] = 0;
    }
    p->last = t; p->heard++;
    p->lat = (int32_t)lround(lat * 1e6); p->lon = (int32_t)lround(lon * 1e6);
    p->value = (int16_t)(value > 32767 ? 32767 : value < -32767 ? MK_NO : value);
    p->level = (int16_t)(level > 32767 || level < -32767 ? MK_NO : level);
    l->rev++;
    const uint32_t since = t - p->kept.t;
    bool want = is_new || since >= 60;
    if (!want && since >= 2) {
        const double off = off_line(p, t);
        if (off > 15) p->moving = 1;
        want = off > 60 || (off > 15 && since >= 20) ||
               (p->value != MK_NO && p->kept.value != MK_NO && since >= 10 && abs(p->value - p->kept.value) > 90) ||
               (p->level != MK_NO && since >= 10 && (p->kept.level == MK_NO || abs(p->level - p->kept.level) >= 30));
    }
    if (want) keep(l, i, t);
    return i;
}

uint32_t mk_log_oldest(const mk_log *l, uint32_t now)
{
    return l->head ? l->fix[l->head < MK_FIXES ? 0 : l->head % MK_FIXES].t : now;
}

int mk_log_at(const mk_log *l, uint32_t t, uint32_t quiet, mk_at *out)
{
    /* The fix before and the fix after, each thing's own. One pass. */
    static EXT_RAM_BSS_ATTR uint16_t prev[MK_THINGS], next[MK_THINGS];
    memset(prev, 0xff, sizeof prev);
    memset(next, 0xff, sizeof next);
    const int n = mk_log_used(l);
    for (int i = 0; i < n; i++) {
        const mk_fix *f = mk_log_fix(l, i);
        if (!f) continue;
        if (f->t <= t) prev[f->thing] = (uint16_t)i;
        else if (next[f->thing] == 0xffff) next[f->thing] = (uint16_t)i;
    }
    int on = 0;
    for (int i = 0; i < l->things; i++) {
        mk_at *o = &out[i];
        *o = (mk_at){ .course = -1, .value = MK_NO, .level = MK_NO };
        if (prev[i] == 0xffff) continue;
        const mk_thing *p = &l->thing[i];
        const mk_fix *a = mk_log_fix(l, prev[i]);
        /* Past its last kept fix it is still heard until `last`. */
        const mk_fix now = { .t = p->last, .lat = p->lat, .lon = p->lon, .value = p->value, .level = p->level };
        const mk_fix *b = next[i] != 0xffff ? mk_log_fix(l, next[i]) : p->last > a->t ? &now : NULL;
        const uint32_t gap = b ? b->t - a->t : 0;
        o->age = t - a->t;
        if (b && t <= b->t && gap <= quiet) o->age = 0;
        else if (b && t > b->t) { a = b; b = NULL; o->age = t - a->t; }
        else b = NULL;
        if (o->age > quiet) continue;
        o->on = true; on++;
        const float k = b && gap ? (float)(t - a->t) / gap : 0;
        const double dlat = b ? b->lat - a->lat : 0, dlon = b ? remainder((double)b->lon - a->lon, 360e6) : 0;
        o->lat = (float)((a->lat + k * dlat) * 1e-6);
        o->lon = (float)((a->lon + k * dlon) * 1e-6);
        o->value = !b || a->value == MK_NO || b->value == MK_NO ? a->value : (int16_t)lround(a->value + k * (b->value - a->value));
        o->level = a->level;
        if (hypot(dlat, dlon) > 200)
            o->course = (float)fmod(atan2(dlon * cos(o->lat * M_PI / 180), dlat) * 180 / M_PI + 360, 360);
    }
    return on;
}

int mk_log_track(const mk_log *l, int thing, mk_fix *out, int max)
{
    const int used = mk_log_used(l);
    int total = 0, n = 0, seen = 0;
    for (int i = 0; i < used; i++) {
        const mk_fix *f = mk_log_fix(l, i);
        total += f && f->thing == thing;
    }
    const int step = total <= max - 1 ? 1 : (total + max - 2) / (max - 1);
    for (int i = 0; i < used && n < max; i++) {
        const mk_fix *f = mk_log_fix(l, i);
        if (!f || f->thing != thing) continue;
        if (seen++ % step == 0) out[n++] = *f;
    }
    /* Where it is now, whatever the thinning left out. */
    const mk_thing *p = &l->thing[thing];
    if (n && (out[n - 1].t != p->last)) {
        if (n == max) n--;
        out[n++] = (mk_fix){ p->last, p->lat, p->lon, p->value, p->level, (uint16_t)thing, p->gen };
    }
    return n;
}

void mk_log_curve(const mk_log *l, int thing, bool level, uint32_t now, uint32_t span, uint32_t quiet, float *out, int n)
{
    for (int i = 0; i < n; i++) out[i] = NAN;
    if (n < 2 || !span) return;
    const uint32_t from = now > span ? now - span : 0;
    const double per = (double)(n - 1) / (now - from);
    const mk_fix *a = NULL;
    const mk_thing *p = &l->thing[thing];
    const mk_fix last = { .t = p->last, .value = p->value, .level = p->level };
    const int used = mk_log_used(l);
    for (int i = 0; i <= used; i++) {
        const mk_fix *f = i < used ? mk_log_fix(l, i) : &last;
        if (!f || (i < used && f->thing != thing)) continue;
        const int16_t v = level ? f->level : f->value;
        if (v == MK_NO) continue;
        if (f->t >= from && f->t <= now) out[(int)((f->t - from) * per + 0.5)] = v;
        if (a && f->t - a->t <= quiet && f->t > a->t) {
            const float u = level ? a->level : a->value;
            int x0 = (int)((a->t < from ? 0 : a->t - from) * per + 0.5), x1 = (int)((f->t - from) * per + 0.5);
            if (f->t < from) x1 = -1;
            if (x1 >= n) x1 = n - 1;
            for (int x = x0; x <= x1; x++) {
                const double t = from + x / per;
                double k = (t - a->t) / (f->t - a->t);
                k = k < 0 ? 0 : k > 1 ? 1 : k;
                out[x] = (float)(u + k * (v - u));
            }
        }
        a = f;
    }
}

void mk_log_busy(const mk_log *l, uint32_t now, uint32_t span, float *out, int n)
{
    static EXT_RAM_BSS_ATTR uint16_t seen[MK_THINGS];
    static EXT_RAM_BSS_ATTR uint32_t from_t[MK_THINGS];
    memset(out, 0, sizeof(*out) * (size_t)n);
    memset(seen, 0xff, sizeof seen);
    memset(from_t, 0, sizeof from_t);
    const uint32_t from = now > span ? now - span : 0;
    const int used = mk_log_used(l);
    for (int i = 0; i < used; i++) {
        const mk_fix *f = mk_log_fix(l, i);
        if (!f || f->t < from || f->t > now) continue;
        int x = (int)((uint64_t)(f->t - from) * n / (now - from + 1));
        /* On the air all the way from its last fix, when that is not long ago. */
        int x0 = seen[f->thing] != 0xffff && f->t - from_t[f->thing] <= 120 ? seen[f->thing] + 1 : x;
        for (; x0 <= x; x0++) out[x0] += 1;
        seen[f->thing] = (uint16_t)x;
        from_t[f->thing] = f->t;
    }
}
