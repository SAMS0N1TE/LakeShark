/* SPDX-License-Identifier: GPL-3.0-or-later */
/* See lap_cross.h. Least squares on flat ground around the first place: good to some 60 miles. */
#include "lap_cross.h"
#include <math.h>

#define RAD 0.0174532925f
#define PLACE_M 5.0f                    /* what a GPS place itself is worth */

int lap_cross(const lap_cross_line_t *l, int n, lap_cross_t *out)
{
    if (!l || !out || n < 2) return LAP_CROSS_FEW;
    if (n > LAP_CROSS_LINES) n = LAP_CROSS_LINES;
    const double my = 111132.0, mx = 111320.0 * cosf((float)l[0].lat * RAD);
    float ux[LAP_CROSS_LINES], uy[LAP_CROSS_LINES], qx[LAP_CROSS_LINES], qy[LAP_CROSS_LINES];        /* metres and unit vectors: a hundredth of a metre at 60 miles, and half the stack */
    double x = 0, y = 0, a = 0, b = 0, c = 0;
    float wide = 0;
    for (int i = 0; i < n; i++) {
        double dl = l[i].lon - l[0].lon;
        dl += dl > 180 ? -360 : dl < -180 ? 360 : 0;
        qx[i] = (float)(dl * mx); qy[i] = (float)((l[i].lat - l[0].lat) * my);
        ux[i] = sinf(l[i].deg * RAD); uy[i] = cosf(l[i].deg * RAD);
        for (int j = 0; j < i; j++) { float s = fabsf(ux[i] * uy[j] - uy[i] * ux[j]); s = asinf(s < 1 ? s : 1) / RAD; if (s > wide) wide = s; }
    }
    if (wide < 6) return LAP_CROSS_FLAT;
    for (int round = 0; round < 8; round++) {       /* the weights need the distances, the distances the place */
        double r0 = 0, r1 = 0;
        a = b = c = 0;
        for (int i = 0; i < n; i++) {
            const double nx = uy[i], ny = -ux[i], d = round ? hypotf((float)(x - qx[i]), (float)(y - qy[i])) : 1000;
            const double sd = (l[i].sigma > 0.5f ? l[i].sigma : 0.5) * RAD * d, w = 1 / (sd * sd + PLACE_M * PLACE_M), h = nx * qx[i] + ny * qy[i];
            a += w * nx * nx; b += w * nx * ny; c += w * ny * ny; r0 += w * nx * h; r1 += w * ny * h;
        }
        const double det = a * c - b * b;
        if (!(det > 1e-9 * a * c)) return LAP_CROSS_FLAT;
        x = (c * r0 - b * r1) / det; y = (a * r1 - b * r0) / det;
    }
    float worst = 0;
    for (int i = 0; i < n; i++) {
        const double dx = x - qx[i], dy = y - qy[i], along = dx * ux[i] + dy * uy[i], off = dx * uy[i] - dy * ux[i];
        if (along <= 0) return LAP_CROSS_BEHIND;
        const float s = fabsf(atan2f((float)off, (float)along)) / RAD / (l[i].sigma > 0.5f ? l[i].sigma : 0.5f);
        if (s > worst) worst = s;
    }
    const double det = a * c - b * b, p = c / det, q = -b / det, r = a / det;       /* covariance */
    const float m = (float)(p + r) / 2, e = hypotf((float)(p - r) / 2, (float)q), deg = fmodf(450 - 0.5f * atan2f(2 * (float)q, (float)(p - r)) / RAD, 180);
    *out = (lap_cross_t){ .lat = l[0].lat + y / my, .lon = l[0].lon + x / mx, .error_m = sqrtf(m + e), .narrow_m = sqrtf(m - e > 0 ? m - e : 0),
                          .error_deg = deg, .angle = wide, .worst = worst, .lines = n };
    return LAP_CROSS_OK;
}
