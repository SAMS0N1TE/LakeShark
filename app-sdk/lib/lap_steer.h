/* Steering that forgives: a finger on the glass as a stick, a ship that keeps itself
   level, and a gentle pull onto a target the player is already bringing to the cross.
   Header only, no memory of its own, the lap3d vectors.

       // touch: cells from where the finger went down, full deflection after 9
       float yaw = -lap_steer_drag(t.x - t.x0, 9 * cw);

       // aim help: the angles from the nose to the lead point, in radians
       lap_steer_pull(&yaw, &pitch, right, above, 30);

       // one step of flight: turn is the ship's rate in radians a second
       ship.attitude = lap_steer_level(ship.attitude, yaw, pitch, turn, 28, dt);

   yaw is positive to the left and pitch positive nose up, both -1..1, as lap3d's
   angles run. The nose looks along local -Z. See docs/STEERING.md. */
#ifndef LAP_STEER_H
#define LAP_STEER_H
#include "lakeshark_app.h"
#include <math.h>

#define LAP_STEER_RAD (3.14159265f / 180)

static inline float lap_steer_clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* How far a finger has moved, as a stick: nothing in the first six hundredths, fine
   near the middle, hard at the edge. */
static inline float lap_steer_drag(float moved, float full) {
    const float d = lap_steer_clamp(moved / full, -1, 1);
    return fabsf(d) < .06f ? 0 : d * (.35f + .65f * fabsf(d));
}

/* Lean the stick towards a target `right` and `above` radians off the nose. Nothing
   beyond `reach` degrees, strongest dead ahead, and never more than the player can
   hold against. True while it pulls. */
static inline bool lap_steer_pull(float *yaw, float *pitch, float right, float above, float reach) {
    right = atan2f(sinf(right), cosf(right));
    const float off = hypotf(right, above) / LAP_STEER_RAD;
    if (off >= reach) return false;
    const float k = 1 - off / (reach * 2);
    *yaw = lap_steer_clamp(*yaw - lap_steer_clamp(right * 3, -.8f, .8f) * k, -1, 1);
    *pitch = lap_steer_clamp(*pitch + lap_steer_clamp(above * 3, -.8f, .8f) * k, -1, 1);
    return true;
}

/* The attitude that looks along d with the wings `roll` degrees over. */
static inline l3_quat lap_steer_face(l3_vec d, float roll) {
    return l3_quat_euler(-atan2f(d.x, -d.z) / LAP_STEER_RAD, atan2f(d.y, hypotf(d.x, d.z)) / LAP_STEER_RAD, roll);
}

/* Turn about the world's up, lean `lean` degrees into it and come back level. The nose
   stops short of straight up and down, so left stays left. */
static inline l3_quat lap_steer_level(l3_quat q, float yaw, float pitch, float turn, float lean, float dt) {
    const l3_vec f = l3_quat_rotate(q, l3v(0, 0, -1));
    const float head = atan2f(f.x, -f.z) - yaw * turn * dt;
    const float climb = lap_steer_clamp(atan2f(f.y, hypotf(f.x, f.z)) + pitch * turn * dt, -80 * LAP_STEER_RAD, 80 * LAP_STEER_RAD);
    const l3_vec want = l3v(sinf(head) * cosf(climb), sinf(climb), -cosf(head) * cosf(climb));
    const l3_quat flat = lap_steer_face(want, 0);
    const l3_vec up = l3_quat_rotate(q, l3v(0, 1, 0));
    float roll = atan2f(-l3_dot(up, l3_quat_rotate(flat, l3v(1, 0, 0))), l3_dot(up, l3_quat_rotate(flat, l3v(0, 1, 0))));
    roll += (yaw * lean * LAP_STEER_RAD - roll) * fminf(1, dt * 3);
    return lap_steer_face(want, roll / LAP_STEER_RAD);
}
#endif
