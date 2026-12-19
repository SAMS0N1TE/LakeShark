/* The DMR receive path without a vocoder, for host tests that only care
   about framing, link control and calls. Every frame comes back silent. */
#include <string.h>

#include "dmr_voice.h"

void dmr_voice_reset(unsigned slot)
{
    (void)slot;
}

bool dmr_voice_decode(unsigned slot, const uint8_t frame[DMR_AMBE_BYTES],
                      bool synthesise, int16_t pcm[DMR_PCM_SAMPLES])
{
    (void)slot;
    (void)frame;
    (void)synthesise;
    memset(pcm, 0, DMR_PCM_SAMPLES * sizeof(pcm[0]));
    return false;
}

bool dmr_voice_conceal(unsigned slot, int16_t pcm[DMR_PCM_SAMPLES])
{
    (void)slot;
    memset(pcm, 0, DMR_PCM_SAMPLES * sizeof(pcm[0]));
    return false;
}

float dmr_voice_error_rate(unsigned slot)
{
    (void)slot;
    return 0.0f;
}
