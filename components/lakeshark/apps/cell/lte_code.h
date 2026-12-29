/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_LTE_CODE_H
#define LS_LTE_CODE_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* LTE sequences and channel codes (TS 36.211 7.2, TS 36.212 5.1). Soft values
 * are positive for a 0 bit. Nothing here allocates or keeps state. */

/* The length-31 Gold sequence, from its bit `skip` on. */
void lte_gold(uint32_t seed, uint32_t skip, uint8_t *out, int count);
/* `width` check bits of generator `poly` over bits held one per byte. */
uint32_t lte_crc(const uint8_t *bits, int count, uint32_t poly, int width);
#define LTE_CRC16 0x1021u
#define LTE_CRC24A 0x864CFBu

/* Rate 1/3, K=7 tail-biting code (133,171,165). */
#define LTE_TAIL_BITS 64
typedef struct {
    float gamma[LTE_TAIL_BITS][8], score[2][64], bound[64];
    uint64_t trace[LTE_TAIL_BITS];
} lte_tail_t;
/* coded[bit][stream]. Maximum likelihood over the paths that end in the state
 * they started from. False when even that one agrees with less than `least` of
 * the input's magnitude, as noise does. No choice is ever made by a CRC. */
bool lte_tail_decode(const float (*coded)[3], int bits, float least, uint8_t *out, lte_tail_t *ws);
/* Where each of the 3 * bits rate-matched values goes, as 3 * bit + stream. */
void lte_tail_map(int bits, uint16_t *map);

/* The turbo code, for the block sizes format 1A can schedule. */
#define LTE_TURBO_MAX 2240
bool lte_turbo_size(int k);
typedef struct {
    float d[3][LTE_TURBO_MAX+4];            /* in: soft values, tails included */
    uint8_t bits[LTE_TURBO_MAX];            /* out */
    float alpha[LTE_TURBO_MAX+4][8], ext[LTE_TURBO_MAX], pri[LTE_TURBO_MAX], sys[LTE_TURBO_MAX+3], par[LTE_TURBO_MAX+3];
} lte_turbo_t;
/* k bits, the last 24 their CRC24A. Stops as soon as the CRC holds. */
bool lte_turbo_decode(lte_turbo_t *t, int k, int iterations);
bool lte_turbo_decode_cancel(lte_turbo_t *t,int k,int iterations,bool (*stop)(void *),void *arg);
/* Where each position of the circular buffer goes, as 3 * index + stream;
 * 0xffff for a dummy. Returns its length, 3 * 32 * rows. */
int lte_turbo_map(int k, uint16_t *map);
#define LTE_TURBO_MAP (3*32*((LTE_TURBO_MAX+4+31)/32))
#ifdef __cplusplus
}
#endif
#endif
