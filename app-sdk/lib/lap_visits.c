/* SPDX-License-Identifier: GPL-3.0-or-later */
/* See lap_visits.h. */
#include "lap_visits.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

float lap_visits_metres(int32_t lat6, int32_t lon6, int32_t to_lat6, int32_t to_lon6)
{
    const float up = (float)(to_lat6 - lat6) * 0.111195f;
    float over = (float)to_lon6 - (float)lon6;
    if (over > 180e6f) over -= 360e6f;
    if (over < -180e6f) over += 360e6f;
    over *= 0.111195f * cosf((float)lat6 * 1.7453293e-8f);
    return sqrtf(up * up + over * over);
}
static int near_by(const lap_visit_t *a, const lap_visit_t *b)
{
    return a->placed && b->placed && lap_visits_metres(a->lat6, a->lon6, b->lat6, b->lon6) < LAP_VISIT_NEAR_M;
}
void lap_visits_init(lap_visits_t *v, lap_visit_t *room, int max)
{
    memset(v, 0, sizeof(*v));
    v->room = room; v->max = max;
}
/* Full: the oldest of the place with the most visits goes, so one place cannot push out the rest. */
static void keep(lap_visits_t *v, const lap_visit_t *one)
{
    if (v->max <= 0) return;
    if (v->n == v->max) {
        int out = 0, most = 0;
        for (int i = 0; i < v->n; i++) {
            int same = 1;
            for (int k = i + 1; k < v->n; k++) same += near_by(&v->room[i], &v->room[k]);
            if (same > most) { most = same; out = i; }
        }
        memmove(&v->room[out], &v->room[out + 1], (size_t)(v->n - 1 - out) * sizeof(v->room[0]));
        v->n--;
    }
    v->room[v->n++] = *one;
}
int lap_visits_end(lap_visits_t *v)
{
    if (!v->open) return 0;
    v->open = 0;
    v->now.stay = v->last_s - v->from_s;
    if (!v->now.n || !v->now.placed || v->now.stay < LAP_VISIT_STAY_S) return 0;     /* no place: it could never be found again */
    keep(v, &v->now);
    v->revision++;
    return 1;
}
int lap_visits_put(lap_visits_t *v, const lap_visit_here_t *h, uint32_t key, int level, int kind)
{
    int began = 0;
    if (v->open && (h->up_s - v->last_s > LAP_VISIT_GAP_S ||
                    (h->placed && v->now.placed && lap_visits_metres(v->now.lat6, v->now.lon6, h->lat6, h->lon6) > LAP_VISIT_NEAR_M))) lap_visits_end(v);
    if (!v->open) {
        memset(&v->now, 0, sizeof(v->now));
        v->open = began = 1;
        v->from_s = h->up_s;
        lap_visit_t *o = v->n ? &v->room[v->n - 1] : NULL;
        if (o && h->placed && h->unix_s && o->at && h->unix_s >= o->at + o->stay && h->unix_s - o->at - o->stay <= LAP_VISIT_GAP_S &&
            lap_visits_metres(o->lat6, o->lon6, h->lat6, h->lon6) < LAP_VISIT_NEAR_M) {
            v->now = *o;                /* the same visit, cut by a restart */
            v->from_s = h->up_s - (h->unix_s - o->at);
            v->n--;
        }
    }
    v->last_s = h->up_s;
    v->now.stay = v->last_s - v->from_s;
    if (!v->now.at && h->unix_s) v->now.at = h->unix_s - v->now.stay;
    if (!v->now.placed && h->placed) { v->now.placed = 1; v->now.lat6 = h->lat6; v->now.lon6 = h->lon6; }
    lap_visit_thing_t *t = (lap_visit_thing_t *)lap_visit_find(&v->now, key);
    if (!t) {
        if (v->now.n == LAP_VISIT_THINGS) { if (v->now.more < 65535) v->now.more++; return began; }
        t = &v->now.thing[v->now.n++];
        *t = (lap_visit_thing_t){ key, (int16_t)level, (uint8_t)kind, 0 };
    } else if (t->kind != kind) { t->kind = (uint8_t)kind; t->level = (int16_t)level; }     /* another receiver: its scale from here on */
    else if (level > t->level) t->level = (int16_t)level;
    if (t->looks < 255) t->looks++;
    return began;
}
const lap_visit_t *lap_visits_here(const lap_visits_t *v, int k)
{
    if (!v->open) return NULL;
    for (int i = v->n - 1; i >= 0; i--) if (near_by(&v->room[i], &v->now) && k-- == 0) return &v->room[i];
    return NULL;
}
const lap_visit_t *lap_visits_before(const lap_visits_t *v) { return lap_visits_here(v, 0); }
const lap_visit_thing_t *lap_visit_find(const lap_visit_t *visit, uint32_t key)
{
    for (int i = 0; visit && i < visit->n; i++) if (visit->thing[i].key == key) return &visit->thing[i];
    return NULL;
}
int lap_visits_change(const lap_visit_t *now, const lap_visit_t *last, int i, int *db)
{
    if (db) *db = 0;
    if (!last || i < 0 || i >= now->n) return 0;
    const lap_visit_thing_t *a = &now->thing[i], *b = lap_visit_find(last, a->key);
    if (!b) return last->more ? 0 : LAP_VISIT_NEW;      /* that list was cut short: it may have been here */
    if (!a->kind || a->kind != b->kind) return LAP_VISIT_THERE;
    const int d = a->level - b->level;
    if (db) *db = d;
    return d >= LAP_VISIT_STEP ? LAP_VISIT_UP : d <= -LAP_VISIT_STEP ? LAP_VISIT_DOWN : LAP_VISIT_SAME;
}
int lap_visits_gone(const lap_visit_t *now, const lap_visit_t *last, int k, int (*looked)(uint32_t, void *), void *ctx)
{
    if (!last || k < 0 || k >= last->n || !looked || now->more) return 0;
    const uint32_t key = last->thing[k].key;
    return !lap_visit_find(now, key) && looked(key, ctx);
}
size_t lap_visits_line(const lap_visit_t *o, char *out, size_t cap)
{
    int n = snprintf(out, cap, "visit1 %lu %lu %ld %ld %u %u", (unsigned long)o->at, (unsigned long)o->stay, (long)o->lat6, (long)o->lon6, o->more, o->n);
    for (int i = 0; i < o->n && n > 0 && (size_t)n < cap; i++)
        n += snprintf(out + n, cap - (size_t)n, " %lx:%d:%u:%u", (unsigned long)o->thing[i].key, o->thing[i].level, o->thing[i].kind, o->thing[i].looks);
    if (n > 0 && (size_t)n < cap) n += snprintf(out + n, cap - (size_t)n, " .");      /* a line torn by a power cut has no end */
    if (n <= 0 || (size_t)n >= cap) { if (cap) out[0] = 0; return 0; }
    return (size_t)n;
}
static int number(const char **p, int base, int end, long long lo, long long hi, long long *out)
{
    char *q;
    if (**p == ' ') return 0;
    *out = strtoll(*p, &q, base);
    if (q == *p || *out < lo || *out > hi) return 0;
    if (end ? *q != end : (*q && *q != ' ' && *q != '\n' && *q != '\r')) return 0;
    *p = *q == end || *q == ' ' ? q + 1 : q;
    return 1;
}
int lap_visits_parse(lap_visits_t *v, const char *line)
{
    static const long long LO[6] = { 0, 0, -90000000, -180000000, 0, 1 }, HI[6] = { 0xFFFFFFFFLL, 0xFFFFFFFFLL, 90000000, 180000000, 65535, LAP_VISIT_THINGS };
    long long f[6], t[4];
    if (strncmp(line, "visit1 ", 7)) return 0;
    const char *p = line + 7;
    for (int i = 0; i < 6; i++) if (!number(&p, 10, i < 5 ? ' ' : 0, LO[i], HI[i], &f[i])) return 0;
    lap_visit_t o;
    memset(&o, 0, sizeof(o));
    o.at = (uint32_t)f[0]; o.stay = (uint32_t)f[1]; o.lat6 = (int32_t)f[2]; o.lon6 = (int32_t)f[3]; o.more = (uint16_t)f[4]; o.placed = 1;
    for (int i = 0; i < (int)f[5]; i++) {
        if (!number(&p, 16, ':', 0, 0xFFFFFFFFLL, &t[0]) || !number(&p, 10, ':', -32768, 32767, &t[1]) ||
            !number(&p, 10, ':', 0, 255, &t[2]) || !number(&p, 10, 0, 0, 255, &t[3])) return 0;     /* cut off: none of it */
        o.thing[o.n++] = (lap_visit_thing_t){ (uint32_t)t[0], (int16_t)t[1], (uint8_t)t[2], (uint8_t)t[3] };
    }
    if (*p != '.') return 0;
    keep(v, &o);
    return 1;
}
