/* lap_drops: begin, length and blame of a drop, and the hours it comes at. */
#include "../lib/lap_drops.h"
#include <stdio.h>
#include <string.h>
void lap_put_cell(int x, int y, int16_t c, uint8_t a) { (void)x; (void)y; (void)c; (void)a; }
void lap_put_str(int x, int y, const char *s, uint8_t a) { (void)x; (void)y; (void)s; (void)a; }
static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static lap_drops_t D;
static uint32_t t;
static int run(int secs, int part, int step) { int ev = 0; for (int i = 0; i < secs; i += step) { ev |= lap_drops_feed(&D, t, part); t += (uint32_t)step; } return ev; }
int main(void)
{
    uint32_t secs; int part, its; char b[24];
    t = 20300u * 86400u + 20 * 3600;
    OK(run(60, 0, 1) == 0 && run(2, 3, 1) == 0 && run(20, 0, 1) == 0 && D.n == 0);       /* two seconds are no drop */
    const uint32_t at = t;
    OK(run(1, 1, 1) == 0 && run(40, 3, 1) == LAP_DROPS_DOWN && lap_drops_down(&D));      /* part 1 first, part 3 most of it */
    OK(run(5, 0, 1) == LAP_DROPS_UP && !lap_drops_down(&D));
    const lap_drop_t *d = lap_drops_at(&D, 0);
    OK(D.n == 1 && d->at == at && d->secs == 41 && d->part == 3 && !lap_drops_at(&D, 1));
    OK(run(10, 2, 1) == LAP_DROPS_DOWN);
    OK(run(1, 0, 1) == 0 && run(4, 2, 1) == 0 && lap_drops_down(&D) && D.n == 2);        /* one good second does not end it */
    lap_drops_pause(&D, t);
    OK(!lap_drops_down(&D) && lap_drops_at(&D, 0)->secs == 15);
    OK(lap_drops_sum(&D, at, &secs, &part, &its) == 2 && secs == 56 && part == 3 && its == 1);
    OK(lap_drops_sum(&D, at + 45, &secs, &part, &its) == 1 && part == 2);
    /* five seconds between two looks do as well */
    t += 600;
    OK((run(30, 4, 5) & LAP_DROPS_DOWN) && run(20, 0, 5) == LAP_DROPS_UP && lap_drops_at(&D, 0)->secs == 30);
    /* every evening at nine, for a week */
    for (uint32_t day = 20301; day < 20308; day++) {
        t = day * 86400u + 18 * 3600;
        run(3 * 3600 + 600, 0, 5); run(60, 3, 5); run(3000, 0, 5);
    }
    int seen, of;
    OK(lap_week_next(&D.week, 20308, 12, &seen, &of) == 21 && seen == 7);
    /* the clock is put right in the middle: no drop of 56 years */
    lap_drops_clear(&D);
    OK(D.n == 0 && D.watched_s == 0);
    t = 100; run(20, 3, 1); t = 20310u * 86400u; run(20, 0, 1);
    OK(D.n == 1 && lap_drops_at(&D, 0)->secs < 25);
    for (int i = 0; i < 100; i++) { run(10, 1, 1); run(10, 0, 1); }
    OK(D.n == LAP_DROPS_MAX && lap_drops_at(&D, 63) && !lap_drops_at(&D, 64) && lap_drops_at(&D, 0)->at > lap_drops_at(&D, 1)->at);
    OK(!strcmp(lap_drops_text(b, sizeof(b), 41), "41 s") && !strcmp(lap_drops_text(b, sizeof(b), 185), "3 min 5 s") && !strcmp(lap_drops_text(b, sizeof(b), 7800), "2 h 10 min"));
    if (!bad) puts("drops ok");
    return bad;
}
