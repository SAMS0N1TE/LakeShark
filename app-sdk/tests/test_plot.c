/* lap_plot on a page of its own. */
#include "lakeshark_app.h"
#include "lap_plot.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

enum { X = 3, Y = 2, W = 40, H = 10 };
static int cells;
static int16_t page[64][64];
static uint8_t ink[64][64];
static char said[32];
void lap_put_cell(int x, int y, int16_t ch, uint8_t attr) { if (x < X || y < Y || x >= X + W || y >= Y + H) exit(3); page[y][x] = ch; ink[y][x] = attr; cells++; }
void lap_put_str(int x, int y, const char *s, uint8_t attr) { (void)attr; if (x < X || y < Y || x + (int)strlen(s) > X + W || y >= Y + H) exit(4); snprintf(said, sizeof(said), "%s", s); }

int main(void)
{
    int bad = 0;
    static lap_plot_t p;
    CHECK(lap_plot_begin(&p, X, Y, W, H, 0, 79, -39, 0));
    lap_plot_dot(&p, 0, 0, 5);                              /* top left, bottom right */
    lap_plot_dot(&p, 79, -39, 6);
    lap_plot_dot(&p, 500, 500, 7);
    lap_plot_flush(&p);
    CHECK(cells == 2 && page[Y][X] == LAP_BRAILLE(1) && page[Y + H - 1][X + W - 1] == LAP_BRAILLE(128) && ink[Y][X] == 5);
    cells = 0;
    lap_plot_flush(&p);
    CHECK(cells == 0);                                      /* a flush leaves it empty */
    /* A line from far outside to far outside crosses the middle, and is not walked for ever. */
    lap_plot_line(&p, -1e6f, -20, 1e6f, -20, 1, 2);
    lap_plot_flush(&p);
    CHECK(cells == W);
    cells = 0;
    lap_plot_line(&p, -50, 10, 50, 10, 1, 2);
    lap_plot_flush(&p);
    CHECK(cells == 0);
    const float v[5] = { -10, -20, NAN, -5, -5 };
    lap_plot_trace(&p, v, 5, 3);
    lap_plot_flush(&p);
    CHECK(cells > W / 3 && cells < W);                      /* the hole stays one */
    lap_plot_grid(&p, 20, 10, 1);
    lap_plot_grid(&p, 1e-9f, 0, 1);
    lap_plot_mark(&p, 79, 0, 1);
    lap_plot_flush(&p);
    lap_plot_word(&p, 79, -5, "nearest", 7);
    CHECK(!strcmp(said, "nearest"));
    CHECK(!lap_plot_begin(&p, X, Y, W, H, 1, 1, 0, 1) && !lap_plot_begin(&p, X, Y, 0, H, 0, 1, 0, 1));
    lap_plot_dot(&p, 0, 0, 1); lap_plot_line(&p, 0, 0, 1, 1, 1, 1); lap_plot_trace(&p, v, 5, 1); lap_plot_grid(&p, 1, 1, 1); lap_plot_flush(&p);
    CHECK(lap_plot_step(600, 6) == 100 && lap_plot_step(80, 5) == 20 && fabsf(lap_plot_step(0.9f, 5) - 0.2f) < 1e-4f && lap_plot_step(0, 5) == 1);
    CHECK(lap_plot_ink(0) == ' ' && lap_plot_ink(1) == '#' && lap_plot_heat(-3) == lap_plot_heat(0));
    printf("%d bad\n", bad);
    return bad != 0;
}
