/* What is new against the quiet. Show it a few sweeps while nothing special
   happens and it keeps how loud each step got; after that it says which steps
   stand over that, and by how much.

       static lap_quiet_t Q;
       lap_quiet_clear(&Q, 64);
       if (Q.looks < 12) lap_quiet_learn(&Q, level);           // tenths of a dB, or any unit
       else {
           int first, last;
           const int over = lap_quiet_over(&Q, level, 100, &first, &last);
           if (over) ...                                       // steps first..last are new, the best by `over`
       }

   One quiet per band and receiver width: a wider receiver hears more noise.
   More looks learn more of what comes and goes; a step that was loud once while
   learning counts as part of the room. */
#ifndef LAP_QUIET_H
#define LAP_QUIET_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_QUIET_MAX 128
typedef struct { uint16_t n, looks; int16_t top[LAP_QUIET_MAX]; } lap_quiet_t;

void lap_quiet_clear(lap_quiet_t *q, int n);                    /* n steps, nothing learned */
void lap_quiet_learn(lap_quiet_t *q, const int16_t *v);         /* one more sweep of the room */
/* How far the strongest step stands over what was learned, 0 when none does by
   `margin`; first and last are the steps beside it that do too. The steps next
   to a learned loud one are judged against that one: a carrier may drift. */
int lap_quiet_over(const lap_quiet_t *q, const int16_t *v, int margin, int *first, int *last);
int lap_quiet_top(const lap_quiet_t *q, int i);                 /* what step i counts against */

#ifdef __cplusplus
}
#endif
#endif
