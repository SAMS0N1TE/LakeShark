/* One transmission given as its frequency, 50000 values a second, on the
   SX1262: anything of constant level (FSK, GFSK, 4FSK, NFM), without a break in
   the carrier or a jump in its phase. A change lands on that grid; of changes
   closer than 40 us some are left out, and about 17000 a second got through on
   the board. The LR2021 has an I/Q input for this (ls_lora_iq_send). */
#ifndef LS_FREQ_TX_H
#define LS_FREQ_TX_H
#include <stddef.h>
#include <stdint.h>
#include "ls_sx_slope.h"

#define LS_FREQ_TX_RATE 50000u
#define LS_FREQ_TX_HZ 2                 /* a value of 1 is 2 Hz off `hz` */
#define LS_FREQ_TX_MAX 30000            /* 60 kHz to either side */
#define LS_FREQ_TX_MAX_VALUES (2u * LS_FREQ_TX_RATE)

/* Samples of a steady level at 4800 to 1000000 a second into values. 0 with
   *why when their level changes or they reach further than LS_FREQ_TX_MAX. */
size_t ls_freq_from_iq8(const int8_t *iq, size_t pairs, uint32_t rate, int16_t *out, size_t cap, const char **why);

/* The interrupt wrote ring[r]; how many values on is the next one worth writing?
   At least `least`, then past those that are the same, 32 at most. */
#define LS_FREQ_TX_RUN 32u
static inline __attribute__((always_inline)) unsigned
ls_freq_tx_run(const int16_t *ring, unsigned size, unsigned r, unsigned left, unsigned least)
{
    unsigned n = least;
    while (n < left && n < LS_FREQ_TX_RUN && ring[(r + n) % size] == ring[r % size]) n++;
    return n;
}

typedef struct {
    unsigned percent;                   /* of a core, inside the interrupt */
    unsigned late;                      /* values that were not there in time */
    unsigned every_us, behind_us;       /* on average: between two writes, from the alarm to the write */
} ls_freq_tx_cost_t;

#if LS_BOARD_DEVIATION
/* Blocks for the length of it. The caller holds the mesh's radio. */
esp_err_t ls_freq_tx_send(uint32_t hz, int dbm, const int16_t *values, size_t n);
/* How the last one went. */
void ls_freq_tx_cost(ls_freq_tx_cost_t *out);
#else
static inline void ls_freq_tx_cost(ls_freq_tx_cost_t *out) { *out = (ls_freq_tx_cost_t){ 0 }; }
static inline esp_err_t ls_freq_tx_send(uint32_t hz, int dbm, const int16_t *values, size_t n)
{ (void)hz; (void)dbm; (void)values; (void)n; return ESP_ERR_NOT_SUPPORTED; }
#endif
#endif
