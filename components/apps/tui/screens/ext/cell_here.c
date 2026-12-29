/* See cell_here.h. */
#include "cell_here.h"
#include "cell_core.h"
#include <math.h>
#include <string.h>

static uint32_t key_of(const cell_entry_t *e) { return CELL_VISIT_KEY(e->hz, e->tdd, e->pci); }
typedef struct { const lap_visit_t *visit; uint8_t source; } look_t;        /* source 0: any */
/* Was the whole band this channel is in searched in that visit, with that receiver? */
static int looked(uint32_t key, void *ctx)
{
    const look_t *l = ctx;
    /* Any row that holds it, also one of another region: it was listened to. */
    for (uint32_t rows = cell_rows_at(CELL_VISIT_HZ(key)); rows; rows &= rows - 1) {
        const lap_visit_thing_t *t = lap_visit_find(l->visit, CELL_VISIT_BAND(__builtin_ctz(rows)));
        if (t && (!l->source || t->kind == l->source)) return 1;
    }
    return 0;
}
bool cell_looked(const lap_visit_t *visit, uint32_t hz)
{
    look_t l = { visit, 0 };
    return looked(CELL_VISIT_KEY(hz, false, 0), &l);
}
static int weakest(const lap_visit_t *v, uint8_t source)
{
    int low = 0;
    for (int i = 0; i < v->n; i++) if (v->thing[i].kind == source && !CELL_VISIT_IS_BAND(v->thing[i].key) && v->thing[i].level < low) low = v->thing[i].level;
    return low;
}
void cell_here(const cell_entry_t *rows, unsigned n, const lap_visit_t *now, const lap_visit_t *last, uint8_t source,
               cell_here_t *out, uint8_t *how, int16_t *db10)
{
    memset(out, 0, sizeof(*out));
    memset(how, 0, n);
    memset(db10, 0, n * sizeof(*db10));
    if (!now) return;
    out->visit = true;
    if (!last) return;
    out->before = true;
    out->last_at = last->at;
    look_t then = { last, 0 }, here = { now, source };
    for (int i = 0; i < now->n; i++) {
        const lap_visit_thing_t *t = &now->thing[i];
        if (CELL_VISIT_IS_BAND(t->key)) continue;
        int d;
        int h = lap_visits_change(now, last, i, &d);
        then.source = t->kind;
        if (h == LAP_VISIT_NEW && (!looked(t->key, &then) || t->level < weakest(last, t->kind) + LAP_VISIT_STEP)) h = 0;
        out->news += h == LAP_VISIT_NEW; out->up += h == LAP_VISIT_UP; out->down += h == LAP_VISIT_DOWN; out->same += h == LAP_VISIT_SAME || h == LAP_VISIT_THERE;
        for (unsigned k = 0; k < n; k++) if (key_of(&rows[k]) == t->key) { how[k] = (uint8_t)h; db10[k] = (int16_t)d; break; }
    }
    const int edge = weakest(now, source) + LAP_VISIT_STEP;
    for (int k = 0; k < last->n; k++) {
        const lap_visit_thing_t *t = &last->thing[k];
        if (CELL_VISIT_IS_BAND(t->key) || t->kind != source || t->level < edge || !lap_visits_gone(now, last, k, looked, &here)) continue;
        unsigned at = out->lost < CELL_LOST ? out->lost++ : CELL_LOST - 1;
        if (at == CELL_LOST - 1 && out->gone[at].key && out->gone[at].level10 >= t->level) continue;
        for (; at && out->gone[at - 1].level10 < t->level; at--) out->gone[at] = out->gone[at - 1];
        out->gone[at].key = t->key; out->gone[at].level10 = t->level;
    }
}

void cell_mast(const cell_entry_t *e, const cell_bearing_t *b, unsigned n, bool have, double lat, double lon, cell_mast_t *out)
{
    memset(out, 0, sizeof(*out));
    lap_cross_line_t line[LAP_CROSS_LINES];
    int lines = 0;
    float apart = 0;                    /* two bearings from one spot cross where you stand: that says nothing */
    double nearest = 1e12;
    const double r = cos(lat * M_PI / 180);
    for (unsigned i = 0; i < n && lines < LAP_CROSS_LINES; i++) {
        if (b[i].pci / 3 != e->pci / 3) continue;
        /* The numbers come round again: a place far from where the cell was heard means another tower. */
        if (e->fix && cell_entry_metres(e, b[i].lat, b[i].lon) > 32000) continue;
        line[lines++] = (lap_cross_line_t){ b[i].lat, b[i].lon, b[i].deg, b[i].sigma };
        for (int k = 0; k < lines - 1; k++) {
            const float m = lap_visits_metres((int32_t)(line[k].lat * 1e6), (int32_t)(line[k].lon * 1e6), (int32_t)(b[i].lat * 1e6), (int32_t)(b[i].lon * 1e6));
            if (m > apart) apart = m;
        }
        const double y = (b[i].lat - lat) * 111195, x = (b[i].lon - lon) * 111195 * r, far = have ? floor(hypot(x, y) / 100) : 0;
        if (lines == 1 || far < nearest || (far == nearest && b[i].sigma < out->best.sigma)) { nearest = far; out->best = b[i]; }
    }
    out->lines = lines;
    out->crossed = apart >= 60 && lap_cross(line, lines, &out->at) == LAP_CROSS_OK && out->at.worst <= 3;
}
