/* The picture and the touch turned together on a square panel. */
#include "ls_test.h"
#include "ls_panel_turn.h"

enum { N = 480 };

/* ls_touch.c's map_point at one count a pixel. */
static void touch(int rx, int ry, ls_panel_ws_touch_map_t m, int *x, int *y)
{
    *x = m.swap_xy ? ry : rx;
    *y = m.swap_xy ? rx : ry;
    if (m.mirror_x) *x = N - 1 - *x;
    if (m.mirror_y) *y = N - 1 - *y;
}
/* The raw report for a finger on this glass pixel. */
static void raw_of(int gx, int gy, ls_panel_ws_touch_map_t m, int *rx, int *ry)
{
    if (m.mirror_x) gx = N - 1 - gx;
    if (m.mirror_y) gy = N - 1 - gy;
    *rx = m.swap_xy ? gy : gx;
    *ry = m.swap_xy ? gx : gy;
}

LS_CASE(a_finger_lands_on_what_it_touches_every_way_up)
{
    static const int P[][2] = { {0, 0}, {479, 0}, {0, 479}, {479, 479}, {100, 300}, {7, 240} };
    for (int map = 0; map < 8; map++) {
        const ls_panel_ws_touch_map_t m = { map & 1, map >> 1 & 1, map >> 2 & 1 };
        for (int q = 0; q < 4; q++)
            for (unsigned i = 0; i < sizeof(P) / sizeof(P[0]); i++) {
                int gx, gy, rx, ry, x, y;
                ls_turn_point(q, N, P[i][0], P[i][1], &gx, &gy);
                raw_of(gx, gy, m, &rx, &ry);
                touch(rx, ry, ls_turn_touch(q, m), &x, &y);
                LS_EQ_INT(x, P[i][0]);
                LS_EQ_INT(y, P[i][1]);
            }
    }
}

LS_CASE(the_top_of_the_picture_is_at_the_edge_that_is_up)
{
    int gx, gy;
    ls_turn_point(0, N, 240, 0, &gx, &gy); LS_EQ_INT(gy, 0);
    ls_turn_point(1, N, 240, 0, &gx, &gy); LS_EQ_INT(gx, 0);
    ls_turn_point(2, N, 240, 0, &gx, &gy); LS_EQ_INT(gy, N - 1);
    ls_turn_point(3, N, 240, 0, &gx, &gy); LS_EQ_INT(gx, N - 1);
}

LS_CASE(changed_rows_cover_their_own_pixels_and_no_more)
{
    for (int q = 0; q < 4; q++) {
        const ls_turn_rect_t r = ls_turn_rows(q, N, 17, 53);
        LS_EQ_INT(r.w * r.h, N * (53 - 17));
        for (int y = 17; y < 53; y += 35)
            for (int x = 0; x < N; x += 479) {
                int gx, gy;
                ls_turn_point(q, N, x, y, &gx, &gy);
                LS_CHECK(gx >= r.x && gx < r.x + r.w && gy >= r.y && gy < r.y + r.h);
            }
    }
}
