/* A picture of numbers in line dots, two across and four down a cell, each cell
   in one colour. You give the area and what its edges mean; points, lines and
   columns come in your own units.

       static lap_plot_t P;                                 // 8 KB: keep it static
       lap_plot_begin(&P, x, y, w, h, 0, 600, -40, 40);     // seconds across, kHz up
       lap_plot_grid(&P, 120, 20, dim);
       lap_plot_line(&P, t0, f0, t1, f1, 1, green);
       lap_plot_dot(&P, t, f, yellow);
       lap_plot_flush(&P);                                  // now it is on the page
       lap_plot_word(&P, 300, 0, "nearest", white);         // words after the flush

   What is drawn last colours the cell. No firmware call newer than API 1.0. */
#ifndef LAP_PLOT_H
#define LAP_PLOT_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_PLOT_CELLS 4096             /* w * h at most; more is cut from the bottom */

typedef struct {
    int x, y, w, h;                     /* cells */
    float x0, x1, y0, y1;               /* left, right, bottom, top, in your units */
    uint8_t dot[LAP_PLOT_CELLS], ink[LAP_PLOT_CELLS];
} lap_plot_t;

/* False when there is no room or an axis has no length. x1 may lie left of x0. */
bool lap_plot_begin(lap_plot_t *p, int x, int y, int w, int h, float x0, float x1, float y0, float y1);
/* Where a point falls, in dots from the top left (w * 2 by h * 4). May lie outside. */
void lap_plot_xy(const lap_plot_t *p, float vx, float vy, int *px, int *py);
void lap_plot_px(lap_plot_t *p, int px, int py, uint8_t attr);          /* one dot, by dots */
void lap_plot_dot(lap_plot_t *p, float vx, float vy, uint8_t attr);
void lap_plot_mark(lap_plot_t *p, float vx, float vy, uint8_t attr);    /* three by three, to be seen */
/* every: 1 a solid line, 3 one dot in three. */
void lap_plot_line(lap_plot_t *p, float ax, float ay, float bx, float by, int every, uint8_t attr);
void lap_plot_column(lap_plot_t *p, float vx, float from, float to, uint8_t attr);
/* n values spread over the whole width, joined; NAN leaves a hole. */
void lap_plot_trace(lap_plot_t *p, const float *v, int n, uint8_t attr);
/* Dotted lines at whole steps; 0 leaves an axis out. */
void lap_plot_grid(lap_plot_t *p, float step_x, float step_y, uint8_t attr);
void lap_plot_flush(lap_plot_t *p);
/* Words beside a point, kept inside the area. */
void lap_plot_word(const lap_plot_t *p, float vx, float vy, const char *text, uint8_t attr);

/* A step of 1, 2 or 5 that cuts `span` into at most `most` parts. */
float lap_plot_step(float span, int most);
/* 0..1 as a colour (dark blue to white) and as a character (' ' to '#'). */
uint8_t lap_plot_heat(float f);
char lap_plot_ink(float f);

#ifdef __cplusplus
}
#endif
#endif
