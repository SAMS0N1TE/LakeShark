/* What a balloon's own track says: which way it is going, where it burst and
   where it will come down. Pure, so the bench flies one. */
#ifndef SONDE_MATH_H
#define SONDE_MATH_H

#include "rs41_store.h"

typedef enum { SONDE_NO_FIX, SONDE_CLIMBING, SONDE_LEVEL, SONDE_FALLING, SONDE_DOWN } sonde_phase_t;

typedef struct {
    sonde_phase_t phase;
    bool moving;               /* the track is long enough for a course */
    float mps, course;         /* over the ground, from the last half minute */
    bool burst;                /* it has been higher than it is now */
    float burst_m;
    int64_t burst_us;
    double burst_lat, burst_lon;
    bool lands;                /* falling, and a landing worked out */
    double land_lat, land_lon;
    float land_s;              /* from the last fix */
} sonde_math_t;

/* `ground_m` is the height to fall to. The way down uses the fall rate now,
   slowing as the air thickens, and the wind the track itself measured at
   each height on the way up; heights it never crossed keep the course now. */
void sonde_work(const rs41_sonde_t *s, float ground_m, sonde_math_t *out);

#endif
