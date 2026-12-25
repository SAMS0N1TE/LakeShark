/* How often each level was there: a spectrum's whole behaviour in one picture.
   A peak-hold line says how strong something once was; a cloud also says
   whether it is always there or came once. A signal that showed up for a
   moment stays as a ghost in LAP_CLOUD_RARE's colour.

       static lap_cloud_t C;
       void *mem = malloc(lap_cloud_bytes(512, 100));
       lap_cloud_init(&C, mem, 512, 100, floor_db - 10, 1.0f);   // from there up, 1 dB steps
       each new spectrum line:  lap_cloud_add(&C, db);
       in draw():               lap_cloud_draw(&C, x, y, w, h, lo, hi, floor_db + 10, db);

   A line of 512 values costs 512 additions, whatever the size of the picture.
   Caller's memory, no firmware call newer than API 1.0. */
#ifndef LAP_CLOUD_H
#define LAP_CLOUD_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int bins, levels;
    float bottom, step;                     /* dB of the lowest level, dB from one to the next */
    float *hit, *seen;                      /* weight of each level of each bin; of each bin in all */
    float w, grow, keep;                    /* what the next line weighs */
    uint32_t lines;
} lap_cloud_t;

size_t lap_cloud_bytes(int bins, int levels);
bool lap_cloud_init(lap_cloud_t *c, void *mem, int bins, int levels, float bottom_db, float step_db);
void lap_cloud_clear(lap_cloud_t *c);
/* 0 forgets nothing. Otherwise a line counts for less and less, and is gone after about three times `lines`. */
void lap_cloud_memory(lap_cloud_t *c, float lines);
void lap_cloud_add(lap_cloud_t *c, const float *db);
/* The radio was tuned up by so many bins: what is still in the span stays, the rest starts empty. */
void lap_cloud_shift(lap_cloud_t *c, int bins);

/* 0..1: the share of its time bin `bin` was at `db` or above. Below 0: never listened there. */
float lap_cloud_share(const lap_cloud_t *c, int bin, float db);
/* The level half the time is under, and the highest one kept. NAN when never listened there. */
float lap_cloud_usual(const lap_cloud_t *c, int bin);
float lap_cloud_top(const lap_cloud_t *c, int bin);

/* The picture, two dots across and four down a cell. What was there less than
   one time in a hundred at `rare_db` or above gets the rare colour; under it,
   seldom levels are the edge of the noise and stay dark blue. live: the newest
   line on top of it, or NULL. */
void lap_cloud_draw(const lap_cloud_t *c, int x, int y, int w, int h, float lo_db, float hi_db, float rare_db,
                    const float *live);
/* Columns for a share a bin (0..1) on a log scale from 0.1 % to 100 %. */
void lap_cloud_often(const float *share, int bins, int x, int y, int w, int h);

/* The colours and from which share on each one starts, for a legend. */
#define LAP_CLOUD_INKS 6
#define LAP_CLOUD_RARE 0x0D                 /* bright magenta on black */
float lap_cloud_from(int ink);
uint8_t lap_cloud_ink(float share);

#ifdef __cplusplus
}
#endif
#endif
