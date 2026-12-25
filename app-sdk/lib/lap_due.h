/* SPDX-License-Identifier: GPL-3.0-only
   Who comes again, how often, and when next. Times go in, senders come out.

       static lap_due_t d;                                   // 13 KB
       lap_due_init(&d, 6000);                               // 6 kHz apart is another sender
       each time something was on the air, in the order of time:
           lap_due_event_t e = { .t_us = t, .len_us = len, .pulses = n, .db = level, .hz = offset };
           int i = lap_due_add(&d, &e);                      // d.s[i] is who it was
       to draw:
           int missed; int64_t next = lap_due_next(&d.s[i], now_us, &missed);

   What looks alike (frequency, length, pulses, level) is one kind. In the times of
   a kind it looks for chains, times that lie on a grid, each found from the newest
   back, so two sensors of the same make become two senders. A chain needs four
   times, most of its places filled, and must be better than what the same number
   of times thrown at random would give (`chance`). A sender whose times
   wander too much for a grid has `period_us` 0 and `lo_us`..`hi_us`, the middle
   half of its intervals, once there are five that agree within a third.

   Times are microseconds of any clock that does not jump. No firmware call. */
#ifndef LAP_DUE_H
#define LAP_DUE_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LAP_DUE_SENDERS = 24, LAP_DUE_KEPT = 48 };

typedef struct {
    int64_t t_us;               /* its start */
    uint32_t len_us;
    uint16_t pulses;            /* 0: not counted */
    float db, hz;
} lap_due_event_t;

typedef struct {
    int id;                     /* 1, 2, 3 in the order they were found; 0: free */
    uint32_t count, missed;     /* times heard; places of the grid that stayed empty */
    int64_t first_us, last_us;
    uint32_t period_us;         /* 0: none found */
    uint32_t wander_us;         /* how far a time is from its place on the grid, on average */
    uint32_t lo_us, hi_us;      /* without a period: the usual interval, 0 when it is anything */
    float chance;               /* how many such chains chance would give, when it was found */
    float len_us, pulses, db, hz;   /* averages, the newest count more */
    int64_t at[LAP_DUE_KEPT];   /* the newest times, at[(n-1) % LAP_DUE_KEPT] the last */
    uint32_t n;
} lap_due_sender_t;

typedef struct {
    float apart_hz;
    int found;
    lap_due_sender_t s[LAP_DUE_SENDERS];
    struct { int64_t t[LAP_DUE_KEPT], mine[LAP_DUE_KEPT], rest[LAP_DUE_KEPT]; uint32_t gap[LAP_DUE_KEPT]; lap_due_sender_t was; } work;    /* kept off the stack */
} lap_due_t;

void lap_due_init(lap_due_t *d, float apart_hz);
/* Returns the sender's place in s[]. A chain found in a kind takes its times
   along to a new place. */
int lap_due_add(lap_due_t *d, const lap_due_event_t *e);
/* When it is due after `now`, -1 for one without a period. *missed: how many it
   has left out since it was last heard. A place counts as missed when it is over
   by three times the wander and a fiftieth of the period. */
int64_t lap_due_next(const lap_due_sender_t *s, int64_t now_us, int *missed);
/* The nth time back, 0 the last. -1 past what is kept. */
int64_t lap_due_at(const lap_due_sender_t *s, unsigned back);

#ifdef __cplusplus
}
#endif
#endif
