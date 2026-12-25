/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_room: is it in this room or next door? Levels heard outside held against levels heard inside.
 *
 *     lap_room_put(&d, LAP_ROOM_OUT, dbm);            every reading while you stand outside
 *     lap_room_put(&d, LAP_ROOM_IN, dbm);             and every one inside
 *     lap_room_say_t s;
 *     if (lap_room_judge(&d, seconds_out, seconds_in, &s) == LAP_ROOM_HERE) ...       s.by dB louder in here
 *
 * One level says little: the same tag on the same table jumps by several dB from one packet to the next. So the middle
 * of the readings is compared, and a difference smaller than their spread is "not sure". For Bluetooth tags, Wi-Fi,
 * a remote that keeps sending. Listening once more on both sides from other spots, on top of the first time, takes most
 * of the wrong answers out: keep putting readings into the same lap_room_t. Pure arithmetic, no firmware calls. Test: bench/tests/test_lap_room.c. */
#ifndef LAP_ROOM_H
#define LAP_ROOM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define LAP_ROOM_KEEP  80               /* the newest readings of each side: four listens of half a minute */
#define LAP_ROOM_MIN   5                /* fewer than this say nothing, unless the other side heard three times as many */
#define LAP_ROOM_QUIET 30               /* seconds of listening before "not heard there" counts */
#define LAP_ROOM_FLOOR (-100)           /* what "not heard there" is taken for, dBm */
#define LAP_ROOM_LEAST 9.0f             /* dB: no smaller difference counts. The spot you stand on adds a few dB that no
                                           number of readings there takes out: at 6, one tag next door in seven was
                                           told wrong (test_lap_room) */
enum { LAP_ROOM_OUT, LAP_ROOM_IN };
typedef struct { uint8_t n[2], at[2]; int8_t dbm[2][LAP_ROOM_KEEP]; } lap_room_t;      /* all zero is empty */
enum { LAP_ROOM_WAIT,                   /* too few readings on a side */
       LAP_ROOM_UNSURE,                 /* the difference is inside the spread */
       LAP_ROOM_HERE,                   /* louder in here */
       LAP_ROOM_ELSEWHERE,              /* louder out there, or not heard in here */
       LAP_ROOM_WITH_YOU };             /* loud and the same on both sides: it came in with you */
typedef struct {
    float out, in;                      /* the middle of each side, dBm; the floor when it was not heard there */
    float by, spread;                   /* in less out, and what it has to beat, dB */
} lap_room_say_t;
void lap_room_put(lap_room_t *d, int side, int dbm);
int lap_room_judge(const lap_room_t *d, float out_s, float in_s, lap_room_say_t *say);
#ifdef __cplusplus
}
#endif
#endif
