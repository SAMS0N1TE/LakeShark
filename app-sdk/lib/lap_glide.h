/* Something seen a few times a second, shown in every picture: other players,
   aircraft, a tracker on a map. Give it each report with the time it was true;
   ask where it is now. Reports may come late, in the wrong order or not at all.

   Two ways. BEHIND shows it a moment ago, between two reports that are both
   known: for people on foot, no guessing, no sliding. The moment is as short as
   the reports' own lateness allows. AHEAD shows where it must be now, from its
   speed: for ships and cars, where being in the right place matters more. When
   the guess was off it is steered back over a quarter of a second. */
#ifndef LAP_GLIDE_H
#define LAP_GLIDE_H
#include <stdbool.h>
#include <stdint.h>
#include "lap3d.h"
#define LAP_GLIDE_KEEP 8
typedef struct { uint32_t t; l3_vec p, v; l3_quat q; } lap_glide_seen;     /* t in ms, v in units a second */
typedef struct {
    lap_glide_seen s[LAP_GLIDE_KEEP];       /* oldest first */
    int n;
    float late, gap;                        /* ms: how late reports come, how far apart they are */
    float snap;                             /* further off than this it jumps; 0 = never */
    l3_vec off, shown;                      /* what a wrong guess still owes; where it stood last */
    uint32_t last;
    bool ahead, on;
} lap_glide_t;
void lap_glide_begin(lap_glide_t *g, bool ahead, float snap);
/* now: the same clock, when it came. False: older than what is kept, or already here. */
bool lap_glide_add(lap_glide_t *g, const lap_glide_seen *r, uint32_t now);
/* False until there is a report. After a second without one it stands still. */
bool lap_glide_at(lap_glide_t *g, uint32_t now, lap_glide_seen *out);
uint32_t lap_glide_quiet(const lap_glide_t *g, uint32_t now);              /* ms since the newest report was true */
float lap_glide_behind(const lap_glide_t *g);                              /* ms: what BEHIND keeps back now */
#endif
