/* See lap_pass.h. */
#include "lap_pass.h"
#include <math.h>
#include <stddef.h>

#define EARTH 6371.0f                   /* km */
#define MU    398600.4f                 /* km3/s2 */
#define LIGHT 299792.458f               /* km/s */
#define DEG   57.29578f

static float turn(float alt) { const float r = EARTH + alt; return sqrtf(MU / (r * r * r)); }
float lap_pass_period(float alt_km) { return 6.2831853f / turn(alt_km); }

static void at(double carrier, float alt, float cos_side, float dt, float *km, float *deg, float *hz)
{
    const float r = EARTH + alt, w = turn(alt), cg = cos_side * cosf(w * dt);
    const float d = sqrtf(EARTH * EARTH + r * r - 2 * EARTH * r * cg);
    if (km) *km = d;
    if (deg) *deg = asinf((r * cg - EARTH) / d) * DEG;
    if (hz) *hz = (float)(-carrier / LIGHT) * (EARTH * r * cos_side * w * sinf(w * dt) / d);
}
void lap_pass_at(const lap_pass_t *p, float t, float *km, float *deg, float *hz)
{
    at(p->carrier_hz, p->alt_km, cosf(p->side), t - p->t0, km, deg, hz);
}
float lap_pass_height(float alt_km, float km)
{
    const float r = EARTH + alt_km, s = (r * r - EARTH * EARTH - km * km) / (2 * EARTH * km);
    return asinf(s > 1 ? 1 : s < -1 ? -1 : s) * DEG;
}
lap_pass_t lap_pass_make(double carrier_hz, float alt_km, float t0, float near_km)
{
    const float r = EARTH + alt_km, c = (EARTH * EARTH + r * r - near_km * near_km) / (2 * EARTH * r);
    return (lap_pass_t){ .carrier_hz = carrier_hz, .alt_km = alt_km, .t0 = t0, .near_km = near_km, .side = acosf(c > 1 ? 1 : c < -1 ? -1 : c),
                         .top_deg = lap_pass_height(alt_km, near_km) };
}
float lap_pass_half(const lap_pass_t *p)
{
    const float c = EARTH / (EARTH + p->alt_km) / cosf(p->side);
    return c < 1 ? acosf(c) / turn(p->alt_km) : 0;
}
/* The readings with the sine and cosine of their own turn worked out once: the
   search then needs no more than a root for each. */
typedef struct { int n; float r, k, far, max_off, c[LAP_PASS_READINGS], s[LAP_PASS_READINGS], hz[LAP_PASS_READINGS]; } work_t;

/* How badly this t0 and side fit, readings that lie far off counted only so far;
   the receiver's own error falls out as the middle. */
static float cost(const work_t *q, int passes, float wt0, float side, float *offset, int *used)
{
    const float cs = cosf(side), c0 = cosf(wt0), s0 = sinf(wt0), rr = EARTH * EARTH + q->r * q->r, er = EARTH * q->r * cs, far = q->far;
    float off = 0, sum = 0, d[LAP_PASS_READINGS];
    int k = 0;
    for (int i = 0; i < q->n; i++) {
        const float c = q->c[i] * c0 + q->s[i] * s0, s = q->s[i] * c0 - q->c[i] * s0;       /* of the turn since t0 */
        d[i] = q->hz[i] + q->k * er * s / sqrtf(rr - 2 * er * c);
    }
    for (int pass = 0; pass <= passes; pass++) {
        float s = 0;
        k = 0;
        sum = 0;
        for (int i = 0; i < q->n; i++) {
            const float e = d[i] - off;
            if (pass && fabsf(e) > far) { sum += far * far; continue; }
            s += e; sum += e * e; k++;
        }
        if (pass < passes && k) off += s / (float)k;
        if (off > q->max_off) off = q->max_off;
        if (off < -q->max_off) off = -q->max_off;
    }
    *offset = off;
    if (used) *used = k;
    return sum / (float)q->n;
}
bool lap_pass_fit(const lap_pass_obs_t *o, int n, double carrier_hz, float alt_km, float max_offset_hz, lap_pass_t *out)
{
    if (n < 5) return false;
    float first = o[0].t, last = o[0].t;
    for (int i = 1; i < n; i++) { first = fminf(first, o[i].t); last = fmaxf(last, o[i].t); }
    if (last - first < 20) return false;
    const float limb = acosf(EARTH / (EARTH + alt_km)), far = fmaxf(300, (float)(carrier_hz * 5e-7)), w = turn(alt_km);
    const float reach = limb / w;
    work_t q = { .n = n < LAP_PASS_READINGS ? n : LAP_PASS_READINGS, .r = EARTH + alt_km, .far = far, .max_off = max_offset_hz,
                 .k = (float)(carrier_hz / LIGHT) * w };
    for (int i = 0; i < q.n; i++) {                 /* more than fit: evenly thinned */
        const lap_pass_obs_t *v = &o[q.n == n ? i : i * (n - 1) / (q.n - 1)];
        q.c[i] = cosf(w * (v->t - first)); q.s[i] = sinf(w * (v->t - first)); q.hz[i] = v->hz;
    }
    float best = 1e30f, t0 = 0, side = 0, off = 0, dt = 12, ds = limb / 10;
    for (float t = last - reach; t <= first + reach; t += dt)
        for (int k = 0; k < 10; k++) {
            float f;
            const float c = cost(&q, 1, w * (t - first), ds * (float)k, &f, NULL);
            if (c < best) { best = c; t0 = t; side = ds * (float)k; off = f; }
        }
    if (best > 1e29f) return false;
    best = 1e30f;                                   /* from here on with the wrong ones left out */
    for (int turns = 0; turns < 60 && (dt > 0.05f || ds > 0.0005f); turns++) {
        bool better = false;
        static const signed char D[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { -1, -1 }, { 1, -1 }, { -1, 1 } };
        const float t1 = t0, s1 = side;
        for (int k = 0; k < 8; k++) {
            float f, s = fabsf(s1 + ds * D[k][1]);
            const float t = t1 + dt * D[k][0];
            if (s > limb) continue;
            const float c = cost(&q, 2, w * (t - first), s, &f, NULL);
            if (c < best) { best = c; t0 = t; side = s; off = f; better = true; }
        }
        if (!better) { dt *= 0.5f; ds *= 0.5f; }
    }
    *out = (lap_pass_t){ .carrier_hz = carrier_hz, .alt_km = alt_km, .t0 = t0, .side = side };
    best = cost(&q, 2, w * (t0 - first), side, &off, &out->used);
    out->offset_hz = off;
    out->rms_hz = sqrtf(fmaxf(0, best * (float)q.n - (float)(q.n - out->used) * far * far) / (float)(out->used ? out->used : 1));
    if (out->used * 2 < q.n || out->used < 5) return false;
    lap_pass_at(out, t0, &out->near_km, &out->top_deg, NULL);
    /* Give or take: how far t0 (then the side) can go before the misfit grows by
       more than chance, the other one following along. */
    const float grown = best + 6 * fmaxf(best, 900) / (float)out->used;
    float f, worst_t = 0, near = out->near_km, far_km = out->near_km;
    for (int k = 0; k <= 12; k++) {
        const float s = limb * (float)k / 12;
        float bt = t0, bc = 1e30f, step = 32;
        while (step > 0.5f) {
            float was = bt;
            for (int j = -1; j <= 1; j++) {
                const float c = cost(&q, 2, w * (was + step * (float)j - first), s, &f, NULL);
                if (c < bc) { bc = c; bt = was + step * (float)j; }
            }
            if (bt == was) step *= 0.5f;
        }
        if (bc > grown) continue;
        lap_pass_t other = *out;
        float km;
        other.side = s;
        lap_pass_at(&other, t0, &km, NULL, NULL);
        near = fminf(near, km); far_km = fmaxf(far_km, km);
        worst_t = fmaxf(worst_t, fabsf(bt - t0));
    }
    for (float d = 1; d < 512; d *= 1.5f) {
        if (cost(&q, 2, w * (t0 + d - first), side, &f, NULL) > grown &&
            cost(&q, 2, w * (t0 - d - first), side, &f, NULL) > grown) { worst_t = fmaxf(worst_t, d); break; }
        if (d * 1.5f >= 512) worst_t = 512;
    }
    out->t0_err = fmaxf(last < t0 ? 1.6f * worst_t : worst_t, 2);       /* before it was nearest the end of the curve is a forecast */
    out->near_err = fmaxf(far_km - near, (last < t0 + 20 ? 0.10f : 0.05f) * out->near_km) / 2;     /* the circle, its height and the still earth cost that much */
    out->top_err = fmaxf(1, (lap_pass_height(alt_km, out->near_km - out->near_err) - lap_pass_height(alt_km, out->near_km + out->near_err)) / 2);
    /* It must have been over the horizon while it was heard, and a satellite's
       curve is smooth: what is left over is only the reading's own error. */
    const float up = lap_pass_half(out) + 40;
    out->sure = out->t0_err < 45 && out->near_err < 0.35f * out->near_km && first > t0 - up && last < t0 + up &&
                out->rms_hz < 60 + (float)(carrier_hz * 1e-7);
    return true;
}
