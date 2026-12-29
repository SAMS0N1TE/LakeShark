/* The RECEIVER's band view: a spectrum over a waterfall you tune by touch,
   the filter drawn on it with a grip on each edge that can move, the
   memories in view, and beside it the level history with the squelch as a
   line across it.

   A waterfall row keeps the frequency it was taken at, so turning the dial
   slides the picture and never wipes it. The history runs on the clock: a
   slot nobody measured stays blank.

   It draws and it says what a finger did. It tunes nothing itself: scr_fm.c
   gives it the receiver as it stands and acts on the answer. UI task only. */
#ifndef FM_BAND_H
#define FM_BAND_H

#include <stdbool.h>
#include <stdint.h>
#include "../../ls_tui.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint32_t hz; uint8_t n, hue; } fm_band_mark_t;

typedef struct {
    int bottom;
    uint32_t dial_hz;
    int32_t  lo, hi;            /* the passband, Hz from the dial; lo == hi: none */
    bool     grip_lo, grip_hi;  /* this edge can be moved */
    uint8_t  hue;               /* the mode's colour */
    const char *mode;
    uint32_t snap_hz;           /* a tap lands on a multiple of this */
    bool     lr;                /* the LR2021 feeds it, through the shared source */
    const char *deaf, *way_out; /* the radio cannot hear here: said in place of a band */
    const fm_band_mark_t *marks;
    int      n_marks;
} fm_band_rx_t;

/* What a finger asked for. TUNE: hz. EDGE: hz is the edge's new place, from
   the dial. GATE: level, 0 to 1. A drag answers EDGE and GATE as it moves
   and once more, with `done`, when it lets go; TUNE only when it lets go. */
typedef enum { FM_BAND_NONE, FM_BAND_TUNE, FM_BAND_EDGE, FM_BAND_GATE } fm_band_did_t;
typedef struct { fm_band_did_t did; int32_t hz; float level; bool done; } fm_band_act_t;

/* Once a frame, whatever page is up, before anything is drawn. */
fm_band_act_t fm_band_follow(const fm_band_rx_t *rx);
/* A completed tap; NONE off the picture. */
fm_band_act_t fm_band_touch(const fm_band_rx_t *rx, int col, int row);

uint32_t fm_band_pending(void);
void fm_band_confirmed(void);
void fm_band_draw(tui_surface *sf, tui_rect r, const fm_band_rx_t *rx);
/* One measurement of the level, any page, any rate; the clock sorts it. */
void fm_band_level(float level, bool valid);
void fm_band_history(tui_surface *sf, tui_rect r, uint8_t hue, bool has_gate,
                     float gate, const char *gate_word);
/* The pages this draws on are gone: the picture and the zoom go back. */
void fm_band_release(void);

/* The span on show, and one step narrower (-1) or wider (+1). */
uint32_t fm_band_span(void);
void fm_band_span_step(int direction);
bool fm_band_span_can(int direction);
/* The span a mode opens with: wide for broadcast, close in for CW. */
void fm_band_span_for(int rx_mode);

/* ------------------------------------------------------- the arithmetic -- */

/* The frequency under the middle of column `col` of `w`. */
static inline uint32_t fm_band_hz_at(uint32_t centre, uint32_t span, int w, double col)
{
    const double hz = (double)centre + ((col + 0.5) / (w > 0 ? w : 1) - 0.5) * (double)span;
    return hz < 0 ? 0 : hz > 4294967295.0 ? 4294967295u : (uint32_t)(hz + 0.5);
}
/* The column a frequency is in; may be off the picture either way. */
static inline int fm_band_col_of(uint32_t centre, uint32_t span, int w, double hz)
{
    const double c = ((hz - (double)centre) / (double)(span ? span : 1) + 0.5) * w;
    return c < -10000 ? -10000 : c > 10000 ? 10000 : (int)(c < 0 ? c - 1 : c);
}
static inline uint32_t fm_band_snap(uint32_t hz, uint32_t step)
{
    return step > 1 ? (uint32_t)(((uint64_t)hz + step / 2) / step * step) : hz;
}
/* The history: which slot of the ring a moment is in. */
#define FM_BAND_SLOT_MS 500u
#define FM_BAND_SLOTS   960          /* eight minutes */
#define FM_BAND_NO_SLOT 0xFFu

#ifdef __cplusplus
}
#endif
#endif
