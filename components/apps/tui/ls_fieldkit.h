/* What the outdoor apps share on the screen: GPS, FOX HUNT, RF SURVEY and the
   sniffers. Panes, page tabs, a graph that stands on its floor, a map scale,
   and distances said the way the board is set to say them. Drawing only; it
   keeps no state and touches no radio. Compiled into each module that uses
   it, so the firmware carries none of it. */
#ifndef LS_FIELDKIT_H
#define LS_FIELDKIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "ls_tui_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FK_A(c) TUI_ATTR((c), TUI_BLACK)
#define FK_B(c) TUI_ATTR((c) | TUI_BRIGHT, TUI_BLACK)
#define FK_BIG_ROWS 3

/* Answers the columns written. */
int  fk_put(tui_surface *sf, tui_rect c, int x, int y, uint8_t at, const char *f, ...) __attribute__((format(printf, 6, 7)));
void fk_right(tui_surface *sf, tui_rect c, int xe, int y, uint8_t at, const char *s);
void fk_mid(tui_surface *sf, tui_rect c, int y, uint8_t at, const char *s);
/* Figures three rows tall. Answers the column after them. */
int  fk_big(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at);
int  fk_big_width(const char *s);

/* An instrument's glass; answers the inside. */
tui_rect fk_glass(tui_surface *sf, tui_rect r, const char *title);
/* A label over its value, or beside it when the pane is one row. */
void fk_value(tui_surface *sf, tui_rect c, int x, int y, const char *label, const char *value, uint8_t at);

typedef struct { const char *name, *art; uint8_t hue; } fk_tab_t;
/* Page tabs across `r`, 3 rows tall or more; `hit` gets a rect for each. */
void fk_tabs(tui_surface *sf, tui_rect r, const fk_tab_t *t, int n, int on, tui_rect *hit);
int  fk_tab_at(const tui_rect *hit, int n, int col, int row);

/* A braille dot's width over its height: what keeps a circle round. */
float fk_dot_aspect(void);
/* `get(ctx, i, &v)` for i = 0..n-1 from the left; false leaves a gap. Dots
   stand on the floor of `r`. hue 0 colours each cell by its height. */
typedef bool (*fk_get_fn)(void *ctx, int i, float *v);
void fk_hills(tui_surface *sf, tui_rect r, fk_get_fn get, void *ctx, int n, float lo, float hi, uint8_t hue);
/* The colour of a level from 0 to 1. */
uint8_t fk_heat(float v);

/* "2.31 mi" or "340 ft"; "3.72 km" or "104 m" where the board is metric. */
const char *fk_dist(double m, char *out, size_t n);
/* A height or a short length: always feet or metres. */
const char *fk_len(double m, char *out, size_t n);
double fk_speed(double mps);             /* in the unit fk_speed_unit names */
const char *fk_speed_unit(void);
/* A scale bar of a round length, at most `cells` wide, for a picture with
   `m_per_cell` metres a cell across. Answers its width. */
int  fk_scale(tui_surface *sf, tui_rect c, int x, int y, int cells, double m_per_cell, uint8_t at);
/* "4:14p" or "16:14" where the board is; "--:--" for 0. */
const char *fk_clock(time_t t, char *out, size_t n);
/* "42 s", "12:04", "1:02:33". */
const char *fk_span(uint32_t s, char *out, size_t n);

/* Who talks to whom: names at places in `in` (in braille dots, 2 a column and
   4 a row), a line for each pair, brighter while they talk, and for
   FK_FLIGHT_MS after each packet a spark on its way from a to b. A tie with
   b < 0 calls to everyone: a ring that opens. Names step aside for each
   other. Call between ls_ink_begin_braille and ls_ink_flush: first
   fk_ties, then flush, then fk_spots for the names. */
#define FK_FLIGHT_MS 1200u
typedef struct { int x, y; char text[24]; uint8_t ink; bool hot, dim; } fk_spot_t;
typedef struct { int a, b; uint32_t age_ms; } fk_tie_t;
void fk_ties(const fk_spot_t *s, const fk_tie_t *t, int n);
void fk_spots(tui_surface *sf, tui_rect in, const fk_spot_t *s, int n);

/* Names beside marks on a chart, none over another. Begin, keep the cells
   the marks stand on, then ask for each name, the one that matters most
   first: it goes to the right of its mark, else the left, below or above.
   With `must` it is drawn even where it covers something; otherwise a mark
   with no room keeps only itself, and the answer is false. */
void fk_label_begin(void);
void fk_label_keep(int x, int y, int w, int h);
bool fk_label(tui_surface *sf, tui_rect in, int x, int y, int gap, uint8_t at, const char *text, bool must);

#ifdef __cplusplus
}
#endif
#endif
