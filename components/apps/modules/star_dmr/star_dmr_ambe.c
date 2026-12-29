/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr_ambe.h"

/* The inverse of LakeShark's clear AMBE VCW decoder. The high bits of
 * the pitch, voicing and gain fields go in the strongest codeword. */
static uint32_t systematic23(uint32_t data)
{
    uint32_t word = data << 11;
    uint32_t rem = word;
    for (int i = 11; i >= 0; --i)
        if ((rem >> (i + 11)) & 1u) rem ^= 0xc75u << i;
    return word | rem;
}

bool star_dmr_ambe_pack(const int indices[9], star_dmr_codeword_t *out)
{
    static const uint8_t bits[] = {7, 5, 5, 9, 7, 5, 4, 4, 3};
    static const uint8_t low[]  = {3, 1, 1, 1, 3, 1, 1, 1, 2};
    if (!indices || !out) return false;
    uint32_t high[3] = {0}, tail[9];
    for (unsigned k = 0; k < 9; ++k) {
        unsigned v = (unsigned)indices[k];
        if (v >= (1u << bits[k])) return false;
        if (!k && v >= 120 && v != 124 && v != 125) return false;
        unsigned group = k < 3 ? 0 : k < 5 ? 1 : 2;
        high[group] = (high[group] << (bits[k] - low[k])) | (v >> low[k]);
        tail[k] = v & ((1u << low[k]) - 1u);
    }
    uint32_t c0 = systematic23(high[0]);
    uint32_t c1 = systematic23(high[1]);
    uint32_t seed = high[0] << 4;
    for (int i = 22; i >= 0; --i) {
        seed = (173u * seed + 13849u) & 65535u;
        c1 ^= (seed >> 15) << i;
    }
    uint32_t c3 = (tail[1] << 1) | tail[2];
    c3 = (c3 << 3) | tail[0];
    for (unsigned k = 3; k < 9; ++k) c3 = (c3 << low[k]) | tail[k];
    const uint32_t words[4] = {(c0 << 1) | __builtin_parity(c0), c1, high[2], c3};
    /* Read four columns of 18 bits across the 24/23/11/14-bit words. */
    for (unsigned byte = 0; byte < sizeof(out->bytes); ++byte) {
        unsigned value = 0;
        for (unsigned j = 0; j < 8; ++j) {
            const unsigned bit = 2 * byte + j / 4 + 18 * (j % 4);
            const unsigned w = bit < 24 ? 0 : bit < 47 ? 1 : bit < 58 ? 2 : 3;
            static const uint8_t last[] = {23, 46, 57, 71};
            value = (value << 1) | ((words[w] >> (last[w] - bit)) & 1u);
        }
        out->bytes[byte] = (uint8_t)value;
    }
    return true;
}
