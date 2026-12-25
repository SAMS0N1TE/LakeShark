/* lap_day: the day as the board's owner writes it. */
#include "../lib/lap_day.h"
#include "../include/lakeshark_app.h"
#include <stdio.h>
#include <string.h>

static uint32_t ms;
static int year = 2026;
static uint16_t units = LAP_DISPLAY_IMPERIAL;
uint32_t lap_millis(void) { return ms; }
int lap_caps(lap_caps_t *c, size_t n) { memset(c, 0, n); c->display_flags = units; return 0; }
void lap_time(lap_time_t *t) { memset(t, 0, sizeof(*t)); t->year = year; t->month = 10; t->day = 3; }

static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)

int main(void)
{
    char b[LAP_DAY_TEXT];
    OK(lap_day_today() == 20261003);
    OK(!strcmp(lap_day_text(b, sizeof(b), 20261023), "Oct 23"));
    units = LAP_DISPLAY_METRIC;
    ms += 2000;
    OK(!strcmp(lap_day_text(b, sizeof(b), 20261023), "23 Oct"));
    OK(!strcmp(lap_day_text(b, sizeof(b), 0), "") && !strcmp(lap_day_text(b, sizeof(b), 20261323), ""));
    year = 1970;
    OK(lap_day_today() == 0);
    if (!bad) puts("day ok");
    return bad;
}
