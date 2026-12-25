/* How strong it was which way: levels by direction, drawn round a point, and
   what they say. For an antenna turned on the spot, or you turning with it.

       static lap_polar_t T;
       lap_polar_clear(&T);
       each reading:  lap_polar_put(&T, heading_deg, level_db);
       draw:          lap_polar_fig_t f;
                      lap_polar_read(&T, &f);            // strongest way, width, front to back
                      lap_polar_begin(&plot, x, y, w, h);
                      lap_polar_rings(&plot, 3, dim);
                      lap_polar_shape(&plot, &T, 0, f.top_db - 30, f.top_db, green);
                      lap_polar_ray(&plot, heading_deg, 0, 1, white);
                      lap_plot_flush(&plot);

   Directions run clockwise, 0 is up. The reading of the numbers is pure; the
   drawing uses lap_plot.h. */
#ifndef LAP_POLAR_H
#define LAP_POLAR_H
#include "lap_plot.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_POLAR_WAYS 72                       /* 5 degrees each */

typedef struct {
    float db[LAP_POLAR_WAYS];
    uint8_t n[LAP_POLAR_WAYS];                  /* readings, 0: not turned that way yet */
} lap_polar_t;

typedef struct {
    int heard;                                  /* ways, of LAP_POLAR_WAYS */
    bool clear;                                 /* at least half a turn, 4 dB between the ways, and a pattern and not a flutter */
    float top_db, top_deg;                      /* strongest */
    float low_db, low_deg;                      /* weakest */
    float width_deg;                            /* between the two ways 3 dB below the strongest; 0 not known */
    float back_db;                              /* strongest over the opposite way; 0 not known */
} lap_polar_fig_t;

void lap_polar_clear(lap_polar_t *p);
/* A sender that pauses does not pull its way down at once: up fast, down slowly. */
void lap_polar_put(lap_polar_t *p, float deg, float db);
/* The level that way, between its neighbours; NAN where nothing was read. */
float lap_polar_at(const lap_polar_t *p, float deg);
void lap_polar_read(const lap_polar_t *p, lap_polar_fig_t *out);

/* A round area in the box: radius 1 touches its nearer edge. */
bool lap_polar_begin(lap_plot_t *plot, int x, int y, int w, int h);
void lap_polar_rings(lap_plot_t *plot, int rings, uint8_t attr);
/* The outline, lo in the middle and hi at the rim, turned back by `up` degrees
   (your heading, to have it ahead of you; 0 for north up). every as in lap_plot_line. */
void lap_polar_shape(lap_plot_t *plot, const lap_polar_t *p, float up, float lo, float hi, int every, uint8_t attr);
void lap_polar_ray(lap_plot_t *plot, float deg, float from, float to, int every, uint8_t attr);
/* The cell a point falls in, for letters round the rim. */
void lap_polar_cell(const lap_plot_t *plot, float deg, float r, int *col, int *row);

#ifdef __cplusplus
}
#endif
#endif
