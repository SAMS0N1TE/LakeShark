/* lap_week: an hour nothing ever came in, and no word before there are days enough. */
#include "lakeshark_app.h"
#include "lap_week.h"
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static char page[40][140];
void lap_put_cell(int x, int y, int16_t ch, uint8_t attr) { (void)attr; page[y][x] = (char)ch; }
void lap_put_str(int x, int y, const char *s, uint8_t attr) { (void)attr; memcpy(&page[y][x], s, strlen(s)); }
static void hours(lap_week_t *w, uint32_t day, int a, int b) { for (int h = a; h < b; h++) for (int m = 0; m < 60; m++) lap_week_look(w, day, h, 60000); }

int main(void)
{
    int bad = 0, a, b, y, m, d;
    static lap_week_t w;
    CHECK(lap_week_day(1970, 1, 1) == 0 && lap_week_day(2026, 12, 24) == 20811 && lap_week_weekday(20811) == 3);    /* a Thursday */
    for (uint32_t n = 10957; n < 25000; n += 13) { lap_week_date(n, &y, &m, &d); CHECK(lap_week_day(y, m, d) == n); }
    const uint32_t D = lap_week_day(2026, 3, 2);        /* a Monday, and a month end inside the window */
    CHECK(lap_week_weekday(D) == 0);
    /* four days, heard at 9: too few to call 3 o'clock new */
    for (int i = 0; i < 4; i++) { hours(&w, D + i, 0, 24); lap_week_hit(&w, D + i, 9, 2, 30000); }
    CHECK(lap_week_is(&w, D + 4, 3, &a, &b) == LAP_WEEK_LEARNING && a == 0 && b == 4);
    hours(&w, D + 4, 0, 24); lap_week_hit(&w, D + 4, 9, 1, 0);
    CHECK(lap_week_is(&w, D + 5, 3, &a, &b) == LAP_WEEK_NEW && b == 5);
    CHECK(lap_week_is(&w, D + 5, 9, &a, &b) == LAP_WEEK_USUAL && a == 5);
    CHECK(lap_week_is(&w, D + 5, 10, &a, &b) == LAP_WEEK_USUAL && lap_week_is(&w, D + 5, 8, &a, &b) == LAP_WEEK_USUAL);
    CHECK(lap_week_is(&w, D + 5, 11, &a, &b) == LAP_WEEK_NEW);
    CHECK(lap_week_learned(&w, D + 5) == 5);
    CHECK(lap_week_next(&w, D + 5, 3, &a, &b) == 9 && a == 5 && b == 5 && lap_week_next(&w, D + 5, 9, &a, &b) == 9);
    CHECK(lap_week_next(&w, D + 4, 3, &a, &b) == -1);
    /* an hour nobody listened to is no evidence */
    static lap_week_t v;
    for (int i = 0; i < 10; i++) hours(&v, D + i, 8, 20);
    CHECK(lap_week_is(&v, D + 10, 3, &a, &b) == LAP_WEEK_LEARNING && b == 0);
    /* four weeks of work days: a Sunday is new though the hour is not */
    memset(&v, 0, sizeof(v));
    for (int i = 0; i < 28; i++) { hours(&v, D + i, 0, 24); if (i % 7 < 5) lap_week_hit(&v, D + i, 9, 3, 700000); }
    CHECK(lap_week_is(&v, D + 27, 9, &a, &b) == LAP_WEEK_NEW_DAY && a == 0 && b == 3);
    CHECK(lap_week_is(&v, D + 28, 9, &a, &b) == LAP_WEEK_USUAL);
    CHECK(lap_week_is(&v, D + 60, 9, &a, &b) == LAP_WEEK_LEARNING && b == 0);               /* all of it is old now */
    /* round midnight */
    memset(&v, 0, sizeof(v));
    for (int i = 0; i < 6; i++) { hours(&v, D + i, 0, 24); lap_week_hit(&v, D + i, 0, 1, 0); }
    CHECK(lap_week_is(&v, D + 6, 23, &a, &b) == LAP_WEEK_USUAL);
    /* the picture */
    lap_week_hit(&w, D + 5, 3, 1, 0);
    memset(page, ' ', sizeof(page));
    lap_week_draw(&w, 0, 0, 1, D + 5, -1);
    CHECK(!memcmp(page[0], "Mon .........#......", 19) && page[5][7] == '!' && page[6][13] == ' ');
    memset(page, ' ', sizeof(page));
    lap_week_dates(&w, 0, 0, 7, 2, D + 5, -1);
    CHECK(!memcmp(page[0], "S 7", 3) && page[0][10] == '!' && page[0][11] == '!' && page[5][22] == '=' && page[1][22] == '-');
    CHECK(lap_week_touch(0, 0, 7, 2, 10, 3) == 3 * 24 + 3 && lap_week_touch(0, 0, 7, 2, 3, 3) == -1 && lap_week_row_day(D + 5, 6) == D - 1);
    /* Sunday on top: the rows move, the days in them and the picks do not */
    lap_week_begin(6);
    memset(page, ' ', sizeof(page));
    lap_week_draw(&w, 0, 0, 1, D + 5, -1);
    CHECK(!memcmp(page[0], "Sun", 3) && !memcmp(page[1], "Mon .........#......", 19) && page[6][7] == '!');
    CHECK(lap_week_touch(0, 0, 7, 2, 10, 0) == 6 * 24 + 3 && lap_week_touch(0, 0, 7, 2, 10, 6) == 5 * 24 + 3);
    lap_week_begin(0);
    CHECK(sizeof(w) < 3000);
    if (!bad) puts("week ok");
    return bad ? 1 : 0;
}
