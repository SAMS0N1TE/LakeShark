#pragma once
/* The host's I/Q gain stepping for the LR2021, apart from the radio so the
   host bench runs the same code: what to do after a drain, and how the
   on-chip route's int8 blocks meet the raw routes' 16-bit thresholds.
   ls_lora_lr20xx.c owns the state and writes the steps to the chip. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LS_IQ_GAIN_AUTO   (-1)
#define LS_IQ_GAIN_CHIP   0
#define IQAGC_CLIP        26000      /* about -2 dBFS: step down          */
#define IQAGC_QUIET       5800       /* about -15 dBFS: room to step up   */
#define IQAGC_DOWN_US     20000
#define IQAGC_UP_US       300000

typedef struct {
    int mode;                /* this session's: LS_IQ_GAIN_AUTO, _CHIP or a step */
    int gain;                /* step in force, 0 = chip AGC */
    int peak;                /* largest |sample| since the last decision */
    int64_t since_us;        /* when the current quiet window started */
    int64_t last_change_us;
    uint32_t ups, downs, write_errors;
} ls_iqagc_t;

/* After a drain: one step at most, down fast, up slowly. Returns the step
   to write, 0 for none; the caller sets a->gain when the chip took it. */
static inline int ls_iqagc_decide(ls_iqagc_t *a, int64_t now)
{
    int want = 0;
    if (a->mode != LS_IQ_GAIN_AUTO || !a->gain) return 0;
    if (a->peak >= IQAGC_CLIP) {
        if (a->gain > 1 && now - a->last_change_us >= IQAGC_DOWN_US) {
            want = a->gain - 1;
            a->downs++;
            a->last_change_us = now;
        }
        a->peak = 0;
        a->since_us = now;
        return want;
    }
    if (a->peak >= IQAGC_QUIET) { a->since_us = now; a->peak = 0; return 0; }
    if (now - a->since_us >= IQAGC_UP_US) {
        if (a->gain < 13) {
            want = a->gain + 1;
            a->ups++;
            a->last_change_us = now;
        }
        a->since_us = now;
        a->peak = 0;
    }
    return want;
}

/* The on-chip route's output full scale, in int8 counts: the 6-bit input
   (+-32) times the CIC's gain, shifted; 64 at the live setting (/8, order
   2, shift 5). */
static inline uint32_t ls_iqagc_chip_full(unsigned dec, unsigned shift, bool order3)
{
    uint32_t full = 32u * dec * dec * (order3 ? dec : 1u) >> shift;
    return full < 1 ? 1 : full > 127 ? 127 : full;
}

/* One on-chip block's peak on the raw routes' 16-bit scale, so the same
   thresholds hold: full scale reads 32768. */
static inline int ls_iqagc_chip_peak(const uint8_t *d, size_t n, uint32_t full)
{
    int top = 0;
    for (size_t k = 0; k < n; k++) {
        int v = (int8_t)d[k];
        if (v < 0) v = -v;
        if (v > top) top = v;
    }
    return (int)((uint32_t)top * 32768u / full);
}
