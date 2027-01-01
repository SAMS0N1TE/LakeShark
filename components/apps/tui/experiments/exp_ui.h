/* What the experiment pages draw with: plates laid out for a tall, a wide or
   a square screen, readings in dot-matrix figures, dot graphs fed by real
   counts, a bearing scope, and a list whose picked row is one solid band.
   UI task only. Everything here is inside the EXPERIMENTS module. */
#ifndef LS_EXP_UI_H
#define LS_EXP_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "../ls_tui_ui.h"
#include "../ls_plate.h"
#include "../ls_drag_scroll.h"

#define XA(c) TUI_ATTR((c), TUI_BLACK)
#define XB(c) TUI_ATTR((uint8_t)((c) | TUI_BRIGHT), TUI_BLACK)

/* ---- words ---- */
int  xk_put(tui_surface *sf, tui_rect c, int x, int y, uint8_t at, const char *f, ...) __attribute__((format(printf, 6, 7)));
/* Ending before column `xe`; centred in `c`. */
void xk_put_r(tui_surface *sf, tui_rect c, int xe, int y, uint8_t at, const char *f, ...) __attribute__((format(printf, 6, 7)));
void xk_put_c(tui_surface *sf, tui_rect c, int y, uint8_t at, const char *f, ...) __attribute__((format(printf, 5, 6)));
/* "LABEL value": the label dim, the value bright in `hue`. */
int  xk_kv(tui_surface *sf, tui_rect c, int x, int y, const char *label, uint8_t hue, const char *f, ...) __attribute__((format(printf, 7, 8)));
/* `text` over up to `rows` lines, broken at spaces; the lines used. */
int  xk_wrap(tui_surface *sf, tui_rect r, int y, int rows, uint8_t at, const char *text);

/* ---- numbers people read ---- */
void xk_num(char *out, size_t n, long v);               /* 28,450 */
void xk_age(char *out, size_t n, int64_t us);           /* 12s 4m 3h 2d; "-" for never */
void xk_clock(char *out, size_t n, int64_t us);         /* 0:42 12:07 1:02:33 */
/* Feet, miles and mph, or metres and km/h: the house UNITS choice. */
bool xk_us(void);
void xk_dist(char *out, size_t n, double metres);       /* 820 ft, 1.4 mi, 23 mi */
long xk_alt(double metres);
const char *xk_alt_u(void);
double xk_speed(double mps);
const char *xk_speed_u(void);
float xk_f(float c);

/* ---- where the plates go ----
   Sections in order of importance. A tall pane stacks them, a wide one uses
   two columns (`col` 0 or 1), and they share what is over by `grow`. What
   does not fit goes on a further view, with the first section kept on top
   where there is room for both; the screen has a VIEW key while there is
   more than one. Rects of what this view does not show are empty. Returns
   how many it shows. */
typedef struct { uint8_t min, grow, col; } xk_sec_t;
bool xk_wide(tui_rect a);
int  xk_layout(tui_rect a, const xk_sec_t *s, int n, tui_rect *out);
int  xk_views(void);            /* of the last layout: how many, */
int  xk_view(void);             /* which one is up, */
void xk_view_next(void);        /* and the next */
void xk_view_first(void);

/* ---- plates ---- */
tui_rect xk_plate(tui_surface *sf, tui_rect r, uint8_t hue, const char *title, const char *chip, uint8_t chip_hue);
/* A figure in dots, three rows tall, and the unit after it on its foot.
   Returns the column after. */
int  xk_big(tui_surface *sf, tui_rect c, int x, int y, const char *text, const char *unit, uint8_t hue);
/* "[=======.....] -87 dBm" filling w columns; NAN draws an empty meter and --. */
void xk_level(tui_surface *sf, tui_rect c, int x, int y, int w, float dbm, float lo, float hi, uint8_t hue);
void xk_rule(tui_surface *sf, tui_rect c, int y, const char *text, uint8_t hue);

/* ---- graphs: dots, two across and four down a cell ---- */
/* Columns standing on the floor of r. `flat` one attribute, or 0 for a colour
   by height; `top`, or NULL, leaves a dot at a second, higher line. NAN is a gap. */
void xk_hills(tui_surface *sf, tui_rect r, const float *v, const float *top, int n, float lo, float hi, uint8_t flat);
uint8_t xk_heat(float f);
/* A graph with its scale: `v` oldest first, the top figure and what a column
   is under it. A count that is all zero says so instead of a blank. */
void xk_rate(tui_surface *sf, tui_rect r, const float *v, int n, uint8_t hue, const char *span, const char *none);

/* A dot canvas over a rect, for lines and circles that share cells. One at a
   time; the last ink in a cell wins. */
void xk_ink_begin(tui_rect r);
void xk_ink_dot(int x, int y, uint8_t at);
void xk_ink_line(int x0, int y0, int x1, int y1, uint8_t at, int gap);
void xk_ink_ring(int cx, int cy, int r, uint8_t at, int gap);
void xk_ink_end(tui_surface *sf);

/* A bearing scope, north up: rings, the four points, the outer ring's range. */
typedef struct { tui_rect r; int cx, cy, rad; double range_m; } xk_scope_t;
double xk_scope_range(double farthest_m);               /* the ring that holds it: 1, 2, 5, 10 ... mi */
void xk_scope_begin(xk_scope_t *s, tui_rect r, double range_m, uint8_t hue);
void xk_scope_dot(const xk_scope_t *s, double bearing, double metres, int *x, int *y);
void xk_scope_line(const xk_scope_t *s, double b0, double m0, double b1, double m1, uint8_t at);
void xk_scope_end(tui_surface *sf, const xk_scope_t *s, uint8_t hue);
/* After _end: a mark and its name at a bearing. */
void xk_scope_mark(tui_surface *sf, const xk_scope_t *s, double bearing, double metres, char mark, const char *name, uint8_t at);

/* ---- a list ---- */
typedef struct { int sel, first, count, rowh, rows; tui_rect hit, up, down; ls_slide_pick_t slide; } xk_list_t;
/* Fit `count` rows of `rowh` into r, keeping two rows for the pager keys when they do not all fit.
   True when a held finger chose `sel` this frame. */
bool xk_list_fit(tui_surface *sf, xk_list_t *l, tui_rect r, int count, int rowh, uint8_t hue);
/* The rect of the i'th entry, false when it is not on this page. */
bool xk_list_row(const xk_list_t *l, int i, tui_rect *out);
/* After an entry is drawn: turns the picked one into a solid band. */
void xk_list_mark(tui_surface *sf, const xk_list_t *l, int i, uint8_t hue);
bool xk_list_move(xk_list_t *l, ls_tk_t k);
/* True when the tap was the list's; `sel` moved. */
bool xk_list_touch(xk_list_t *l, int x, int y);

#endif
