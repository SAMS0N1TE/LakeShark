#include "ambe_vcw.h"

#include <stdbool.h>

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#define AMBE_WORK EXT_RAM_BSS_ATTR
#else
#define AMBE_WORK
#endif

/* Wire bit k lands at bit (MAP[k] % 32) of codeword (MAP[k] / 32), so the
 * four words are read out of one pass over the 72 bits. Derived from the
 * DMR interleave schedule (DSD's rW/rX/rY/rZ, ETSI TS 102 361-1 B.2.2) and
 * equal, entry for entry, to OP25's Phase 2 extract_vcw() table. */
static const uint8_t MAP[AMBE_VCW_BITS] = {
    23, 5, 42, 67, 22, 4, 41, 66, 21, 3, 40, 65,
    20, 2, 39, 64, 19, 1, 38, 109, 18, 0, 37, 108,
    17, 54, 36, 107, 16, 53, 35, 106, 15, 52, 34, 105,
    14, 51, 33, 104, 13, 50, 32, 103, 12, 49, 74, 102,
    11, 48, 73, 101, 10, 47, 72, 100, 9, 46, 71, 99,
    8, 45, 70, 98, 7, 44, 69, 97, 6, 43, 68, 96
};

/* Syndrome to error pattern for Golay(23,12), generator 0xC75. Every
 * pattern of one, two or three bits is reachable, which is the code's full
 * correction radius; 8 KB, built once on the first frame. */
static AMBE_WORK uint32_t s_fix[2048];
static bool s_ready;

static uint32_t syndrome(uint32_t p)
{
    for (int i = 22; i >= 11; i--)
        if (p & (1u << i)) p ^= 0xC75u << (i - 11);
    return p;
}

static void put(uint32_t e)
{
    s_fix[syndrome(e)] = e;
}

static void build(void)
{
    put(0);
    for (int i = 0; i < 23; i++) {
        put(1u << i);
        for (int j = i + 1; j < 23; j++) {
            put(1u << i | 1u << j);
            for (int k = j + 1; k < 23; k++) put(1u << i | 1u << j | 1u << k);
        }
    }
    s_ready = true;
}

static uint32_t golay23(uint32_t cw, int *errs)
{
    const uint32_t e = s_fix[syndrome(cw & 0x7FFFFFu)];
    *errs = __builtin_popcount(e);
    return ((cw ^ e) >> 11) & 0xFFFu;
}

static int decode_words(const uint32_t c[4], int b[9], int *e0, int *e1)
{
    int u[4];

    /* C0 carries 24 bits: the Golay(23,12) codeword and, at the bottom, a
       parity bit the decoder does not need. */
    u[0] = (int)golay23(c[0] >> 1, e0);

    /* C1 was scrambled with a 23-bit run of a linear congruential generator
       seeded from u0, so C0 has to be right before C1 can be. That is why a
       frame with a broken C0 is not worth synthesising whatever C1 says. */
    uint32_t pr = 16u * (uint32_t)u[0], m1 = 0;
    for (int n = 0; n < 23; n++) {
        pr = (173u * pr + 13849u) & 0xFFFFu;
        m1 = (m1 << 1) | (pr >> 15);
    }
    u[1] = (int)golay23(c[1] ^ m1, e1);

    u[2] = (int)c[2];
    u[3] = (int)c[3];

    /* u0..u3 to the nine quantiser indices. b0 is the fundamental, b1 the
       voicing decisions, b2 the gain and b3..b8 the PRBA and higher-order
       coefficients; each borrows its low bits from u3. */
    b[0] = ((u[0] >> 5) & 0x78) + ((u[3] >> 9) & 0x7);
    b[1] = ((u[0] >> 3) & 0x1e) + ((u[3] >> 13) & 0x1);
    b[2] = ((u[0] << 1) & 0x1e) + ((u[3] >> 12) & 0x1);
    b[3] = ((u[1] >> 3) & 0x1fe) + ((u[3] >> 8) & 0x1);
    b[4] = ((u[1] << 3) & 0x78) + ((u[3] >> 5) & 0x7);
    b[5] = ((u[2] >> 6) & 0x1e) + ((u[3] >> 4) & 0x1);
    b[6] = ((u[2] >> 3) & 0x0e) + ((u[3] >> 3) & 0x1);
    b[7] = (u[2] & 0x0e) + ((u[3] >> 2) & 0x1);
    b[8] = ((u[2] << 2) & 0x04) + (u[3] & 0x3);

    return *e0 + *e1;
}

int ambe_vcw_decode(const uint8_t bits[AMBE_VCW_BYTES], int b[9],
                    int *e0, int *e1)
{
    if (!s_ready) build();
    uint32_t c[4] = {0, 0, 0, 0};
    for (unsigned k = 0; k < AMBE_VCW_BITS; k++) {
        const uint32_t bit = (bits[k >> 3] >> (7u - (k & 7u))) & 1u;
        c[MAP[k] >> 5] |= bit << (MAP[k] & 31);
    }
    return decode_words(c, b, e0, e1);
}

int ambe_vcw_decode_dibits(const uint8_t dibits[AMBE_VCW_DIBITS], int b[9],
                           int *e0, int *e1)
{
    if (!s_ready) build();
    uint32_t c[4] = {0, 0, 0, 0};
    for (unsigned k = 0; k < AMBE_VCW_BITS; k++) {
        const uint32_t bit = (dibits[k >> 1] >> ((k & 1u) ? 0u : 1u)) & 1u;
        c[MAP[k] >> 5] |= bit << (MAP[k] & 31);
    }
    return decode_words(c, b, e0, e1);
}
