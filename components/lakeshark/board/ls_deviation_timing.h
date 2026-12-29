#ifndef LS_DEVIATION_TIMING_H
#define LS_DEVIATION_TIMING_H

#include <stddef.h>
#include <stdint.h>
#include "ls_deviation_tx.h"

enum {
    LS_DEVIATION_PACKET_MAX = 255,
    LS_DEVIATION_SESSION_US = 30000000,
    /* Allows the TCXO/ramp and ordinary command/clock uncertainty. */
    LS_DEVIATION_PACKET_MARGIN_US = 8000,
};

static inline uint32_t ls_deviation_airtime(size_t len)
{
    return (uint32_t)(len * 8u * (1000000u / LS_DEVIATION_BIT_RATE));
}

static inline uint32_t ls_deviation_timeout(size_t len)
{
    return ls_deviation_airtime(len) + LS_DEVIATION_PACKET_MARGIN_US;
}

static inline uint32_t ls_deviation_ticks(uint32_t us, uint32_t hz)
{
    return (uint32_t)(((uint64_t)us * hz + 999999u) / 1000000u);
}

#endif
