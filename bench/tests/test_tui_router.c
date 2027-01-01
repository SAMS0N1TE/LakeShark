/* LS_TEST_SOURCES: ${FW}/components/apps/tui/ls_tui_screen.c + chrome + core */
/* The router: what a tap means, and what a key means. */

#include "ls_test.h"
#include "tui_core.h"
#include "ls_tui_screen.h"
#include "ls_notify.h"
#include "ls_tui_chrome.h"
#include "ls_theme.h"
#include "ls_anim.h"

#include <string.h>
bool ls_scr_files_show_path(const char *path, void (*done)(void)) { (void)path; (void)done; return true; }   /* LOCKER */
/* The NXDN page reads the tuned P25 frequency. */
uint32_t s_tune_freq_hz;

/* ---------------------------------------------------------------- stubs -- */

static int s_cols = 115, s_rows = 27;

/* The music waterfall's image cells; nothing in this test draws pixels. */
void ls_slide_want(int side) { (void)side; }          /* the slide sheets, not linked here */
ls_tui_plot_t *ls_tui_plot(tui_rect cells, int w, int h) { (void)cells; (void)w; (void)h; return NULL; }
void ls_tui_image(tui_rect cells, const uint16_t *src, int w, int h, uint32_t serial) { (void)cells; (void)src; (void)w; (void)h; (void)serial; }
bool ls_tui_image_now(tui_rect *cells, const uint16_t **src, int *w, int *h, uint32_t *serial) { (void)cells; (void)src; (void)w; (void)h; (void)serial; return false; }
void ls_tui_image_ring(tui_rect cells, const uint16_t *src, int w, int h, int x0, int y0, int dx, int dy, uint32_t serial) { (void)cells; (void)src; (void)w; (void)h; (void)x0; (void)y0; (void)dx; (void)dy; (void)serial; }
void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch)
{
    if (cols) *cols = s_cols;
    if (rows) *rows = s_rows;
    if (cw) *cw = 10;
    if (ch) *ch = 17;
}
void ls_tui_invalidate(void) { }

/* How many cells at each end of a chrome row carry no words. The
   real ls_tui.c works it out from the panel's pixels; the router only ever
   sees the count, so a case sets it. Zero unless a case says otherwise. */
static int s_corner_pad;
int ls_tui_corner_pad(int row) { (void)row; return s_corner_pad; }

/* The camera hole's cells; none unless a case sets one. */
static tui_rect s_hole;
bool ls_tui_cutout(tui_rect *cells)
{
    if (cells) *cells = s_hole;
    return s_hole.w > 0;
}

static const ls_tui_theme_t *s_active;
const ls_tui_theme_t *ls_tui_get_theme(void)
{
    return s_active ? s_active : ls_tui_theme_at(0);
}
void ls_tui_set_theme(const ls_tui_theme_t *t) { s_active = t; }
/* The waterfall linked in here asks whether the ground is white. */
bool ls_tui_daylight(void) { return false; }

/* --------------------------------------------------------- test screens -- */

static int s_keys_seen[8];
static ls_tk_t s_last_key[8];
static bool s_consume;
static int s_enters[8], s_leaves[8];
static tui_rect s_area;            /* the page the last draw was given */

#define SCREEN(idx, nm)                                                      \
    static void enter##idx(void) { s_enters[idx]++; }                       \
    static void leave##idx(void) { s_leaves[idx]++; }                       \
    static bool key##idx(ls_tk_t k, char ch) {                               \
        (void)ch; s_keys_seen[idx]++; s_last_key[idx] = k;                   \
        return s_consume;                                                    \
    }                                                                        \
    static void draw##idx(tui_surface *sf, tui_rect a) { (void)sf; s_area = a; }\
    static const ls_tui_screen_t SCR##idx = {                                \
        .name = nm, .hint = "H hint", .enter = enter##idx, .leave = leave##idx,          \
        .draw = draw##idx, .key = key##idx }

SCREEN(0, "HOME");
SCREEN(1, "P25");
SCREEN(2, "FM");
SCREEN(3, "ADSB");

/* Stable descriptors for the capacity regression below. */
static ls_tui_screen_t s_extra_screens[LS_TUI_MAX_SCREENS];

static int s_rotates;
static void on_rotate(void) { s_rotates++; }
static int s_keylights;
static void on_keylight(void) { s_keylights++; }

static tui_cell g_back[140 * 70];
static tui_cell g_front[140 * 70];
static tui_surface g_sf;

static void setup(int cols, int rows)
{
    ls_tui_screen_set_dispatch_cb(NULL);
    s_cols = cols; s_rows = rows;
    s_corner_pad = 0;
    s_hole = tui_rect_make(0, 0, 0, 0);
    tui_surface_setup(&g_sf, g_back, g_front, cols, rows);
    memset(s_keys_seen, 0, sizeof(s_keys_seen));
    s_consume = false;
    s_rotates = 0;
    ls_tui_screen_set_rotate_cb(on_rotate);
    s_keylights = 0;
    ls_tui_screen_set_keylight_cb(on_keylight);

    /* Registration is idempotent per process: the router keeps a static
       table, so register once and reset the selection between cases. */
    if (ls_tui_screen_count() == 0) {
        ls_tui_screen_register(&SCR0);
        ls_tui_screen_register(&SCR1);
        ls_tui_screen_register(&SCR2);
        ls_tui_screen_register(&SCR3);
    }
    ls_tui_screen_show(0);

    /* The router keeps the help overlay in a static, and there is no reset
       entry point, so a case that leaves it open would change what the next
       case's first touch means. One tap on the status row closes it if it is
       open and otherwise lands on the clock, which answers nothing ().
       Either way each case starts from the same state. */
    ls_tui_router_touch(0, 0);
    s_rotates = 0;

    /* A draw is what assigns the tab strip its column ranges, so a touch test
       that skips it is testing stale or zeroed bounds. */
    ls_tui_router_draw(&g_sf);
}

static int s_queued_screen;
static bool s_defer_switch;
static bool defer_switch(int index)
{
    if (!s_defer_switch) return false;
    s_queued_screen = index;
    return true;
}

LS_CASE(deferred_switch_waits_before_releasing_the_current_screen)
{
    setup(120, 32);
    memset(s_enters, 0, sizeof(s_enters));
    memset(s_leaves, 0, sizeof(s_leaves));
    s_queued_screen = -1;
    s_defer_switch = true;
    ls_tui_screen_set_dispatch_cb(defer_switch);
    ls_tui_screen_show(2);
    LS_CHECK(s_queued_screen == 2);
    LS_CHECK(ls_tui_screen_current() == 0);
    LS_CHECK(s_leaves[0] == 0 && s_enters[2] == 0);
    ls_tui_screen_show(0);
    LS_CHECK(s_queued_screen == 0);
    ls_tui_screen_show(-1);
    LS_CHECK(s_queued_screen == 0);
    ls_tui_screen_show(2);
    s_defer_switch = false;
    ls_tui_screen_show(s_queued_screen);
    LS_CHECK(ls_tui_screen_current() == 2);
    LS_CHECK(s_leaves[0] == 1 && s_enters[2] == 1);
    ls_tui_screen_set_dispatch_cb(NULL);
}

/* ---------------------------------------------------------------- cases -- */

LS_CASE(opening_allows_first_navigation_and_options_key)
{
    setup(115, 27);
    ls_anim_start(0, "TEST", TUI_CYAN);
    LS_CHECK(ls_tui_router_key(LS_TK_F3, 0));
    LS_EQ_INT(ls_tui_screen_current(), 2);
    LS_CHECK(!ls_anim_active());

    ls_anim_start(0, "TEST", TUI_CYAN);
    s_consume = true;
    const int before = s_keys_seen[2];
    LS_CHECK(ls_tui_router_key(LS_TK_CHAR, 'o'));
    LS_EQ_INT(s_keys_seen[2], before + 1);
    LS_EQ_INT(s_last_key[2], LS_TK_CHAR);
    LS_CHECK(!ls_anim_active());
    s_consume = false;
}

LS_CASE(opening_keeps_body_input_dismiss_only_but_allows_tab_touch)
{
    setup(115, 27);
    ls_anim_start(0, "TEST", TUI_CYAN);
    const int before = s_keys_seen[0];
    LS_CHECK(ls_tui_router_touch(20, 10));
    LS_EQ_INT(s_keys_seen[0], before);
    LS_CHECK(!ls_anim_active());

    ls_anim_start(0, "TEST", TUI_CYAN);
    LS_CHECK(ls_tui_router_key(LS_TK_ENTER, 0));
    LS_EQ_INT(s_keys_seen[0], before);
    LS_CHECK(!ls_anim_active());

    /* Upright, where the tabs are. */
    setup(54, 71);
    ls_anim_start(0, "TEST", TUI_CYAN);
    ls_tui_router_draw(&g_sf);
    /* Find a column that belongs to another visible tab. */
    bool switched = false;
    for (int col = 0; col < 54 && !switched; col++) {
        ls_anim_start(0, "TEST", TUI_CYAN);
        LS_CHECK(ls_tui_router_touch(col, 3));
        switched = ls_tui_screen_current() != 0;
    }
    LS_CHECK(switched);
    LS_CHECK(!ls_anim_active());
}

LS_CASE(no_tap_on_the_status_row_turns_the_screen)
{

    setup(115, 27);

    const ls_tui_status_layout_t l = ls_tui_status_layout(115, 9, 0, 0, 0);
    LS_CHECK_MSG(l.clock_x >= 0, "no room for the clock at 115");
    LS_EQ_INT(-1, l.help_x);

    for (int c = 0; c < 115; c++) {
        LS_CHECK_MSG(ls_tui_router_touch(c, 0),
                     "column %d of the status row let its tap through", c);
    }
    LS_CHECK_MSG(s_rotates == 0,
                 "the status row turned the screen %d times", s_rotates);


}

LS_CASE(f11_rotates_too)
{
    setup(115, 27);
    LS_CHECK(ls_tui_router_key(LS_TK_F11, 0));
    LS_EQ_INT(1, s_rotates);
}

/* Four tabs here, so F8 is free: it toggles the keyboard light and stays
   on the screen it was pressed on. */
LS_CASE(f8_toggles_the_keyboard_light)
{
    setup(115, 27);
    ls_tui_screen_show(2);
    LS_CHECK(ls_tui_router_key(LS_TK_F8, 0));
    LS_EQ_INT(1, s_keylights);
    LS_EQ_INT(2, ls_tui_screen_current());
    LS_CHECK(ls_tui_router_key(LS_TK_F8, 0));
    LS_EQ_INT(2, s_keylights);
    /* F1..F4 are still the tabs. */
    LS_CHECK(ls_tui_router_key(LS_TK_F2, 0));
    LS_EQ_INT(1, ls_tui_screen_current());
    LS_EQ_INT(2, s_keylights);
}

LS_CASE(f8_without_the_hook_changes_nothing)
{
    setup(115, 27);
    ls_tui_screen_set_keylight_cb(NULL);
    ls_tui_screen_show(3);
    LS_CHECK(ls_tui_router_key(LS_TK_F8, 0));
    LS_EQ_INT(0, s_keylights);
    LS_EQ_INT(3, ls_tui_screen_current());
}

static bool grid_has(const char *needle)
{
    char line[160];
    for (int y = 0; y < s_rows; y++) {
        int k = 0;
        for (int x = 0; x < s_cols && k + 1 < (int)sizeof(line); x++) {
            const char c = g_back[(size_t)y * s_cols + x].ch;
            line[k++] = (c >= 0x20 && c < 0x7F) ? c : ' ';
        }
        line[k] = 0;
        if (strstr(line, needle)) return true;
    }
    return false;
}

LS_CASE(tapping_a_tab_selects_that_screen)
{
    setup(54, 71);
    /* Walk every column of the strip. Each one either selects the screen whose
       label covers it or is a gap, and no column may select the wrong one. */
    for (int want = 0; want < 4; want++) {
        int hits = 0;
        for (int x = 0; x < s_cols; x++) {
            ls_tui_screen_show(0);
            ls_tui_router_draw(&g_sf);
            ls_tui_router_touch(x, 3);
            if (ls_tui_screen_current() == want && want != 0) hits++;
        }
        if (want) LS_CHECK_MSG(hits > 0, "no column selects screen %d", want);
    }
}

LS_CASE(a_tap_on_the_strip_never_reaches_the_screen)
{
    /* A miss between two tabs must be swallowed. Letting it through would
       reach the body handler and move a selection the user was not touching. */
    setup(54, 71);
    memset(s_keys_seen, 0, sizeof(s_keys_seen));
    for (int x = 0; x < s_cols; x++) ls_tui_router_touch(x, 3);
    for (int i = 0; i < 4; i++)
        LS_EQ_INT(0, s_keys_seen[i]);
}

LS_CASE(the_body_maps_to_up_enter_and_down_by_thirds)
{
    setup(115, 27);
    s_consume = true;

    int body_top = 1, body_h = s_rows - 1;
    ls_tui_screen_show(0);

    /* Top third. */
    ls_tui_router_touch(50, body_top);
    LS_EQ_INT(LS_TK_UP, s_last_key[0]);

    /* Bottom third: the page runs to the last row. */
    ls_tui_router_touch(50, body_top + body_h - 1);
    LS_EQ_INT(LS_TK_DOWN, s_last_key[0]);

    /* Middle. */
    ls_tui_router_touch(50, body_top + body_h / 2);
    LS_EQ_INT(LS_TK_ENTER, s_last_key[0]);
}

LS_CASE(f10_opens_the_key_list_over_a_page_that_runs_to_the_last_row)
{
    setup(115, 27);
    s_consume = true;
    memset(s_keys_seen, 0, sizeof(s_keys_seen));
    LS_CHECK(ls_tui_router_touch(10, s_rows - 1));
    LS_EQ_INT(LS_TK_DOWN, s_last_key[0]);       /* the last row is the page's */

    /* No row of key names round the page, and the list is one key away. */
    ls_tui_router_draw(&g_sf);
    LS_CHECK(!grid_has("F10") && !grid_has("F1 ") && !grid_has("H hint"));
    s_consume = false;
    LS_CHECK(ls_tui_router_key(LS_TK_F10, 0));
    s_consume = true;
    ls_tui_router_draw(&g_sf);
    LS_CHECK(grid_has("TAP HERE"));

    memset(s_keys_seen, 0, sizeof(s_keys_seen));
    LS_CHECK(ls_tui_router_touch(50, 10));
    LS_EQ_INT(0, s_keys_seen[0]);

    /* And it is now closed, so the next tap behaves normally. */
    ls_tui_router_touch(50, 3);
    LS_CHECK(s_keys_seen[0] > 0);
}

LS_CASE(with_the_tabs_on_the_drop_down_the_page_has_every_row_but_the_status)
{
    static const int G[][2] = { { 118, 31 }, { 45, 27 }, { 54, 71 } };
    for (unsigned i = 0; i < sizeof(G) / sizeof(G[0]); i++) {
        setup(G[i][0], G[i][1]);
        ls_tui_screen_hide_tabs(true);
        s_consume = true;
        ls_tui_router_draw(&g_sf);
        LS_CHECK(ls_tui_router_touch(20, 1));
        LS_EQ_INT(LS_TK_UP, s_last_key[0]);
        LS_CHECK(ls_tui_router_touch(20, s_rows - 1));
        LS_EQ_INT(LS_TK_DOWN, s_last_key[0]);
        ls_tui_screen_hide_tabs(false);
    }
}

LS_CASE(function_keys_select_screens_and_do_not_reach_them)
{
    setup(115, 27);
    s_consume = false;
    static const ls_tk_t F[] = { LS_TK_F1, LS_TK_F2, LS_TK_F3, LS_TK_F4 };
    for (int i = 0; i < 4; i++) {
        LS_CHECK(ls_tui_router_key(F[i], 0));
        LS_EQ_INT(i, ls_tui_screen_current());
    }
}

LS_CASE(a_screen_that_consumes_a_key_stops_the_router_seeing_it)
{
    /* The contract that lets a screen with a text field keep TAB. */
    setup(115, 27);
    ls_tui_screen_show(0);
    s_consume = true;
    ls_tui_router_key(LS_TK_TAB, 0);
    LS_EQ_INT(0, ls_tui_screen_current());

    s_consume = false;
    ls_tui_router_key(LS_TK_TAB, 0);
    LS_CHECK(ls_tui_screen_current() != 0);
}

LS_CASE(the_router_draws_within_the_grid_at_both_geometries)
{
    /* The help overlay is a fixed 46 columns wide, which is one column of
       margin either side in 48-column portrait. Draw it at both real sizes
       and check nothing landed off the grid. */
    static const int GEOM[][2] = { { 115, 27 }, { 48, 66 } };
    for (unsigned g = 0; g < 2; g++) {
        setup(GEOM[g][0], GEOM[g][1]);
        for (int i = 0; i < 140 * 70; i++) g_back[i].ch = '#';

        ls_tui_router_touch(1, GEOM[g][1] - 1);   /* open the key list */
        ls_tui_router_draw(&g_sf);

        /* The surface's stride is its own width, so "outside the grid" is
           every cell past cols*rows in the backing store, not a rectangle in
           some wider buffer. Getting that wrong reads row n+1 as if it were
           off the end of row n. */
        int used = GEOM[g][0] * GEOM[g][1];
        for (int i = used; i < 140 * 70; i++)
            LS_CHECK_MSG(g_back[i].ch == '#',
                         "wrote past the %dx%d grid at cell %d",
                         GEOM[g][0], GEOM[g][1], i);
        ls_tui_router_touch(1, 1);   /* close it again */
    }
}

LS_CASE(a_tap_outside_the_grid_is_harmless)
{
    setup(115, 27);
    s_consume = true;
    memset(s_keys_seen, 0, sizeof(s_keys_seen));
    ls_tui_router_touch(-1, -1);
    ls_tui_router_touch(9999, 9999);
    ls_tui_router_touch(-5, 10);
    ls_tui_router_touch(10, -5);
    /* Nothing to assert beyond surviving: the point is that a touch
       controller reporting a spurious coordinate cannot drive the UI. */
    LS_CHECK(1);
}

/* The left status belongs to the screen that wrote it. */

/* Row 0 of the drawn grid, as a string. The status bar is the only thing on
   it, so anything found here is on the glass. */
static void status_row(char *out, size_t n)
{
    size_t k = 0;
    for (int x = 0; x < s_cols && k + 1 < n; x++) out[k++] = g_back[x].ch;
    out[k] = 0;
}

LS_CASE(a_screens_status_note_does_not_follow_you_to_the_next_screen)
{

    setup(115, 27);
    ls_tui_status_set("z12C 12/12t r302 c4", NULL);
    ls_tui_router_draw(&g_sf);

    char row[160];
    status_row(row, sizeof(row));
    LS_CHECK_MSG(strstr(row, "z12C") != NULL,
                 "precondition: the note should be on screen first, got '%s'",
                 row);

    ls_tui_screen_show(2);
    ls_tui_router_draw(&g_sf);
    status_row(row, sizeof(row));
    LS_CHECK_MSG(strstr(row, "z12C") == NULL,
                 "the previous screen's note is still in the status bar: '%s'",
                 row);
}

LS_CASE(the_right_status_survives_a_screen_change)
{

    setup(115, 27);
    ls_tui_status_set(NULL, "KBD Terminal Bay");
    ls_tui_router_draw(&g_sf);

    ls_tui_screen_show(3);
    ls_tui_router_draw(&g_sf);

    char row[160];
    status_row(row, sizeof(row));
    LS_CHECK_MSG(strstr(row, "KBD") != NULL,
                 "the keyboard indicator was cleared by a screen change: '%s'",
                 row);
}

/* ------------------------------------------- the unread count -- */

/* Run the banner out. SHOW_FRAMES is 150 and the poll decrements once a
   call, so this is comfortably past the end of it. */
static void notices_expire(int visible)
{
    for (int i = 0; i < 200; i++) ls_notify_poll(visible);
}

static void post_on(int screen, const char *title)
{
    ls_notice_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.title, sizeof(n.title), "%s", title);
    n.screen = screen;
    ls_notify_post(&n);
}

LS_CASE(an_unread_count_is_cleared_by_looking_at_what_it_counts)
{

    setup(115, 27);
    ls_notify_clear();

    post_on(1, "A MESSAGE");
    LS_EQ_INT(1, ls_notify_unread());

    notices_expire(0);
    LS_CHECK_MSG(ls_notify_unread() == 1,
                 "the count cleared itself while the operator was on another "
                 "screen - then it is not a count of anything");

    /* And on the screen it came from, it has been seen. */
    ls_notify_poll(1);
    LS_CHECK_MSG(ls_notify_unread() == 0,
                 "the count is still %d with its own screen in front - the "
                 "badge says unread while it is being read",
                 ls_notify_unread());
}

LS_CASE(a_system_notice_shows_a_banner_but_is_not_a_message)
{
    /* The UPDATE pop-up wears the banner but must stay out of the MSG count. */
    setup(115, 27);
    ls_notify_clear();

    ls_notice_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.title, sizeof(n.title), "UPDATE");
    n.screen = 3;
    n.accent = TUI_MAGENTA;
    ls_notify_post(&n);
    LS_CHECK(ls_notify_showing());
    LS_EQ_INT(0, ls_notify_unread());

    /* A real message still counts, and a system notice after it neither adds
       to the count nor takes away the screen that clears it. */
    post_on(1, "A MESSAGE");
    LS_EQ_INT(1, ls_notify_unread());
    ls_notify_post(&n);
    LS_EQ_INT(1, ls_notify_unread());
    notices_expire(0);
    LS_EQ_INT(1, ls_notify_unread());
    ls_notify_poll(1);
    LS_EQ_INT(0, ls_notify_unread());

    /* One with nowhere to go does not clear a message's count either. */
    post_on(1, "A MESSAGE");
    n.screen = -1;
    ls_notify_post(&n);
    notices_expire(0);
    LS_EQ_INT(1, ls_notify_unread());
    ls_notify_clear();
}

LS_CASE(a_notice_with_nowhere_to_go_is_read_when_its_banner_ends)
{
    /* The other half, and the one that made the badge permanent.

       A notice whose screen is -1 has no app behind it - the alert self test
       posts one, and so does everything the console posts. Those can never
       reach the rule above, because there is no screen that being on counts
       as having read them. Three of them from testing left "3 MSG" on the
       status row with nothing on the unit able to clear it. */
    setup(115, 27);
    ls_notify_clear();

    post_on(-1, "SELF TEST");
    LS_EQ_INT(1, ls_notify_unread());

    /* While the banner is up it is still unread - it is being shown. */
    ls_notify_poll(0);
    LS_CHECK_MSG(ls_notify_unread() == 1,
                 "a notice was marked read before its banner had finished");

    notices_expire(0);
    LS_CHECK_MSG(ls_notify_unread() == 0,
                 "a notice with no screen behind it left a count of %d that "
                 "nothing on the unit can clear",
                 ls_notify_unread());
}

LS_CASE(the_badge_is_steady_with_or_without_unread_messages)
{
    /* The badge never flashes (owner rule: motion only from real data; a
       blinking badge also kept the idle power gate at full frame rate). An
       unread message shows as a count, not as a blink. */
    setup(115, 27);
    ls_notify_clear();

    bool seen_on = false, seen_off = false;
    for (int i = 0; i < 60; i++) {
        ls_notify_poll(0);
        if (ls_notify_badge_inverted()) seen_on = true; else seen_off = true;
    }
    LS_CHECK_MSG(!seen_on, "the badge inverted with nothing unread");

    post_on(1, "A MESSAGE");
    seen_on = seen_off = false;
    for (int i = 0; i < 50; i++) {
        ls_notify_poll(0);
        if (ls_notify_badge_inverted()) seen_on = true; else seen_off = true;
    }
    LS_CHECK_MSG(!(seen_on && seen_off),
                 "the badge changed state across two seconds with a message "
                 "unread (it must not blink) - on %d, off %d", seen_on, seen_off);
    LS_EQ_INT(1, ls_notify_unread());

    ls_notify_clear();
}

/* --------------------------------------- words off the corners -- */

/* Anywhere on the grid, as text, with the non-printing cells as spaces. The
   key list is drawn over the body, so this is how a case sees it open. */
LS_CASE(the_status_rows_words_start_where_the_corner_padding_ends)
{
    /* Backgrounds and text both stay inside the physical corner margin. */
    setup(54, 71);
    s_corner_pad = 3;
    ls_tui_status_set_clock("14:32Z");
    ls_tui_router_draw(&g_sf);

    /* The caps carry the bar's colour, not black: a black cap is blitted black
       and shows as a box at each end until the end paint covers it. */
    const uint8_t bar = TUI_ATTR(TUI_BLACK, TUI_CYAN);
    for (int x = 0; x < 3; x++) {
        const tui_cell *l = &g_back[x], *r = &g_back[s_cols - 1 - x];
        LS_CHECK_MSG(l->ch == ' ' && r->ch == ' ',
                     "corner cell %d of the status row carries '%c' / '%c'",
                     x, l->ch, r->ch);
        LS_CHECK_MSG(l->attr == bar && r->attr == bar,
                     "corner cell %d of the status row is not bar coloured", x);
    }
    char row[160];
    status_row(row, sizeof(row));
    /* No hidden help slot between the clock and the wordmark. */
    LS_CHECK_MSG(strncmp(row + 3, "14:32Z  LAKESHARK", 17) == 0,
                 "the clock is not where the padding ends: '%s'",
                 row);
    ls_tui_status_set_clock("");        /* the router keeps it in a static */
}

LS_CASE(status_taps_do_not_open_help_and_titles_follow_every_switch)
{
    const int geom[][2] = { {54, 67}, {120, 32} };
    const int order[] = {0, 1, 2, 3, 2, 0, 3, 1};
    for (int g = 0; g < 2; g++) for (int hole = 0; hole < 2; hole++) {
        setup(geom[g][0], geom[g][1]);
        s_corner_pad = 3;
        if (hole) s_hole = tui_rect_make(s_cols / 2 - 3, 0, 6, 4);
        ls_tui_status_set("", "");
        ls_tui_status_set_clock("14:32Z");
        for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
            ls_tui_screen_show(order[i]);
            ls_tui_router_draw(&g_sf);
            char row[160];
            status_row(row, sizeof(row));
            /* Sideways, with no drop-down, the wordmark is the way HOME. */
            const bool way = geom[g][0] > geom[g][1] && order[i];
            LS_CHECK_MSG(!strncmp(row + 3, way ? "14:32Z  < HOME   " : "14:32Z  LAKESHARK", 17), "%s", row);
            LS_CHECK(strstr(row, "[?") == NULL && strchr(row, ']') == NULL);
            LS_CHECK_MSG(strstr(row, ls_tui_screen_name(order[i])),
                         "screen %d has stale title: %s", order[i], row);
            for (int c = 0; c < s_cols; c++) {
                LS_CHECK(ls_tui_router_touch(c, 0));
                ls_tui_router_draw(&g_sf);
                LS_CHECK_MSG(!grid_has("TAP HERE"), "status tap %d opened help", c);
                LS_EQ_INT(way && c <= 3 + 8 + 9 ? 0 : order[i], ls_tui_screen_current());
                ls_tui_screen_show(order[i]);
                ls_tui_router_draw(&g_sf);
            }
        }
        LS_EQ_INT(0, s_rotates);
        LS_CHECK(ls_tui_router_key(LS_TK_F10, 0));
        ls_tui_router_draw(&g_sf);
        LS_CHECK(grid_has("TAP HERE") && !grid_has("SHIFT TAB"));      /* no keyboard: what a finger does */
        LS_CHECK(ls_tui_router_key(LS_TK_ESC, 0));
        ls_tui_router_draw(&g_sf);
        LS_CHECK(!grid_has("TAP HERE"));
        ls_tui_status_set_clock("");
    }
}

LS_CASE(the_thirteenth_app_is_reachable_and_capacity_is_bounded)
{
    setup(54, 71);
    while (ls_tui_screen_count() < LS_TUI_MAX_SCREENS) {
        int i = ls_tui_screen_count();
        s_extra_screens[i] = SCR0;
        s_extra_screens[i].name = i == 12 ? "LINK" : "EXTRA";
        int registered = ls_tui_screen_register(&s_extra_screens[i]);
        LS_CHECK_MSG(registered == i, "screen %d was silently rejected", i);
        if (registered < 0) break;
    }
    LS_CHECK(ls_tui_screen_count() == LS_TUI_MAX_SCREENS);
    LS_CHECK(ls_tui_screen_register(&SCR0) == -1);
    ls_tui_screen_show(12);
    LS_CHECK(ls_tui_screen_current() == 12);
    const char *name = ls_tui_screen_name(12);
    LS_CHECK(name && strcmp(name, "LINK") == 0);
    ls_tui_screen_show(0);
    ls_tui_screen_set_tab_count(4);
}

LS_CASE(screen_lock_consumes_keys_and_taps_without_changing_app)
{
    setup(120, 32);
    ls_tui_set_locked(true);
    ls_tui_router_draw(&g_sf);
    LS_CHECK(grid_has("SCREEN LOCKED"));
    ls_tui_router_key(LS_TK_F2, 0);
    ls_tui_router_touch(100, 10);
    LS_CHECK(ls_tui_locked());
    LS_CHECK(ls_tui_screen_current() == 0);
    ls_tui_router_key(LS_TK_LEFT, 0);
    ls_tui_router_key(LS_TK_ENTER, 0);
    ls_tui_router_key(LS_TK_RIGHT, 0);
    LS_CHECK(ls_tui_locked());
    ls_tui_router_touch(10, 10);
    ls_tui_router_touch(100, 10);
    LS_CHECK(!ls_tui_locked());
    LS_CHECK(ls_tui_screen_current() == 0);
}


static int s_alert_calls;
void ls_notify_alert_hw(bool ring, bool vibe)
{
    (void)ring; (void)vibe;
    s_alert_calls++;
}
LS_CASE(route_banner_does_not_invoke_audio_or_change_notification_preferences)
{
    setup(115,27);
    ls_notify_clear();
    ls_notify_set_alerts(true,true);
    s_alert_calls=0;
    ls_notice_t notice={ .screen=-1, .accent=TUI_CYAN };
    ls_notify_post_quiet(&notice);
    LS_CHECK(ls_notify_showing());LS_EQ_INT(0,s_alert_calls);
    LS_CHECK(ls_notify_ring());LS_CHECK(ls_notify_vibe());LS_EQ_INT(0,ls_notify_unread());
    ls_notify_post(&notice);LS_EQ_INT(1,s_alert_calls);
}

#include "ls_sweep_ui.h"
#include "ls_sweep_app.h"
#include "ls_tui_ui.h"
#include "esp_timer.h"
/* The row a drawn text sits on, so taps follow the layout instead of
   hard-coding it. */
static int grid_row(const char *needle)
{
    char line[160];
    for (int y = 0; y < s_rows; y++) {
        int k = 0;
        for (int x = 0; x < s_cols && k + 1 < (int)sizeof(line); x++) {
            const char c = g_back[(size_t)y * s_cols + x].ch;
            line[k++] = (c >= 0x20 && c < 0x7F) ? c : ' ';
        }
        line[k] = 0;
        if (strstr(line, needle)) return y;
    }
    return -1;
}
LS_CASE(sweep_views_mute_and_drawn_touch_bounds_in_both_orientations) {
    for(int orientation=0;orientation<2;orientation++) {
        setup(orientation?118:52,orientation?31:70);s_corner_pad=orientation?2:5;
        ls_sweep_clear();ls_sweep_settings_t s={.version=2,.enabled=15,.muted=2,.receive_only=true};
        LS_CHECK(ls_sweep_settings_set(&s));ls_sweep_start(true);
        tui_rect a=tui_rect_make(0,3,s_cols,s_rows-5);
        tui_fill(&g_sf,tui_surface_rect(&g_sf),' ',TUI_ATTR(TUI_WHITE,TUI_BLACK));ls_scr_sweep.draw(&g_sf,a);
        /* V with nothing to hunt stays on LIST and says why, for four seconds. */
        LS_CHECK(ls_scr_sweep.key(LS_TK_CHAR,'v'));ls_scr_sweep.draw(&g_sf,a);LS_CHECK(grid_has("LIST /"));
        LS_CHECK(grid_has("Nothing to select"));ls_shim_time_advance(4000001);
        int64_t now=esp_timer_get_time();
        for(int i=0;i<16;i++) {uint8_t mac[6]={i+1};ls_sweep_match_t m={.category=SW_CAMERA,.label="Axis camera",.vendor="Axis"};ls_sweep_observe(mac,0,0,-40-i,&m,now);}
        ls_scr_sweep.draw(&g_sf,a);LS_CHECK(grid_has("Axis camera"));
        /* Selecting is independent from VIEW; LIST does not start hunt audio. */
        int contact=grid_row("Axis camera");LS_CHECK(contact>a.y);
        LS_CHECK(ls_scr_sweep.touch(3,contact));ls_sweep_settings_get(&s);LS_CHECK(!s.hunt);
        for(int mode=0;mode<2;mode++) {
            tui_fill(&g_sf,tui_surface_rect(&g_sf),' ',TUI_ATTR(TUI_WHITE,TUI_BLACK));ls_scr_sweep.draw(&g_sf,a);
            LS_CHECK(grid_has(mode?"HUNT /":"LIST /"));
            /* START, FIND in HUNT only, MUTE, VIEW, ROOM, OPTIONS. */
            const int keys=5+mode,mute=1+mode;LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_SCREEN),keys);
            int previous=-1,bar_y=-1;
            for(int b=0;b<keys;b++) {
                int x,y,w,h;LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN,b,&x,&y,&w,&h));LS_CHECK(w>=6 && h>=3 && x>previous);previous=x+w-1;
                if(bar_y<0) bar_y=y;
                LS_EQ_INT(y,bar_y);
                LS_EQ_INT(ls_btn_hit(x,y),b);LS_EQ_INT(ls_btn_hit(x+w-1,y+h-1),b);/* A ten-pixel gutter can straddle two cells. */
                int nx=0;
                if(b+1<keys) LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN,b+1,&nx,NULL,NULL,NULL));
                LS_EQ_INT(ls_btn_hit(x+w,y+h/2),b+1<keys && nx==x+w ? b+1 : -1);
            }
            int x,y,w,h;ls_btn_rect_slot(LS_BTN_SLOT_SCREEN,mute,&x,&y,&w,&h);
            LS_CHECK(ls_scr_sweep.touch(x+w/2,y+h/2));ls_sweep_settings_get(&s);LS_CHECK(s.alerts_muted && s.muted==2 && s.enabled==15);
            ls_scr_sweep.draw(&g_sf,a);LS_CHECK(grid_has("MUTED"));LS_CHECK(ls_scr_sweep.key(LS_TK_CHAR,'m'));ls_sweep_settings_get(&s);LS_CHECK(!s.alerts_muted);
            if(mode) {LS_CHECK(grid_has("COLD"));LS_CHECK(grid_has("HOT"));LS_CHECK(ls_scr_sweep.key(LS_TK_CHAR,'b'));}
            ls_btn_rect_slot(LS_BTN_SLOT_SCREEN,mute+1,&x,&y,&w,&h);LS_CHECK(ls_scr_sweep.touch(x+w-1,y+h-1));
        }
        ls_scr_sweep.draw(&g_sf,a);LS_CHECK(grid_has("LIST /"));
        ls_sweep_clear();ls_sweep_match_t near={.category=SW_TRACKER,.state=SW_STATE_NEAR,.label="near tag"};uint8_t mac[6]={1,2,3,4,5,6};
        ls_sweep_observe(mac,0,1,-55,&near,now);ls_scr_sweep.draw(&g_sf,a);
        int footnote=grid_row("owner-nearby tags");LS_CHECK(footnote>a.y);
        LS_CHECK(ls_scr_sweep.touch(3,footnote));LS_CHECK(ls_scr_sweep.key(LS_TK_CHAR,'v'));
        tui_fill(&g_sf,tui_surface_rect(&g_sf),' ',TUI_ATTR(TUI_WHITE,TUI_BLACK));ls_scr_sweep.draw(&g_sf,a);
        LS_CHECK(grid_has("address may change"));LS_CHECK(ls_scr_sweep.key(LS_TK_CHAR,'v'));
        for(int i=0;i<24;i++) {uint8_t normal[6]={30+i};ls_sweep_match_t m={.category=SW_CAMERA,.label="mixed camera"};ls_sweep_observe(normal,0,0,-50,&m,now);}
        ls_scr_sweep.draw(&g_sf,a);
        LS_CHECK(ls_scr_sweep.key(LS_TK_DOWN,0));LS_CHECK(ls_scr_sweep.key(LS_TK_ENTER,0));
        for(int i=0;i<24;i++) {ls_scr_sweep.draw(&g_sf,a);LS_CHECK(ls_scr_sweep.key(LS_TK_DOWN,0));}
        tui_fill(&g_sf,tui_surface_rect(&g_sf),' ',TUI_ATTR(TUI_WHITE,TUI_BLACK));ls_scr_sweep.draw(&g_sf,a);
        LS_CHECK(grid_row("owner-nearby tags")>a.y);
        LS_CHECK(ls_scr_sweep.key(LS_TK_ENTER,0));LS_CHECK(ls_scr_sweep.key(LS_TK_CHAR,'v'));
        tui_fill(&g_sf,tui_surface_rect(&g_sf),' ',TUI_ATTR(TUI_WHITE,TUI_BLACK));ls_scr_sweep.draw(&g_sf,a);
        LS_CHECK(grid_has("near-owner") && grid_has("06:05:04:03:02:01"));
        ls_sweep_settings_get(&s);LS_CHECK(s.hunt && !memcmp(s.hunt_mac,mac,6));
        LS_CHECK(ls_scr_sweep.key(LS_TK_UP,0));ls_sweep_settings_get(&s);LS_CHECK(memcmp(s.hunt_mac,mac,6));
        LS_CHECK(ls_scr_sweep.key(LS_TK_DOWN,0));ls_sweep_settings_get(&s);LS_CHECK(!memcmp(s.hunt_mac,mac,6));
        LS_CHECK(ls_scr_sweep.key(LS_TK_CHAR,'v'));
        ls_sweep_runtime_status(false,"Settings active / NVS save failed");
        tui_fill(&g_sf,tui_surface_rect(&g_sf),' ',TUI_ATTR(TUI_WHITE,TUI_BLACK));ls_scr_sweep.draw(&g_sf,a);
        LS_CHECK(grid_has("NVS save failed") && grid_has("BLE WAIT"));
        ls_sweep_start(false);ls_scr_sweep.draw(&g_sf,a);ls_sweep_status_t st;ls_sweep_status(&st,esp_timer_get_time());LS_CHECK(!st.requested);
    }
}

LS_CASE(portrait_chrome_goes_round_the_camera_and_taps_follow_it)
{
    /* The TFT portrait grid: 52 columns, the hole over cells 23..28 of the
       status row and the top of the tab strip. */
    setup(52, 67);
    s_corner_pad = 2;
    s_hole = tui_rect_make(23, 0, 6, 4);
    ls_tui_status_set_clock("14:32Z");
    ls_tui_router_draw(&g_sf);

    /* Nothing but blank ground under the hole or its one-cell margin, on
       the status row and down the whole tab strip. */
    for (int r = 0; r < 5; r++)
        for (int c = 22; c <= 29; c++)
            LS_CHECK_MSG(g_back[(size_t)r * s_cols + c].ch == ' ',
                         "'%c' drawn at %d,%d beside the camera",
                         g_back[(size_t)r * s_cols + c].ch, c, r);

    /* Status: clock left of it, the current screen name right of it. */
    char row[160];
    status_row(row, sizeof(row));
    LS_CHECK_MSG(!strncmp(row + 2, "14:32Z  LAKESHARK", 17), "'%s'", row);
    LS_CHECK_MSG(!strncmp(row + 30, "HOME", 4), "'%s'", row);

    /* The former help target is inert. */
    ls_tui_router_touch(9, 0);
    ls_tui_router_draw(&g_sf);
    LS_CHECK_MSG(!grid_has("KEYS"), "the removed help target opened help");

    /* Each tab label answers a tap on itself, either side of the hole, and
       the hole's columns answer nothing. */
    int found = 0;
    for (int r = 1; r < 6; r++) {
        for (int c = 0; c < s_cols; c++) {
            char word[12]; int n = 0;
            while (c + n < s_cols && n < 11) {
                const char ch = (char)g_back[(size_t)r * s_cols + c + n].ch;
                if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9'))) break;
                word[n++] = ch;
            }
            word[n] = 0;
            if (n < 2) continue;
            ls_tui_screen_show(0);
            ls_tui_router_draw(&g_sf);
            LS_CHECK(ls_tui_router_touch(c + n / 2, r));
            const char *now = ls_tui_screen_name(ls_tui_screen_current());
            LS_CHECK_MSG(now && !strncmp(now, word, (size_t)n),
                         "tapped '%s' at %d,%d and got %s", word, c, r,
                         now ? now : "nothing");
            found++;
            c += n;
        }
    }
    LS_EQ_INT(4, found);
    ls_tui_screen_show(1);
    ls_tui_router_draw(&g_sf);
    for (int c = 22; c <= 29; c++) {
        ls_tui_router_touch(c, 2);
        LS_EQ_INT(1, ls_tui_screen_current());
    }
    ls_tui_status_set_clock("");
    s_hole = tui_rect_make(0, 0, 0, 0);
}

LS_CASE(with_the_tabs_hidden_page_taps_and_preview_all_begin_under_the_status_row)
{
    /* The TFT's grids in its three fonts, and the cells the lens covers. */
    static const struct { int cols, rows; tui_rect hole; } G[] = {
        { 52, 67, { 23, 0, 6, 4 } }, { 58, 71, { 25, 0, 8, 4 } }, { 34, 44, { 15, 0, 4, 3 } } };
    for (unsigned i = 0; i < sizeof(G) / sizeof(G[0]); i++) {
        setup(G[i].cols, G[i].rows);
        s_hole = G[i].hole;
        const int top = 1;
        ls_tui_screen_hide_tabs(true);
        s_consume = true;
        ls_tui_router_draw(&g_sf);
        LS_EQ_INT(top, s_area.y);
        LS_EQ_INT(s_rows, s_area.y + s_area.h);
        /* HOME's sliding preview is laid out on the same rows. */
        s_area.y = -1;
        ls_tui_router_page(&g_sf);
        LS_EQ_INT(top, s_area.y);
        LS_EQ_INT(s_rows, s_area.y + s_area.h);
        /* A tap beside the lens belongs to the page drawn there. */
        for (int r = 1; r < G[i].hole.h; r++) for (int c = 0; c < s_cols; c++) {
            memset(s_keys_seen, 0, sizeof(s_keys_seen));
            LS_CHECK(ls_tui_router_touch(c, r));
            LS_EQ_INT(1, s_keys_seen[0]);
            LS_EQ_INT(0, ls_tui_screen_current());
        }
        LS_CHECK(ls_tui_router_touch(5, top));
        LS_EQ_INT(LS_TK_UP, s_last_key[0]);
        LS_CHECK(ls_tui_router_touch(5, s_rows - 1));
        LS_EQ_INT(LS_TK_DOWN, s_last_key[0]);

        /* The tabs part round the lens as before. */
        ls_tui_screen_hide_tabs(false);
        ls_tui_router_draw(&g_sf);
        LS_CHECK(s_area.y > G[i].hole.h);

        /* AMOLED: every row but the status one. */
        s_hole = tui_rect_make(0, 0, 0, 0);
        ls_tui_screen_hide_tabs(true);
        ls_tui_router_draw(&g_sf);
        LS_EQ_INT(1, s_area.y);
        ls_tui_router_page(&g_sf);
        LS_EQ_INT(1, s_area.y);
        ls_tui_screen_hide_tabs(false);
    }
    /* Sideways the lens sits on an edge and the page keeps its whole width. */
    setup(115, 30);
    s_hole = tui_rect_make(109, 13, 6, 4);
    ls_tui_screen_hide_tabs(true);
    ls_tui_router_draw(&g_sf);
    const tui_rect live = s_area;
    LS_EQ_INT(1, live.y);
    LS_EQ_INT(0, live.x);
    LS_EQ_INT(115, live.w);
    ls_tui_router_page(&g_sf);
    LS_EQ_INT(live.x, s_area.x);
    LS_EQ_INT(live.w, s_area.w);
    /* Turned the other way the lens is where lines begin: the page starts right of it. */
    s_hole = tui_rect_make(0, 13, 6, 4);
    ls_tui_router_draw(&g_sf);
    LS_EQ_INT(6, s_area.x);
    LS_EQ_INT(109, s_area.w);
    ls_tui_screen_hide_tabs(false);
    s_hole = tui_rect_make(0, 0, 0, 0);
}

void ls_tui_last_cost(uint32_t *us, int *cells)
{ if (us) *us = 0; if (cells) *cells = 0; }
