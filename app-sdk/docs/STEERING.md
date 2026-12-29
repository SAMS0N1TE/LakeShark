# Steering by finger, level flight and aim help

`lap_steer.h` is a header in `app-sdk/lib` with the four pieces of SUPREME T.'s
ARCADE mode that any flying or driving app can use. It has no state, allocates
nothing, adds no firmware exports and uses the lap3d vectors from
`lakeshark_app.h`.

| Call | What it does |
| --- | --- |
| `lap_steer_drag(moved, full)` | Turns the distance a finger has moved into a stick from -1 to 1, with a dead zone and a curve that is fine near the middle. |
| `lap_steer_pull(&yaw, &pitch, right, above, reach)` | Leans the stick towards a target that is less than `reach` degrees off the nose. |
| `lap_steer_level(q, yaw, pitch, turn, lean, dt)` | One step of flight that turns about the world's up, leans into the turn and comes back level. |
| `lap_steer_face(d, roll)` | The attitude that looks along `d`. |

Yaw is positive to the left and pitch is positive nose up, as in lap3d.

```c
#include "lap_steer.h"

static l3_quat attitude = {0, 0, 0, 1};
static l3_vec place;

static void fly(l3_vec target, float dt) {
    lap_touch_t t;
    float yaw = 0, pitch = 0;
    int cw, ch;
    lap_cell_px(&cw, &ch);
    if (lap_touch(&t) && t.down) {
        yaw = -lap_steer_drag(t.x - t.x0, 9 * cw);
        pitch = -lap_steer_drag(t.y - t.y0, 6 * ch);
    }
    l3_vec f = l3_quat_rotate(attitude, l3v(0, 0, -1)), to = l3_sub(target, place);
    float right = atan2f(to.x, -to.z) - atan2f(f.x, -f.z);
    float above = atan2f(to.y, hypotf(to.x, to.z)) - atan2f(f.y, hypotf(f.x, f.z));
    lap_steer_pull(&yaw, &pitch, right, above, 30);
    attitude = lap_steer_level(attitude, yaw, pitch, 1.2f, 28, dt);
    place = l3_add(place, l3_scale(l3_quat_rotate(attitude, l3v(0, 0, -1)), 90 * dt));
}
```

Aim help works best on the point where the target will be when the shot gets
there, and only while the player is steering. A stick held hard against the pull
always wins, because the pull is never more than 0.8 of full deflection.

A keyboard goes into the same two numbers: set yaw or pitch to 1 or -1 on the
arrow key and let it decay over a fifth of a second.
