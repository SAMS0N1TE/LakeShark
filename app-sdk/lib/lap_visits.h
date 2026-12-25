/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_visits: what changed at a place since you were last there.
 *
 * For anything with a number of its own and a level: phone cells, Wi-Fi access
 * points, Bluetooth beacons. A visit begins with the first thing heard and ends
 * when you go 400 m away or hear nothing for half an hour. One shorter than a
 * minute and a half is dropped, so a drive leaves no list of places.
 *
 *     static lap_visit_t room[LAP_VISITS];
 *     static lap_visits_t v;
 *     lap_visits_init(&v, room, LAP_VISITS);
 *     // for every line of the saved file:       lap_visits_parse(&v, line);
 *     // for everything heard:
 *     lap_visits_put(&v, &here, key, level, receiver);
 *     const lap_visit_t *last = lap_visits_before(&v);        // NULL: never been here
 *     int db; const int how = lap_visits_change(&v.now, last, i, &db);   // the i-th thing
 *     // what was here then and is not now:       lap_visits_gone(&v.now, last, k, looked, ctx)
 *     // to save, one line a visit:               lap_visits_line(visit, text, sizeof(text))
 *
 * Levels are compared only when the same kind of receiver took both. Nothing
 * here allocates, draws or calls the firmware. Test: app-sdk/tests/test_visits.py. */
#ifndef LAP_VISITS_H
#define LAP_VISITS_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define LAP_VISITS 24                   /* kept, 532 bytes each */
#define LAP_VISIT_THINGS 64
#define LAP_VISIT_LINE 1640             /* room for the longest saved line */
#define LAP_VISIT_NEAR_M 400
#define LAP_VISIT_GAP_S 1800
#define LAP_VISIT_STAY_S 90
#define LAP_VISIT_STEP 60               /* levels are in tenths of a dB: less than this is the air, not a change */

typedef struct { uint32_t key; int16_t level; uint8_t kind, looks; } lap_visit_thing_t;     /* the strongest level heard; kind: the receiver, 0 not known */
typedef struct {
    uint32_t at, stay;                  /* unix seconds it began, 0 with no clock; how long, seconds */
    int32_t lat6, lon6;                 /* 1e-6 degrees */
    uint8_t placed, n;
    uint16_t more;                      /* things that found no room */
    lap_visit_thing_t thing[LAP_VISIT_THINGS];
} lap_visit_t;
typedef struct { uint32_t up_s, unix_s; int placed; int32_t lat6, lon6; } lap_visit_here_t;     /* seconds since the start, for the gap; the clock, 0 without */

typedef struct {
    lap_visit_t *room; int max, n;      /* the finished ones, oldest first */
    lap_visit_t now; int open;          /* the one going on */
    uint32_t from_s, last_s;
    uint32_t revision;                  /* steps when a visit was finished, so there is something to save */
} lap_visits_t;

enum { LAP_VISIT_NEW = 1, LAP_VISIT_SAME, LAP_VISIT_UP, LAP_VISIT_DOWN, LAP_VISIT_THERE };  /* THERE: here both times, levels not comparable */

void lap_visits_init(lap_visits_t *v, lap_visit_t *room, int max);
/* One thing heard. 1 when this began a new visit. After a restart the visit read
   back from the card goes on when the clock says it is the same one. */
int lap_visits_put(lap_visits_t *v, const lap_visit_here_t *here, uint32_t key, int level, int kind);
/* Ends the visit going on: the app closes. 1 when it was long enough to keep. */
int lap_visits_end(lap_visits_t *v);
/* The newest finished visit to this place, NULL without a position or a visit. */
const lap_visit_t *lap_visits_before(const lap_visits_t *v);
/* The k-th visit to this place, newest first, the one going on not among them. */
const lap_visit_t *lap_visits_here(const lap_visits_t *v, int k);
const lap_visit_thing_t *lap_visit_find(const lap_visit_t *visit, uint32_t key);
/* The i-th thing of a visit against an earlier one: LAP_VISIT_*, the difference in *db, in the levels' unit. */
int lap_visits_change(const lap_visit_t *now, const lap_visit_t *last, int i, int *db);
/* 1 when the k-th thing of the earlier visit is not in this one. looked(key) says
   whether anybody listened where it was: without that nothing is called gone. */
int lap_visits_gone(const lap_visit_t *now, const lap_visit_t *last, int k, int (*looked)(uint32_t key, void *ctx), void *ctx);
float lap_visits_metres(int32_t lat6, int32_t lon6, int32_t to_lat6, int32_t to_lon6);
/* One line without its newline, 0 when it does not fit. parse: 1 when it was one. */
size_t lap_visits_line(const lap_visit_t *visit, char *out, size_t cap);
int lap_visits_parse(lap_visits_t *v, const char *line);
#ifdef __cplusplus
}
#endif
#endif
