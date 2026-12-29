/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr_ambe.h"

#include "../../../lakeshark/audio/ambe_vcw.h"
#include "../../../p25_phase2/upstream/ambe.h"

#include <string.h>

void star_dmr_pcm_reset(star_dmr_pcm_t *decoder)
{
    if (!decoder) return;
    ls_p2_mbe_parms enhanced;
    *decoder = (star_dmr_pcm_t){0};
    ls_p2_mbe_initMbeParms(&decoder->current, &decoder->previous, &enhanced);
}

/* Follow LakeShark DMR voice's per-slot erasure handling. Decode only the
 * unkeyed AMBE codeword and keep synthesis state owned by this codec caller. */
static void synthesize_frame(star_dmr_pcm_t *decoder, const star_dmr_codeword_t *frame,
                             int16_t pcm[STAR_DMR_PCM_FRAME_SAMPLES])
{
    ls_p2_mbe_errs errors = {0};
    int indices[9];
    ambe_vcw_decode(frame->bytes, indices, &errors.E0, &errors.E1);
    if (ls_p2_mbe_dequantizeAmbe2250Parms(&decoder->current, &decoder->previous,
                                         &errors, indices) == 0) {
        decoder->have_good = true;
        decoder->repeats = 0;
    } else if (decoder->have_good && decoder->repeats < 3u) {
        decoder->repeats++;
        ls_p2_mbe_useLastMbeParms(&decoder->current, &decoder->previous);
    } else {
        decoder->dc = 0;
        memset(pcm, 0, STAR_DMR_PCM_FRAME_SAMPLES * sizeof(*pcm));
        return;
    }

    float samples[STAR_DMR_PCM_FRAME_SAMPLES];
    ls_p2_mbe_spectralAmpEnhance(&decoder->current);
    ls_p2_mbe_synthesizeSpeechf(samples, &decoder->current, &decoder->previous, 3);
    for (unsigned i = 0; i < STAR_DMR_PCM_FRAME_SAMPLES; i++) {
        /* Track the bias in synthesized unvoiced bands. One pole at
         * 20 Hz keeps the correction continuous across frame boundaries. */
        const float sample = isfinite(samples[i]) ? 7.0f * samples[i] : 0;
        decoder->dc += (sample - decoder->dc) * 0.01558524f;
        const float value = sample - decoder->dc;
        pcm[i] = !isfinite(value) ? 0 :
                 (int16_t)(value > 32760.0f ? 32760.0f : value < -32760.0f ? -32760.0f : value);
    }
    ls_p2_mbe_moveMbeParms(&decoder->current, &decoder->previous);
}

bool star_dmr_pcm_decode(star_dmr_pcm_t *decoder, const star_dmr_event_t *voice,
                          int16_t pcm[STAR_DMR_PCM_BURST_SAMPLES])
{
    if (!decoder || !voice || voice->kind != STAR_DMR_VOICE || !pcm) return false;
    if (voice->first_voice) star_dmr_pcm_reset(decoder);
    for (unsigned i = 0; i < STAR_DMR_VOICE_FRAMES; i++)
        synthesize_frame(decoder, &voice->frames[i], pcm + i * STAR_DMR_PCM_FRAME_SAMPLES);
    return true;
}
