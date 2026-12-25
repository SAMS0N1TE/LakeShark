/* When each of a few things happened, over the whole time since you began: one
   row a thing, always the full width, half a minute as well as a day. Time is
   kept in 64 stretches that double when they run out.

       static uint8_t cell[20][LAP_WHEN_N];
       static lap_when_t W = { .lanes = 20, .v = cell };
       lap_when_hit(&W, i, now);                               // i did something; now in ms since the begin
       lap_when_draw(&W, i, x, y, cols, now, green);           // . quiet, - = # more and more
       lap_when_axis(x, y + 1, cols, now, dim);                // -36s    -18s    now

   lap_lanes is the other one: the last 15 minutes and 8 hours, with the time
   nobody listened apart. */
#ifndef LAP_WHEN_H
#define LAP_WHEN_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_WHEN_N 64
typedef struct { uint32_t slot_ms; int lanes; uint8_t (*v)[LAP_WHEN_N]; } lap_when_t;   /* slot_ms 0: starts with a second */

void lap_when_clear(lap_when_t *w);             /* everything, the begin is now yours to set again */
void lap_when_lane(lap_when_t *w, int lane);    /* one thing starts over */
void lap_when_hit(lap_when_t *w, int lane, uint32_t now);
/* The busiest stretch under column c of cols, when cols stand for 0 to now: 0 quiet, to 255. */
int lap_when_at(const lap_when_t *w, int lane, int c, int cols, uint32_t now);
void lap_when_draw(const lap_when_t *w, int lane, int x, int y, int cols, uint32_t now, uint8_t attr);
void lap_when_axis(int x, int y, int cols, uint32_t now, uint8_t attr);

#ifdef __cplusplus
}
#endif
#endif
