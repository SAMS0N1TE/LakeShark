/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_cross: where bearings taken at several places meet, and how far off that may be.
 *
 *     lap_cross_line_t l[2] = { { lat0, lon0, 47, 5 }, { lat1, lon1, 12, 6 } };     degrees from true north, 1 sigma
 *     lap_cross_t c;
 *     if (lap_cross(l, 2, &c) == LAP_CROSS_OK) lap_map_ring(c.lat, c.lon, c.error_m, attr, 0);
 *
 * For any bearings: phone towers, FOX HUNT's transmitter, a compass and an eye.
 * Pure arithmetic, no firmware calls. Test: app-sdk/tests/test_cross.py. */
#ifndef LAP_CROSS_H
#define LAP_CROSS_H
#ifdef __cplusplus
extern "C" {
#endif
#define LAP_CROSS_LINES 32
enum { LAP_CROSS_OK = 0,
       LAP_CROSS_FEW = -1,              /* fewer than two lines */
       LAP_CROSS_FLAT = -2,             /* the lines run too much alike: go somewhere else */
       LAP_CROSS_BEHIND = -3 };         /* they meet behind one of the places: a bearing is wrong */
typedef struct { double lat, lon; float deg, sigma; } lap_cross_line_t;
typedef struct {
    double lat, lon;
    float error_m, narrow_m;            /* 1 sigma, the long way and across it */
    float error_deg;                    /* which way the long way runs, 0..180 */
    float angle;                        /* the widest angle two of the lines meet at */
    float worst;                        /* the line that fits worst, in its own sigmas: over 3, one is wrong */
    int lines;
} lap_cross_t;
int lap_cross(const lap_cross_line_t *lines, int n, lap_cross_t *out);
#ifdef __cplusplus
}
#endif
#endif
