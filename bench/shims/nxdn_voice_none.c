#include <string.h>

#include "nxdn_voice.h"

void nxdn_voice_reset(void)
{
}

int nxdn_voice_params(const uint8_t dibits[NXDN_VCW_DIBITS], int b[9])
{
    (void)dibits;
    memset(b, 0, 9 * sizeof(b[0]));
    return 0;
}

bool nxdn_voice_decode(const uint8_t dibits[NXDN_VCW_DIBITS], bool clear, int16_t pcm[NXDN_PCM_SAMPLES])
{
    (void)dibits;
    (void)clear;
    memset(pcm, 0, NXDN_PCM_SAMPLES * sizeof(pcm[0]));
    return false;
}
