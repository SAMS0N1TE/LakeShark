/* ONE LEVEL IN A NARROW PLACE: the name and its value over a long travel, a
   thin - and + at the ends. The keys go while a keyboard is fitted and the
   travel takes their columns. ls_levels_draw (ls_radio_panel.h) is the same
   control for several levels on one strip.

   A page keeps one ls_level_t a level, zeroed. Each frame it asks
   ls_level_follow before it draws, and gives taps to ls_level_touch. */
#pragma once

#include <stdbool.h>
#include "tuilib/tui_core.h"
#include "ls_slider_drag.h"

typedef struct {
    tui_rect down, up, bar, was;            /* was: the travel the last frame drew */
    ls_slider_drag_t drag;
} ls_level_t;

/* The rows it is meant for: three for a finger, two beside a keyboard, one on
   a desk. It fills what it is given. */
int  ls_level_rows(void);

/* LEVELS ONE OVER THE OTHER keep a fingertip apart on the glass: at least
   LS_LEVEL_PITCH from the middle of one to the middle of the next, and
   LS_LEVEL_APART between what a touch can hit, which belongs to neither. In
   tenths of a millimetre, so a board with bigger cells needs fewer rows. A
   page with no room for that shows fewer levels and has the rest in OPTIONS;
   it never squeezes them. */
enum { LS_LEVEL_PITCH = 90, LS_LEVEL_APART = 35 };
/* The free rows after a level `h` rows tall, of which `dead` are its own
   frame and take no touch. */
int  ls_level_gap(int h, int dead);
/* The rows one of several takes with its gap when it is at least `h` tall. */
static inline int ls_level_pitch(int h) { return h + ls_level_gap(h, 0); }
/* How many of `n` framed cards (ls_radio_vfo_card_draw) fit into `rows`, each
   *h rows tall with *gap free ones between. Heights from `most` down to 6. */
int  ls_level_stack(int rows, int n, int most, int *h, int *gap);
#ifndef ESP_PLATFORM
/* The host asks what a finger can hit: called for each level drawn, `px` when
   the rectangles are pixels. Unset costs nothing, a board does not have it. */
extern void (*ls_level_probe)(const char *name, tui_rect down, tui_rect up, tui_rect bar, bool px);
#define LS_LEVEL_NOTE(name, down, up, bar, px) do { if (ls_level_probe) ls_level_probe(name, down, up, bar, px); } while (0)
#else
#define LS_LEVEL_NOTE(name, down, up, bar, px) do { } while (0)
#endif

void ls_level_draw(ls_level_t *l, tui_surface *sf, tui_rect a, const char *name,
                   const char *value, float frac, uint8_t hue, bool live);
/* The finger on the travel: LS_SLIDER_MOVE (use it, save nothing) or
   LS_SLIDER_DONE (save it), with how far along, 0..1. */
int  ls_level_follow(ls_level_t *l, float *frac);
/* A tap: false for a miss. *step is -1 or +1 for a key, else 0 and *frac says
   where on the travel; *frac below 0 is the lift of a drag, already done. */
bool ls_level_touch(ls_level_t *l, int col, int row, int *step, float *frac);

/* The speaker's own volume, whole: drag heard at once and saved on the lift,
   steps of five. */
void ls_volume_draw(ls_level_t *l, tui_surface *sf, tui_rect a, uint8_t hue);
bool ls_volume_touch(ls_level_t *l, int col, int row);
/* A page that has the volume only sometimes: at the start of a frame, so that
   one it does not draw takes no tap; and on leaving, which saves a drag. */
void ls_level_hide(ls_level_t *l);
void ls_volume_leave(ls_level_t *l);
void ls_volume_step(int direction);
