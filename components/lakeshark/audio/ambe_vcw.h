/* AMBE+2 voice codeword: 72 wire bits to the nine quantiser indices.
 *
 * DMR, NXDN EHR and P25 Phase 2 all carry the same 3600 bps AMBE+2 frame -
 * 49 voice bits and 23 of FEC, interleaved across 72 bits - so the step
 * from wire bits to b[0..8] is one piece of code for all three. The
 * interleave is a property of the codeword, not of the air interface: the
 * schedule DSD writes as rW/rX/rY/rZ for DMR and the table OP25 writes as
 * extract_vcw() for Phase 2 are the same permutation, bit for bit.
 *
 * Inside the 72 bits sit four codewords: C0 (24 bits, Golay(23,12) plus a
 * parity bit), C1 (23, Golay(23,12), scrambled by a PRNG seeded from C0's
 * data), C2 (11) and C3 (14), unprotected. C0's twelve data bits are u0,
 * C1's are u1, and u2/u3 are C2/C3 as they stand; b[0..8] is a re-slicing
 * of those four words (ETSI TS 102 361-2 B.1, and the AMBE+2 datasheet).
 *
 * What comes out is quantiser indices, not audio: feed b[] to the vocoder
 * (ls_p2_mbe_dequantizeAmbe2250Parms) to get speech parameters.
 */
#ifndef LS_AMBE_VCW_H
#define LS_AMBE_VCW_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AMBE_VCW_BITS   72u
#define AMBE_VCW_BYTES   9u
#define AMBE_VCW_DIBITS 36u

/* 72 bits packed MSB first (bit i is bits[i / 8] at position 7 - i % 8),
 * which is how a DMR burst carries them. e0 and e1 take the bit errors
 * Golay corrected in C0 and C1; neither may be NULL. Returns e0 + e1.
 *
 * A codeword past the correction radius still returns a b[], because the
 * Golay decoder always lands on its nearest codeword - the error counts
 * are what says whether to trust it. Four or more in C0 means the frame is
 * noise; the caller decides, since muting policy is not FEC's business. */
int ambe_vcw_decode(const uint8_t bits[AMBE_VCW_BYTES], int b[9],
                    int *e0, int *e1);

/* The same, descrambling DMR Basic Privacy with key 1..255 first (0 = off).
 * BP is a fixed keyless scramble, not encryption; see ambe_bp.h. */
int ambe_vcw_decode_bp(const uint8_t bits[AMBE_VCW_BYTES], int b[9],
                       int *e0, int *e1, unsigned bp_key);

/* The same, from 36 dibits - one symbol per byte, the two bits in the low
 * end, most significant first - which is how the NXDN path holds them. */
int ambe_vcw_decode_dibits(const uint8_t dibits[AMBE_VCW_DIBITS], int b[9],
                           int *e0, int *e1);

#ifdef __cplusplus
}
#endif

#endif /* LS_AMBE_VCW_H */
