#ifndef SPEECH_TEXT_H
#define SPEECH_TEXT_H

/* Turns text written for a screen into words a voice can say: "433.920 MHz"
   becomes "four three three point nine two zero megahertz". Plain C, no
   memory of its own, no engine: every voice gets the same words. */

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Takes the next stretch of `*p` (a sentence, or as many whole words as fit)
   and writes it to `out`. Moves `*p` on. False when nothing is left. */
bool speech_text_next(const char **p, char *out, size_t n);

/* The whole text at once, cut at a word when `n` is too small. */
void speech_text(const char *text, char *out, size_t n);

#ifdef __cplusplus
}
#endif

#endif
