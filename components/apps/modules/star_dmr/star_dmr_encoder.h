/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_STAR_DMR_ENCODER_H
#define LS_STAR_DMR_ENCODER_H

#include "star_dmr_ambe.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Caller-owned workspace. Keep one instance per speech stream and reset
 * it at the beginning of a call. No allocation or shared mutable state. */
typedef struct {
    float history[2u * STAR_DMR_PCM_FRAME_SAMPLES];
    float real[512];
    float imag[512];
    ls_p2_mbe_parms predictor;
    float dc_input, dc_output, pitch;
} star_dmr_encoder_t;

void star_dmr_encoder_reset(star_dmr_encoder_t *encoder);

/* Encode the next 20 ms of signed mono PCM at 8 kHz. A rolling 40 ms
 * analysis window adds about 10 ms of analysis delay. A valid call emits
 * one 72-bit wire codeword, including during silence. */
bool star_dmr_encode(star_dmr_encoder_t *encoder,
                     const int16_t pcm[STAR_DMR_PCM_FRAME_SAMPLES],
                     star_dmr_codeword_t *out);

#ifdef __cplusplus
}
#endif

#endif /* LS_STAR_DMR_ENCODER_H */
