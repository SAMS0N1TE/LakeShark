/* SPDX-License-Identifier: GPL-3.0-or-later
 * FLRC frames as plain 2-FSK bits, so an SX1262 can talk to an LR2021 that is
 * using its FLRC modem. Method and settings: lr2021-sdr, research/flrc-over-fsk.
 *
 * On air every bit is the input bit XOR the previous input bit XOR (index
 * mod 2). Coded rates use the K=7 code 0x5B, 0x79 with six tail bits, punctured
 * to 3/4 and 2/3. The rate codes are those of ls_fsk_cfg_t.flrc_cr. */
#ifndef LS_FLRC_FSK_H
#define LS_FLRC_FSK_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { LS_FLRC_TAIL = 6, LS_FLRC_WIRE_MAX = 255 };

/* Which of the two coder outputs a step keeps: bit 0 the first, bit 1 the
   second. No rate keeps neither. */
static inline unsigned ls_flrc_keep(unsigned cr, unsigned step)
{
    static const uint8_t k34[3] = {3, 1, 2};
    return cr == 0 ? 3 : cr == 1 ? k34[step % 3] : (step & 1) ? 1 : 3;
}
/* Bits after the sync word for a payload. cr 2 is uncoded. */
static inline unsigned ls_flrc_wire_bits(unsigned cr, unsigned bytes)
{
    if (cr == 2) return 8 * bytes;
    unsigned n = 0;
    for (unsigned s = 0; s < 8 * bytes + LS_FLRC_TAIL; s++) {
        const unsigned k = ls_flrc_keep(cr, s);
        n += (k & 1) + (k >> 1);
    }
    return n;
}
static inline unsigned ls_flrc_parity(unsigned x) { return (unsigned)__builtin_parity(x); }

/* The sync word an FSK receiver matches to hear FLRC. */
static inline uint32_t ls_flrc_wire_sync(uint32_t sync)
{
    return sync ^ (sync >> 1) ^ 0x80000000u ^ 0x55555555u;
}

/* What follows the FSK sync word AA A4 3E E2: the FLRC sync, the coded
   payload and one byte of 55. Returns the length, 0 if it does not fit. */
static inline unsigned ls_flrc_encode(uint8_t *wire, unsigned cap, uint32_t sync, unsigned cr,
                                      const uint8_t *data, unsigned bytes)
{
    const unsigned body = (ls_flrc_wire_bits(cr, bytes) + 7) / 8;
    if (cr > 3 || !bytes || body + 5 > cap) return 0;
    memset(wire, 0, body + 5);
    const uint32_t head = ls_flrc_wire_sync(sync);
    for (int i = 0; i < 4; i++) wire[i] = (uint8_t)(head >> (24 - 8 * i));
    uint8_t *out = wire + 4;
    unsigned last = sync & 1, n = 0;
    const unsigned steps = 8 * bytes + (cr == 2 ? 0 : LS_FLRC_TAIL);
    unsigned h = 0;
    for (unsigned s = 0; s < steps; s++) {
        const unsigned b = s < 8 * bytes ? (data[s >> 3] >> (7 - (s & 7))) & 1 : 0;
        h = (h >> 1) | (b << 6);
        const unsigned keep = cr == 2 ? 1 : ls_flrc_keep(cr, s);
        for (unsigned k = 0; k < 2; k++) {
            if (!(keep >> k & 1)) continue;
            const unsigned o = cr == 2 ? b : ls_flrc_parity(h & (k ? 0x79 : 0x5B));
            if (o ^ last ^ (n & 1)) out[n >> 3] |= (uint8_t)(0x80 >> (n & 7));
            last = o;
            n++;
        }
    }
    /* Fill bits still follow the transform, so the receiver sees zeros. */
    for (; n < 8 * body; n++) {
        if (last ^ (n & 1)) out[n >> 3] |= (uint8_t)(0x80 >> (n & 7));
        last = 0;
    }
    wire[body + 4] = 0x55;
    return body + 5;
}

/* Undo a frame read after ls_flrc_wire_sync(). work holds 16 bytes for each
   step, 8 * bytes + 6 of them. Clean frames take the short way. Others run
   the code and the transform as one trellis, because one wrong bit on air
   would otherwise turn every later bit over. Returns the corrected bits. */
static inline int ls_flrc_decode(uint8_t *data, unsigned bytes, uint32_t sync, unsigned cr,
                                 const uint8_t *wire, uint8_t (*work)[16])
{
    const unsigned steps = 8 * bytes + (cr == 2 ? 0 : LS_FLRC_TAIL);
    unsigned n = 0, last = sync & 1, h = 0;
    bool clean = true;
#define FLRC_BIT(i) (((wire[(i) >> 3] >> (7 - ((i) & 7))) ^ (i)) & 1u)
    memset(data, 0, bytes);
    for (unsigned s = 0; s < steps && clean; s++) {
        const unsigned keep = cr == 2 ? 1 : ls_flrc_keep(cr, s);
        unsigned b = 2;
        for (unsigned k = 0; k < 2; k++) {
            if (!(keep >> k & 1)) continue;
            const unsigned o = FLRC_BIT(n) ^ last;
            last = o;
            n++;
            const unsigned poly = k ? 0x79 : 0x5B;
            if (b == 2) {
                b = cr == 2 ? o : o ^ ls_flrc_parity((h >> 1) & poly);
                h = (h >> 1) | (b << 6);
            } else if (ls_flrc_parity(h & poly) != o) clean = false;
        }
        if (s < 8 * bytes) data[s >> 3] |= (uint8_t)(b << (7 - (s & 7)));
        else if (b) clean = false;
    }
    if (clean || cr == 2) return 0;

    uint16_t metric[128], next[128];
    uint8_t out[128];               /* bit 0, 1: the outputs for memory | input << 6 */
    for (unsigned i = 0; i < 128; i++) {
        metric[i] = 0x3fff;
        out[i] = (uint8_t)(ls_flrc_parity(i & 0x5B) | ls_flrc_parity(i & 0x79) << 1);
    }
    metric[sync & 1] = 0;
    n = 0;
    for (unsigned s = 0; s < steps; s++) {
        const unsigned keep = ls_flrc_keep(cr, s);
        const unsigned r0 = FLRC_BIT(n);
        n++;
        const bool both = keep == 3;
        const unsigned r1 = both ? FLRC_BIT(n) : 0;
        n += both;
        const unsigned inputs = s < 8 * bytes ? 128 : 64;
        for (unsigned i = 0; i < 128; i++) next[i] = 0x3fff;
        memset(work[s], 0, 16);
        uint16_t best[128];
        for (unsigned m = 0; m < 64; m++)
            for (unsigned o = 0; o < 2; o++) {
                const unsigned a = metric[2 * m] + (o ^ r0), b = metric[2 * m + 1] + (o ^ 1 ^ r0);
                best[2 * m + o] = (uint16_t)(b < a ? b : a);
                if (b < a) work[s][m >> 2] |= (uint8_t)(1u << (2 * (m & 3) + o));
            }
        for (unsigned i = 0; i < inputs; i++) {
            const unsigned first = keep & 1 ? out[i] & 1 : out[i] >> 1;
            const unsigned end = keep & 2 ? out[i] >> 1 : out[i] & 1;
            next[(i >> 1) << 1 | end] = (uint16_t)(best[2 * (i & 63) + first] + (both && (first ^ end) != r1));
        }
        memcpy(metric, next, sizeof metric);
    }
    /* The tail leaves the coder at zero. */
    unsigned end = metric[1] < metric[0], m = 0;
    const int fixed = metric[end];
    memset(data, 0, bytes);
    for (unsigned s = steps; s-- > 0;) {
        const unsigned keep = ls_flrc_keep(cr, s);
        unsigned i = m << 1;
        if ((keep & 2 ? out[i] >> 1 : out[i] & 1u) != end) i |= 1;
        if (s < 8 * bytes && (i >> 6)) data[s >> 3] |= (uint8_t)(0x80 >> (s & 7));
        const unsigned first = keep & 1 ? out[i] & 1 : out[i] >> 1;
        m = i & 63;
        end = work[s][m >> 2] >> (2 * (m & 3) + first) & 1;
    }
#undef FLRC_BIT
    return fixed;
}
#endif
