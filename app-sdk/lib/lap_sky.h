/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_sky: where to look for something that says where it is, and whether it comes your way.
 *
 *     float deg, m;  lap_sky_to(my_lat, my_lon, its_lat, its_lon, &deg, &m);           which way, how far
 *     lap_sky_up_t h = { up, LAP_SKY_TAKEOFF, take_off_m };
 *     float err, look = lap_sky_angle(&h, m, &err);                                   how high, NAN: cannot be known
 *     lap_sky_pass_t p;
 *     if (lap_sky_pass(point, n, now, 5, &p) == LAP_SKY_COMING) ...                    p.near_m +- p.near_err, p.in_s
 *
 * For drones (Remote ID), planes (ADS-B), boats (AIS), a friend's position. Each answer has its error, and there is
 * none where the numbers do not carry one. Pure arithmetic, no firmware calls, no memory of its own.
 * Test: bench/tests/test_lap_sky.c. */
#ifndef LAP_SKY_H
#define LAP_SKY_H
#ifdef __cplusplus
extern "C" {
#endif

/* Degrees from true north and metres over the ground. Either may be NULL. */
void lap_sky_to(double lat0, double lon0, double lat1, double lon1, float *deg, float *m);

/* What its height is measured from. Land between you and there is not flat, so a height above the ground or above the
   take-off point is less sure the further that ground is from you. Above sea level needs your own height above the sea. */
enum { LAP_SKY_NONE, LAP_SKY_GROUND, LAP_SKY_TAKEOFF, LAP_SKY_SEA };
typedef struct {
    float up;                   /* m above that, or above you for LAP_SKY_SEA (its height less yours); NAN unknown */
    int from;                   /* LAP_SKY_* */
    float from_m;               /* LAP_SKY_TAKEOFF: how far the take-off point is from you; NAN unknown */
} lap_sky_up_t;
/* Degrees above the horizon for something m metres away over the ground; *err 1 sigma. NAN when the error would be
   over LAP_SKY_VAGUE degrees, or a number is missing. */
#define LAP_SKY_VAGUE 12.0f
float lap_sky_angle(const lap_sky_up_t *h, float m, float *err);

/* Its path so far, metres east and north of you, seconds on any clock, oldest first. */
typedef struct { double t; float e, n; } lap_sky_point_t;
#define LAP_SKY_POINTS 5        /* a course needs this many points ... */
#define LAP_SKY_SPAN   4.0      /* ... over this many seconds ... */
#define LAP_SKY_LOOK   20.0     /* ... of the newest 20 */
enum { LAP_SKY_FEW,             /* not enough points: no answer */
       LAP_SKY_HOVERS,          /* slower than it can be told from standing */
       LAP_SKY_TURNS,           /* flies, but not straight: no pass to give */
       LAP_SKY_COMING, LAP_SKY_LEAVING };
typedef struct {
    float speed, deg;           /* m/s and its course */
    float near_m, near_err;     /* COMING: how close it gets on this course, 1 sigma */
    float near_deg;             /* and where it is then, seen from you */
    float in_s, in_err;         /* seconds from now until then */
    int points;                 /* points the course is drawn through */
} lap_sky_pass_t;
/* here_m: 1 sigma of your own place. Coming, but not here within 5 minutes: LAP_SKY_COMING with near_m NAN. */
int lap_sky_pass(const lap_sky_point_t *p, int n, double now, float here_m, lap_sky_pass_t *out);

#ifdef __cplusplus
}
#endif
#endif
