/* SPDX-License-Identifier: GPL-3.0-or-later
   LakeShark original glue around the OP25 IMBE vocoder, which is
   GPL-3.0-or-later. See COPYRIGHT and UPSTREAM.md in this directory. */
/* imbe_shim.h - plain-C entry to OP25's fixed-point IMBE decoder.
 *
 * Lets the C DSD decoder (dsd_main.c) call the C++ imbe_vocoder without pulling
 * C++ into that translation unit. decode_88 takes the 88-bit FEC-decoded IMBE
 * frame (11 bytes, u0..u7 = 12,12,12,12,11,11,11,7 bits, MSB-first) and writes
 * 160 int16 PCM samples. */
#ifndef IMBE_SHIM_H
#define IMBE_SHIM_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void imbe_shim_init(void);
void imbe_shim_decode_88(const uint8_t *imbe88, int16_t *snd160);
/* False on invalid input or unavailable PSRAM; output zeroed when non-NULL.
 * Caller must not count/queue failed frames as decoded voice. Retry allowed. */
bool imbe_shim_try_decode_88(const uint8_t *imbe88, int16_t *snd160);
/* The encoder: 160 samples at 8 kHz in, 88 bits (u0..u7, MSB first) out. One
   instance per stream; NULL from _new when PSRAM is short. */
void *imbe_shim_encoder_new(void);
void imbe_shim_encoder_free(void *enc);
void imbe_shim_encode_88(void *enc, const int16_t *snd160, uint8_t *imbe88);
/* Decode on such an instance (own state, apart from the shared decoder). */
void imbe_shim_decode_88_with(void *voc, const uint8_t *imbe88, int16_t *snd160);

#ifdef __cplusplus
}
#endif

#endif /* IMBE_SHIM_H */
