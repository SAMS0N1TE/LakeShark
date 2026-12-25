/* RF SURVEY's readings of a grid: coverage, the loudest cell, the spread of
   levels, the ground between cells, and two surveys of one place compared. */
#include "ls_test.h"
#include "ls_rfs_look.h"
#include <math.h>
#include <string.h>

static ls_rfs_grid_t A, B;
#define LAT 28.5375
#define LON (-81.3839)

/* The first place asked about is the grid's origin. */
static void start(ls_rfs_grid_t *g, float cell)
{
    int x, y;
    ls_rfs_grid_reset(g, cell, 2);
    ls_rfs_grid_index(g, LAT, LON, &x, &y);
}

static void at(ls_rfs_grid_t *g, double east, double north, float ch0, float ch1)
{
    ls_rfs_row_t r;
    memset(&r, 0, sizeof(r));
    r.lat = LAT + north / 111132.0;
    r.lon = LON + east / (111132.0 * cos(LAT * M_PI / 180));
    for (int i = 0; i < LS_RFS_CH_MAX; i++) r.level[i] = r.floor[i] = LS_RFS_NO_LEVEL;
    if (isfinite(ch0)) { r.level[0] = (int16_t)lroundf(ch0 * 100); r.floor[0] = -11000; }
    if (isfinite(ch1)) { r.level[1] = (int16_t)lroundf(ch1 * 100); r.floor[1] = -11000; }
    ls_rfs_grid_add(g, &r);
}

LS_CASE(ground_covered_and_the_loudest_cell)
{
    ls_rfs_cover_t c;
    start(&A, 10);
    LS_CHECK(!ls_rfs_look_cover(&A, &c));
    LS_CHECK(ls_rfs_look_best(&A, -1, LS_RFS_MAX, NULL) == -1);
    /* An L: five cells east, then three north of the last. */
    for (int i = 0; i < 5; i++) at(&A, 5 + 10 * i, 5, -90 + i, NAN);
    for (int i = 1; i < 4; i++) at(&A, 45, 5 + 10 * i, -80 + i, -70);
    LS_CHECK(ls_rfs_look_cover(&A, &c));
    LS_CHECK(c.cells == 8);
    LS_CHECK(c.x1 - c.x0 == 4);
    LS_CHECK(c.y1 - c.y0 == 3);
    LS_CHECK(fabs(c.area_m2 - 800) < 1e-6 && fabs(c.box_m2 - 2000) < 1e-6);
    LS_CHECK(c.percent == 40);
    LS_CHECK((int)c.rows == 8);
    float v = 0;
    double la, lo;
    const int b = ls_rfs_look_best(&A, 0, LS_RFS_MAX, &v);
    ls_rfs_grid_centre(&A, b, &la, &lo);
    LS_CHECK(fabsf(v + 77) < 0.01f);
    LS_CHECK(fabs((la - LAT) * 111132.0 - 35) < 6);
    uint16_t bin[4];
    LS_CHECK(ls_rfs_look_spread(&A, 0, LS_RFS_MAX, -90, -70, bin, 4) == 8);
    LS_CHECK(bin[0] == 5);
    LS_CHECK(bin[1] == 0);
    LS_CHECK(bin[2] == 3);
    LS_CHECK(ls_rfs_look_spread(&A, 1, LS_RFS_MAX, -90, -75, bin, 4) == 3);
    LS_CHECK(bin[3] == 3);              /* past the end goes in the last */
}

LS_CASE(ground_between_cells_is_estimated_only_near_two)
{
    start(&A, 10);
    at(&A, 5, 5, -90, NAN);
    float v = 0;
    int ix, iy;
    LS_CHECK(ls_rfs_look_cell(&A, LAT + 5 / 111132.0, LON + 5 / (111132.0 * cos(LAT * M_PI / 180)), &ix, &iy));
    LS_CHECK(!ls_rfs_look_between(&A, ix + 1, iy, 0, LS_RFS_MAX, 3, &v));      /* one point says nothing */
    at(&A, 45, 5, -70, NAN);
    LS_CHECK(ls_rfs_look_between(&A, ix + 2, iy, 0, LS_RFS_MAX, 3, &v));
    LS_CHECK(fabsf(v + 80) < 0.01f);                        /* half way */
    LS_CHECK(ls_rfs_look_between(&A, ix + 1, iy, 0, LS_RFS_MAX, 3, &v));
    LS_CHECK(v < -87 && v > -90);                            /* nine to one */
    LS_CHECK(!ls_rfs_look_between(&A, ix, iy, 0, LS_RFS_MAX, 3, &v));          /* measured */
    LS_CHECK(!ls_rfs_look_between(&A, ix + 9, iy, 0, LS_RFS_MAX, 3, &v));      /* too far */
    LS_CHECK(!ls_rfs_look_between(&A, ix + 2, iy, 1, LS_RFS_MAX, 3, &v));      /* never heard */
}

/* The window drawn on the screen is the single cell's answer everywhere, a
   walked cell that never heard the channel left empty rather than guessed. */
LS_CASE(a_window_is_every_cell_at_once)
{
    enum { C = 23, R = 17, REACH = 3 };
    static float v[C * R], w[C * R];
    static uint8_t n[C * R];
    start(&A, 10);
    unsigned x = 7;
    for (int i = 0; i < 60; i++) {
        x = x * 1103515245u + 12345u;
        at(&A, (x >> 8) % 260, (x >> 20) % 200, i % 7 ? -110.0f + (float)(i % 40) : NAN, -100);
    }
    const int x0 = 2, y0 = 1;
    int measured = 0, guessed = 0, empty = 0;
    ls_rfs_look_window(&A, x0, y0, C, R, 0, LS_RFS_MAX, REACH, v, w, n);
    for (int j = 0; j < R; j++)
        for (int i = 0; i < C; i++) {
            const int k = j * C + i;
            const int at_ = ls_rfs_grid_find(&A, x0 + i, y0 + j);
            float want;
            if (at_ >= 0) {
                if (ls_rfs_grid_value(&A, at_, 0, LS_RFS_MAX, &want)) { LS_CHECK(n[k] == LS_RFS_WALKED); LS_NEAR(v[k], want, 1e-4); measured++; }
                else { LS_CHECK(n[k] == 0 && isnan(v[k])); empty++; }
            } else if (ls_rfs_look_between(&A, x0 + i, y0 + j, 0, LS_RFS_MAX, REACH, &want)) { LS_CHECK(n[k] >= 2 && n[k] < 200); LS_NEAR(v[k], want, 1e-2); guessed++; }
            else LS_CHECK(n[k] < 2 && isnan(v[k]));
        }
    LS_CHECK(measured > 20 && guessed > 60 && empty > 0);
}

LS_CASE(channels_match_by_where_they_listen)
{
    const ls_rfs_ch_t then[3] = {{.hz = 152007500, .bw_hz = 12500}, {.hz = 157450000, .bw_hz = 12500}, {.hz = 929612500, .bw_hz = 25000}};
    ls_rfs_ch_t c = {.hz = 157452500, .bw_hz = 12500};
    LS_CHECK(ls_rfs_look_same_channel(&c, then, 3) == 1);
    c.hz = 157470000;
    LS_CHECK(ls_rfs_look_same_channel(&c, then, 3) == -1);
    c.hz = 929600000; c.bw_hz = 12500;
    LS_CHECK(ls_rfs_look_same_channel(&c, then, 3) == 2);
    LS_CHECK(ls_rfs_look_same_channel(&c, then, 0) == -1);
}

/* The second survey starts somewhere else and has other cells; channel 0 is
   10 dB louder in its eastern half, the channels are in another order. */
LS_CASE(two_surveys_of_one_place)
{
    static float d[LS_RFS_CELLS];
    ls_rfs_change_t c;
    const int map[2] = {1, 0};
    start(&A, 10);
    start(&B, 12);
    LS_CHECK(!ls_rfs_look_change(&A, &B, map, 0, LS_RFS_MAX, d, &c));
    for (int y = 0; y < 6; y++)
        for (int x = 0; x < 40; x++) at(&B, 1 + 3 * x, 1 + 9 * y, -95, -90);
    for (int y = 0; y < 6; y++)
        for (int x = 0; x < 16; x++) at(&A, 5 + 10 * x, 5 + 9 * y, x < 6 ? -90 : -80, -95);
    LS_CHECK(ls_rfs_look_change(&A, &B, map, 0, LS_RFS_MAX, d, &c));
    LS_CHECK(c.common >= 60 && c.common < A.count);   /* the walk went further east than before */
    LS_CHECK(c.louder > 20 && c.quieter == 0);
    LS_CHECK(fabsf(c.most - 10) < 0.01f && fabsf(c.least) < 0.01f);
    LS_CHECK(c.mean > 3 && c.mean < 7);
    double la, lo;
    ls_rfs_grid_centre(&A, c.most_cell, &la, &lo);
    LS_CHECK((lo - LON) * 111132.0 * cos(LAT * M_PI / 180) > 55);
    int none = 0;
    for (int i = 0; i < A.count; i++) none += !isfinite(d[i]);
    LS_CHECK(none == A.count - c.common);
    const int alone[2] = {-1, 0};                              /* channel 0 is in one of them only */
    LS_CHECK(!ls_rfs_look_change(&A, &B, alone, 0, LS_RFS_MAX, d, &c));
    LS_CHECK(ls_rfs_look_change(&A, &B, alone, -1, LS_RFS_MAX, d, &c));
    LS_CHECK(fabsf(c.mean) < 0.01f);                   /* -95 then and now on the other */
}
