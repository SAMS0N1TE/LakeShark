#ifndef PARTY_VOICE_H
#define PARTY_VOICE_H
#include "party_core.h"

/* Called with the PARTY lock. */
void party_voice_reset(void);
bool party_voice_tick(uint32_t now);
void party_voice_hear(const party_hdr_t *h, const party_voice_msg_t *m, uint32_t now);
bool party_voice_emit(int type, const party_voice_msg_t *v);

/* Takes ownership of the allocated 8 kHz clip on success. */
party_voice_state_t party_voice_clip(int16_t *clip, unsigned samples);
#endif
