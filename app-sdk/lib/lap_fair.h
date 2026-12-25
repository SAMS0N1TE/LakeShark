/* Do these counts come out evenly, or does one happen too often? Dice, the
   channels a hopper lands on, the slots of a schedule.

       uint32_t c[6] = { 12, 9, 11, 8, 10, 10 };
       lap_fair_t f = lap_fair(c, 6);
       if (f.n < f.need) ... "%u more before this means anything", f.need - f.n
       else if (f.p < .01f) ... something is off

   p is how often pure chance looks at least this uneven (Pearson's chi-square,
   which holds from five expected in each place: that is `need`). A small fault
   needs far more than that: `shows` is how many it takes before one place that
   comes a quarter too often would be noticed four times out of five. */
#ifndef LAP_FAIR_H
#define LAP_FAIR_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t n;             /* counted so far */
    uint32_t need;          /* below this p says nothing */
    uint32_t shows;
    float expect;           /* in each place, if even */
    float chi2, p;
} lap_fair_t;
lap_fair_t lap_fair(const uint32_t *count, int places);     /* 2..64 places */

/* The chance of each total of some dice: chance[t] for t = 0..room-1, exact.
   sides[i] is die i's faces, 1..sides. Returns the highest total, 0 when it
   does not fit. */
int lap_fair_dice(const uint8_t *sides, int dice, float *chance, int room);

#ifdef __cplusplus
}
#endif
#endif
