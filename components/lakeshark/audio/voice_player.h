#ifndef VOICE_PLAYER_H
#define VOICE_PLAYER_H

/* Speaks a text with a voice from the card, or with a way of speaking built on
   one (<id>.sty, both in voice_small.h). The firmware module
   "voice": speech.c calls it for a chosen voice and speaks with the
   built-in voice whenever the answer is VOICE_SAY_NO, also when the module is
   not loaded yet. Runs in the speech task only. */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VOICE_ID_MAX  24                /* with its end */
#ifndef VOICE_PACK_DIR
#define VOICE_PACK_DIR "/sdcard/lakeshark/packs"
#endif

typedef enum {
    VOICE_SAY_NO = 0,                   /* no card, no such voice, no word in the text, or the card went away */
    VOICE_SAY_DONE,
    VOICE_SAY_STOPPED,                  /* the sink said stop */
} voice_say_t;

/* 16 kHz samples; false: stop. */
typedef bool (*voice_sink_fn)(const int16_t *pcm, int n, void *ctx);

/* A failed cache read is synthesized from the loaded model. Never replay
   earlier sentences through the fallback after PCM has reached the sink. */
voice_say_t voice_player_say(const char *id, const char *text, voice_sink_fn sink, void *ctx, uint32_t *samples);
/* Gives file and memory back; the next sentence opens the voice again. */
void voice_player_rest(void);
/* Whether the player is there. In a firmware with modules this also asks for
   it, so that it is loaded by the time somebody speaks. */
bool voice_player_ready(void);
/* Asked before the module leaves memory: false while a voice is open. */
bool voice_player_free(void);

/* Lower case letters, digits and '-', 1 to VOICE_ID_MAX - 1 of them. */
static inline bool voice_id_ok(const char *id)
{
    int n = 0;
    for (; id && id[n]; n++) {
        const char c = id[n];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') || n >= VOICE_ID_MAX - 1) return false;
    }
    return n > 0;
}

#ifdef __cplusplus
}
#endif

#endif
