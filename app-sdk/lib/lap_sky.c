/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lap_sky.h"
#include <math.h>
#include <string.h>

#define RAD 0.017453292519943295

/* Floats, since an app gets no double sine: the differences are taken first, so near places keep their inches. */
void lap_sky_to(double lat0, double lon0, double lat1, double lon1, float *deg, float *m)
{
    const float dp = (float)((lat1 - lat0) * RAD), d = (float)((lon1 - lon0) * RAD);
    const float c0 = cosf((float)(lat0 * RAD)), c1 = cosf((float)(lat1 * RAD)), sa = sinf(dp / 2), sb = sinf(d / 2);
    const float h = sa * sa + c0 * c1 * sb * sb;
    if (m) *m = 12742000.0f * asinf(sqrtf(h < 1 ? h : 1));
    if (deg) {
        const float b = atan2f(sinf(d) * c1, sinf(dp) + 2 * sinf((float)(lat0 * RAD)) * c1 * sb * sb) / (float)RAD;
        *deg = b < 0 ? b + 360 : b;
    }
}

float lap_sky_angle(const lap_sky_up_t *h, float m, float *err)
{
    if (err) *err = NAN;
    if (!h || h->from == LAP_SKY_NONE || !isfinite(h->up) || !isfinite(m)) return NAN;
    /* How far off "up" may be: its own height is given to a few metres, and the land there is not at your level. 4 %
       of the way is gentle hills; two GPS heights are about 15 m off each other. */
    float off;
    if (h->from == LAP_SKY_SEA) off = 15;
    else {
        const float to = h->from == LAP_SKY_TAKEOFF ? h->from_m : m;
        if (!isfinite(to)) return NAN;
        off = 4 + 0.04f * to;
    }
    /* A circle of 5 m around each place, which matters straight overhead. */
    const float r2 = m * m + h->up * h->up;
    if (r2 < 1) return NAN;
    const float e = sqrtf(m * m * off * off + h->up * h->up * 50) / r2 / (float)RAD;
    if (e > LAP_SKY_VAGUE) return NAN;
    if (err) *err = e;
    return atan2f(h->up, m) / (float)RAD;
}

int lap_sky_pass(const lap_sky_point_t *p, int n, double now, float here_m, lap_sky_pass_t *out)
{
    memset(out, 0, sizeof(*out));
    out->speed = out->deg = out->near_m = out->near_err = out->near_deg = out->in_s = out->in_err = NAN;
    if (!p || n < LAP_SKY_POINTS) return LAP_SKY_FEW;
    int a = n - 1;
    while (a > 0 && p[n - 1].t - p[a - 1].t <= LAP_SKY_LOOK) a--;
    const int k = n - a;
    if (k < LAP_SKY_POINTS || p[n - 1].t - p[a].t < LAP_SKY_SPAN || now - p[n - 1].t > LAP_SKY_LOOK) return LAP_SKY_FEW;
    /* A straight line through them, each axis against time. */
    float t0 = 0, e0 = 0, n0 = 0, tt = 0, te = 0, tn = 0, left = 0;
    for (int i = a; i < n; i++) { t0 += (float)(p[i].t - now); e0 += p[i].e; n0 += p[i].n; }
    t0 /= k; e0 /= k; n0 /= k;
    for (int i = a; i < n; i++) {
        const float t = (float)(p[i].t - now) - t0;
        tt += t * t; te += t * (p[i].e - e0); tn += t * (p[i].n - n0);
    }
    const float ve = te / tt, vn = tn / tt, v = sqrtf(ve * ve + vn * vn);
    for (int i = a; i < n; i++) {
        const float t = (float)(p[i].t - now) - t0, de = p[i].e - e0 - ve * t, dn = p[i].n - n0 - vn * t;
        left += de * de + dn * dn;
    }
    /* What a point is off, 1 sigma an axis; never less than 1.5 m, since a drone's own error drifts and does not show. */
    const float off2 = fmaxf(left / (float)(2 * k - 4), 2.25f), voff = sqrtf(off2 / tt);
    out->points = k;
    out->speed = v;
    if (v < 1 || v < 3 * voff) return LAP_SKY_HOVERS;
    out->deg = (atan2f(ve, vn) / (float)RAD);
    if (out->deg < 0) out->deg += 360;
    if (sqrtf(off2) > 6 && sqrtf(off2) > 0.06f * v * (float)(p[n - 1].t - p[a].t)) return LAP_SKY_TURNS;
    /* From the middle of the line on: nearest where the way to it stands square to the course. */
    const float at = -(e0 * ve + n0 * vn) / (v * v);            /* seconds after the middle */
    const float in = at + t0;                                     /* and after now */
    if (in <= 0) return LAP_SKY_LEAVING;
    if (in > 300) return LAP_SKY_COMING;
    const float e = e0 + ve * at, nn = n0 + vn * at;
    out->near_m = sqrtf(e * e + nn * nn);
    out->near_err = sqrtf(off2 / k + at * at * voff * voff + here_m * here_m);
    out->near_deg = (atan2f(e, nn) / (float)RAD);
    if (out->near_deg < 0) out->near_deg += 360;
    out->in_s = in;
    /* A course a little off also moves the nearest point along it, the more the wider it passes. */
    const float slip = out->near_m * voff / v;
    out->in_err = (sqrtf(off2 / k + at * at * voff * voff + slip * slip + here_m * here_m) / v);
    return LAP_SKY_COMING;
}
