/* A frequency in MHz, as the UI and the action table carry it, to the Hz a
   tuner takes. */
#ifndef LS_MHZ_H
#define LS_MHZ_H

#include <math.h>
#include <stdint.h>

/* A float holds about seven significant digits: 851.0125 arrives as
   851.01251220703125, and a straight product tunes 12 Hz off what was
   typed (44 Hz when the product was a float too). What anyone types or
   stores is a short decimal, so take the coarsest step - 1 MHz down to
   1 Hz - whose rounding still reads back as the same float. That is the
   decimal that was meant, and Hz -> MHz -> Hz comes back unchanged. */
static inline uint32_t ls_mhz_to_hz(float mhz)
{
    const double hz = (double)mhz * 1e6;
    if (!(hz > 0.0)) return 0;
    if (hz >= 4294967295.0) return UINT32_MAX;
    for (double step = 1e6; step >= 1.0; step /= 10.0) {
        const double r = floor(hz / step + 0.5) * step;
        if ((float)(r / 1e6) == mhz) return (uint32_t)r;
    }
    return (uint32_t)(hz + 0.5);
}

#endif /* LS_MHZ_H */
