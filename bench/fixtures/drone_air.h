/* A made-up air for the DRONES rules: every sender is a stream of bursts with
   a centre, a width, a level and, for LoRa, a spreading factor. Receivers ask
   what is on the air at an instant or what began in an interval, on a clock
   that only moves forward.

   NOTHING HERE IS A RECORDING. Timing comes from public figures (named beside
   each sender), levels and how many there are is chosen. The bench shows which
   rule breaks and how, never how often that happens in a real street. */
#ifndef DRONE_AIR_H
#define DRONE_AIR_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "ls_test.h"

#define AIR_MAX 400

typedef enum {
    AIR_BEACON, AIR_WIFI, AIR_BT, AIR_BLE_ADV, AIR_OVEN, AIR_ZIGBEE,
    AIR_LORA_FIXED, AIR_LORAWAN_UP, AIR_LORAWAN_DOWN, AIR_METER, AIR_GRID,
    AIR_ELRS24, AIR_ELRS900, AIR_CRSF, AIR_TELEM, AIR_OFDM
} air_kind_t;

typedef struct {
    air_kind_t kind;
    ls_rng_t rng;
    float mhz, bw, dbm;         /* now: the current burst's */
    float home, level, load;    /* what it was made with */
    int64_t from, to;           /* the current burst */
    int64_t from0;              /* it is silent before this */
    int64_t busy_to;            /* AIR_WIFI: the train of packets ends */
    int64_t preamble_us;        /* LoRa */
    unsigned sf, rate, n;       /* LoRa SF; packets a second; packets sent */
    float lbw;                  /* LoRa width, kHz */
    uint8_t list[100];          /* a hopper's channels in this round's order */
} air_tx_t;

typedef struct { air_tx_t tx[AIR_MAX]; int n; ls_rng_t rng; } air_t;

static inline float air_u(ls_rng_t *r) { return (float)(ls_rng_u32(r) / 4294967296.0); }
static inline float air_in(ls_rng_t *r, float a, float b) { return a + (b - a) * air_u(r); }
static inline int64_t air_exp(ls_rng_t *r, float mean_us) { return (int64_t)(-logf(1.0f - air_u(r)) * mean_us) + 1; }

static inline float air_lora_us(unsigned sf, float khz, float symbols) { return symbols * (float)(1u << sf) * 1000.0f / khz; }

/* The hop'th channel: every channel once a round, each round in a new order. A
   fixed step through the list would walk in time with a scanner's own steps. */
static unsigned air_hop(air_tx_t *e, unsigned hop, unsigned chans)
{
    if (hop % chans == 0) {
        for (unsigned i = 0; i < chans; i++) e->list[i] = (uint8_t)i;
        for (unsigned i = chans - 1; i; i--) {
            const unsigned j = ls_rng_u32(&e->rng) % (i + 1);
            const uint8_t was = e->list[i];
            e->list[i] = e->list[j]; e->list[j] = was;
        }
    }
    return e->list[hop % chans];
}

/* The burst after the current one. */
static void air_next(air_tx_t *e)
{
    ls_rng_t *r = &e->rng;
    const int64_t t = e->to;
    e->dbm = e->level;
    switch (e->kind) {
    case AIR_BEACON:            /* every 102.4 ms, about 300 bytes at 1 Mb/s */
        e->from += 102400;
        e->to = e->from + 2400;
        break;
    case AIR_WIFI: {            /* trains of packets; one packet is at most 5.484 ms on the air */
        if (t >= e->busy_to) {
            const float on = e->load > .8f ? 900000.0f : 60000.0f;
            const int64_t gap = air_exp(r, on * (1 - e->load) / e->load);
            e->from = t + gap;
            e->busy_to = e->from + air_exp(r, on);
        } else {
            e->from = t + (int64_t)air_in(r, 40, 300);
        }
        e->to = e->from + (int64_t)air_in(r, 200, 5484);
        e->dbm = e->level + air_in(r, -3, 3);
        break;
    }
    case AIR_BT:                /* 79 channels, slots of 625 us, music: five slots every 15 ms or so */
        e->from += 625 * (int64_t)(16 + 8 * (ls_rng_u32(r) & 1));
        e->to = e->from + 2870;
        e->mhz = 2402.0f + (float)(ls_rng_u32(r) % 79);
        break;
    case AIR_BLE_ADV:           /* 37, 38, 39 one after the other, then the interval plus up to 10 ms */
        if (++e->n % 3) e->from += 600;
        else e->from += (int64_t)(e->load * 1000) + (int64_t)air_in(r, 0, 10000);
        e->to = e->from + 350;
        e->mhz = e->n % 3 == 0 ? 2402 : e->n % 3 == 1 ? 2426 : 2480;
        break;
    case AIR_OVEN:              /* half of each 60 Hz cycle one tone, which drifts `load` MHz up on the way */
        e->from += 16667;
        e->to = e->from + 8000;
        e->mhz = e->home + air_in(r, -4, 4);
        break;
    case AIR_ZIGBEE:
        e->from = t + air_exp(r, e->load * 1000);
        e->to = e->from + (int64_t)air_in(r, 600, 4200);
        break;
    case AIR_LORA_FIXED:        /* a mesh: one channel, `load` seconds between packets */
        e->from = t + air_exp(r, e->load * 1e6f);
        e->to = e->from + (int64_t)air_lora_us(e->sf, e->lbw, air_in(r, 40, 180));
        e->dbm = e->level + air_in(r, -25, 0);
        break;
    case AIR_LORAWAN_UP:        /* 902.3 + 0.2 n, 125 kHz, a network uses eight of the 64 */
        e->from = t + air_exp(r, e->load * 1e6f);
        e->sf = 7 + ls_rng_u32(r) % 4;
        e->to = e->from + (int64_t)air_lora_us(e->sf, 125, air_in(r, 30, 60));
        e->mhz = 902.3f + .2f * (float)(8 + ls_rng_u32(r) % 8);
        e->dbm = e->level + air_in(r, -30, 0);
        break;
    case AIR_LORAWAN_DOWN:      /* 923.3 + 0.6 n, 500 kHz: the ELRS raster to the kHz */
        e->from = t + air_exp(r, e->load * 1e6f);
        e->sf = 7 + ls_rng_u32(r) % 4;
        e->to = e->from + (int64_t)air_lora_us(e->sf, 500, air_in(r, 30, 80));
        e->preamble_us = (int64_t)air_lora_us(e->sf, 500, 12);
        e->mhz = 923.3f + .6f * (float)(ls_rng_u32(r) % 8);
        break;
    case AIR_METER:             /* 96 bits at 16.384 kb/s, another channel of 910..920 each time */
        e->from = t + air_exp(r, e->load * 1e6f);
        e->to = e->from + 5860;
        e->mhz = 910.0f + .2f * (float)(ls_rng_u32(r) % 50);
        break;
    case AIR_GRID:              /* a power company's own mesh: 902..928, hopping, packets of any length */
        e->from = t + air_exp(r, e->load * 1e6f);
        e->to = e->from + (int64_t)air_in(r, 4000, 90000);
        e->mhz = 902.4f + .4f * (float)(ls_rng_u32(r) % 63);
        e->dbm = e->level + air_in(r, -20, 0);
        break;
    case AIR_ELRS24: case AIR_ELRS900: {
        /* A packet every 1/rate s, another channel every fourth one. */
        const unsigned chans = e->kind == AIR_ELRS24 ? 80 : 40, k = e->n++;
        const unsigned ch = k % 4 ? e->list[k / 4 % chans] : air_hop(e, k / 4, chans);
        e->from += 1000000 / e->rate;
        e->to = e->from + (int64_t)air_lora_us(e->sf, e->lbw, e->kind == AIR_ELRS24 ? 32 : 30);
        e->preamble_us = (int64_t)air_lora_us(e->sf, e->lbw, 10);
        e->mhz = e->kind == AIR_ELRS24 ? 2400.4f + (float)ch : 903.5f + .6f * (float)ch;
        break;
    }
    case AIR_CRSF:              /* a burst at each of `rate` ticks, another channel each time; the timing only */
        e->from += 1000000 / e->rate;
        e->to = e->from + 3600;
        e->mhz = 902.5f + .26f * (float)air_hop(e, e->n, 97);
        e->n++;
        break;
    case AIR_TELEM: {           /* a telemetry radio: two sides take turns of the same length, another of 50 channels each time; `rate` of its turns in 10 s, `load` of one used */
        const int64_t round = 10000000 / e->rate;
        e->from += round;
        e->to = e->from + (int64_t)((float)round / 2 * e->load * air_in(r, .5f, 1));
        e->mhz = 915.25f + .25f * (float)air_hop(e, e->n, 50);
        e->dbm = e->level + air_in(r, -5, 5);
        e->n++;
        break;
    }
    case AIR_OFDM: {            /* a video link: frames of 5 ms, on the air for `load` of each */
        e->from += 5000;
        e->to = e->from + (int64_t)(5000 * e->load);
        e->dbm = e->level + air_in(r, -2, 2);
        break;
    }
    }
}

static air_tx_t *air_add(air_t *a, air_kind_t kind, float mhz, float bw, float dbm, float load)
{
    if (a->n >= AIR_MAX) { ls_fail(__FILE__, __LINE__, "too many senders"); return &a->tx[0]; }
    air_tx_t *e = &a->tx[a->n++];
    memset(e, 0, sizeof(*e));
    ls_rng_seed(&e->rng, ((unsigned long long)ls_rng_u32(&a->rng) << 32 | ls_rng_u32(&a->rng)) + 1);
    e->kind = kind; e->mhz = e->home = mhz; e->bw = bw; e->dbm = e->level = dbm; e->load = load;
    e->from = e->to = -(int64_t)air_in(&e->rng, 0, 100000);
    return e;
}
static air_tx_t *air_add_lora(air_t *a, air_kind_t kind, float mhz, float dbm, float load, unsigned sf, float khz, unsigned rate)
{
    air_tx_t *e = air_add(a, kind, mhz, khz / 1000, dbm, load);
    e->sf = sf; e->lbw = khz; e->rate = rate; e->preamble_us = (int64_t)air_lora_us(sf, khz, 12);
    return e;
}
static void air_begin(air_t *a, unsigned long long seed) { a->n = 0; ls_rng_seed(&a->rng, seed * 7919 + 17); }

/* What an OFDM sender puts beside its own width, dB under its middle: the most
   802.11 allows (20 dB at 11 MHz from the centre of an 18 MHz signal, 28 at 20,
   40 at 30), less `air_clean`, by how much a real one keeps under that. */
static float air_clean = 8;
static float air_skirt(float off, float bw)
{
    const float d = off / bw * 18;
    if (d >= 45) return 200;
    return air_clean + (d < 11 ? (d - 9) * 10 : d < 20 ? 20 + (d - 11) * 8 / 9 : d < 30 ? 28 + (d - 20) * 1.2f : 40);
}

/* The level at instant t through a filter `rbw` wide (MHz) at `mhz`. The part
   of a wide signal that the filter lets through, plus the floor. */
static float air_level(air_t *a, int64_t t, float mhz, float rbw)
{
    double mw = 0;
    for (int i = 0; i < a->n; i++) {
        air_tx_t *e = &a->tx[i];
        while (e->to <= t) air_next(e);
        if (t < e->from || t < e->from0) continue;
        const float at = e->kind == AIR_OVEN ? e->mhz + e->load * (float)(t - e->from) / (float)(e->to - e->from) : e->mhz;
        const float lo = fmaxf(mhz - rbw / 2, at - e->bw / 2), hi = fminf(mhz + rbw / 2, at + e->bw / 2);
        if (hi <= lo) {
            if (e->bw >= 5) mw += pow(10, (e->dbm + 10 * log10f(rbw / e->bw) - air_skirt(fabsf(mhz - at), e->bw) + air_in(&a->rng, -2, 2)) / 10);
            continue;
        }
        /* A short look at a signal wider than the filter reads a few dB up or down. */
        mw += pow(10, (e->dbm + 10 * log10f((hi - lo) / e->bw) + (e->bw > rbw ? air_in(&a->rng, -2, 2) : 0)) / 10);
    }
    const float floor_dbm = -107 + 10 * log10f(rbw) + (air_u(&a->rng) + air_u(&a->rng) + air_u(&a->rng) - 1.5f) * 3;
    return (float)(10 * log10(mw + pow(10, floor_dbm / 10)));
}

/* A LoRa preamble this receiver would lock on that was heard between t0 and
   t1: the same chirp slope, near enough to the centre, loud enough. Also
   counts the wide bursts over the channel in that time, for a detector that
   answers to them by mistake. Time must not go back. */
static bool air_lora(air_t *a, int64_t t0, int64_t t1, float mhz, float khz, unsigned sf, float *dbm, unsigned *wide, float *wide_dbm)
{
    bool heard = false;
    for (int i = 0; i < a->n; i++) {
        air_tx_t *e = &a->tx[i];
        for (;;) {
            if (e->from < t1 && e->to > t0 && e->to >= e->from0) {
                if (e->lbw == khz && e->sf == sf && fabsf(e->mhz - mhz) < khz / 4000 && e->from + e->preamble_us > t0 && e->dbm > -108) {
                    if (!heard || e->dbm > *dbm) *dbm = e->dbm;
                    heard = true;
                } else if (e->bw >= 5 && fabsf(e->mhz - mhz) < e->bw / 2) {
                    (*wide)++;
                    *wide_dbm = fmaxf(*wide_dbm, e->dbm + 10 * log10f(khz / 1000 / e->bw));
                }
            }
            if (e->to > t1) break;
            air_next(e);
        }
    }
    return heard;
}
#endif
