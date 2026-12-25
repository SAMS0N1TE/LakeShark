/* Tuning with a finger on the waterfall: the sums, and reading the plot's span
   back through the shared marker. */
#include "ls_test.h"
#include "ls_wf_drag.h"

/* A 43-column plot of 256 kHz from 162.422 MHz, with the shared waterfall's
   own habit: a second tap on the marked column takes the mark off. */
static const uint32_t LEFT = 162422000u, SPAN = 256000u;
static int s_mark = 21;
static bool s_feed = true;
bool ls_wf_touch(int col, int row)
{
    if (row != 5 || col < 1 || col > 43) return false;
    s_mark = s_mark == col - 1 ? -1 : col - 1;
    return true;
}
uint32_t ls_wf_marker_hz(void)
{
    if (s_mark < 0 || !s_feed) return 0;
    return LEFT + (uint32_t)((uint64_t)SPAN * (2 * s_mark + 1) / 86);
}

LS_CASE(a_finger_tunes_by_whole_steps)
{
    /* The band goes with the finger: left is up, in whole steps. */
    LS_EQ_INT(ls_wf_drag_hz(SPAN, 43, -12, 12500), 75000);
    LS_EQ_INT(ls_wf_drag_hz(SPAN, 43, 12, 12500), -75000);
    /* A short drag, or no span known, is still one step. */
    LS_EQ_INT(ls_wf_drag_hz(SPAN, 43, -1, 100000), 100000);
    LS_EQ_INT(ls_wf_drag_hz(0, 0, 8, 12500), -12500);
    LS_EQ_INT(ls_wf_drag_hz(SPAN, 43, 0, 12500), 0);
    /* A tap lands on the dial's own raster, whatever the raster is. */
    LS_EQ_INT(ls_wf_tap_hz(LEFT, SPAN, 43, 21, 162550000u, 12500), 162550000);
    LS_EQ_INT(ls_wf_tap_hz(LEFT, SPAN, 43, 29, 162550000u, 12500), 162600000);
    LS_EQ_INT((ls_wf_tap_hz(LEFT, SPAN, 43, 3, 162551250u, 12500) - 162551250) % 12500, 0);
    LS_EQ_INT(ls_wf_tap_hz(LEFT, 0, 43, 3, 162550000u, 12500), 162550000);

    const tui_rect plot = { 1, 5, 43, 4 };
    uint32_t left = 0, span = 0;
    for (int from = -1; from < 43; from++) {      /* whatever was marked */
        s_mark = from;
        LS_CHECK(ls_wf_shown(plot, &left, &span));
        LS_CHECK(left + 20 > LEFT && left < LEFT + 20);
        LS_CHECK(span + 20 > SPAN && span < SPAN + 20);
        LS_EQ_INT(s_mark, 21);
    }
    s_feed = false;
    LS_CHECK(!ls_wf_shown(plot, &left, &span));
}
