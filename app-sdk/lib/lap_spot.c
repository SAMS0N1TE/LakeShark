#include "lap_spot.h"
#include <math.h>
#include <stdint.h>
#include <string.h>

#define G LAP_SPOT_GRID
#define NOISE 6.0f                      /* dB a level strays from the smooth fall: walls, cars, the holder */
#define TOGETHER 25.0f                  /* metres over which the same wall is in the way: closer levels say less */

/* log10 of x to 0.004, a tenth of the library call's time */
static float log10_quick(float x)
{
    union { float f; uint32_t u; } v = { x };
    const float e = (float)((int)(v.u >> 23) - 127);
    v.u = (v.u & 0x7fffff) | 0x3f800000;
    const float m = v.f;
    return (e + ((-0.33333333f * m + 2.0f) * m - 1.66666667f)) * 0.30103f;
}

typedef struct { float e, n, step; } sheet_t;       /* the grid's corner cell and its spacing */

/* The log of how likely a place is silent with this mean level there, a step of 1 dB from -130 dBm up. Three times of
   ten it is missed however loud: a scan comes round every few seconds, a car moves on. */
#define STEPS 80
static void silence(float *t)
{
    for (int i = 0; i < STEPS; i++) t[i] = logf(0.3f + 0.7f / (1 + expf(1.7f * (i - 130 - LAP_SPOT_FLOOR) / (NOISE + 2))));
}

static void fill(const lap_spot_heard_t *p, int all, int n, float weight, float at_1m, sheet_t s, float *w)
{
    static const float FALL[3] = { 22, 30, 38 };    /* dB for ten times the distance: open street to houses between */
    const float some = weight * n / (NOISE * NOISE), prior = isfinite(at_1m) ? 1 / 64.0f : 0;
    float best = -1e30f, mute[STEPS];
    silence(mute);
    for (int y = 0; y < G; y++) for (int x = 0; x < G; x++) {
        const float e = s.e + x * s.step, no = s.n + y * s.step;
        float sl = 0, sll = 0, sd = 0, sdd = 0, sld = 0, near = 1e30f, quiet[LAP_SPOT_MOST];
        int h = 0;
        for (int i = 0; i < all; i++) {
            const float a = p[i].e - e, b = p[i].n - no;
            const float m = a * a + b * b + 16.0f, l = 0.5f * log10_quick(m), d = p[i].dbm;     /* never nearer than 4 m */
            if (!isfinite(d)) { quiet[h++] = l; continue; }
            if (m < near) near = m;
            sl += l; sll += l * l; sd += d; sdd += d * d; sld += l * d;
        }
        float sum = 0, top = -1e30f, one[3];
        for (int k = 0; k < 3; k++) {
            const float f = FALL[k], mean = (sd + f * sl) / n;
            const float square = sdd + 2 * f * sld + f * f * sll - n * mean * mean;
            float q = -0.5f * weight * square / (NOISE * NOISE), from = mean;
            if (prior > 0) {
                q -= 0.5f * (mean - at_1m) * (mean - at_1m) / (1 / prior + 1 / some);
                from = (mean * some + at_1m * prior) / (some + prior);
            }
            float miss = 0;
            for (int i = 0; i < h; i++) { const int t = (int)(from - f * quiet[i] + 130.5f); miss += mute[t < 0 ? 0 : t >= STEPS ? STEPS - 1 : t]; }
            q += miss * (weight < 0.5f ? 0.5f : weight);
            one[k] = q;
            if (q > top) top = q;
        }
        for (int k = 0; k < 3; k++) sum += expf(one[k] - top);
        /* What a road hears mostly stands along it: at 40 m from the nearest hearing half as likely, at 120 m a tenth. */
        const float q = top + logf(sum / (1 + near / 1600));
        w[y * G + x] = q;
        if (q > best) best = q;
    }
    float sum = 0;
    for (int i = 0; i < G * G; i++) { w[i] = w[i] < best - 20 ? 0 : expf(w[i] - best); sum += w[i]; }
    for (int i = 0; i < G * G; i++) w[i] /= sum;
}

/* The middle of what lies on one side of the line, and the radius that holds two thirds of it. side 0: all. */
static float middle(const float *w, sheet_t s, float le, float ln, float ue, float un, int side, float *e, float *n, float *err)
{
    float m = 0, me = 0, mn = 0;
    for (int y = 0; y < G; y++) for (int x = 0; x < G; x++) {
        const float a = s.e + x * s.step, b = s.n + y * s.step, off = (a - le) * un - (b - ln) * ue;
        if (side && (off < 0) != (side < 0)) continue;
        const float v = w[y * G + x];
        m += v; me += v * a; mn += v * b;
    }
    if (m <= 0) { *err = NAN; return 0; }
    *e = me / m; *n = mn / m;
    float ring[64] = { 0 };
    const float wide = G * s.step / 64;
    for (int y = 0; y < G; y++) for (int x = 0; x < G; x++) {
        const float a = s.e + x * s.step, b = s.n + y * s.step, off = (a - le) * un - (b - ln) * ue;
        if (side && (off < 0) != (side < 0)) continue;
        int r = (int)(hypotf(a - *e, b - *n) / wide);
        ring[r > 63 ? 63 : r] += w[y * G + x];
    }
    float held = 0; int r = 0;
    while (r < 63 && held + ring[r] < 0.68f * m) held += ring[r++];
    /* Half as wide again: on the test's made-up streets, which do not fall as smoothly as this sum believes, the bare
       ring held the true place 36 to 60 times of a hundred. */
    *err = 1.5f * fmaxf((r + (ring[r] > 0 ? (0.68f * m - held) / ring[r] : 0)) * wide, s.step * 0.6f);
    return m;
}

int lap_spot_find(const lap_spot_heard_t *p, int all, float at_1m, float *w, lap_spot_t *o)
{
    o->e = o->n = o->err = o->e2 = o->n2 = o->err2 = NAN; o->share = 1;
    if (all > LAP_SPOT_MOST) all = LAP_SPOT_MOST;
    int n = 0, last = -1;
    float ce = 0, cn = 0, e0 = 1e30f, e1 = -1e30f, n0 = 1e30f, n1 = -1e30f, way = 0;
    for (int i = 0; i < all; i++) {
        if (!isfinite(p[i].dbm)) continue;
        ce += p[i].e; cn += p[i].n; n++;
        e0 = fminf(e0, p[i].e); e1 = fmaxf(e1, p[i].e); n0 = fminf(n0, p[i].n); n1 = fmaxf(n1, p[i].n);
        if (last >= 0) way += fminf(hypotf(p[i].e - p[last].e, p[i].n - p[last].n), TOGETHER);
        last = i;
    }
    if (n < LAP_SPOT_LEAST) return LAP_SPOT_FEW;
    ce /= n; cn /= n;
    if (hypotf(e1 - e0, n1 - n0) < 40) return LAP_SPOT_FEW;
    const float weight = fminf(1, fmaxf(way / TOGETHER + 1, 3) / n);
    /* the line the places lie along: a straight road cannot tell its two sides apart */
    float see = 0, snn = 0, sen = 0;
    for (int i = 0; i < all; i++) if (isfinite(p[i].dbm)) { const float a = p[i].e - ce, b = p[i].n - cn; see += a * a; snn += b * b; sen += a * b; }
    const float turn = 0.5f * atan2f(2 * sen, see - snn), ue = cosf(turn), un = sinf(turn);
    const float room = 180;
    sheet_t s = { e0 - room, n0 - room, fmaxf(e1 - e0, n1 - n0) / (G - 1) + 2 * room / (G - 1) };
    s.e = (e0 + e1) / 2 - s.step * (G - 1) / 2; s.n = (n0 + n1) / 2 - s.step * (G - 1) / 2;
    for (int look = 0; look < 3; look++) {
        fill(p, all, n, weight, at_1m, s, w);
        /* again, closer, over what is left standing */
        int x0 = G, x1 = -1, y0 = G, y1 = -1; float top = 0;
        for (int i = 0; i < G * G; i++) if (w[i] > top) top = w[i];
        for (int i = 0; i < G * G; i++) if (w[i] > top * 0.01f) {
            const int x = i % G, y = i / G;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
        const int span = (x1 - x0 > y1 - y0 ? x1 - x0 : y1 - y0) + 3;
        if (look == 2 || span > G * 3 / 4) break;
        const float step = s.step * span / (G - 1);
        s.e += s.step * (x0 + x1) / 2 - step * (G - 1) / 2; s.n += s.step * (y0 + y1) / 2 - step * (G - 1) / 2; s.step = step;
    }
    float le, ln, lr, re, rn, rr;
    const float left = middle(w, s, ce, cn, ue, un, -1, &le, &ln, &lr), right = middle(w, s, ce, cn, ue, un, 1, &re, &rn, &rr);
    const float less = fminf(left, right) / (left + right);
    if (less > 0.08f && hypotf(le - re, ln - rn) > (lr + rr) * 0.67f) {
        const int l = left > right;
        o->e = l ? le : re; o->n = l ? ln : rn; o->err = l ? lr : rr;
        o->e2 = l ? re : le; o->n2 = l ? rn : ln; o->err2 = l ? rr : lr;
        o->share = 1 - less;
        return o->err > LAP_SPOT_RING ? LAP_SPOT_WIDE : LAP_SPOT_SIDES;
    }
    middle(w, s, ce, cn, ue, un, 0, &o->e, &o->n, &o->err);
    return o->err > LAP_SPOT_RING ? LAP_SPOT_WIDE : LAP_SPOT_PLACE;
}
