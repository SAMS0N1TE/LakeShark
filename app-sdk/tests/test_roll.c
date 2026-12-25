/* lap_roll: new, here and away, and the hours of each. */
#include "../lib/lap_roll.h"
#include <stdio.h>
#include <string.h>

void lap_put_cell(int x, int y, int16_t c, uint8_t a) { (void)x; (void)y; (void)c; (void)a; }
void lap_put_str(int x, int y, const char *s, uint8_t a) { (void)x; (void)y; (void)s; (void)a; }
static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static lap_roll_t R;
static const uint8_t A[6] = { 1, 1, 1, 1, 1, 1 }, B[6] = { 2, 1 }, C[6] = { 0, 9 };
static void look(uint32_t day, int hour, bool a, bool b, bool c)
{
    lap_roll_begin(&R, day, hour, 5);
    if (a) lap_roll_here(&R, A);
    if (b) { lap_roll_here(&R, B); lap_roll_here(&R, B); }
    if (c) lap_roll_here(&R, C);
    lap_roll_end(&R);
}
int main(void)
{
    const uint32_t D = 20300;
    int of;
    look(D, 9, true, false, false);
    look(D, 9, true, true, false);
    OK(R.n == 2 && lap_roll_count(&R, LAP_ROLL_NEW) == 0 && R.seen == 2);
    look(D, 10, true, false, false);
    OK(lap_roll_state(&R, lap_roll_find(&R, B)) == LAP_ROLL_HERE && !lap_roll_answered(&R, lap_roll_find(&R, B)));      /* asleep once */
    look(D, 11, true, false, false);
    OK(lap_roll_state(&R, lap_roll_find(&R, B)) == LAP_ROLL_AWAY);
    look(D, 12, true, false, true);                         /* learned by now: C is new, and stays so */
    OK(lap_roll_find(&R, C) == 0 && lap_roll_find(&R, A) == 1 && lap_roll_state(&R, 0) == LAP_ROLL_NEW);
    look(D, 13, true, false, false); look(D, 14, true, false, false);
    OK(lap_roll_state(&R, 0) == LAP_ROLL_NEW && R.one[0].last_min == 725);
    for (int i = 0; i < 5; i++) { lap_roll_begin(&R, D, 14, 9); OK(!lap_roll_answered(&R, 1)); }       /* broken off: A is not missed for it */
    OK(lap_roll_state(&R, 1) == LAP_ROLL_HERE);
    lap_roll_know(&R, 0);
    OK(lap_roll_state(&R, 0) == LAP_ROLL_AWAY);
    /* B only in the evening, eight days long */
    for (uint32_t d = D + 1; d <= D + 8; d++) for (int h = 8; h < 23; h++) look(d, h, true, h >= 19, false);
    const int b = lap_roll_find(&R, B);
    OK(lap_roll_hour(&R, b, 20, &of) == 8 && of == 8);
    OK(lap_roll_hour(&R, b, 10, &of) == 0 && of == 9);
    OK(lap_roll_hour(&R, b, 3, &of) == 0 && of == 0);
    OK(lap_roll_crowd(&R, 3) < 0 && lap_roll_crowd(&R, 20) == 2 && lap_roll_crowd(&R, 15) == 1);
    static lap_week_t w;
    int seen;
    lap_roll_week(&R, b, &w);
    OK(lap_week_is(&w, D + 9, 20, &seen, &of) == LAP_WEEK_USUAL && seen == 8);
    OK(lap_week_is(&w, D + 9, 12, &seen, &of) == LAP_WEEK_NEW);
    /* four weeks later nothing of it is left */
    look(D + 40, 20, true, false, false);
    OK(lap_roll_hour(&R, b, 20, &of) == 0 && of == 1);
    /* no clock: who is here still counts, no hour is written */
    look(0, 0, true, true, false);
    OK(lap_roll_state(&R, b) == LAP_ROLL_HERE && R.one[b].last == D + 8);
    /* full: a named one stays, the longest away goes */
    strcpy(R.one[lap_roll_find(&R, C)].name, "PRINTER");
    lap_roll_begin(&R, D + 41, 1, 0);
    for (int i = 0; i < 300; i++) { const uint8_t id[6] = { 7, 0, 0, 0, (uint8_t)(i >> 8), (uint8_t)i }; if (i < 100 || i > 200) { if (i == 201) { lap_roll_end(&R); lap_roll_begin(&R, D + 42, 1, 0); } lap_roll_here(&R, id); } }
    lap_roll_end(&R);
    OK(R.n == LAP_ROLL_MAX && lap_roll_find(&R, C) >= 0);
    OK(sizeof(R) < 20000);
    if (!bad) puts("roll ok");
    return bad;
}
