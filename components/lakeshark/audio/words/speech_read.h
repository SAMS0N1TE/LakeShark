#ifndef SPEECH_READ_H
#define SPEECH_READ_H

/* From words to sounds, for every voice: the words built into the firmware,
   then a big list and a net for names when they are there, then the caller's
   own rules. Goes between speech_text.h and a voice. One user at a time. */

#include "speech_words.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*speech_rules_fn)(const char *word, char *ipa, unsigned cap);

/* A word as IPA for the formant voices; false when the rules should say it. */
bool speech_read_word(const char *word, char *ipa, unsigned cap);

/* The big list (read piece by piece) and what guesses a name (speech_guess.h);
   NULL takes one away. */
bool speech_read_list(sw_read_fn read, void *ctx, uint32_t bytes);
typedef int (*speech_guess_fn)(const char *word, uint8_t *said, int cap);
void speech_read_guess(speech_guess_fn guess);
/* What says a word that nothing here knows. */
void speech_read_rules(speech_rules_fn rules);

/* A text (already prepared by speech_text.h) as the numbers a small voice takes,
   with its begin and end. Moves *text on; false when nothing is left. Cuts at a
   sentence, else at a word, when more than max numbers would be needed. */
bool speech_read_ids(const char **text, uint8_t *ids, int max, int *n);

#ifdef __cplusplus
}
#endif

#endif
