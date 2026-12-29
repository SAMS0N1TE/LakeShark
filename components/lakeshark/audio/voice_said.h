#ifndef VOICE_SAID_H
#define VOICE_SAID_H

/* Sentences a small voice said before, so that saying them again costs a read
   instead of a synthesis. The sound is kept as it was, sample for sample, under
   a key of everything it is made from (voice_small.c).

   Only what is said a second time is kept: most texts come once, and a message
   somebody sent does not end up on the card for having been read out. New
   sounds stay in memory until voice_said_rest(), which writes them; the file
   has 64 places of 8 s and the one not used for longest is overwritten, so it
   never passes 16.4 MB. It can be deleted at any time. Speech task only. */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef VOICE_SAID_FILE
#define VOICE_SAID_FILE "/sdcard/lakeshark/packs/said.bin"
#endif
#define VOICE_SAID_PLACES 64
#define VOICE_SAID_MAX    (128 * 1024)      /* samples of one sentence, 8.2 s */

/* Samples of that sentence, 0 when it has to be made. Then _read() gives them. */
int  voice_said_find(uint64_t key);
bool voice_said_read(int at, int16_t *pcm, int n);

/* For one being made: whether it is worth keeping, its samples as they come,
   and whether it was finished. */
bool voice_said_begin(uint64_t key);
void voice_said_add(const int16_t *pcm, int n);
void voice_said_end(bool whole);

/* Writes what is new and gives file and memory back. */
void voice_said_rest(void);

#ifdef __cplusplus
}
#endif

#endif
