/* Touch history lives with the sampler. A press and its release can both
   arrive between two rendered frames. Coordinates are native pixels. */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    int64_t since;
    int excursion, vx, vy;
    bool cancelled;
} ls_touch_motion_t;

typedef struct {
    ls_touch_motion_t motion;
    int x0, y0;
    unsigned at;
    struct { int x,y; int64_t us; } recent[32];
} ls_touch_path_t;

static inline void ls_touch_track(ls_touch_path_t *p, bool first, int x, int y, int64_t us)
{
    if (first) {
        ls_touch_motion_t m={0}; p->motion=m; p->motion.since=us;
        p->x0=x; p->y0=y; p->at=0;
    }
    int dx=x-p->x0, dy=y-p->y0;
    if (dx*dx+dy*dy>p->motion.excursion) p->motion.excursion=dx*dx+dy*dy;
    p->motion.vx=p->motion.vy=0;
    for (unsigned k=1; k<=p->at && k<=32; ++k) {
        unsigned j=(p->at-k)%32;
        int64_t dt=us-p->recent[j].us;
        if (dt>60000) break;
        if (k<p->at && k<32 && us-p->recent[(j+31)%32].us<=60000) continue;
        if (dt>0) {
            p->motion.vx=(int)((int64_t)(x-p->recent[j].x)*1000000/dt);
            p->motion.vy=(int)((int64_t)(y-p->recent[j].y)*1000000/dt);
        }
    }
    unsigned i=p->at++%32;
    p->recent[i].x=x; p->recent[i].y=y; p->recent[i].us=us;
}
