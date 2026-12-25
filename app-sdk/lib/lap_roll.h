/* A roll call: who is here, who is new, who is missing, and at which hours each
   one usually is here. For anything with an address that you look for again and
   again: devices on a network, tags in a room, nodes of a mesh.

       static lap_roll_t R;                                // 18 KB; zeroed is empty, lap_save it whole
       lap_roll_begin(&R, day, hour, minute);              // a look begins (lap_week_day; day 0: no clock)
       lap_roll_here(&R, mac);                             // for each one that answered, any number of times
       lap_roll_end(&R);                                   // the look is over: who did not answer?
       lap_roll_state(&R, i)                               // LAP_ROLL_NEW, _HERE or _AWAY

   The first LAP_ROLL_LEARN looks only take names down: nobody is new in a room
   nobody knows. After them, one that was never there is NEW until you say
   lap_roll_know. One look without an answer is not yet AWAY, phones sleep. The
   list is by address, so an index holds only until the next lap_roll_here.
   When it is full the one away the longest without a name makes room. */
#ifndef LAP_ROLL_H
#define LAP_ROLL_H
#include "lap_week.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_ROLL_MAX 128
#define LAP_ROLL_LEARN 3
enum { LAP_ROLL_AWAY, LAP_ROLL_HERE, LAP_ROLL_NEW };        /* NEW: here or not */
typedef struct {
    uint8_t id[6], flags, miss;             /* miss: looks in a row without it */
    uint32_t first, last;                   /* days, 0: no clock then */
    uint16_t first_min, last_min, looks;    /* minutes of the day; looks: how often it was here */
    uint16_t user;                          /* yours */
    uint8_t hours[LAP_WEEK_DAYS][3];        /* a bit an hour */
    char name[24];                          /* yours */
} lap_roll_one_t;
typedef struct {
    uint16_t n, seen;
    uint32_t looks, day;                    /* the last look */
    uint16_t min, was_min;
    uint32_t was_day;                       /* the look before it */
    uint32_t days[LAP_WEEK_DAYS];
    uint8_t looked[LAP_WEEK_DAYS][3];
    lap_roll_one_t one[LAP_ROLL_MAX];
} lap_roll_t;

void lap_roll_begin(lap_roll_t *r, uint32_t day, int hour, int minute);
int lap_roll_here(lap_roll_t *r, const uint8_t id[6]);      /* its index; -1: full of names */
void lap_roll_end(lap_roll_t *r);        /* a look broken off is simply not ended: nobody is missed for it */
int lap_roll_find(const lap_roll_t *r, const uint8_t id[6]);
int lap_roll_state(const lap_roll_t *r, int i);
bool lap_roll_answered(const lap_roll_t *r, int i);         /* in the look going on, or the last one */
int lap_roll_count(const lap_roll_t *r, int state);
void lap_roll_know(lap_roll_t *r, int i);
void lap_roll_drop(lap_roll_t *r, int i);
/* How often it was here at this hour of the day, of the days somebody looked then. */
int lap_roll_hour(const lap_roll_t *r, int i, int hour, int *of);
/* How many were here at this hour on an average day; below 0: never looked. */
float lap_roll_crowd(const lap_roll_t *r, int hour);
/* Its hours as a lap_week, to draw or to ask lap_week_is. */
void lap_roll_week(const lap_roll_t *r, int i, lap_week_t *out);

#ifdef __cplusplus
}
#endif
#endif
