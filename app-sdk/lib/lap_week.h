/* What is usual at this hour. You say when you listened and when something was
   there; it keeps 28 days of 24 hours in 2.8 KB, and says whether this hour of
   the day, or of this weekday, ever had it before.

       static lap_week_t W;                                    // zeroed is empty; lap_save it whole
       const uint32_t day = lap_week_day(t.year, t.month, t.day);
       lap_week_look(&W, day, t.hour, ms_since_last);          // while listening, heard or not
       lap_week_hit(&W, day, t.hour, 1, 0);                    // it came
       lap_week_hit(&W, day, t.hour, 0, ms_since_last);        // it is still there
       if (lap_week_is(&W, day, t.hour, &seen, &of) == LAP_WEEK_NEW) ...   // not once in `of` days

   An hour counts for a day when half of it was listened to. Nothing is called
   new before five such days (three of the same weekday), and an hour beside one
   that had it is not new either: 14:58 and 15:02 are the same habit. Only start
   it with a clock that is set. */
#ifndef LAP_WEEK_H
#define LAP_WEEK_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_WEEK_DAYS 28
#define LAP_WEEK_ENOUGH 5
typedef struct { uint32_t day; uint16_t air_s[24]; uint8_t look_min[24], count[24]; } lap_week_day_t;
typedef struct { lap_week_day_t d[LAP_WEEK_DAYS]; uint32_t look_ms, air_ms; } lap_week_t;
enum { LAP_WEEK_LEARNING, LAP_WEEK_USUAL, LAP_WEEK_RARE, LAP_WEEK_NEW, LAP_WEEK_NEW_DAY };    /* NEW_DAY: never on this weekday */

uint32_t lap_week_day(int year, int month, int day);            /* days since 1970, a Thursday */
void lap_week_date(uint32_t day, int *year, int *month, int *mday);
int lap_week_weekday(uint32_t day);                             /* 0 Monday */
void lap_week_look(lap_week_t *w, uint32_t day, int hour, uint32_t ms);
void lap_week_hit(lap_week_t *w, uint32_t day, int hour, int times, uint32_t ms);
const lap_week_day_t *lap_week_at(const lap_week_t *w, uint32_t day);      /* NULL: not that day */
/* What the days before `day` say about this hour: on `seen` of `of` days (for
   NEW_DAY: of that weekday) it was there within an hour of it. */
int lap_week_is(const lap_week_t *w, uint32_t day, int hour, int *seen, int *of);
/* The next hour, from the one after this on, that on at least half of five days or
   more had it itself; -1 when no hour in a day is that sure. */
int lap_week_next(const lap_week_t *w, uint32_t day, int hour, int *seen, int *of);
int lap_week_learned(const lap_week_t *w, uint32_t day);        /* days with an hour listened to, this one too */

/* The weekday the seven rows begin with: 0 Monday, as at the start, 6 Sunday. A pick stays a
   weekday and an hour whatever stands first. */
void lap_week_begin(int weekday);
/* Seven rows, one a weekday, or the last `rows` dates, newest first. cw: columns
   an hour, 4 more go in front. A blank was not listened to, '.' was quiet, - = #
   more and more; '!' is what was new. pick: row * 24 + hour in reverse, or -1. */
void lap_week_draw(const lap_week_t *w, int x, int y, int cw, uint32_t day, int pick);
void lap_week_dates(const lap_week_t *w, int x, int y, int rows, int cw, uint32_t day, int pick);
void lap_week_axis(int x, int y, int cw, int hour, uint8_t attr);  /* 0 6 12 18, and '^' under now */
int lap_week_touch(int x, int y, int rows, int cw, int col, int row);      /* a pick, or -1; 7 rows are the week */
uint32_t lap_week_row_day(uint32_t day, int row);               /* the latest day a row of the week stands for */

#ifdef __cplusplus
}
#endif
#endif
