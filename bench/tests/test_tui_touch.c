/* LS_TEST_SOURCES: ls_tui_touch.c with the controller and the grid faked */

#include "ls_test.h"
#include "ls_tui_touch.h"
#include "ls_touch.h"
extern void ls_touch_frame(const ls_touch_contact_t *,unsigned);

#include <string.h>
#include <stdbool.h>
#include <stdint.h>

/* ---------------------------------------------------------------- fakes -- */

#define CELL_W 10
#define CELL_H 17
#define COLS   115
#define ROWS   27

static uint16_t s_x, s_y;
static bool     s_pressed;
static bool     s_read_ok = true;
static int      s_reads;

static uint16_t s_held_x, s_held_y;

bool ls_touch_read(uint16_t *x, uint16_t *y, bool *pressed)
{
    s_reads++;
    if (!s_read_ok) return false;
    if (s_pressed) { s_held_x = s_x; s_held_y = s_y; }
    if (x) *x = s_held_x;
    if (y) *y = s_held_y;
    if (pressed) *pressed = s_pressed;
    return true;
}

/* The board driver's resting-contact flag (the Tab5's), one-shot. */
static bool s_cancel;
bool ls_touch_cancel_take(void) { const bool c = s_cancel; s_cancel = false; return c; }

bool ls_tui_pixel_to_cell(int nx, int ny, int *col, int *row)
{
    if (nx < 0 || ny < 0) return false;
    int c = nx / CELL_W, r = ny / CELL_H;
    if (c >= COLS || r >= ROWS) return false;
    if (col) *col = c;
    if (row) *row = r;
    return true;
}

/* The grid starts at the panel's corner in this test. */
bool ls_tui_pixel_to_grid(int nx, int ny, int *gx, int *gy)
{
    if (gx) *gx = nx;
    if (gy) *gy = ny;
    return true;
}

/* ------------------------------------------------------------- helpers -- */

/* Put the finger on the centre of a cell. */
static void finger_at(int col, int row, bool down)
{
    s_x = (uint16_t)(col * CELL_W + CELL_W / 2);
    s_y = (uint16_t)(row * CELL_H + CELL_H / 2);
    s_pressed = down;
}

static bool poll(ls_tui_touch_t *t)
{
    ls_tui_touch_t scratch;
    return ls_tui_touch_poll(t ? t : &scratch);
}

/* Drain any latched state so each case starts from the same place. */
static void settle(void)
{
    s_read_ok = true;
    finger_at(0, 0, false);
    for (int i = 0; i < 4; i++) poll(NULL);
}

/* ---------------------------------------------------------------- cases -- */

LS_CASE(a_pinch_with_a_stationary_first_contact_does_not_fire_a_tap)
{
    settle();
    ls_touch_contact_t p[2]={{0,105,93},{1,220,93}};
    finger_at(10,5,true);
    ls_touch_frame(p,1); LS_CHECK(!poll(NULL));
    ls_touch_frame(p,2); LS_CHECK(!poll(NULL));
    ls_touch_frame(p,1); LS_CHECK(!poll(NULL));
    finger_at(10,5,false);
    ls_touch_frame(p,0); LS_CHECK(!poll(NULL));
    finger_at(10,5,true); LS_CHECK(!poll(NULL));
    finger_at(10,5,false); LS_CHECK(poll(NULL));
}

LS_CASE(a_press_alone_fires_nothing)
{
    settle();
    finger_at(10, 5, true);
    LS_CHECK(!poll(NULL));
    /* And staying down keeps firing nothing, however long it is held. */
    for (int i = 0; i < 20; i++) LS_CHECK(!poll(NULL));
}

LS_CASE(a_contact_set_aside_as_resting_fires_nothing)
{
    settle();
    finger_at(20, 7, true);
    poll(NULL);

    /* The driver set the contact aside: the press ends with no tap. */
    finger_at(20, 7, false);
    s_cancel = true;
    LS_CHECK(!poll(NULL));
    LS_CHECK(!s_cancel);

    /* The next ordinary tap fires as usual. */
    finger_at(4, 4, true);
    poll(NULL);
    finger_at(4, 4, false);
    ls_tui_touch_t t = { -1, -1 };
    LS_CHECK(poll(&t));
    LS_EQ_INT(4, t.col);
}

LS_CASE(a_press_and_release_on_one_cell_fires_that_cell)
{
    settle();
    finger_at(10, 5, true);
    poll(NULL);

    finger_at(10, 5, false);
    ls_tui_touch_t t = { -1, -1 };
    LS_CHECK(poll(&t));
    LS_EQ_INT(10, t.col);
    LS_EQ_INT(5, t.row);
}

LS_CASE(a_release_fires_once_and_not_again)
{
    settle();
    finger_at(3, 3, true);
    poll(NULL);
    finger_at(3, 3, false);
    LS_CHECK(poll(NULL));
    /* The finger is still off; nothing more may come of it. */
    for (int i = 0; i < 10; i++) LS_CHECK(!poll(NULL));
}

LS_CASE(a_drag_across_cells_fires_nothing)
{
    /* The reason this layer exists. Firing the control under the finger at
       release is how a list activates the row you scrolled past. */
    settle();
    finger_at(10, 5, true);
    poll(NULL);
    for (int c = 11; c <= 20; c++) { finger_at(c, 5, true); LS_CHECK(!poll(NULL)); }
    finger_at(20, 5, false);
    LS_CHECK_MSG(!poll(NULL), "a drag from 10,5 to 20,5 fired");
}

LS_CASE(a_drag_that_returns_to_the_first_cell_still_fires)
{

    settle();
    finger_at(10, 5, true);
    poll(NULL);
    finger_at(14, 5, true); poll(NULL);
    finger_at(10, 5, true); poll(NULL);
    s_pressed = false;
    LS_CHECK(poll(NULL));
}

LS_CASE(a_drag_claimed_by_the_picture_cannot_fire_on_return)
{
    settle();
    finger_at(10, 5, true); poll(NULL);
    finger_at(14, 5, true); poll(NULL);
    ls_tui_touch_claim();
    finger_at(10, 5, true); poll(NULL);
    s_pressed = false;
    LS_CHECK(!poll(NULL));
}

LS_CASE(a_finger_dragged_off_the_grid_and_lifted_fires_nothing)
{
    /* The finger has to be seen off the grid while still down for that to be
       where it ended - a release carries no position of its own. Dragging
       onto the bezel and lifting is a cancelled tap. */
    settle();
    finger_at(10, 5, true);
    poll(NULL);

    s_x = (uint16_t)(COLS * CELL_W + 50);
    s_y = 20;
    s_pressed = true;                /* still down, now off the grid */
    poll(NULL);

    s_pressed = false;
    LS_CHECK_MSG(!poll(NULL), "a tap cancelled onto the bezel still fired");
}

LS_CASE(a_press_off_the_grid_cannot_be_completed_on_it)
{
    /* A press that began on the bezel is not a tap on whatever cell the
       finger happens to be over when it lifts. */
    settle();
    s_x = (uint16_t)(COLS * CELL_W + 50);
    s_y = 20;
    s_pressed = true;
    poll(NULL);

    finger_at(4, 4, false);
    LS_CHECK_MSG(!poll(NULL), "a press off the grid completed on a cell");
}

LS_CASE(a_failed_read_reports_nothing)
{
    settle();
    s_read_ok = false;
    for (int i = 0; i < 5; i++) LS_CHECK(!poll(NULL));
    s_read_ok = true;
}

LS_CASE(a_read_that_fails_across_a_release_still_fires_the_pressed_cell)
{

    settle();
    finger_at(10, 5, true);
    poll(NULL);

    s_read_ok = false;
    s_pressed = false;
    for (int i = 0; i < 3; i++) LS_CHECK(!poll(NULL));

    s_x = 40 * CELL_W;
    s_y = 12 * CELL_H;
    s_read_ok = true;

    ls_tui_touch_t t = { -1, -1 };
    LS_CHECK_MSG(poll(&t), "a late release lost the tap entirely");
    LS_EQ_INT(10, t.col);
    LS_EQ_INT(5, t.row);
}

LS_CASE(the_poll_survives_a_null_output)
{
    settle();
    finger_at(2, 2, true);
    ls_tui_touch_poll(NULL);
    finger_at(2, 2, false);
    /* Returns true with nowhere to put the result, and must not write through
       the null. */
    LS_CHECK(ls_tui_touch_poll(NULL));
}

LS_CASE(a_release_seen_late_on_the_same_cell_still_counts)
{
    /* The user did press and release that cell. Observing it a few polls
       later does not make it a different gesture. */
    settle();
    finger_at(7, 9, true);
    poll(NULL);

    s_read_ok = false;
    finger_at(7, 9, false);
    for (int i = 0; i < 3; i++) LS_CHECK(!poll(NULL));

    s_read_ok = true;
    ls_tui_touch_t t = { -1, -1 };
    LS_CHECK_MSG(poll(&t), "a late release on the pressed cell was dropped");
    LS_EQ_INT(7, t.col);
    LS_EQ_INT(9, t.row);
}

LS_CASE(a_gesture_lost_to_the_bus_cannot_fire_a_cell_that_was_never_pressed)
{

    settle();
    finger_at(10, 5, true);
    poll(NULL);

    s_read_ok = false;
    finger_at(10, 5, false); poll(NULL);   /* A's release, unseen */
    finger_at(40, 20, true); poll(NULL);   /* B's press, unseen   */
    s_read_ok = true;

    s_pressed = false;
    ls_tui_touch_t t = { -1, -1 };
    if (poll(&t))
        LS_CHECK_MSG(t.col == 10 && t.row == 5,
                     "fired cell %d,%d, which was never reported pressed",
                     t.col, t.row);
}

LS_CASE(a_tap_that_wobbles_a_cell_between_press_and_release_still_fires)
{
    settle();
    finger_at(10, 5, true);
    poll(NULL);

    /* One cell right and one down: 10 px and 17 px, well inside a fingertip
       and nothing like a gesture. */
    finger_at(11, 6, true);
    poll(NULL);
    s_pressed = false;

    ls_tui_touch_t t = { -1, -1 };
    LS_CHECK_MSG(poll(&t), "a one-cell wobble cancelled the tap");
    LS_CHECK_MSG(t.col == 10 && t.row == 5,
                 "fired %d,%d - a tap belongs to the cell it was pressed on, "
                 "not the one the finger drifted to", t.col, t.row);
}

LS_CASE(a_wobble_past_the_slop_is_still_a_drag)
{
    /* Far enough that no finger roll explains it. The guard has to keep
       refusing these or 's whole reason for existing is gone. */
    settle();
    finger_at(10, 5, true);
    poll(NULL);
    finger_at(15, 5, true);          /* 50 px, past the 32 px slop */
    poll(NULL);
    s_pressed = false;
    LS_CHECK_MSG(!poll(NULL), "a 50 px drag fired a tap");
}

LS_CASE(a_release_carries_the_position_the_finger_was_last_at)
{

    settle();
    finger_at(9, 4, true);
    poll(NULL);

    /* Release with the controller reporting nothing new, as it does. */
    s_pressed = false;
    ls_tui_touch_t t = { -1, -1 };
    LS_CHECK_MSG(poll(&t), "a release with no fresh coordinates fired nothing");
    LS_EQ_INT(9, t.col);
    LS_EQ_INT(4, t.row);
}

LS_CASE(window_translation_preserves_raw_input_and_overrides_glass_for_the_app)
{
    settle();ls_tui_touch_client_clear();
    finger_at(40,20,true);poll(NULL);
    ls_tui_touch_client(20,10,203,172,true);
    ls_tui_touch_client(5,4,53,70,true);
    int sc,sr,c,r,x,y,x0,y0;
    LS_CHECK(ls_tui_touch_input_held(&sc,&sr,&c,&r));
    LS_EQ_INT(40,sc);LS_EQ_INT(20,sr);LS_EQ_INT(40,c);LS_EQ_INT(20,r);
    LS_CHECK(ls_tui_touch_held(&sc,&sr,&c,&r));
    LS_EQ_INT(20,sc);LS_EQ_INT(10,sr);LS_EQ_INT(5,c);LS_EQ_INT(4,r);
    LS_CHECK(ls_tui_touch_px(&x,&y,&x0,&y0,NULL));
    LS_EQ_INT(203,x0);LS_EQ_INT(172,y0);LS_EQ_INT(53,x);LS_EQ_INT(70,y);
    ls_tui_touch_client(5,4,53,70,false);
    LS_CHECK(!ls_tui_touch_held(NULL,NULL,NULL,NULL));
    LS_CHECK(ls_tui_touch_input_held(NULL,NULL,NULL,NULL));
    ls_tui_touch_client_clear();settle();
    ls_tui_touch_remote(40,20,405,348,true);
    ls_tui_touch_client(20,10,205,178,true);
    LS_CHECK(ls_tui_touch_input_held(&sc,&sr,&c,&r));LS_EQ_INT(40,c);LS_EQ_INT(20,r);
    LS_CHECK(ls_tui_touch_held(&sc,&sr,&c,&r));LS_EQ_INT(20,c);LS_EQ_INT(10,r);
    ls_tui_touch_client_clear();ls_tui_touch_remote(40,20,405,348,false);
}
