/* Drawing over the map: a dot canvas at sextant resolution, two dots across
   and three down per cell, flushed as glass cells so the picture shows
   between the strokes. Lines, rings and symbols go in as dots; text goes
   straight to the surface afterwards. UI task only. */

#ifndef LS_MAP_INK_H
#define LS_MAP_INK_H

#include <stdbool.h>
#include <stdint.h>

#include "tuilib/tui_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Start a canvas over `cells`. False when the rectangle is empty or larger
   than the canvas can hold; every other call is then a no-op. */
enum { LS_INK_COLS = 384, LS_INK_ROWS = 112, LS_INK_MASK = LS_INK_COLS * LS_INK_ROWS / 8 };
bool ls_ink_begin(tui_rect cells);
/* Opt in after begin for MAP and its preview. Other plots add all dots. */
void ls_ink_protect_symbols(void);
/* Inclusive, pane-relative range. Symbols reserve cells before any label. */
void ls_ink_reserve(int x0, int x1, int y);
bool ls_ink_reserved(int x0, int x1, int y);
/* Off-screen outline cache only. Its back buffer must match the ink
   rectangle in size, with the first cell at cache offset zero. */
void ls_ink_flush_cache(tui_surface *cache);

/* The same canvas in braille: two dots across and four down a cell, 0..2w-1
   by 0..4h-1, flushed as braille characters. For screens drawing their
   own pictures (RF SURVEY's heat, FOX HUNT's scope); MAP keeps sextants. */
bool ls_ink_begin_braille(tui_rect cells);

/* In dots from the rectangle's top left: 0..2w-1 across, 0..3h-1 down.
   A cell takes the attribute of the highest priority dot written into it,
   the later one on a tie. In protected mode priorities 4 and above own the silhouette as well:
   weaker strokes cannot add dots to a symbol. */
void ls_ink_dot(int x, int y, uint8_t attr, uint8_t prio);

/* `dash` 0 is solid; n draws n dots and skips n; -n draws one in every n. */
void ls_ink_line(int x0, int y0, int x1, int y1, uint8_t attr, uint8_t prio, int dash);

/* An ellipse with radii in dots on each axis, so a ring measured in map
   pixels stays round whatever the cell shape. */
void ls_ink_ellipse(int cx, int cy, int rx, int ry, uint8_t attr, uint8_t prio, int dash);

/* Dots drawn while on are a pulse (a ring that grows and starts again):
   drawn like any other, but never counted by ls_ink_cell_used, so a place
   name does not lose its slot every time one passes. */
void ls_ink_pulse(bool on);

/* Whether the canvas already has a dot in this cell, pulses aside. */
bool ls_ink_cell_used(int col, int row);

/* The highest priority of any dot in the cell, 0 when it has none. */
int ls_ink_cell_prio(int col, int row);

/* Write every cell with a dot in it, as glass. `skip` cells are left alone
   (a panel drawn over the map). */
void ls_ink_flush(tui_surface *sf, tui_rect skip);

/* One colour for everything drawn over the map: every hue becomes `base`,
   bright staying bright and dim staying dim, so a red night map keeps its
   aircraft and labels red. 0 turns it off. */
void    ls_ink_set_tint(uint8_t base);
uint8_t ls_ink_tinted(uint8_t attr);

/* Text over the map: glass characters, spaces left see-through. */
void ls_ink_text(tui_surface *sf, tui_rect clip, int x, int y, const char *s, int n, uint8_t attr);

#ifdef __cplusplus
}
#endif

#endif /* LS_MAP_INK_H */
