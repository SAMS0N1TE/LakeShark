/* lap_chart on a page of its own: places land where they should, names never
   touch, and the sums hold over the date line. */
#include "lakeshark_app.h"
#include "lap_chart.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 60, H = 24 };
static char page[H + 2][W + 2];
static int braille, over;               /* cells of dots; letters put on letters */
void lap_cell_px(int *w, int *h) { *w = 10; *h = 17; }
void lap_put_cell(int x, int y, int16_t ch, uint8_t attr) { (void)attr; (void)ch; if (x < 0 || y < 0 || x >= W || y >= H) exit(3); page[y][x] = '.'; braille++; }
void lap_put_str(int x, int y, const char *s, uint8_t attr)
{
    (void)attr;
    for (; *s; s++, x++) {
        if (x < 0 || y < 0 || x >= W || y >= H) exit(4);
        if (page[y][x] && page[y][x] != '.') over++;
        page[y][x] = *s;
    }
}
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

int main(void)
{
    int bad = 0, x, y, x1, y1;
    static lap_chart_t c;
    const double home[2] = { 28.54, -81.38 };
    double at[6][2];
    /* Six in a huddle: every name that is drawn stands free. */
    for (int i = 0; i < 6; i++) { at[i][0] = home[0] + 0.001 * i; at[i][1] = home[1] + 0.0004 * i; }
    CHECK(lap_chart_fit(&c, 0, 0, W, H, true, home[0], home[1], (const double (*)[2])at, 6, 0));
    lap_chart_ground(&c, true, 1, 2);
    lap_chart_line(&c, -900000, -900000, 900000, 900000, 1, 1);
    lap_chart_flush(&c);
    CHECK(braille > 100);
    lap_chart_middle(&c, 7);
    int named = 0;
    for (int i = 0; i < 6; i++) {
        lap_chart_xy(&c, at[i][0], at[i][1], &x, &y);
        CHECK(x >= 0 && x < W * 2 && y >= 0 && y < H * 4);
        char t[16]; snprintf(t, sizeof(t), "STATION-%d", i);
        named += lap_chart_name(&c, x, y, 7, t, false);
    }
    lap_chart_rings(&c, true, 1);
    CHECK(named >= 5);
    CHECK(over == 0);
    CHECK(!lap_chart_name(&c, -4, 10, 7, "OFF THE PAGE", true));
    for (int r = 0; r < H; r++) { for (int k = 0; k < W; k++) putchar(page[r][k] ? page[r][k] : ' '); putchar('\n'); }
    /* North is up, east is right, and a kilometre is a kilometre both ways. */
    lap_chart_xy(&c, home[0] + 1 / 111.1949, home[1], &x, &y);
    lap_chart_go(&c, W, H * 2, 0, 1000, &x1, &y1);
    CHECK(x == W && y < H * 2 && x1 == x && abs(y1 - y) <= 1);
    lap_chart_xy(&c, home[0], home[1] + 1 / (111.1949 * cos(home[0] * 0.0174532925)), &x, &y);
    lap_chart_go(&c, W, H * 2, 90, 1000, &x1, &y1);
    CHECK(x > W && y == H * 2 && abs(x1 - x) <= 1);
    /* A ring is 1, 2 or 5 of a unit and there is room for at least one. */
    for (double far = 200; far < 4e6; far *= 1.7) for (int imp = 0; imp < 2; imp++) {
        const double one[1][2] = { { home[0] + far / 111194.9, home[1] } };
        CHECK(lap_chart_fit(&c, 0, 0, W, H, true, home[0], home[1], one, 1, 0));
        const double ring = lap_chart_ring(&c, imp), reach = H * 2 * c.m_dot;
        CHECK(ring > reach * 0.1 && ring < reach * 0.6);
    }
    /* Two places either side of the date line are close together. */
    const double line[2][2] = { { -17, 179.9 }, { -17, -179.9 } };
    CHECK(lap_chart_fit(&c, 0, 0, W, H, false, 0, 0, line, 2, 0));
    CHECK(fabs(fabs(c.lon) - 180) < 1e-6 && c.m_dot < 600);
    CHECK(!lap_chart_fit(&c, 0, 0, W, H, false, 0, 0, NULL, 0, 0));
    CHECK(lap_chart_fit(&c, 0, 0, 100, 60, true, 0, 0, NULL, 0, 0) && c.w * c.h <= LAP_CHART_CELLS);
    /* Coming at you from 1000 m east at 10 m/s, 100 m off to the north. */
    double m, s;
    CHECK(lap_chart_pass(1000, 100, -10, 0, &m, &s) && fabs(m - 100) < 1e-6 && fabs(s - 100) < 1e-6);
    CHECK(!lap_chart_pass(1000, 100, 10, 0, &m, &s));
    CHECK(!lap_chart_pass(1000, 100, 0.1, 0, &m, &s));
    printf("%d failed\n", bad);
    return bad ? 1 : 0;
}
