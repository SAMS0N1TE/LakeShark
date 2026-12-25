/* Tuning with a finger on a spectrum or a waterfall. The band goes with the
   finger, so a drag to the left tunes up; it moves in whole tuning steps from
   where the dial is and never by less than one. The sums are plain; the two
   functions at the end ask the shared waterfall what it is showing. */
#ifndef LS_WF_DRAG_H
#define LS_WF_DRAG_H

#include <stdint.h>
#include "ls_waterfall.h"

/* Whole steps nearest to `hz`, rounded away from zero on a half. */
static inline int64_t ls_wf_steps(int64_t hz, uint32_t step)
{
    if (!step) return 0;
    return hz >= 0 ? (hz + step / 2) / step : -((-hz + step / 2) / step);
}

/* How far a drag of `dx` cells moves the dial, on a plot `w` cells wide that
   shows `span` Hz. With no span known it is one step. */
static inline int64_t ls_wf_drag_hz(uint32_t span, int w, int dx, uint32_t step)
{
    if (!dx || !step) return 0;
    int64_t n = span && w > 0 ? ls_wf_steps(-(int64_t)dx * span / w, step) : 0;
    if (!n) n = dx < 0 ? 1 : -1;
    return n * step;
}

/* The channel under column `col` of that plot, whole steps from the dial. */
static inline int64_t ls_wf_tap_hz(uint32_t left, uint32_t span, int w, int col, uint32_t dial, uint32_t step)
{
    if (!span || w <= 0) return dial;
    const int64_t at = (int64_t)left + (int64_t)span * (2 * col + 1) / (2 * w);
    return (int64_t)dial + ls_wf_steps(at - dial, step) * step;
}

/* Puts the shared marker on a column of the plot, whatever it was on: a tap
   on the column it is on already takes it off. */
static inline uint32_t ls_wf_mark(tui_rect plot, int col)
{
    if (!ls_wf_touch(plot.x + col, plot.y)) return 0;
    uint32_t hz = ls_wf_marker_hz();
    if (!hz && ls_wf_touch(plot.x + col, plot.y)) hz = ls_wf_marker_hz();
    return hz;
}

/* The left edge and the span the plot shows now, zoom and all; false while it
   shows nothing. The marker is left on the plot's middle. */
static inline bool ls_wf_shown(tui_rect plot, uint32_t *left, uint32_t *span)
{
    if (plot.w < 4) return false;
    const uint32_t a = ls_wf_mark(plot, 0), b = ls_wf_mark(plot, plot.w - 1);
    (void)ls_wf_mark(plot, plot.w / 2);
    if (!a || b <= a) return false;
    *span = (uint32_t)((uint64_t)(b - a) * plot.w / (plot.w - 1));
    *left = a - *span / (2 * plot.w);
    return true;
}

#endif /* LS_WF_DRAG_H */
