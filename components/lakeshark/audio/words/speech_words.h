#ifndef SPEECH_WORDS_H
#define SPEECH_WORDS_H

/* How a word is said: packed word lists first, then the endings and joins of
   words they know, then letters by name for what has no vowel. What is left
   (names, mostly) is for the caller's rules or net.

   A list is made by app-sdk/voice/make_words.py. It is read through a function,
   so it can lie in flash, on storage or on the card; only a few blocks of it
   are in memory at a time. Plain C, nothing allocated, one user at a time per reader. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SW_SAID  96                     /* signs of one word, one byte each */
#define SW_WORD  40
#define SW_SIGNS 62
#define SW_BLOCK 640
#define SW_LISTS 3
#define SW_HELD  8                      /* blocks kept: the endings of a word search the same ones again */
#define SW_TOP   128                    /* first steps of a search that are remembered */

/* n bytes at off into to; false when it cannot. */
typedef bool (*sw_read_fn)(void *ctx, uint32_t off, void *to, uint32_t n);

typedef struct {
    sw_read_fn read;
    void *ctx;
    uint32_t words, blocks, index, body, bytes;
    uint8_t len[2][64];                 /* bits of each letter and each sign */
    uint8_t top[SW_TOP][12];            /* the words met there, cut off; empty: not yet */
} sw_list_t;

typedef struct {
    sw_list_t list[SW_LISTS];           /* the first that knows a word wins */
    int lists;
    bool join;                          /* also read unknown words as two known ones; a net does it better */
    struct { const sw_list_t *l; uint32_t i, bits, used; uint8_t from, b[SW_BLOCK]; } held[SW_HELD];
    uint32_t clock;
    uint32_t reads;                     /* for measurements */
} sw_t;

typedef enum { SW_NONE = 0, SW_LISTED, SW_ENDING, SW_JOINED, SW_LETTERS } sw_how_t;

/* Adds a list; false when it is not one. */
bool sw_add(sw_t *w, sw_read_fn read, void *ctx, uint32_t bytes);
bool sw_add_mem(sw_t *w, const void *list, uint32_t bytes);

/* The signs of one word (letters and ' in any case), as the small voices take
   them: values 1..61. Returns what it came from; *n is their number. */
sw_how_t sw_word(sw_t *w, const char *word, uint8_t said[SW_SAID], int *n);

/* Signs as IPA in UTF-8, the way the formant voices take it. */
int sw_ipa(const uint8_t *said, int n, char *out, size_t cap);
/* And back, for what the formant voices' rules make of a word. */
int sw_from_ipa(const char *ipa, uint8_t *said, int cap);

#ifdef __cplusplus
}
#endif

#endif
