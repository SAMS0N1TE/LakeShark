/* LS_TEST_SOURCES: ls_drag_scroll.h and its one copy in ls_tui_ui.c */
/* A list of rows too small for a finger: hold, slide, lift. */
#include "ls_test.h"
#include "ls_drag_scroll.h"
#include "ls_tui_ui.h"
#include "ls_tui.h"

bool ls_tui_cutout(tui_rect *cells) { (void)cells; return false; }
void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch)
{
    if (cols) *cols = 56;
    if (rows) *rows = 72;
    if (cw) *cw = 10;
    if (ch) *ch = 17;
}
bool ls_tui_keyboard_mode(void) { return false; }
int ls_tui_corner_pad(int row) { (void)row; return 0; }
int ls_tui_screen_current(void) { return 0; }
uint8_t ls_tui_input_mods(void) { return 0; }

static int64_t s_now;
static bool s_down;
static int s_sc, s_sr, s_c, s_r;

bool ls_tui_touch_held(int *sc, int *sr, int *c, int *r)
{
    if (!s_down) return false;
    *sc = s_sc; *sr = s_sr; *c = s_c; *r = s_r;
    return true;
}

/* One list: two cells a row from row 10, ten of them in the window. */
typedef struct { ls_slide_pick_t p; tui_rect r; int cells, first, total, visible, sel; bool scrolled; } list_t;
static list_t list_of(int total)
{
    return (list_t){ .r = tui_rect_make(5, 10, 30, 20), .cells = 2, .total = total, .visible = 10, .sel = 1 };
}
static bool frame(list_t *l)
{
    s_now += 20000;
    ls_shim_time_set(s_now);
    return ls_slide_pick(&l->p, l->r, l->cells, &l->first, l->total, l->visible, &l->sel, &l->scrolled);
}
static void down(int c, int r) { s_down = true; s_sc = s_c = c; s_sr = s_r = r; }
static bool stay(list_t *l, int ms)
{
    bool on = false;
    for (int t = 0; t < ms; t += 20) on = frame(l);
    return on;
}
static bool lift(list_t *l) { s_down = false; (void)frame(l); return ls_slide_pick_tap_is_lift(&l->p); }
static void fresh(void) { s_now = 10000000; s_down = false; }

LS_CASE(a_finger_that_rested_chooses_the_row_it_moves_to)
{
    fresh();
    list_t l = list_of(40);
    l.first = 5;
    down(8, 14);
    LS_CHECK(!stay(&l, 300));
    LS_EQ_INT(l.sel, 1);                    /* resting alone chooses nothing */
    s_r = 19;
    LS_CHECK(frame(&l));
    LS_EQ_INT(l.sel, 5 + 4);
    LS_CHECK(!l.scrolled);
    s_r = 15;
    LS_CHECK(frame(&l));
    LS_EQ_INT(l.sel, 5 + 2);
    LS_EQ_INT(l.first, 5);
    LS_CHECK(lift(&l));                     /* the lift is not a tap */
    LS_EQ_INT(l.sel, 5 + 2);
    s_now += 300000;
    ls_shim_time_set(s_now);
    LS_CHECK(!ls_slide_pick_tap_is_lift(&l.p));
}

LS_CASE(a_finger_that_moves_at_once_carries_a_long_list)
{
    fresh();
    list_t l = list_of(40);
    down(8, 24);
    LS_CHECK(!frame(&l) && !l.scrolled);
    s_r = 18;
    LS_CHECK(!frame(&l) && l.scrolled);
    LS_EQ_INT(l.first, 3);
    LS_EQ_INT(l.sel, 1);
    /* and goes on carrying it, however long it then stays */
    LS_CHECK(!stay(&l, 600));
    s_r = 14;
    LS_CHECK(!frame(&l) && l.scrolled);
    LS_EQ_INT(l.first, 5);
    LS_CHECK(lift(&l));
}

LS_CASE(a_short_list_has_nothing_to_carry_so_any_slide_chooses)
{
    fresh();
    list_t l = list_of(6);
    down(8, 10);
    LS_CHECK(!frame(&l));
    s_r = 16;
    LS_CHECK(frame(&l) && !l.scrolled);
    LS_EQ_INT(l.sel, 3);
    s_r = 29;                               /* under the last row: the last row */
    LS_CHECK(stay(&l, 600));
    LS_EQ_INT(l.sel, 5);
    LS_EQ_INT(l.first, 0);
    LS_CHECK(lift(&l));
}

LS_CASE(at_an_edge_it_goes_on_a_row_every_120_ms)
{
    fresh();
    list_t l = list_of(40);
    l.first = 10;
    down(8, 20);
    (void)stay(&l, 300);
    s_r = 29;
    LS_CHECK(frame(&l));
    LS_EQ_INT(l.sel, 19);
    LS_CHECK(stay(&l, 1200));
    LS_EQ_INT(l.first, 20);
    LS_EQ_INT(l.sel, 29);
    s_r = 40;                               /* past the list it still does */
    LS_CHECK(stay(&l, 2400));
    LS_EQ_INT(l.first, 30);                 /* and stops at the end */
    LS_EQ_INT(l.sel, 39);
    s_r = 20;                               /* away from the edge it holds */
    LS_CHECK(stay(&l, 600));
    LS_EQ_INT(l.first, 30);
    LS_EQ_INT(l.sel, 35);
    s_r = 10;
    LS_CHECK(frame(&l));
    LS_EQ_INT(l.sel, 30);
    LS_CHECK(stay(&l, 600));
    LS_EQ_INT(l.first, 25);
    LS_EQ_INT(l.sel, 25);
    s_r = 2;
    LS_CHECK(stay(&l, 6000));
    LS_EQ_INT(l.first, 0);
    LS_EQ_INT(l.sel, 0);
    LS_CHECK(lift(&l));
}

LS_CASE(a_finger_on_the_last_row_goes_on_from_there)
{
    fresh();
    list_t l = list_of(40);
    l.first = 5;
    down(8, 28);
    (void)stay(&l, 300);
    s_r = 30;                               /* off the end, never over another row */
    LS_CHECK(frame(&l));
    LS_EQ_INT(l.sel, 14);
    LS_CHECK(stay(&l, 600));
    LS_EQ_INT(l.first, 10);
    LS_EQ_INT(l.sel, 19);
    LS_CHECK(lift(&l));
    s_now += 60000000;
    ls_shim_time_set(s_now);
    down(8, 10);                            /* and the same off the top */
    (void)stay(&l, 300);
    s_r = 9;
    LS_CHECK(frame(&l));
    LS_EQ_INT(l.sel, 10);
    LS_CHECK(stay(&l, 600));
    LS_EQ_INT(l.sel, 5);
    LS_CHECK(lift(&l));
}

LS_CASE(a_late_frame_steps_one_row_not_many)
{
    fresh();
    list_t l = list_of(40);
    down(8, 20);
    (void)stay(&l, 300);
    s_r = 29;
    (void)frame(&l);
    s_now += 1000000;
    LS_CHECK(frame(&l));
    LS_EQ_INT(l.first, 1);
}

LS_CASE(a_tap_stays_a_tap)
{
    fresh();
    list_t l = list_of(40), s = list_of(6);
    down(8, 14);
    (void)stay(&l, 100);
    LS_CHECK(!lift(&l));
    down(8, 14);                            /* a long press too */
    (void)stay(&l, 900);
    LS_CHECK(!lift(&l));
    down(8, 15);                            /* and one that slips a cell on the way */
    (void)frame(&s);
    s_r = 16;
    LS_CHECK(!stay(&s, 100));
    LS_CHECK(!lift(&s));
    LS_EQ_INT(s.sel, 1);
}

LS_CASE(two_lists_on_a_page_do_not_share_a_finger)
{
    fresh();
    list_t a = list_of(6), b = list_of(6);
    b.r.y = 32;
    down(8, 12);
    (void)frame(&a); (void)frame(&b);
    s_r = 36;
    LS_CHECK(frame(&a));
    LS_CHECK(!frame(&b));
    LS_EQ_INT(a.sel, 5);
    LS_EQ_INT(b.sel, 1);
    LS_CHECK(!lift(&b));
    LS_CHECK(lift(&a));
}

LS_CASE(sideways_is_no_choice_until_one_has_begun)
{
    fresh();
    list_t l = list_of(6);
    down(8, 12);
    (void)frame(&l);
    s_c = 20; s_r = 14;
    LS_CHECK(!frame(&l));
    LS_CHECK(!lift(&l));
    LS_EQ_INT(l.sel, 1);
    s_now += 60000000;
    ls_shim_time_set(s_now);
    LS_CHECK(!ls_slide_pick_lately());
    down(8, 12);
    (void)frame(&l);
    s_r = 16;
    LS_CHECK(frame(&l));
    s_c = 60; s_r = 18;                     /* off the list, still choosing */
    LS_CHECK(frame(&l));
    LS_EQ_INT(l.sel, 4);
    LS_CHECK(ls_slide_pick_lately());       /* so the page does not turn either */
    LS_CHECK(lift(&l));
}

LS_CASE(an_empty_list_chooses_nothing)
{
    fresh();
    list_t l = list_of(0);
    l.sel = 0;
    down(8, 12);
    (void)frame(&l);
    s_r = 20;
    LS_CHECK(!frame(&l));
    LS_EQ_INT(l.sel, 0);
    LS_EQ_INT(l.first, 0);
}

LS_CASE(the_open_key_takes_its_rows_from_the_list)
{
    static tui_cell back[56 * 72], front[56 * 72];
    tui_surface sf;
    tui_surface_setup(&sf, back, front, 56, 72);
    ls_btn_clear_hits();
    LS_CHECK(!ls_open_key_hit(5, 5));
    tui_rect r = tui_rect_make(0, 10, 56, 30);
    ls_open_key(&sf, &r, "OPEN", TUI_GREEN);
    int ch = 0;
    ls_tui_geometry(NULL, NULL, NULL, &ch);
    LS_CHECK((30 - r.h) * ch - 8 >= 44);
    LS_CHECK(!ls_open_key_hit(20, r.y + r.h - 1));
    LS_CHECK(ls_open_key_hit(20, r.y + r.h) && ls_open_key_hit(20, 39));
    LS_CHECK(!ls_open_key_hit(20, 40));
    ls_btn_clear_hits();
    LS_CHECK(!ls_open_key_hit(20, 39));
}

LS_CASE(a_list_that_keeps_its_place_shows_a_row_chosen_elsewhere)
{
    fresh();
    ls_slide_pick_t p = {0};
    const tui_rect r = tui_rect_make(5, 10, 30, 20);
    int first = 0, sel = 0;
    LS_CHECK(!ls_slide_view(&p, r, 2, &first, 40, 10, &sel));
    sel = 14;                               /* by a key */
    LS_CHECK(!ls_slide_view(&p, r, 2, &first, 40, 10, &sel));
    LS_EQ_INT(first, 5);
    sel = 2;
    (void)ls_slide_view(&p, r, 2, &first, 40, 10, &sel);
    LS_EQ_INT(first, 2);
    first = 20;                             /* carried away: it stays there */
    (void)ls_slide_view(&p, r, 2, &first, 40, 10, &sel);
    LS_EQ_INT(first, 20);
    (void)ls_slide_view(&p, r, 2, &first, 15, 10, &sel);    /* rows went away */
    LS_EQ_INT(first, 5);
    sel = -1;                               /* nothing chosen yet */
    (void)ls_slide_view(&p, r, 2, &first, 15, 10, &sel);
    LS_CHECK(first >= 0);
    LS_EQ_INT(sel, -1);
}

LS_CASE(rows_of_uneven_height_get_the_line_under_the_finger)
{
    fresh();
    ls_slide_pick_t p = {0};
    const tui_rect r = tui_rect_make(5, 10, 30, 20);
    int line = 0, step = 0;
    down(8, 12);
    LS_CHECK(!ls_slide_lines(&p, r, &line, &step));
    s_r = 17;
    bool on = false;
    for (int i = 0; i < 20; i++) { s_now += 20000; ls_shim_time_set(s_now); on = ls_slide_lines(&p, r, &line, &step); }
    LS_CHECK(on);
    LS_EQ_INT(line, 17);
    LS_EQ_INT(step, 0);
    s_r = 29;
    int steps = 0;
    for (int i = 0; i < 31; i++) { s_now += 20000; ls_shim_time_set(s_now); (void)ls_slide_lines(&p, r, &line, &step); steps += step; }
    LS_EQ_INT(line, 29);
    LS_EQ_INT(steps, 5);                    /* 600 ms at the last line */
    s_down = false;
    s_now += 20000;
    ls_shim_time_set(s_now);
    (void)ls_slide_lines(&p, r, &line, &step);
    LS_CHECK(ls_slide_pick_tap_is_lift(&p));
}
