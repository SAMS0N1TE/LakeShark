#include "lap_beat.h"
#include <math.h>

#define TURN 6.28318531f

void lap_beat_begin(lap_beat_t *b, double hz) { *b = (lap_beat_t){ .hz = hz }; }

void lap_beat_add(lap_beat_t *b, uint32_t t_us, float there, float share)
{
    if (!b->n++) b->from = t_us;
    /* Whole turns come off in double: a float would lose the beat after some seconds.
       The board has no floor() for a double. */
    const double turns = (double)(int32_t)(t_us - b->from) * 1e-6 * b->hz;
    const float a = (float)(turns - (double)(int32_t)turns) * TURN, x = there - share;
    b->re += x * cosf(a);
    b->im += x * sinf(a);
    b->sum2 += x * x;
}

float lap_beat_sure(const lap_beat_t *b)
{
    return b->sum2 > 0.5f ? (b->re * b->re + b->im * b->im) / b->sum2 : 0;
}

float lap_beat_phase(const lap_beat_t *b)
{
    const float p = atan2f(b->im, b->re) / TURN;
    return p < 0 ? p + 1 : p;
}
