#ifndef VOICE_FX_H
#define VOICE_FX_H

/* Effects on finished speech, 16 kHz, in the stream, behind any voice. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VOICE_FX_NONE = 0,
    VOICE_FX_ROBOT_LIGHT,               /* ring modulator and a short comb */
    VOICE_FX_ROBOT,                     /* the words on one steady tone (18 band vocoder) */
    VOICE_FX_ROBOT_HARD,                /* two tones, comb, no fading between levels */
    VOICE_FX_BROADCAST,                 /* speech band, hard compression, a little saturation */
    VOICE_FX_BROADCAST_HARD,            /* narrower and more of it, loudspeaker tail, line noise under the words */
    VOICE_FX_COUNT
} voice_fx_t;

typedef struct voice_fx voice_fx_state_t;
unsigned voice_fx_bytes(void);
void voice_fx_begin(voice_fx_state_t *s, voice_fx_t kind);
/* In place. After the speech, voice_fx_tail() samples of silence let it ring out. */
void voice_fx_run(voice_fx_state_t *s, int16_t *pcm, int n);
int  voice_fx_tail(voice_fx_t kind);

#ifdef __cplusplus
}
#endif

#endif
