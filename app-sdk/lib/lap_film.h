/* A whole sitting on one page: what each frequency did since the start, newest
   on top, however long that is. Slots are short at first; when all are used,
   two become one and each takes twice as long. A slot keeps the highest level,
   so a blip of a tenth of a second is still there after ten hours.

       static lap_film_t F;
       lap_film_init(&F, malloc(lap_film_bytes(256, 240)), 256, 240, 250, floor_db - 10);
       each new spectrum line:  lap_film_add(&F, db, 512, lap_millis());
       in draw():               lap_film_draw(&F, x, y, w, h, floor_db + 10, floor_db + 60);
       a finger on it:          lap_film_pick(&F, w, h, col, row, &p) says what that was.

   Time in which nothing was fed stays empty, time that was quiet is a field of
   faint dots. Caller's memory, no firmware call newer than API 1.0. */
#ifndef LAP_FILM_H
#define LAP_FILM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int bins, slots;
    uint8_t *v;                             /* slots x bins: 0 not listened, else 1 + dB over the bottom */
    float bottom;
    uint32_t slot_ms, first_ms, last_ms;    /* as it is now; as it began */
    uint64_t ms;                            /* since the start */
    int used;                               /* slots begun */
} lap_film_t;

size_t lap_film_bytes(int bins, int slots);
/* slots: an even number. */
bool lap_film_init(lap_film_t *f, void *mem, int bins, int slots, uint32_t slot_ms, float bottom_db);
void lap_film_clear(lap_film_t *f);
/* n values, as many as the film has bins or more: the highest of each group is kept. */
void lap_film_add(lap_film_t *f, const float *db, int n, uint32_t now_ms);
/* The radio was tuned up by so many of the film's bins. */
void lap_film_shift(lap_film_t *f, int bins);
/* The highest level in slots s0..s1-1 (0 the oldest) and bins b0..b1-1. NAN: not listened. */
float lap_film_max(const lap_film_t *f, int s0, int s1, int b0, int b1);

/* lit_db and up is drawn, coloured up to hot_db. */
void lap_film_draw(const lap_film_t *f, int x, int y, int w, int h, float lit_db, float hot_db);
/* How long ago the top of a row of that picture was, in ms; past the start: more than f->ms. */
uint64_t lap_film_row_ms(const lap_film_t *f, int h, int row);
typedef struct { int bin; float db; uint64_t ago_ms; uint32_t span_ms; int col, row; } lap_film_spot_t;
/* The strongest thing within one cell of (col, row), both counted from the picture's corner. False: nothing was heard there. */
bool lap_film_pick(const lap_film_t *f, int w, int h, int col, int row, lap_film_spot_t *out);
/* One frequency through the sitting: n values, oldest first, NAN where not listened. Returns n. */
int lap_film_lane(const lap_film_t *f, int b0, int b1, float *out, int n);

#ifdef __cplusplus
}
#endif
#endif
