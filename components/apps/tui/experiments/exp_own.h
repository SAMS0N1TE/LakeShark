#pragma once
/* A decoder whose own band is out of reach on a bench can be fed our own test
   signal in the 433 MHz band, from the console only: `exp rs41 start 433.92`. */
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
static inline bool exp_own_band(double mhz) { return mhz >= 433.05 && mhz <= 434.79; }
/* The frequency in Hz, 0 for anything else. */
static inline unsigned exp_own_hz(const char *text)
{
    char *end = NULL;
    const double v = strtod(text, &end);
    return end != text && !*end && exp_own_band(v) ? (unsigned)(v * 1e6 + 0.5) : 0;
}
