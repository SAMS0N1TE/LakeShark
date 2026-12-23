/* What came in, second by second: a ring of counts an experiment's worker
   adds to and a page draws. Header only and no clock of its own, so the
   decoders keep it under their own lock and the bench can drive it. */
#ifndef LS_EXP_RATE_H
#define LS_EXP_RATE_H

#include <stdint.h>
#include <string.h>

#define EXP_RATE_N 60

typedef struct {
    uint16_t n[EXP_RATE_N];
    int64_t slot;          /* the newest slot's number, since the clock's zero */
    uint32_t total;
} exp_rate_t;

/* `step_us` is how long a slot lasts and must stay the same for one ring. */
static inline void exp_rate_roll(exp_rate_t *r, int64_t now, int64_t step_us)
{
    const int64_t slot = now / step_us;
    int64_t gap = slot - r->slot;
    if (gap <= 0) return;
    if (gap > EXP_RATE_N) gap = EXP_RATE_N;
    for (int64_t k = 1; k <= gap; k++) r->n[(slot - gap + k) % EXP_RATE_N] = 0;
    r->slot = slot;
}

static inline void exp_rate_add(exp_rate_t *r, int64_t now, int64_t step_us, uint32_t n)
{
    exp_rate_roll(r, now, step_us);
    uint16_t *c = &r->n[r->slot % EXP_RATE_N];
    *c = (uint16_t)(*c + n > 0xffffu ? 0xffffu : *c + n);
    r->total += n;
}

/* The ring as it stands at `now`, oldest first and the running slot last.
   Returns the sum. */
static inline uint32_t exp_rate_read(const exp_rate_t *r, int64_t now, int64_t step_us, float out[EXP_RATE_N])
{
    exp_rate_t t = *r;
    exp_rate_roll(&t, now, step_us);
    uint32_t sum = 0;
    for (int i = 0; i < EXP_RATE_N; i++) {
        const uint16_t v = t.n[(t.slot + 1 + i) % EXP_RATE_N];
        out[i] = v;
        sum += v;
    }
    return sum;
}

#endif
