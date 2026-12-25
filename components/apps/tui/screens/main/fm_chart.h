/* A round chart of what has been heard: you in the middle when the GPS has a
   fix, otherwise the middle of what was heard. Rings stand at round
   distances in the board's own units. AIS and APRS draw on it. */
#ifndef FM_CHART_H
#define FM_CHART_H
#include <stdbool.h>
#include "../../ls_tui_ui.h"

typedef struct {
    tui_rect in;        /* cells */
    int w, h;           /* braille dots: 2 a column, 4 a row */
    double lat, lon;    /* the middle */
    double m_dot;       /* metres a dot is tall */
    double asp;         /* a dot's width over its height */
    bool here;          /* the middle is where the board is */
} fm_chart_t;

/* A chart over `in` that holds every one of the n places, then `zoom` steps
   closer. False when there is nothing to stand it on. */
bool fm_chart_fit(fm_chart_t *c, tui_rect in, bool here, double lat, double lon,
                  const double (*at)[2], int n, int zoom, double asp);
void fm_chart_xy(const fm_chart_t *c, double lat, double lon, int *x, int *y);
/* A point `m` metres from (x, y) along `deg`. */
void fm_chart_go(const fm_chart_t *c, int x, int y, double deg, double m, int *x1, int *y1);
/* The distance between rings, in metres: 1, 2 or 5 of a round unit. */
double fm_chart_ring(const fm_chart_t *c, bool imperial);
/* Rings and axes, on an open braille canvas; the words go on after it is
   flushed. */
void fm_chart_ground(const fm_chart_t *c);
/* The middle and north, kept clear of names (after fk_label_begin); then the
   ring distances, last, where a name has left them room. */
void fm_chart_middle(tui_surface *sf, const fm_chart_t *c);
void fm_chart_words(tui_surface *sf, const fm_chart_t *c);

/* How near a mover at (east, north) metres going (ve, vn) metres a second
   comes to the middle, and when. False when it is moving away or still. */
bool fm_chart_pass(double e, double n, double ve, double vn, double *m, double *s);
#endif
