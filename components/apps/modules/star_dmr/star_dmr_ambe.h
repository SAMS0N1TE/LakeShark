/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_STAR_DMR_AMBE_H
#define LS_STAR_DMR_AMBE_H

#include "star_dmr.h"

#include "../../../p25_phase2/upstream/mbelib.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STAR_DMR_PCM_RATE 8000u
#define STAR_DMR_PCM_FRAME_SAMPLES 160u
#define STAR_DMR_PCM_BURST_SAMPLES (STAR_DMR_VOICE_FRAMES * STAR_DMR_PCM_FRAME_SAMPLES)

typedef struct {
    ls_p2_mbe_parms current;
    ls_p2_mbe_parms previous;
    float dc;
    uint8_t repeats;
    bool have_good;
} star_dmr_pcm_t;

/* One initialized synthesizer per receive slot. A VOICE event supplies
 * three consecutive 20 ms frames, with up to three concealed erasures, then
 * silence. Invalid inputs return false and leave PCM untouched. The existing
 * LakeShark AMBE FEC table is initialized lazily, so serialize decode calls
 * with other LakeShark AMBE FEC users during startup. */
void star_dmr_pcm_reset(star_dmr_pcm_t *decoder);
bool star_dmr_pcm_decode(star_dmr_pcm_t *decoder, const star_dmr_event_t *voice,
                          int16_t pcm[STAR_DMR_PCM_BURST_SAMPLES]);

/* Pack the nine AMBE+2 speech quantizer indices into a 72-bit codeword,
 * including the DMR interleave and FEC. Silence indices are also accepted. */
bool star_dmr_ambe_pack(const int indices[9], star_dmr_codeword_t *frame);

#ifdef __cplusplus
}
#endif

#endif /* LS_STAR_DMR_AMBE_H */
