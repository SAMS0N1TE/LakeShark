/* Where a transmitter that stands still is, from how loud it was at places
   along a drive or a walk.

   Give it the places (metres east and north of any point of yours) with the
   level heard at each, one entry for about every 8 m moved, and the places
   before, between and after where you listened and did not hear it (level NAN):
   where it falls silent says as much as where it is loud. It lays a grid over
   the ground, asks at each point how well all that fits a source there, over
   three ways a level may fall with distance, and answers with a place and the
   radius that holds it two times of three. What it will not do:

     - guess from a few hearings: LAP_SPOT_FEW below 6 places or a 40 m strip
     - choose a side of a straight road, where both fit alike: LAP_SPOT_SIDES
       gives both places
     - show a place it is not sure of: LAP_SPOT_WIDE when the radius is over 90 m (300 ft)

   Host test: bench/tests/test_lap_spot.c. One call is about 100 000 small steps,
   so ask when a new level came in and not each frame. */
#ifndef LAP_SPOT_H
#define LAP_SPOT_H
#ifdef __cplusplus
extern "C" {
#endif

#define LAP_SPOT_LEAST 6
#define LAP_SPOT_MOST  64               /* places used; more are ignored */
#define LAP_SPOT_FLOOR (-90.0f)         /* dBm: weaker is mostly not heard */
#define LAP_SPOT_GRID  32
#define LAP_SPOT_RING  90.0f            /* metres: a wider ring than this is no place */

typedef struct { float e, n, dbm; } lap_spot_heard_t;
enum { LAP_SPOT_FEW, LAP_SPOT_WIDE, LAP_SPOT_SIDES, LAP_SPOT_PLACE };
typedef struct {
    float e, n, err;                    /* the place, and the radius around it (metres) */
    float e2, n2, err2;                 /* SIDES: the other one; otherwise NAN */
    float share;                        /* SIDES: how much speaks for the first, 0.5 to 1 */
} lap_spot_t;
/* What a kind of transmitter reads about 1 m away, give or take 8 dB. NAN: not known, only the shape counts. */
#define LAP_SPOT_WIFI (-38.0f)
#define LAP_SPOT_BLE  (-58.0f)

/* work: LAP_SPOT_GRID * LAP_SPOT_GRID floats of the caller's. */
int lap_spot_find(const lap_spot_heard_t *p, int count, float at_1m, float *work, lap_spot_t *out);

#ifdef __cplusplus
}
#endif
#endif
