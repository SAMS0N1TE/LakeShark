#ifndef WORD_READER_H
#define WORD_READER_H

/* Says how a word is pronounced: the table in the module "words", then the big
   list and the net for names from the card, when they are there. speech.c gives
   it to the voice for the CLEAR reading; whatever it does not know, or while
   the module is not loaded yet, is said by the voice's own rules as before.
   Speech task only. */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef WORD_DIR
#define WORD_DIR "/sdcard/lakeshark/packs"      /* words.lsw, names.lsg */
#endif

/* Borrow the two sections until word_reader_rest(), before freeing the voice. */
bool word_reader_bind(const void *list, uint32_t bytes, const void *net, uint32_t len);
/* The word as IPA; false: not known here. */
bool word_reader_word(const char *word, char *ipa, unsigned cap);
/* A text of speech_text.h as the numbers a small voice takes (speech_read.h). */
bool word_reader_ids(const char **text, uint8_t *ids, int max, int *n);
/* Closes the files and gives their memory back; the next word opens them. */
void word_reader_rest(void);
/* Asks for the module, so that it is there when somebody speaks. */
void word_reader_want(void);
bool word_reader_ready(void);
/* Asked before the module leaves memory. */
bool word_reader_free(void);

#ifdef __cplusplus
}
#endif

#endif
