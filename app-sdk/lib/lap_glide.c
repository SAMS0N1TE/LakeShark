#include "lap_glide.h"
#include <math.h>
#include <string.h>
#define COAST 1000      /* ms a guess goes on without a report */
static float len(l3_vec a) { return sqrtf(l3_dot(a, a)); }
void lap_glide_begin(lap_glide_t *g, bool ahead, float snap) { memset(g, 0, sizeof *g); g->ahead = ahead; g->snap = snap; g->gap = 125; }
static lap_glide_seen where(const lap_glide_t *g, uint32_t t) {
    const lap_glide_seen *a = &g->s[g->n - 1];
    if ((int32_t)(t - a->t) >= 0 || g->n == 1) {        /* past the newest: on at its speed, slower and slower to a stop */
        float dt = (int32_t)(t - a->t) * .001f, most = COAST * .001f;
        dt = dt < 0 ? 0 : dt > most ? most : dt;
        lap_glide_seen o = *a;
        const float ease = dt - dt * dt * dt * dt / (4 * most * most * most);
        o.t = t;
        o.p = l3_add(a->p, l3_scale(a->v, ease));
        if (g->n > 1) {                                 /* and turning on as it turned, for a quarter of a second */
            const lap_glide_seen *b = &g->s[g->n - 2];
            const float gap = (a->t - b->t) * .001f;
            if (gap > .02f && gap < .5f) {
                l3_quat back = {-b->q.x, -b->q.y, -b->q.z, b->q.w}, d = l3_quat_mul(a->q, back);
                if (d.w < 0) d = (l3_quat){-d.x, -d.y, -d.z, -d.w};
                const float k = fminf(dt, .25f) / gap;
                const int whole = (int)k;
                o.q = l3_quat_mul(l3_quat_slerp((l3_quat){0, 0, 0, 1}, d, k - (float)whole), a->q);
                for (int i = 0; i < whole; i++) o.q = l3_quat_mul(d, o.q);
            }
        }
        return o;
    }
    int i = g->n - 1;
    while (i > 0 && (int32_t)(t - g->s[i].t) < 0) i--;
    const lap_glide_seen *b = &g->s[i], *c = &g->s[i + 1];
    if ((int32_t)(t - b->t) <= 0) { lap_glide_seen o = *b; o.t = t; return o; }
    const float T = (c->t - b->t) * .001f, k = (t - b->t) * .001f / T, k2 = k * k, k3 = k2 * k;
    lap_glide_seen o = {t, {0, 0, 0}, {0, 0, 0}, l3_quat_slerp(b->q, c->q, k)};
    /* a curve that leaves and arrives at the reported speeds; a straight line when they do not fit the way made */
    const l3_vec way = l3_sub(c->p, b->p);
    const bool fits = len(l3_sub(l3_scale(l3_add(b->v, c->v), .5f * T), way)) < .5f * len(way) + .001f;
    if (fits)
        o.p = l3_add(l3_add(l3_scale(b->p, 2 * k3 - 3 * k2 + 1), l3_scale(b->v, (k3 - 2 * k2 + k) * T)),
                     l3_add(l3_scale(c->p, 3 * k2 - 2 * k3), l3_scale(c->v, (k3 - k2) * T)));
    else o.p = l3_add(b->p, l3_scale(way, k));
    o.v = l3_scale(way, 1 / T);
    return o;
}
float lap_glide_behind(const lap_glide_t *g) {
    const float b = g->late + g->gap * 1.15f + 20;
    return b < 120 ? 120 : b > 900 ? 900 : b;
}
static uint32_t due(const lap_glide_t *g, uint32_t now) { return g->ahead ? now : now - (uint32_t)lap_glide_behind(g); }
bool lap_glide_add(lap_glide_t *g, const lap_glide_seen *r, uint32_t now) {
    int i = g->n;
    while (i > 0 && (int32_t)(r->t - g->s[i - 1].t) < 0) i--;
    if (i > 0 && g->s[i - 1].t == r->t) return false;
    if (g->n == LAP_GLIDE_KEEP && !i) return false;
    lap_glide_seen before;
    const bool had = g->on;
    if (had) before = where(g, due(g, g->last));
    const float late = (float)(int32_t)(now - r->t);
    g->late += (late - g->late) * (late > g->late ? .4f : .02f);       /* quick to believe it is late, slow to forget */
    if (g->late < 0) g->late = 0;
    if (g->late > 900) g->late = 900;
    if (g->n && i == g->n) {
        const float gap = (float)(r->t - g->s[g->n - 1].t);
        if (gap < 1500) g->gap += (gap - g->gap) * (gap > g->gap ? .3f : .04f);
    }
    if (g->n == LAP_GLIDE_KEEP) { memmove(g->s, g->s + 1, sizeof g->s[0] * (LAP_GLIDE_KEEP - 1)); g->n--; i--; }
    memmove(g->s + i + 1, g->s + i, sizeof g->s[0] * (size_t)(g->n - i));
    g->s[i] = *r;
    g->n++;
    if (had) {                                          /* seen from the same moment it must not jump */
        const lap_glide_seen after = where(g, due(g, g->last));
        g->off = l3_add(g->off, l3_sub(before.p, after.p));
        if (g->snap > 0 && len(g->off) > g->snap) g->off = l3v(0, 0, 0);
    }
    return true;
}
bool lap_glide_at(lap_glide_t *g, uint32_t now, lap_glide_seen *out) {
    if (!g->n) return false;
    if (g->on && (int32_t)(now - g->last) > 0) {
        const float dt = (now - g->last) * .001f;
        g->off = l3_scale(g->off, expf(-dt / (g->ahead ? .12f : .08f)));
    }
    g->last = now;
    g->on = true;
    *out = where(g, due(g, now));
    out->p = l3_add(out->p, g->off);
    g->shown = out->p;
    return true;
}
uint32_t lap_glide_quiet(const lap_glide_t *g, uint32_t now) { return g->n && (int32_t)(now - g->s[g->n - 1].t) > 0 ? now - g->s[g->n - 1].t : 0; }
