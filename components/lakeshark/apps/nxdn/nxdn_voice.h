#ifndef LS_NXDN_VOICE_H
#define LS_NXDN_VOICE_H

#include <stdbool.h>
#include <stdint.h>

#include "nxdn.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NXDN_PCM_SAMPLES 160

void nxdn_voice_reset(void);
int nxdn_voice_params(const uint8_t dibits[NXDN_VCW_DIBITS], int b[9]);
bool nxdn_voice_decode(const uint8_t dibits[NXDN_VCW_DIBITS], bool clear, int16_t pcm[NXDN_PCM_SAMPLES]);

#ifdef __cplusplus
}
#endif

#endif
