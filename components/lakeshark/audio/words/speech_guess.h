#ifndef SPEECH_GUESS_H
#define SPEECH_GUESS_H

/* How a word no list knows is probably said: a small net from letters to
   sounds (sanoTTS, GPL-3.0-or-later; see NOTICE). The net's file is made by
   app-sdk/voice/make_guess.py. Plain C, nothing allocated. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_LETTERS 40
#define SG_SOUNDS  62
#define SG_D       64

typedef struct {                        /* about 66 KB, may lie in PSRAM */
    float mem[SG_LETTERS + 2][SG_D], mk[SG_LETTERS + 2][SG_D], mv[SG_LETTERS + 2][SG_D], tmp[2][SG_D];
    float k[SG_SOUNDS + 1][SG_D], v[SG_SOUNDS + 1][SG_D];
    float a[2 * SG_D], b[2 * SG_D], score[SG_SOUNDS + 3];
} sg_t;

/* net: 4-byte aligned. word: ASCII letters and '. The signs, numbered as in
   speech_words.h, go to said; returns how many, 0 when it cannot. */
int sg_word(sg_t *g, const void *net, size_t len, const char *word, uint8_t *said, int cap);

#ifdef __cplusplus
}
#endif

#endif
