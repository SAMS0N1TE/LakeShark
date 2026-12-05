#pragma once
#include "ls_imu.h"
#include <math.h>

static inline ls_imu_pose_t ls_imu_classify_pose(const ls_imu_sample_t *s)
{
    float x = fabsf(s->ax), y = fabsf(s->ay), z = fabsf(s->az);
    float gravity = x*x + y*y + z*z;
    if (!isfinite(gravity) || gravity < .5625f || gravity > 1.5625f || z > .75f)
        return LS_IMU_FLAT;
    /* A diagonal grip and movement are not deliberate orientation changes. */
    if (fabsf(s->gx) > 60 || fabsf(s->gy) > 60 || fabsf(s->gz) > 60)
        return LS_IMU_FLAT;
    if (y > .65f && y > x * 1.35f)
        return s->ay > 0 ? LS_IMU_UP : LS_IMU_DOWN;
    if (x > .65f && x > y * 1.35f)
        return s->ax > 0 ? LS_IMU_RIGHT : LS_IMU_LEFT;
    return LS_IMU_FLAT;
}

/* The screen quarter a pose asks for, or -1 for FLAT (leave it).

   Rotation 1 draws clockwise (logical up at the glass's native left edge,
   the keyboard pose) and 3 counter-clockwise. The T-Display-P4 TFT reads
   its sensor's x the other way round from the AMOLED: a counter-clockwise
   turn reports LEFT there, and both landscapes came up upside down (#31).
   x_reversed swaps the two landscapes; portrait is unaffected. */
static inline int ls_imu_pose_quarter(ls_imu_pose_t pose, bool x_reversed)
{
    switch (pose) {
    case LS_IMU_UP:    return 0;
    case LS_IMU_LEFT:  return x_reversed ? 3 : 1;
    case LS_IMU_DOWN:  return 2;
    case LS_IMU_RIGHT: return x_reversed ? 1 : 3;
    default:           return -1;
    }
}
