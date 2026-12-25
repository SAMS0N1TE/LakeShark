/* lap_room on made-up rooms: a tag's level falls with distance, a wall takes some, and each packet jumps about. */
#include "ls_test.h"
#include "lap_room.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
static float gauss(float s) { float a = 0; for (int i = 0; i < 12; i++) a += rand() / (float)RAND_MAX; return (a - 6) * s; }
static float at(float m, int walls) { return -56 - 22 * log10f(m < 0.3f ? 0.3f : m) - 8 * walls; }
/* `spot` is what one place adds (it stays while you stand still), the rest changes with each packet. */
static void stand(lap_room_t *d, int side, float level, int n, float spot)
{
    const float s = gauss(spot);
    for (int i = 0; i < n; i++) { const float v = level + s + gauss(4); if (v > -98) lap_room_put(d, side, (int)lroundf(v)); }
}
enum { ROOMS = 2000 };
/* `passes`: both sides again, each time from another spot, on top of what is there. */
static int run(int kind, int want, int passes, int *unsure, int *wrong)
{
    int right = 0; *unsure = *wrong = 0;
    for (int k = 0; k < ROOMS; k++) {
        lap_room_t d = { 0 }; lap_room_say_t s;
        for (int p = 0; p < passes; p++) {
            const float in = 1 + rand() % 300 / 100.0f, out = 4 + rand() % 400 / 100.0f;
            if (kind == 0) { stand(&d, LAP_ROOM_OUT, at(out, 1), 20, 3); stand(&d, LAP_ROOM_IN, at(in, 0), 20, 3); }             /* on a shelf in this room */
            else if (kind == 1) { stand(&d, LAP_ROOM_OUT, at(out, 1), 20, 3); stand(&d, LAP_ROOM_IN, at(out, 1), 20, 3); }      /* next door: a wall from both */
            else if (kind == 2) { stand(&d, LAP_ROOM_OUT, at(.4f, 0), 20, 2); stand(&d, LAP_ROOM_IN, at(.4f, 0), 20, 2); }      /* in your pocket */
            else { stand(&d, LAP_ROOM_OUT, at(in, 0), 20, 3); stand(&d, LAP_ROOM_IN, at(out, 1), 20, 3); }                      /* in the hall */
        }
        const int v = lap_room_judge(&d, 45, 45, &s);
        right += v == want; *unsure += v == LAP_ROOM_UNSURE || v == LAP_ROOM_WAIT; *wrong += v != want && v != LAP_ROOM_UNSURE && v != LAP_ROOM_WAIT;
    }
    return right;
}
LS_CASE(made_up_rooms)
{
    static const char *const WHAT[] = { "in this room", "next door", "in your pocket", "in the hall" };
    static const int WANT[] = { LAP_ROOM_HERE, LAP_ROOM_UNSURE, LAP_ROOM_WITH_YOU, LAP_ROOM_ELSEWHERE };
    srand(11);
    for (int k = 0; k < 4; k++) {
        int before = 0;
        for (int p = 1; p <= 3; p++) {
            int unsure, wrong; const int right = run(k, WANT[k], p, &unsure, &wrong);
            printf("    %-15s listened %d x: told right %5.1f %%, not sure %4.1f %%, wrong %4.1f %%\n", WHAT[k], p, 100.0 * right / ROOMS, 100.0 * unsure / ROOMS, 100.0 * wrong / ROOMS);
            LS_CHECK(right > ROOMS * 8 / 10); LS_CHECK(wrong < ROOMS / 8);
            if (p == 1) before = wrong;
            else if (k == 1) LS_CHECK_MSG(wrong * 2 <= before, "next door called wrong %d times in %d, %d with one listen", wrong, ROOMS, before);
        }
    }
}
LS_CASE(too_little_says_nothing)
{
    lap_room_t d = { 0 }; lap_room_say_t s;
    LS_CHECK(lap_room_judge(&d, 60, 60, &s) == LAP_ROOM_WAIT);
    for (int i = 0; i < 4; i++) lap_room_put(&d, LAP_ROOM_IN, -50);
    LS_CHECK(lap_room_judge(&d, 60, 60, &s) == LAP_ROOM_WAIT); LS_CHECK(isnan(s.by));
    lap_room_put(&d, LAP_ROOM_IN, -50);
    LS_CHECK(lap_room_judge(&d, 10, 60, &s) == LAP_ROOM_WAIT);          /* nobody listened outside yet */
    LS_CHECK(lap_room_judge(&d, 40, 60, &s) == LAP_ROOM_HERE); LS_CHECK(s.out == LAP_ROOM_FLOOR && s.by == 50);
    /* faint in here and silent out there may only be the edge of its range */
    lap_room_t f = { 0 };
    for (int i = 0; i < 12; i++) lap_room_put(&f, LAP_ROOM_IN, -96 + i % 3);
    LS_CHECK(lap_room_judge(&f, 40, 40, &s) == LAP_ROOM_UNSURE);
}
LS_CASE(once_in_here_and_often_out_there)
{
    lap_room_t d = { 0 }; lap_room_say_t s;
    for (int i = 0; i < 27; i++) lap_room_put(&d, LAP_ROOM_OUT, -83 + i % 4);
    lap_room_put(&d, LAP_ROOM_IN, -90);
    LS_CHECK(lap_room_judge(&d, 30, 12, &s) == LAP_ROOM_WAIT);          /* half a minute first */
    LS_CHECK(lap_room_judge(&d, 30, 30, &s) == LAP_ROOM_ELSEWHERE); LS_CHECK(s.in == LAP_ROOM_FLOOR);
    /* a tag that sends every ten seconds is not told by that */
    lap_room_t f = { 0 };
    for (int i = 0; i < 6; i++) lap_room_put(&f, LAP_ROOM_OUT, -70);
    for (int i = 0; i < 3; i++) lap_room_put(&f, LAP_ROOM_IN, -70);
    LS_CHECK(lap_room_judge(&f, 30, 30, &s) == LAP_ROOM_WAIT);
}
LS_CASE(one_wild_reading_changes_nothing)
{
    lap_room_t d = { 0 }; lap_room_say_t s;
    for (int i = 0; i < 9; i++) { lap_room_put(&d, LAP_ROOM_OUT, -80 + i % 3); lap_room_put(&d, LAP_ROOM_IN, -80 + i % 3); }
    lap_room_put(&d, LAP_ROOM_IN, -30);
    LS_CHECK(lap_room_judge(&d, 40, 40, &s) == LAP_ROOM_UNSURE); LS_CHECK(fabsf(s.by) <= 1);
}
LS_CASE(only_the_newest_are_kept)
{
    lap_room_t d = { 0 }; lap_room_say_t s;
    for (int i = 0; i < 2 * LAP_ROOM_KEEP; i++) { lap_room_put(&d, LAP_ROOM_OUT, -80); lap_room_put(&d, LAP_ROOM_IN, i < LAP_ROOM_KEEP ? -90 : -60); }
    LS_CHECK(d.n[1] == LAP_ROOM_KEEP); LS_CHECK(lap_room_judge(&d, 40, 40, &s) == LAP_ROOM_HERE); LS_CHECK(s.in == -60);
}
