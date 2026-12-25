/* A satellite's pass, read from its Doppler shift. A satellite that comes
   towards you is heard too high, one that goes away too low, and the curve
   between the two says when it was nearest, how near, and how high it stood.
   You need the frequency it sends on, its height above the ground, and some
   readings of the frequency you heard. Which side it passed on stays unknown:
   the curve is the same left and right.

       lap_pass_obs_t o[64];  o[n++] = (lap_pass_obs_t){ .t = seconds, .hz = heard - sent };
       lap_pass_t p;
       if (lap_pass_fit(o, n, 1626270833.0, LAP_PASS_IRIDIUM_KM, 15000, &p))
           p.t0, p.t0_err            when it is nearest, seconds, and give or take
           p.near_km, p.top_deg      how near then, how high it stands
           p.offset_hz               how far off your own receiver is
       lap_pass_at(&p, t, &km, &deg, &hz)      the same for any moment
   t0 may lie ahead: half a pass is enough. p.sure says the curve bends enough
   to believe it. A circular orbit is assumed; the turning of the earth is
   left out, which costs up to 7 % of the speed. Pure sums, no firmware calls. */
#ifndef LAP_PASS_H
#define LAP_PASS_H
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_PASS_IRIDIUM_KM 780.0f
#define LAP_PASS_ISS_KM     420.0f
#define LAP_PASS_READINGS   48          /* what a fit looks at; more are thinned evenly */

typedef struct { float t, hz; } lap_pass_obs_t;
typedef struct {
    double carrier_hz;
    float alt_km;
    float t0, t0_err;                   /* seconds, on the clock of your readings */
    float side;                         /* radians between you and its track, seen from the earth's middle */
    float near_km, near_err, top_deg, top_err;
    float offset_hz, rms_hz;
    int used;                           /* readings that fitted */
    bool sure;
} lap_pass_t;

/* n readings, any order. max_offset_hz: how wrong your receiver may be at
   most (10 parts in a million of the carrier is usual). False with fewer than
   five readings, less than 20 s of them, or nothing that fits. */
bool lap_pass_fit(const lap_pass_obs_t *o, int n, double carrier_hz, float alt_km, float max_offset_hz, lap_pass_t *out);
/* Distance, height over the horizon in degrees (below 0: not up) and shift at
   t. Any pointer may be NULL. */
void lap_pass_at(const lap_pass_t *p, float t, float *km, float *deg, float *hz);
/* How high a satellite stands that is this far away, in degrees. */
float lap_pass_height(float alt_km, float km);
/* A pass put together from what was kept of it: when and how near. */
lap_pass_t lap_pass_make(double carrier_hz, float alt_km, float t0, float near_km);
/* Seconds from the horizon to nearest; 0 when it never rises. */
float lap_pass_half(const lap_pass_t *p);
/* Seconds for one turn round the earth. */
float lap_pass_period(float alt_km);

#ifdef __cplusplus
}
#endif
#endif
