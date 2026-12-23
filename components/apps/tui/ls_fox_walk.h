/* The walking half of a hunt: which way to turn, where to stand next so two
   bearings cross well, how much nearer a stronger signal means, and the beep
   that rises with it. ls_fox has the crossing itself and its error.

   Pure: no radio, sensor, speaker or screen is touched here. */
#ifndef LS_FOX_WALK_H
#define LS_FOX_WALK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How far to turn from `heading` to face `bearing`: -180..180, right is
   positive. NAN when either is unknown. */
float ls_fox_turn(float heading, float bearing);

/* The direction to walk so the next bearing crosses the one along `bearing`
   as squarely as it can: ninety degrees off it, on the side nearer to
   `heading` (either side when that is NAN). */
float ls_fox_sideways(float bearing, float heading);

/* How far sideways until two lines to something `range_m` away cross at
   `angle` degrees. */
double ls_fox_sidestep(double range_m, float angle);

/* What a level `gain_db` stronger says about distance over open ground,
   where the level falls 6 dB each time the distance doubles: the new
   distance as a share of the old. Walls and hills break it. */
float ls_fox_nearer(float gain_db);

/* The beep for a level from 0 (as weak as this hunt has heard) to 1: higher
   and quicker as it grows. */
typedef struct { float hz; int ms, gap_ms; } ls_fox_beep_t;
ls_fox_beep_t ls_fox_beep(float level);
/* That beep at `rate` samples a second, faded in and out, `peak` at most.
   Answers the samples written. */
size_t ls_fox_beep_pcm(const ls_fox_beep_t *b, int rate, int peak, int16_t *out, size_t cap);

/* Level against time: the strongest reading of each second, and a gap where
   nothing was heard. */
#define LS_FOX_HIST 240
typedef struct { float v[LS_FOX_HIST]; int64_t sec; bool any; } ls_fox_hist_t;
void ls_fox_hist_clear(ls_fox_hist_t *h);
void ls_fox_hist_add(ls_fox_hist_t *h, float level, int64_t us);
/* The second `ago` seconds before `us`; false for a gap. */
bool ls_fox_hist_at(const ls_fox_hist_t *h, int64_t us, int ago, float *v);

#ifdef __cplusplus
}
#endif
#endif
