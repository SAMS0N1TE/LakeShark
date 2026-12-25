/* What was on the air here: bursts that follow each other closely are one
 * transmission, with its own frequency, length and shape, and lap_due says
 * which of them come again and when. Pure (no lap_* calls of the firmware), so
 * tests/test_air.c drives it with made-up signals. */
#ifndef AIR_H
#define AIR_H

#include "burst_det.h"
#include "lap_due.h"

enum { AIR_WIDE = 200, AIR_KEEP = 6, AIR_RING = 32768, AIR_NEWS = 8, AIR_PULSES = 64, AIR_ONCE = 4 };

/* The shape of a transmission: AIR_WIDE columns over len_us, each the loudest
   reading in it, in half dB over the floor. */
typedef struct { int64_t t_us; uint32_t len_us; uint8_t v[AIR_WIDE]; } air_shape_t;

typedef struct {
    int id;                     /* the lap_due sender these belong to */
    int n, head;
    air_shape_t shape[AIR_KEEP];
    bool gone;                  /* it was said that it stopped */
} air_sender_t;

typedef struct {
    bool on, run_on;            /* run_on: pulses that never pause, each one counts for itself */
    int64_t start_us, end_us;
    int pulses, npulse;
    burst_t pulse[AIR_PULSES];
    float re, im, peak;
} air_open_t;

enum { AIR_GONE = 1, AIR_BACK };
typedef struct { int kind, sender, missed; int64_t t_us; } air_news_t;

typedef struct {
    burst_level_t *lvl;
    uint32_t join_us;           /* quieter for longer than this ends a transmission */
    int64_t t0, t;              /* listening since; the newest reading */
    /* what is on the air: up to four at once, told apart by their frequency */
    air_open_t open[AIR_ONCE];
    int64_t over_us;            /* the first of them is over then, when nothing more of it comes */
    float re, im;               /* the pulse now */
    int seen;                   /* readings in them */
    float quiet_re, quiet_im;   /* what the receiver adds by itself: its zero line */
    uint8_t level[AIR_RING];    /* the last readings, in half dB over the floor */
    uint8_t whose[AIR_RING];    /* 1 and up: the open[] whose pulse it was */
    uint32_t nread;
    uint32_t reading_us;
    /* what came of it */
    uint32_t count;             /* transmissions */
    int last;                   /* the sender of the newest one, -1 */
    int64_t last_us;
    uint32_t last_len_us;
    lap_due_t due;
    air_sender_t s[LAP_DUE_SENDERS];
    air_news_t news[AIR_NEWS];
    int nnews;
} air_t;

void air_start(air_t *a, burst_level_t *lvl, uint32_t join_us);
/* One reading: before is whether the detector had a burst open, b the burst that ended with it or NULL. */
void air_reading(air_t *a, int64_t t_us, float db, const float turn[2], bool before, const burst_det_t *d, const burst_t *b);
/* Who stayed away for longer than its own record explains, said once. Call it now and then. */
void air_watch(air_t *a);
/* A sender's newest shapes, 0 the last; NULL past what is kept. */
const air_shape_t *air_shape(const air_t *a, int sender, int back);
/* How alike two shapes are, 0 to 1, moved against each other by a few columns at most. */
float air_alike(const air_shape_t *x, const air_shape_t *y);
/* How many misses in a row chance would give a sender less than once in a thousand times. */
int air_patience(const lap_due_sender_t *s);

#endif
