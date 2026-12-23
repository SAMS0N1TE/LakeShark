/* What RF SURVEY says about a walked grid beyond the grid itself: how much
   ground it covers, where a channel was loudest, how its levels spread, an
   estimate for the ground between the cells, and what changed between two
   surveys of the same place. Arithmetic on ls_rfs_grid_t; no screen, radio
   or card. Tests: bench/tests/test_rfs_look.c. */
#ifndef LS_RFS_LOOK_H
#define LS_RFS_LOOK_H

#include <stdbool.h>
#include <stdint.h>
#include "ls_rfs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The cell a place falls in, for a grid nobody may change. */
bool ls_rfs_look_cell(const ls_rfs_grid_t *g, double lat, double lon, int *ix, int *iy);

/* The value at a cell nobody walked, from the walked ones within `reach`
   cells of it, each weighted by one over its distance squared. False for a
   walked cell and where fewer than two are near: one cell is a point, and a
   line from one point goes anywhere. */
bool ls_rfs_look_between(const ls_rfs_grid_t *g, int ix, int iy, int ch, ls_rfs_metric_t m, int reach, float *out);

/* The same for a window of cols x rows cells from (x0, y0), y0 the southern
   row, all at once: near[] is LS_RFS_WALKED for a walked cell that heard the
   channel, else how many walked ones are within reach; val[] is the measured
   value, or the estimate where near[] is 2 or more. `weight` is scratch. */
#define LS_RFS_WALKED 255
void ls_rfs_look_window(const ls_rfs_grid_t *g, int x0, int y0, int cols, int rows, int ch, ls_rfs_metric_t m,
                        int reach, float *val, float *weight, uint8_t *near);

typedef struct {
    int cells;               /* walked */
    int x0, x1, y0, y1;      /* the box they fill */
    double area_m2, box_m2;
    int percent;             /* of the box walked */
    uint32_t rows;           /* kept rows in the cells */
} ls_rfs_cover_t;
bool ls_rfs_look_cover(const ls_rfs_grid_t *g, ls_rfs_cover_t *out);

/* The cell where a channel (-1: any) stood highest. -1 with none. */
int ls_rfs_look_best(const ls_rfs_grid_t *g, int ch, ls_rfs_metric_t m, float *v);

/* How many cells fall in each of `n` equal steps from lo to hi; the ends
   take what lies outside. Answers the cells counted. */
int ls_rfs_look_spread(const ls_rfs_grid_t *g, int ch, ls_rfs_metric_t m, float lo, float hi, uint16_t *bin, int n);

/* The channel of `then` that listens where channel `ch` of `now` does: its
   centre inside the wider of the two. -1 when it has none. */
int ls_rfs_look_same_channel(const ls_rfs_ch_t *now, const ls_rfs_ch_t *then, int nthen);

typedef struct {
    int common;              /* cells both surveys walked */
    int louder, quieter;     /* of those, by LS_RFS_CHANGE_DB or more */
    float mean;              /* dB, later less earlier */
    float most, least;       /* the largest rise and the largest fall */
    int most_cell, least_cell;   /* in the later grid, -1 with none */
} ls_rfs_change_t;
#define LS_RFS_CHANGE_DB 6.0f

/* Later less earlier for every cell of `now`, into `delta[now->count]`, NAN
   where the earlier survey was not or did not hear the channel. The surveys
   may start at different places and use different cells: each cell is looked
   up by where its middle is. `map[i]` is the earlier channel for channel i,
   -1 for none; `ch` -1 compares the loudest of the channels both have. */
bool ls_rfs_look_change(const ls_rfs_grid_t *now, const ls_rfs_grid_t *then, const int *map, int ch,
                        ls_rfs_metric_t m, float *delta, ls_rfs_change_t *out);

#ifdef __cplusplus
}
#endif
#endif
