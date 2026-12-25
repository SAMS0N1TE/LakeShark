/* The channel with nobody on it, for LAKE TV's AIM page: the level reads the
   receive task takes anyway when 40 ms went by without a packet, put together
   to one look every half second. It asks the radio for nothing by itself, so
   a station that comes back loses no packet to it. */
#pragma once
#include <stdbool.h>
#include <string.h>
#include "tv_lab.h"

#define TV_AIR_SILENT_US 1000000   /* no packet for this long first */
#define TV_AIR_LOOK_US    480000
#define TV_AIR_MIN_READS  4

typedef struct { int64_t began; int sum, n, lo, hi; } tv_air_look_t;

/* A packet, whole or broken, or a retune: what was read belongs to nobody. */
static inline void tv_air_drop(tv_air_look_t *l) { l->n = 0; }

/* One level read in half dB, `heard` the last packet's time. -> a look was
   finished. It ends before this read is added: the reads in it all have a
   later moment without a packet behind them. */
static inline bool tv_air_read(tv_air_look_t *l, tv_lab_air_t *air, int64_t now, int64_t heard, int half_dbm, uint32_t broken)
{
    if (now - heard < TV_AIR_SILENT_US) { l->n = 0; return false; }
    bool done = false;
    if (l->n >= TV_AIR_MIN_READS && now - l->began >= TV_AIR_LOOK_US) {
        air->lo_dbm = (int16_t)(l->lo / 2);
        air->hi_dbm = (int16_t)(l->hi / 2);
        air->mean_dbm = (int16_t)(l->sum / l->n / 2);
        air->broken = broken;
        air->serial++;
        l->n = 0;
        done = true;
    }
    if (!l->n) { l->began = now; l->sum = 0; l->lo = l->hi = half_dbm; }
    if (half_dbm < l->lo) l->lo = half_dbm;
    if (half_dbm > l->hi) l->hi = half_dbm;
    l->sum += half_dbm;
    l->n++;
    return done;
}
