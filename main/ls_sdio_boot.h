#pragma once

#include <stdbool.h>

enum { BOOT_CARD = 1, BOOT_C6 = 2, BOOT_C6_REJOIN = 3 };

static inline unsigned boot_sdio_c6_stage(bool rejoining)
{
    return rejoining ? BOOT_C6_REJOIN : BOOT_C6;
}

static inline unsigned boot_sdio_skip(unsigned failed)
{
    const unsigned stage = failed >> 4;
    const unsigned skipped = failed & 0xfu;
    /* A failed reset-free rejoin gets one ordinary boot. Early board init
       pulses C6 EN on that boot. If it stalls too, BOOT_C6 skips the link. */
    return skipped | (stage == BOOT_C6_REJOIN ? 0 : stage);
}
