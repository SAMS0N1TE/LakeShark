/* A round chart of what was heard, and names on a picture that never run into
   each other. You are in the middle when the board knows where it is, or the
   middle is what was heard. Rings stand at round distances: 1, 2 or 5 of a
   unit. The harbour and station pages of RECEIVER draw the same way.

       static lap_chart_t C;                              // 6 KB: keep it static
       double at[8][2] = { { lat, lon }, ... };           // degrees
       if (lap_chart_fit(&C, x, y, w, h, here, my_lat, my_lon, at, n, 0)) {
           lap_chart_ground(&C, imperial, LAP_ATTR(LAP_BLUE, LAP_BLACK), dim);
           lap_chart_xy(&C, lat, lon, &px, &py);          // dots, 2 x 4 a cell
           lap_chart_dot(&C, px, py, attr);
           lap_chart_flush(&C);                           // the dots go on the page
           lap_chart_middle(&C, white);                   // N, and (@) where you are
           lap_chart_name(&C, px, py, attr, "WX0XYZ", false);
           lap_chart_rings(&C, imperial, blue);           // last: where there is room
       }

   All of it is for draw(). No firmware call newer than API 1.1. */
#ifndef LAP_CHART_H
#define LAP_CHART_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_CHART_CELLS 3072            /* w * h at most: 64 x 48, 96 x 32.. */
#define LAP_CHART_NAMES 40              /* words kept apart */

typedef struct {
    int x, y, w, h;                     /* cells */
    double lat, lon;                    /* the middle */
    double m_dot, asp;                  /* metres a dot is tall; a dot's width over its height */
    bool here;                          /* the middle is where the board is */
    int names;
    struct { int16_t x, y, w; } name[LAP_CHART_NAMES];
    uint8_t dot[LAP_CHART_CELLS], ink[LAP_CHART_CELLS];
} lap_chart_t;

/* A chart over the cells x, y, w, h that holds all n places, then `zoom` steps
   closer (below 0: wider). A larger area than LAP_CHART_CELLS is cut from the
   bottom. False when there is nothing to stand it on, or no room. */
bool lap_chart_fit(lap_chart_t *c, int x, int y, int w, int h, bool here, double lat, double lon,
                   const double (*at)[2], int n, int zoom);
void lap_chart_xy(const lap_chart_t *c, double lat, double lon, int *px, int *py);
/* A point `m` metres from dot (px, py) along `deg`. */
void lap_chart_go(const lap_chart_t *c, int px, int py, double deg, double m, int *px1, int *py1);
double lap_chart_ring(const lap_chart_t *c, bool imperial);     /* metres between rings */

void lap_chart_dot(lap_chart_t *c, int px, int py, uint8_t attr);
/* Every `every`th dot of a line: 1 is a solid one. */
void lap_chart_line(lap_chart_t *c, int px0, int py0, int px1, int py1, int every, uint8_t attr);
void lap_chart_ground(lap_chart_t *c, bool imperial, uint8_t rings, uint8_t axes);
void lap_chart_flush(lap_chart_t *c);

/* Words, after the flush. A name goes beside its dot, on whichever side is
   free; false when every side is taken and it is not `must`. lap_chart_keep
   holds cells of your own free of them. */
void lap_chart_keep(lap_chart_t *c, int x, int y, int w);
void lap_chart_middle(lap_chart_t *c, uint8_t attr);
bool lap_chart_name(lap_chart_t *c, int px, int py, uint8_t attr, const char *text, bool must);
void lap_chart_rings(lap_chart_t *c, bool imperial, uint8_t attr);

/* How near a mover (east, north) metres off, going (ve, vn) metres a second,
   comes to the middle, and in how many seconds. False when it is moving away
   or standing still. */
bool lap_chart_pass(double e, double n, double ve, double vn, double *m, double *s);

#ifdef __cplusplus
}
#endif
#endif
