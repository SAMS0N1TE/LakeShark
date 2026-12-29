/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_CELL_WALK_H
#define LS_CELL_WALK_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Which channel to look at next, at what gain, and for how long: the policy
 * of a walk over a band, without a receiver in it. */

/* Total receiver gain in dB (HackRF LNA + VGA, the amplifier off), always
 * even. ac_power is I and Q power about their means in converter codes
 * squared, rail the share of samples at full scale. */
#define CELL_GAIN_START 64
#define CELL_GAIN_LOW 16
#define CELL_GAIN_HIGH 98
int cell_gain_next(int db, float ac_power, float rail);
/* False when the capture is worth taking again at another gain. */
bool cell_gain_good(float ac_power, float rail);
/* The setting, in tenths on the scale the receivers share, that gives the
 * HackRF this much (ls_hackrf_gain_from_setting doubles it). */
int cell_gain_setting(int db);

#define CELL_WALK_MAX 400
#define CELL_WALK_EXTRA 4               /* more looks while a cell is still unread */
typedef struct {
    uint32_t hz;
    uint8_t gain;                       /* 0 until looked at */
    uint8_t quiet;                      /* visits in a row with no cell */
    bool checked;                       /* usable capture this round */
    bool stuck;                         /* the last visit's extra looks did not read everything */
} cell_stop_t;
typedef struct {
    cell_stop_t stop[CELL_WALK_MAX];
    unsigned n, at, round, extra;
    int gain;                           /* of the last good capture anywhere */
    bool started, again, regained;
} cell_walk_t;
/* At a round boundary, consume coverage for planned rows. */
uint32_t cell_walk_covered(cell_walk_t *w, uint32_t planned);
void cell_walk_begin(cell_walk_t *w);
/* Adds a channel once; false when full. */
bool cell_walk_add(cell_walk_t *w, uint32_t hz);
/* The next look. Channels quiet twice in a row wait for every fourth round.
 * False with no channels. */
bool cell_walk_next(cell_walk_t *w, uint32_t *hz, int *gain_db);
/* What the look gave: whether it is usable, how many cells it held, how many
 * of those still lack a number they could give. */
void cell_walk_done(cell_walk_t *w, bool usable, unsigned cells, unsigned unread, float ac_power, float rail);
#ifdef __cplusplus
}
#endif
#endif
