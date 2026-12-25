#pragma once
/* How late touch reaches the screen, for `touch` and the release gate.

   Two numbers, because touch can be late in two places:
   - the sampler: the task that reads the touch controller every 10 ms. A
     busier task above it on its core holds it off, and a tap made while it
     waits is read late or, if short, not at all (LAKE TV's H.264 decoder
     did this in 12-2026). Every gap between two reads is counted.
   - the screen: from a touch arriving to the end of the frame that showed
     its answer. `touch probe` queues marked edges the UI takes like a real
     tap but routes nowhere, so an app's own load is what gets measured.

   Plain C and integer only: the console task prints it, and a float format
   overflowed that stack once. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TOUCH_LAT_LATE_US  30000u   /* a sampler gap this long or longer is late */
#define TOUCH_LAT_PROBES   64       /* probe latencies kept, newest win */

/* A read that failed says nothing about the finger, so the last state holds.
   It becomes a lift only after both this many failed reads in a row and this
   long since the last good one: a task held off by a storage write comes back
   late, and its first read may fail too. */
#define TOUCH_HOLD_FAILS   5u
#define TOUCH_HOLD_US      250000

typedef struct {
    uint32_t reads;          /* sampler gaps measured */
    uint32_t gap_max_us;
    uint32_t gap_late;       /* gaps of TOUCH_LAT_LATE_US or more */
    uint64_t gap_sum_us;
    uint32_t probes;         /* probes answered */
    uint32_t probe_lost;     /* probes the UI never took */
    uint32_t probe_us[TOUCH_LAT_PROBES];
} touch_lat_t;

/* Is the finger still down after a failed read? */
static inline bool touch_hold(bool was_down, unsigned fails, int64_t since_good_us)
{
    return was_down && (fails < TOUCH_HOLD_FAILS || since_good_us <= TOUCH_HOLD_US);
}

void touch_lat_reset(touch_lat_t *t);
void touch_lat_gap(touch_lat_t *t, uint32_t us);
void touch_lat_probe(touch_lat_t *t, uint32_t us);
void touch_lat_probe_lost(touch_lat_t *t);
/* Nearest-rank percentile (0..100) of the probes kept, in us; 0 with none. */
uint32_t touch_lat_probe_pct(const touch_lat_t *t, int pct);
/* One line, "touch: reads=..." with every figure in whole ms or a count.
   Returns what snprintf returned. */
int touch_lat_format(const touch_lat_t *t, char *buf, size_t n);

#ifdef __cplusplus
}
#endif
