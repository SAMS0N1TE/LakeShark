/* Streaming P25 Phase 1 transmit for radio B (lrb_p25tx.c), used by the
   voice gateway (`lrb voice start <MHz> ... p25tx`). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct lrb_p25s lrb_p25s_t;

lrb_p25s_t *lrb_p25s_open(unsigned nac, unsigned tg, unsigned long src);
void lrb_p25s_close(lrb_p25s_t *s);
bool lrb_p25s_busy(lrb_p25s_t *s);
void lrb_p25s_hdu(lrb_p25s_t *s);                                   /* new call; worker idle */
void lrb_p25s_tdu(lrb_p25s_t *s);                                   /* end of call; worker idle */
bool lrb_p25s_ldu(lrb_p25s_t *s, const int16_t *pcm, unsigned n);  /* <= 1440 samples, async */
unsigned lrb_p25s_backlog(lrb_p25s_t *s);                           /* symbols not yet rendered */
size_t lrb_p25s_render(lrb_p25s_t *s, int16_t *out, size_t max, bool flush);
typedef struct {
    unsigned ldus, late, stack_free;   /* late: an LDU finished after B ran dry */
    float enc_ms, enc_max;             /* to encode one LDU: last, worst */
} lrb_p25s_stats_t;
void lrb_p25s_stats(lrb_p25s_t *s, lrb_p25s_stats_t *o);
