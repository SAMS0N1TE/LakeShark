/* Synthetic receive FIFO, quantized at the 433o session's 16 kdecisions/s.
 * Begin at the detector's leading quiet decision, then consume its 0111. */
#pragma once
#include "s4_dec.h"
#include <assert.h>
#include <string.h>

typedef struct { uint8_t fifo[252]; unsigned us, pos; } remote_wave_t;

static inline void run_us(remote_wave_t *w, bool high, unsigned us)
{
    w->us += us;
    unsigned end = (w->us * 16 + 500) / 1000;
    while (w->pos < end) {
        if (high && w->pos >= 4) {
            unsigned bit = w->pos - 4;
            assert(bit < 8 * sizeof(w->fifo));
            w->fifo[bit >> 3] |= 0x80 >> (bit & 7);
        }
        w->pos++;
    }
}

static inline void sync_pulse(remote_wave_t *w, unsigned unit, unsigned gap)
{
    run_us(w, true, unit);
    run_us(w, false, unit * gap);
}

static inline void pwm_bits(remote_wave_t *w, unsigned word, unsigned bits, unsigned unit)
{
    for (int i = (int)bits - 1; i >= 0; i--) {
        bool one = (word >> i) & 1;
        run_us(w, true, (one ? 3 : 1) * unit);
        run_us(w, false, (one ? 1 : 3) * unit);
    }
}

static inline lr433_capture_t wave_capture(remote_wave_t *w)
{
    assert(w->pos >= 4 && w->pos - 4 <= sizeof(w->fifo) * 8);
    return (lr433_capture_t){LR433_IN_OOK, 16000, 7, 4, w->fifo, (int)w->pos - 4};
}
