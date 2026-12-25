/* Which channels of a list are alive. You go round the list and hand over the
   level of each; it finds the noise beside every channel, says who is on the
   air now, and keeps when each one was heard, for how long and at which hours
   of the last 14 days. Two parts: K goes on the card, N is only for now.

       static lap_alive_t K;  static lap_alive_now_t N;        // 31 KB and 40 KB, zeroed is empty
       lap_alive_list(&K, &N, hz, n);                          // in rising order; what is known of them stays
       lap_alive_level(&N, i, tenths_dbm);                     // each one of the round
       lap_alive_round(&K, &N, from, to, ms, day, hour, min);  // from..to-1 were looked at; lap_week_day, 0 for no clock
       N.c[i].open, lap_alive_over(&N, i), lap_alive_days(&K, i)

   The noise is the lower quarter of the levels within 15 MHz, so a carrier that
   never stops counts as alive too. With fewer than four neighbours it is the
   lowest level the channel itself ever had. A channel opens 8 dB above it and
   closes 5 dB above it; when a round takes less than 2.5 s one look alone is
   not believed. */
#ifndef LAP_ALIVE_H
#define LAP_ALIVE_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_ALIVE_MAX 512
#define LAP_ALIVE_DAYS 14
#define LAP_ALIVE_LINE 60
typedef struct {
    uint32_t hz, day, air_s;                /* day, min: last heard; day 0: never, or without a clock */
    uint16_t min, times;
    uint8_t hours[LAP_ALIVE_DAYS][3];       /* a bit an hour, beside K.days */
    uint8_t flags, spare;                   /* flags are yours */
} lap_alive_one_t;
typedef struct {
    uint32_t n, look_s;                     /* seconds listened in all */
    uint32_t days[LAP_ALIVE_DAYS];          /* today is days[0] */
    uint8_t looked[LAP_ALIVE_DAYS][3];
    lap_alive_one_t c[LAP_ALIVE_MAX];
} lap_alive_t;
typedef struct {
    int16_t level, base, low;               /* tenths of a dBm; INT16_MIN: not looked at yet */
    uint8_t open, count;                    /* count: looks in a row above the noise */
    uint16_t air_ms;
    uint32_t heard_ms;                      /* when last, 0 not since the start */
    uint8_t line[LAP_ALIVE_LINE];           /* dB over the noise, the highest of each stretch; 255 not looked at. line[0] is now */
} lap_alive_chan_t;
typedef struct {
    uint32_t line_ms, turned_ms, round_ms, look_ms;     /* line_ms: a stretch, 5 s unless you set it */
    lap_alive_chan_t c[LAP_ALIVE_MAX];
} lap_alive_now_t;

int lap_alive_list(lap_alive_t *k, lap_alive_now_t *n, const uint32_t *hz, int count);     /* how many it took */
void lap_alive_level(lap_alive_now_t *n, int i, int tenths_dbm);
void lap_alive_round(lap_alive_t *k, lap_alive_now_t *n, int from, int to, uint32_t ms, uint32_t day, int hour, int minute);
int lap_alive_over(const lap_alive_now_t *n, int i);        /* dB over the noise, -1 not looked at yet */
int lap_alive_days(const lap_alive_t *k, int i);            /* on how many of the 14 days it was heard */
int lap_alive_looked(const lap_alive_t *k);                 /* on how many somebody listened */
bool lap_alive_is(const lap_alive_t *k, const lap_alive_now_t *n, int i);      /* heard on one of them, or since the start */
/* -1 nobody listened in that hour, 0 quiet, 1 heard. back: 0 today. */
int lap_alive_hour(const lap_alive_t *k, int i, int back, int hour);

#ifdef __cplusplus
}
#endif
#endif
