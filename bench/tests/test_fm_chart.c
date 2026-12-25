/* The chart AIS and APRS draw on: places land where they are, everything
   heard fits, and how near a mover passes is right. */
#include <math.h>
#include "ls_test.h"
#include "fm_chart.h"

#define NEAR(a, b, t) LS_CHECK(fabs((double)(a) - (double)(b)) <= (t))

LS_CASE(everything_heard_is_on_the_chart)
{
    static const double at[][2] = { {28.5455, -81.3822}, {28.6155, -81.2583}, {28.3955, -81.5888} };
    fm_chart_t c;
    static const tui_rect R[] = { {0, 0, 52, 30}, {0, 0, 66, 18}, {0, 0, 46, 9} };
    for (int r = 0; r < 3; r++) {
        LS_CHECK(fm_chart_fit(&c, R[r], true, 28.5355, -81.3905, at, 3, 0, 1.18));
        for (int i = 0; i < 3; i++) {
            int x, y;
            fm_chart_xy(&c, at[i][0], at[i][1], &x, &y);
            LS_CHECK(x >= 0 && x < c.w && y >= 0 && y < c.h);
        }
        /* North is up, east is right, and here is the middle. */
        int x, y;
        fm_chart_xy(&c, 28.5355, -81.3905, &x, &y); LS_CHECK(x == c.w / 2 && y == c.h / 2);
        fm_chart_xy(&c, 28.5955, -81.3905, &x, &y); LS_CHECK(x == c.w / 2 && y < c.h / 2);
        fm_chart_xy(&c, 28.5355, -81.3409, &x, &y); LS_CHECK(x > c.w / 2 && y == c.h / 2);
        /* A step closer halves what it covers. */
        const double was = c.m_dot;
        fm_chart_fit(&c, R[r], true, 28.5355, -81.3905, at, 3, 1, 1.18);
        NEAR(c.m_dot, was / 2, 1e-9);
    }
}
LS_CASE(without_a_position_it_stands_on_what_was_heard)
{
    fm_chart_t c;
    LS_CHECK(!fm_chart_fit(&c, tui_rect_make(0, 0, 50, 20), false, 0, 0, NULL, 0, 0, 1.18));
    static const double at[][2] = { {10, 179.9}, {10, -179.9} };   /* across the date line */
    LS_CHECK(fm_chart_fit(&c, tui_rect_make(0, 0, 50, 20), false, 0, 0, at, 2, 0, 1.18));
    NEAR(fabs(c.lon), 180, 0.001);
    int x0, x1, y;
    fm_chart_xy(&c, at[0][0], at[0][1], &x0, &y); fm_chart_xy(&c, at[1][0], at[1][1], &x1, &y);
    LS_CHECK(x0 >= 0 && x1 < c.w && x0 < x1);
}
LS_CASE(rings_are_round_figures_that_fit)
{
    fm_chart_t c;
    for (double far = 0.002; far < 3; far *= 1.7) {
        const double at[1][2] = { {40 + far, -70} };
        LS_CHECK(fm_chart_fit(&c, tui_rect_make(0, 0, 50, 24), true, 40, -70, at, 1, 0, 1.18));
        for (int imp = 0; imp < 2; imp++) {
            const double ring = fm_chart_ring(&c, imp), dots = ring / c.m_dot;
            LS_CHECK_MSG(dots >= c.h / 2 * 0.15 && dots <= c.h / 2, "far %f ring %f dots %f of %d", far, ring, dots, c.h / 2);
        }
    }
}
LS_CASE(how_near_it_passes)
{
    double m, s;
    /* 1000 m east and 300 m north, going west at 5 m/s: 300 m, in 200 s. */
    LS_CHECK(fm_chart_pass(1000, 300, -5, 0, &m, &s)); NEAR(m, 300, 0.01); NEAR(s, 200, 0.01);
    LS_CHECK(!fm_chart_pass(1000, 300, 5, 0, &m, &s));      /* leaving */
    LS_CHECK(!fm_chart_pass(1000, 300, 0.1, 0, &m, &s));    /* standing still */
}
