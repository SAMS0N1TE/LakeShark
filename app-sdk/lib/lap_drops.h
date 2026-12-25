/* When did it break, for how long, and whose fault was it? You say once a second
   (or every few) how it stands: 0 all well, or the number of the part that is
   broken. A drop is written down once it lasted, from its first second; the part
   that was broken for most of it gets the blame. 64 drops are kept and a week of
   hours (lap_week), so it also says at which hours it usually breaks.

       static lap_drops_t D = { .hold_s = 3 };             // zeroed is empty; lap_save it whole
       const uint32_t t = lap_week_day(y, m, d) * 86400u + hour * 3600 + minute * 60 + second;
       switch (lap_drops_feed(&D, t, part)) {              // LAP_DROPS_DOWN, _UP or 0
       case LAP_DROPS_UP: lap_drops_at(&D, 0)->secs ...    // 0 is the newest
       }

   Seconds are the board's clock, days before 1970 + LAP_DROPS_CLOCK days mean it
   was not set: those drops count, but no hour is learned from them. */
#ifndef LAP_DROPS_H
#define LAP_DROPS_H
#include "lap_week.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_DROPS_MAX 64
#define LAP_DROPS_PARTS 8
#define LAP_DROPS_CLOCK 10000u
typedef struct { uint32_t at, secs; uint8_t part, open; uint16_t user; } lap_drop_t;
typedef struct {
    uint16_t hold_s;                        /* shorter than this is no drop; 0 is 3 */
    uint16_t skip;                          /* parts lap_drops_sum leaves out, a bit each: 1u << part */
    uint16_t n, head;                       /* a ring, the newest before head */
    uint32_t watched_s;                     /* since the last clear */
    lap_drop_t d[LAP_DROPS_MAX];
    lap_week_t week;
    uint32_t last, bad, good;               /* the running state */
    uint16_t took[LAP_DROPS_PARTS];
} lap_drops_t;
enum { LAP_DROPS_DOWN = 1, LAP_DROPS_UP = 2 };

int lap_drops_feed(lap_drops_t *q, uint32_t now_s, int part);
void lap_drops_pause(lap_drops_t *q, uint32_t now_s);       /* nobody looks from here on; an open drop ends */
void lap_drops_clear(lap_drops_t *q);
const lap_drop_t *lap_drops_at(const lap_drops_t *q, int back);     /* NULL past the oldest */
bool lap_drops_down(const lap_drops_t *q);
/* The drops that began at or after `since`: how many, their seconds, and the part
   that had most of those seconds with how many of the drops were its own. */
int lap_drops_sum(const lap_drops_t *q, uint32_t since, uint32_t *secs, int *part, int *its);
const char *lap_drops_text(char *out, int cap, uint32_t secs);      /* "41 s", "3 min 5 s", "2 h 10 min" */

#ifdef __cplusplus
}
#endif
#endif
