/* lap_trail: the largest of each slot, folded when full, holes kept. */
#include "lakeshark_app.h"
#include "lap_trail.h"
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static int cells;
void lap_put_cell(int x, int y, int16_t ch, uint8_t attr) { (void)x; (void)y; (void)ch; (void)attr; cells++; }
void lap_put_str(int x, int y, const char *s, uint8_t attr) { (void)x; (void)y; (void)s; (void)attr; }
static bool row_has(const lap_plot_t *p, int cx) { for (int y = 0; y < p->h; y++) if (p->dot[y * p->w + cx]) return true; return false; }

int main(void)
{
    int bad = 0, lo = 0, hi = 0;
    static lap_trail_t t;
    static lap_plot_t P;
    CHECK(!lap_trail_ends(&t, &lo, &hi) && !lap_trail_secs(&t, 5));
    lap_trail_add(&t, 4294967000u, -80);                /* the clock wraps on the way */
    lap_trail_add(&t, 4294967200u, -70);
    lap_trail_add(&t, 4294967250u, -90);
    CHECK(t.n == 1 && t.v[0] == -70);
    lap_trail_add(&t, 4294967000u + 10000u, -60);
    CHECK(t.n == 11 && t.v[10] == -60 && t.v[5] == LAP_TRAIL_NONE && lap_trail_secs(&t, 4294967000u + 10000u) == 10);
    CHECK(lap_trail_ends(&t, &lo, &hi) && lo == -70 && hi == -60);
    /* the hole is a hole in the picture too */
    CHECK(lap_plot_begin(&P, 0, 0, 22, 4, -11, 0, -100, -50));
    lap_trail_draw(&P, &t, 4294967000u + 10000u, 0, 7);
    CHECK(row_has(&P, 2) && !row_has(&P, 10) && row_has(&P, 21));
    CHECK(lap_plot_begin(&P, 0, 0, 22, 4, -11, 0, -100, -50));
    lap_trail_draw(&P, &t, 4294967000u + 10000u, 10000, 7);     /* asked to cross it */
    CHECK(row_has(&P, 10));
    /* a day, one a minute, and one loud one in the middle that must not be lost */
    memset(&t, 0, sizeof(t));
    for (uint32_t m = 0; m < 1440; m++) lap_trail_add(&t, m * 60000u, m == 700 ? -30 : -80 - (int)(m % 5));
    CHECK(t.n <= LAP_TRAIL_N && t.n > LAP_TRAIL_N / 2);
    CHECK(lap_trail_ends(&t, &lo, &hi) && hi == -30 && lo >= -84);
    int at = 0;
    for (int i = 0; i < t.n; i++) { CHECK(t.v[i] != LAP_TRAIL_NONE); if (t.v[i] == -30) at = i; }
    CHECK((uint32_t)at == 700u * 60000u / t.slot_ms);
    /* silence of any length is no loop for ever */
    lap_trail_add(&t, 4000000000u, -50);
    CHECK(t.n <= LAP_TRAIL_N);
    /* earlier than the first, and values past the ends */
    lap_trail_add(&t, 0u, 99999);
    CHECK(lap_trail_ends(&t, &lo, &hi) && hi <= INT16_MAX);
    if (!bad) puts("trail ok");
    return bad ? 1 : 0;
}
