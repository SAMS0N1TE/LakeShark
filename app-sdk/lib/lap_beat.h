/* Does it come and go in step? From looks taken at any times, each only
   "something there" or "quiet", this says whether a given beat is in them:
   60 a second for a microwave oven, 1 a second for a blinking beacon.

       lap_beat_t b;
       lap_beat_begin(&b, 60);
       for (...) lap_beat_add(&b, t_us, there ? 1 : 0, share);
       if (lap_beat_sure(&b) > 30) ...                  // chance gives about 1

   `share` is how often that kind of look finds something at all (0..1). Give
   each frequency its own share, so a round of looks that itself comes back in
   step is not taken for a beat of the air. Times are microseconds and may wrap.
   No firmware call. */
#ifndef LAP_BEAT_H
#define LAP_BEAT_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double hz;
    uint32_t from;
    float re, im, sum2;
    int n;
} lap_beat_t;

void lap_beat_begin(lap_beat_t *b, double hz);
void lap_beat_add(lap_beat_t *b, uint32_t t_us, float there, float share);
/* How much more of the beat there is than chance would give: about 1 for
   nothing, above 20 hardly ever by chance. */
float lap_beat_sure(const lap_beat_t *b);
/* Where in the beat it is there, 0..1 of a turn after the first look. */
float lap_beat_phase(const lap_beat_t *b);

#ifdef __cplusplus
}
#endif
#endif
