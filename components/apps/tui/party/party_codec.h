#ifndef PARTY_CODEC_H
#define PARTY_CODEC_H
#include <stdint.h>

typedef struct { int16_t predictor; uint8_t index; } party_ima_t;
void party_ima_encode(party_ima_t *s, const int16_t *pcm, uint8_t *out, int bytes);
void party_ima_decode(party_ima_t s, const uint8_t *data, int16_t *out, int bytes);

typedef struct { int16_t history[32]; unsigned at; } party_decim_t;
/* Two left-slot samples from the 16 kHz capture lease make one at 8 kHz. */
int16_t party_decimate(party_decim_t *s, int16_t a, int16_t b);
#endif
