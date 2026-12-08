/* One-pole DC removal for one integer I/Q rail. State spans input buffers. */
#ifndef LS_IQ_DC_H
#define LS_IQ_DC_H

#include <stdint.h>

/* For signed samples within +/- 16383, including scaled HackRF CIC output.
   The running mean has a 1024-sample time constant (39 Hz at 250 kS/s). */
static inline int32_t ls_iq_remove_dc(int32_t x, int32_t *mean_q16)
{
    *mean_q16 += (x * 65536 - *mean_q16) >> 10;
    return x - ((*mean_q16 + 32768) >> 16);
}

#endif
