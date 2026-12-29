/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LAP_AIR_PAIRS_H
#define LAP_AIR_PAIRS_H
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* LR2021 full-preamble 1090 RX. The first four FIFO bytes contain 16
 * pairs. Keep short frames and every candidate repairable by either
 * decoder setting. Never apply to payloads with a partial DF prefix. */
static inline uint32_t lap_air_pair_mask(uint32_t word)
{
    uint32_t m = ~(word ^ (word << 1)) & 0xaaaaaaaau;
    m &= m - 1;
    return m & (m - 1);
}

/* AIR1 reply is two little-endian words. An unverified answer always
 * goes through the normal decoder. */
static inline bool lap_air_pair_reply(const uint8_t *frame, const uint8_t *reply, bool *drop)
{
    *drop = false;
    if (memcmp(frame, reply, 4)) return false;
    uint32_t word = 0, mask = 0;
    for (int i=3; i>=0; i--) {
        word = word*256 + reply[i];
        mask = mask*256 + reply[4+i];
    }
    if (lap_air_pair_mask(word) != mask) return false;
    *drop = mask != 0;
    return true;
}
#endif
