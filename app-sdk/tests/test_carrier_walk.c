/* CARRIER on foot: from the seat through the ship and down the ramp, and back up
   it, for every size and shape of hull. The layout only, no picture. */
#include "../apps/carrier/walk.h"
#include <math.h>
#include <stdio.h>

static int bad;
static void need(bool ok, const char *what, float r, float wide) { if (!ok) { printf("FAILED %s (radius %.0f, %.1f wide)\n", what, r, wide); bad++; } }
static void go(walk_state *w, float x, float z, int kind, const char *what, float r, float wide) {
    const walk_spot *s;
    for (int i = 0; i < 1200; i++) {
        const float dx = x - w->feet.x, dz = z - w->feet.z;
        w->yaw = atan2f(dx, -dz) * 57.29578f;
        walk_step(w, 1, 0, 0, 0, .05f);
        walk_spots(&s);
        if (w->spot >= 0 && s[w->spot].kind == kind) return;
    }
    printf("  stopped at %.1f %.1f\n", w->feet.x, w->feet.z);
    need(false, what, r, wide);
}

int main(void) {
    static const float radius[] = {3, 5, 8, 9, 11, 14, 20};
    static const l3_vec shape[] = {{0, 0, 0}, {2.15f, .38f, 1.19f}, {.3f, .2f, 1.4f}};
    for (int a = 0; a < 7; a++)
        for (int k = 0; k < 3; k++)
            for (int used = 0; used <= 20; used += 20) {
                walk_ship s = {.hull_radius = radius[a], .cargo_capacity = 20, .cargo_used = used, .seats = a, .has_engines_room = radius[a] > 4,
                               .shape = shape[k]};
                walk_state w;
                walk_enter(&w, WALK_SHIP, &s);
                need(w.yaw == 0, "getting up you look forward", radius[a], shape[k].x);
                walk_step(&w, 0, 1, 0, 0, .1f);
                need(w.moved > .1f, "there is room to step aside", radius[a], shape[k].x);
                const walk_spot *sp;
                walk_enter(&w, WALK_SHIP, &s);
                const int n = walk_spots(&sp);
                float rx = 0, rz = 0;
                for (int i = 0; i < n; i++) if (sp[i].kind == WS_RAMP_DOWN) { rx = sp[i].p.x; rz = sp[i].p.z; }
                go(&w, rx, rz, WS_RAMP_DOWN, "seat to ramp", radius[a], shape[k].x);
                walk_use(&w, &s);
                need(w.place == WALK_HANGAR, "down the ramp", radius[a], shape[k].x);
                const walk_hull *h = walk_hull_on_pad();
                walk_hull was; l3_vec bay;
                walk_bay(&s, &was, &bay);
                need(h && h->half_width + 5 < bay.x && h->half_length + 5 < bay.z, "the hull fits the bay", radius[a], shape[k].x);
                if (shape[k].x > 0 && h)
                    need(fabsf(h->half_width / h->half_length - shape[k].x / shape[k].z) < .01f, "its own proportions", radius[a], shape[k].x);
                const int m = walk_spots(&sp);
                for (int i = 0; i < m; i++) if (sp[i].kind == WS_RAMP_UP) { rx = sp[i].p.x; rz = sp[i].p.z; }
                for (int i = 0; i < 700 && fabsf(w.feet.x) > .3f; i++) {      /* across behind the ship first */
                    w.yaw = w.feet.x > 0 ? 270 : 90;
                    walk_step(&w, 1, 0, 0, 0, .05f);
                }
                go(&w, rx, rz, WS_RAMP_UP, "back to the ramp", radius[a], shape[k].x);
                walk_use(&w, &s);
                need(w.place == WALK_SHIP, "up the ramp", radius[a], shape[k].x);
            }
    printf(bad ? "%d wrong\n" : "carrier on foot: ok\n", bad);
    return bad != 0;
}
