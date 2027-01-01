/* LS_TEST_SOURCES: experiments/exp_ui.c, experiments/exp_rate.h and
   experiments/sonde_math.c: what every experiment page is laid out with, and
   the balloon arithmetic, flown on a made-up flight. */
#include "ls_test.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "experiments/exp_rate.h"
#include "experiments/exp_ui.h"
#include "experiments/sonde_math.h"

/* The kit draws on these; the desk is off and a figure is its own text. */
#include "ls_calls.h"
uint8_t ls_ink_tab[LS_INK_COUNT];
bool ls_ink_on;
void ls_ink_keep(tui_rect r) { (void)r; }
bool ls_dui_desk(void) { return false; }
/* No finger on the list: the chosen row stays in its window (test_slide_pick has the rest). */
bool ls_slide_view(ls_slide_pick_t *p, tui_rect list, int row_cells, int *first, int total, int visible, int *sel)
{
    (void)p; (void)list; (void)row_cells;
    if (*sel >= *first + visible) *first = *sel - visible + 1;
    if (*sel < *first) *first = *sel;
    if (*first > total - visible) *first = total - visible;
    if (*first < 0) *first = 0;
    return false;
}
bool ls_tui_touch_held(int *sc, int *sr, int *c, int *r) { (void)sc; (void)sr; (void)c; (void)r; return false; }
tui_rect ls_dui_group(tui_surface *sf, tui_rect r, const char *caption) { (void)sf; (void)caption; return r; }
int ls_dui_key(tui_surface *sf, tui_rect clip, int x, int y, const char *label, bool on, bool off, uint8_t hue, tui_rect *hit)
{
    (void)sf; (void)clip; (void)x; (void)y; (void)label; (void)on; (void)off; (void)hue; (void)hit;
    return 0;
}
int ls_calls_big_text(tui_surface *sf, tui_rect clip, int x, int y, const char *text, uint8_t attr)
{
    tui_put_str(sf, clip, x, y + 1, text, attr);
    return x + 4 * (int)strlen(text);
}

static bool apart(tui_rect a, tui_rect b) { return a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y; }

LS_CASE(every_section_is_on_some_view_and_none_overlap)
{
    static const tui_rect AREA[] = {{1, 1, 54, 55}, {1, 1, 116, 24}, {1, 1, 45, 17}, {0, 0, 30, 9}};
    srand(7);
    for (int round = 0; round < 4000; round++) {
        const tui_rect a = AREA[round % 4];
        xk_sec_t s[8];
        const int n = 1 + rand() % 8;
        for (int i = 0; i < n; i++) s[i] = (xk_sec_t){(uint8_t)(rand() % 6 ? 3 + rand() % 14 : 0), (uint8_t)(rand() % 4), (uint8_t)(rand() % 2)};
        int seen[8] = {0};
        tui_rect r[8];
        xk_view_first();
        xk_layout(a, s, n, r);
        const int views = xk_views();
        for (int v = 0; v < views; v++) {
            LS_EQ_INT(xk_view(), v);
            const int k = xk_layout(a, s, n, r);
            int shown = 0;
            for (int i = 0; i < n; i++) {
                if (!r[i].h) continue;
                shown++;
                seen[i]++;
                LS_CHECK(r[i].h >= s[i].min);
                LS_CHECK(r[i].x >= a.x && r[i].y >= a.y && r[i].x + r[i].w <= a.x + a.w && r[i].y + r[i].h <= a.y + a.h);
                for (int j = 0; j < i; j++) if (r[j].h) LS_CHECK(apart(r[i], r[j]));
            }
            LS_EQ_INT(shown, k);
            /* Down to the last row, but for a head that stands alone. */
            if (!xk_wide(a) && !(shown == 1 && r[0].h && !s[0].grow)) {
                int foot = 0;
                for (int i = 0; i < n; i++) if (r[i].h && r[i].y + r[i].h > foot) foot = r[i].y + r[i].h;
                if (shown) LS_EQ_INT(foot, a.y + a.h);
            }
            xk_view_next();
        }
        LS_EQ_INT(xk_view(), 0);
        for (int i = 0; i < n; i++) LS_CHECK_MSG((seen[i] > 0) == (s[i].min > 0 && s[i].min <= a.h), "section %d of %d, %d rows of %d, seen %d", i, n, s[i].min, a.h, seen[i]);
    }
}

LS_CASE(the_first_section_stays_on_top_and_the_rest_fill_the_height)
{
    const tui_rect a = {0, 0, 45, 18};
    static const xk_sec_t S[] = {{8, 0, 0}, {8, 1, 0}, {9, 1, 0}, {7, 2, 0}};
    tui_rect r[4];
    xk_view_first();
    LS_EQ_INT(xk_layout(a, S, 4, r), 2);
    LS_EQ_INT(xk_views(), 3);
    LS_EQ_INT(r[0].h, 8); LS_EQ_INT(r[1].y, 8); LS_EQ_INT(r[1].h, 10);
    xk_view_next();
    xk_layout(a, S, 4, r);
    LS_EQ_INT(r[0].y, 0); LS_EQ_INT(r[1].h, 0); LS_EQ_INT(r[2].h, 10);
    /* A page that grows shorter while a later view is up falls back to the first. */
    xk_view_next();
    xk_layout(a, S, 2, r);
    LS_EQ_INT(xk_view(), 0); LS_EQ_INT(r[1].h, 10);
}

LS_CASE(numbers_read_the_way_people_write_them)
{
    char t[24];
    xk_num(t, sizeof(t), 28450); LS_EQ_STR(t, "28,450");
    xk_num(t, sizeof(t), -1234567); LS_EQ_STR(t, "-1,234,567");
    xk_num(t, sizeof(t), 7); LS_EQ_STR(t, "7");
    xk_num(t, 5, 28450); LS_CHECK(strlen(t) < 5);
    xk_age(t, sizeof(t), -1); LS_EQ_STR(t, "-");
    xk_age(t, sizeof(t), 59999999); LS_EQ_STR(t, "59s");
    xk_age(t, sizeof(t), 7260000000LL); LS_EQ_STR(t, "2h");
    xk_clock(t, sizeof(t), 3723000000LL); LS_EQ_STR(t, "1:02:03");
    xk_dist(t, sizeof(t), 250); LS_EQ_STR(t, "820 ft");
    xk_dist(t, sizeof(t), 2253.1); LS_EQ_STR(t, "1.4 mi");
    xk_dist(t, sizeof(t), 37014.9); LS_EQ_STR(t, "23 mi");
    xk_dist(t, sizeof(t), NAN); LS_EQ_STR(t, "--");
    double was = 0;
    for (double m = 10; m < 2.9e6; m *= 1.07) { const double r = xk_scope_range(m); LS_CHECK(r >= m && r >= was && r <= m * 2.6 + 161); was = r; }
}

static void metric(bool on)
{
#ifdef _WIN32
    _putenv_s("LSSIM_METRIC", on ? "1" : "");
#else
    if (on) setenv("LSSIM_METRIC", "1", 1); else unsetenv("LSSIM_METRIC");
#endif
}
LS_CASE(one_unit_choice_reaches_every_figure)
{
    char t[24];
    metric(true);
    xk_dist(t, sizeof(t), 250); LS_EQ_STR(t, "250 m");
    xk_dist(t, sizeof(t), 2253.1); LS_EQ_STR(t, "2.3 km");
    xk_dist(t, sizeof(t), 37014.9); LS_EQ_STR(t, "37 km");
    LS_EQ_INT(xk_alt(1000), 1000); LS_EQ_STR(xk_alt_u(), "m");
    LS_CHECK(fabs(xk_speed(10) - 36) < 1e-9); LS_EQ_STR(xk_speed_u(), "km/h");
    LS_CHECK(xk_scope_range(1800) == 2000);
    metric(false);
    LS_EQ_INT(xk_alt(1000), 3281); LS_EQ_STR(xk_alt_u(), "ft");
    LS_CHECK(fabs(xk_speed(10) - 22.369363) < 1e-5); LS_EQ_STR(xk_speed_u(), "mph");
    LS_CHECK(fabs(xk_scope_range(1800) - 2 * 1609.344) < 1e-6);
}

LS_CASE(a_big_figure_keeps_its_signs)
{
    static tui_cell cells[60 * 5];
    tui_surface sf = {.w = 60, .h = 5, .back = cells};
    const tui_rect r = {0, 0, 60, 5};
    const char *const W[] = {"-2.61", "315-928", "+7"};
    for (int k = 0; k < 3; k++) {
        tui_fill(&sf, r, ' ', 0);
        xk_big(&sf, r, 0, 0, W[k], "MHz", TUI_CYAN);
        int signs = 0;
        for (int i = 0; i < 60 * 5; i++) signs += cells[i].ch == '-' || cells[i].ch == '+';
        LS_EQ_INT(signs, 1);
    }
}

LS_CASE(names_that_meet_on_a_scope_do_not_become_one_name)
{
    static tui_cell cells[60 * 20];
    tui_surface sf = {.w = 60, .h = 20, .back = cells};
    const tui_rect r = {0, 0, 60, 20};
    /* Every little step apart, both orders: only whole names are left. */
    for (int k = 0; k < 400; k++) {
        tui_fill(&sf, r, ' ', 0);
        xk_scope_t s;
        xk_scope_begin(&s, r, 1000, TUI_GREEN);
        xk_scope_mark(&sf, &s, 90 + k % 20, 200, '<', "N142LS", TUI_CYAN);
        xk_scope_mark(&sf, &s, 90 + k / 20, 200 + 40 * (k % 7), '<', "N6172R", TUI_CYAN);
        for (int y = 0; y < 20; y++) {
            char line[64], *at = line;
            for (int x = 0; x < 60; x++) line[x] = cells[y * 60 + x].ch < 128 ? (char)cells[y * 60 + x].ch : ' ';
            line[60] = 0;
            for (char *w; (w = strtok(at, " <")) != NULL; at = NULL)
                LS_CHECK_MSG(!strcmp(w, "N142LS") || !strcmp(w, "N6172R") || !strncmp("N142LS", w, strlen(w)), "read \"%s\"", w);
        }
    }
}

LS_CASE(a_rate_ring_forgets_what_is_older_than_it)
{
    exp_rate_t r = {0};
    float v[EXP_RATE_N];
    exp_rate_add(&r, 5000000, 1000000, 3);
    exp_rate_add(&r, 5900000, 1000000, 2);
    exp_rate_add(&r, 8000000, 1000000, 1);
    LS_EQ_UINT(exp_rate_read(&r, 8100000, 1000000, v), 6);
    LS_CHECK(v[59] == 1 && v[58] == 0 && v[57] == 0 && v[56] == 5);
    LS_EQ_UINT(exp_rate_read(&r, 64000000, 1000000, v), 6);
    LS_EQ_UINT(exp_rate_read(&r, 65000000, 1000000, v), 1);
    LS_EQ_UINT(exp_rate_read(&r, 900000000, 1000000, v), 0);
    exp_rate_add(&r, 900000000, 1000000, 70000);
    exp_rate_add(&r, 900000001, 1000000, 70000);
    LS_EQ_UINT(exp_rate_read(&r, 900000001, 1000000, v), 65535);
    LS_EQ_UINT(r.total, 140006);
}

LS_CASE(a_list_pages_by_key_and_by_tap)
{
    static tui_cell cells[40 * 20];
    tui_surface sf = {.w = 40, .h = 20, .back = cells};
    xk_list_t l = {0};
    const tui_rect r = {2, 3, 30, 10};
    tui_rect row;
    xk_list_fit(&sf, &l, r, 11, 2, TUI_GREEN);
    LS_EQ_INT(l.rows, 4);
    LS_CHECK(l.down.h == 2 && xk_list_touch(&l, l.down.x + 1, l.down.y));
    xk_list_fit(&sf, &l, r, 11, 2, TUI_GREEN);
    LS_EQ_INT(l.sel, 4); LS_CHECK(!xk_list_row(&l, 3, &row) && xk_list_row(&l, 4, &row) && row.y == 3);
    LS_CHECK(xk_list_touch(&l, 5, 8)); LS_EQ_INT(l.sel, 6);
    LS_CHECK(xk_list_move(&l, LS_TK_PGDN) && xk_list_move(&l, LS_TK_PGDN)); LS_EQ_INT(l.sel, 10);
    xk_list_fit(&sf, &l, r, 11, 2, TUI_GREEN);
    LS_CHECK(xk_list_touch(&l, 5, 10)); LS_EQ_INT(l.sel, 10);           /* below the last one */
    LS_CHECK(!xk_list_touch(&l, 39, 19));
    xk_list_fit(&sf, &l, r, 2, 2, TUI_GREEN);
    LS_EQ_INT(l.sel, 1); LS_CHECK(!l.up.w);
    xk_list_fit(&sf, &l, r, 0, 2, TUI_GREEN);
    LS_EQ_INT(l.sel, 0); LS_CHECK(!xk_list_row(&l, 0, &row));
}

/* A flight of steady winds: 5 m/s up to 27 km, then down, slower as it nears
   the ground; 8 m/s to the east below 10 km and 25 above. */
static double air_at(double h) { return exp(-h / 7400); }
static double fly(rs41_sonde_t *s, double until_s)
{
    double lon = -72, h = 200, t = 0;
    bool up = true;
    rs41_report_t r = {.status = true, .position = true, .serial = "T1234567", .lat = 28.5955, .sats = 9};
    rs41_store_clear();
    for (;; t++) {
        const double v = up ? 5 : -5.5 / sqrt(air_at(h));
        if ((int)t % 2 == 0 && t <= until_s) {
            r.lon = lon; r.alt = h; r.climb = (float)v; r.frame++;
            rs41_store_put(&r, (int64_t)(t * 1e6) + 1);
        }
        if (h > 27000) up = false;
        h += v;
        if (h <= 0) break;
        lon += (h > 10000 ? 25 : 8) / (111194.9 * cos(28.5955 * 0.017453293));
    }
    LS_CHECK(rs41_store_copy(0, s, (int64_t)(until_s * 1e6) + 2));
    return lon;
}
LS_CASE(a_sonde_s_track_says_where_it_burst_and_where_it_lands)
{
    static rs41_sonde_t s;
    sonde_math_t m;
    fly(&s, 3000);
    sonde_work(&s, 0, &m);
    LS_EQ_INT(m.phase, SONDE_CLIMBING); LS_CHECK(!m.burst && !m.lands);
    LS_CHECK_MSG(m.moving && fabsf(m.course - 90) < 2 && fabsf(m.mps - 25) < 2, "%.1f m/s to %.0f", (double)m.mps, (double)m.course);
    const double land = fly(&s, 5700);
    sonde_work(&s, 0, &m);
    LS_EQ_INT(m.phase, SONDE_FALLING);
    LS_CHECK_MSG(m.burst && fabsf(m.burst_m - 27000) < 600, "burst at %.0f", (double)m.burst_m);
    LS_CHECK(m.lands);
    const double off = fabs(m.land_lon - land) * 111.1949 * cos(28.5955 * 0.017453293);
    LS_CHECK_MSG(off < 4, "landing is %.1f km out", off);
    LS_CHECK(fabs(m.land_lat - 28.5955) < 0.01);
}
