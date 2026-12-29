#ifndef VOICE_SMALL_H
#define VOICE_SMALL_H

/* A small neural voice (nvoice/nvoice.h) for voice_player.c: any text, 16 kHz.
   Part of the module "voice"; speech task only. */

#include "voice_player.h"
#include "voice_fx.h"
#include "nvoice/nvoice.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A way of speaking: a file <id>.sty beside the voices, chosen like a voice.
   One line of name=number, all but voice may be left out:
     voice=heart-nano pitch=0.95 melody=0 size=1 even=0.6 slower=1 pause=200 effect=2
   pitch to even as in nvoice.h, slower 1.1 is a tenth slower, pause in ms after
   each sentence, effect as in voice_fx.h. */
typedef struct {
    char       voice[VOICE_ID_MAX];
    nv_style_t how;
    float      slower;
    int        pause;
    voice_fx_t fx;
} voice_style_t;
bool voice_style_read(const char *text, voice_style_t *out);
/* For the open voice, NULL: as it is. */
void voice_small_style(const voice_style_t *style);

/* Takes the voice file over (from heap_caps_malloc, 16-byte aligned). */
bool voice_small_open(void *file, size_t len, void *allocation);
bool voice_small_is_open(void);
voice_say_t voice_small_say(const char *text, voice_sink_fn sink, void *ctx, uint32_t *samples);
void voice_small_close(void);

#ifdef __cplusplus
}
#endif

#endif
