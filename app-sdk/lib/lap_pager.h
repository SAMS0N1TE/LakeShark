/* SPDX-License-Identifier: GPL-3.0-only
   Pagers from I/Q samples: POCSAG 512, 1200, 2400 and FLEX 1600 to 6400.

       lap_pager_t *ear = malloc(lap_pager_bytes());         // 89 KB for each channel
       lap_pager_init(ear, 256000, 0, LAP_PAGER_ALL, page, NULL);
       ...
       lap_pager_iq(ear, iq, pairs);                          // what lap_rx_read gave
       ...
       void page(void *user, const lap_pager_page_t *p) { ... p->address, p->text ... }

   offset_hz puts the channel beside the middle of the stream, so several of these
   on the same samples read several channels at once. After a retune call
   lap_pager_init again, after a gap in the samples lap_pager_cut: a page torn in
   two must not be put together.

   It compares the two (or four) tones over exactly one bit, finds them in the
   spectrum first and corrects the code from the levels, so it reads pages 3 to
   18 dB below what an FM detector needs, and a sender off frequency by up to 2 kHz
   costs next to nothing. The marks say how each letter came through:

       p->text[i] == LAP_PAGER_LOST      nothing is known of it
       lap_pager_mended(p, i)            the code put its word right: likely, not sure
       neither                           it came through

   Plain C, no firmware calls; needs lap_fft. Test: app-sdk/tests/test_pager.py. */
#ifndef LAP_PAGER_H
#define LAP_PAGER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LAP_PAGER_POCSAG, LAP_PAGER_FLEX };
/* What to look for. FLEX by its bits a second and its tones. */
enum { LAP_PAGER_ALL, LAP_PAGER_512, LAP_PAGER_1200, LAP_PAGER_2400, LAP_PAGER_1600_2,
       LAP_PAGER_3200_2, LAP_PAGER_3200_4, LAP_PAGER_6400_4 };
#define LAP_PAGER_TEXT 256
#define LAP_PAGER_LOST 0x7F     /* stands in text[] for a character that did not get through */
typedef struct {
    uint64_t address;           /* the capcode */
    uint16_t baud;
    uint8_t protocol, function, levels;
    char type;                  /* 'A' words, 'N' numbers, 'T' a tone, '?' either */
    char text[LAP_PAGER_TEXT];
    uint8_t mended[LAP_PAGER_TEXT/8]; /* a bit a character: it stands in a word the code had to put right */
    uint8_t fixed;              /* bits put right by the code */
    uint8_t lost;               /* characters missing, at most 255 */
    uint8_t quality;            /* 0..100: how far apart the tones were */
    int16_t offset_hz;          /* the sender beside the channel */
    uint16_t deviation_hz;
} lap_pager_page_t;
static inline bool lap_pager_mended(const lap_pager_page_t *p, int i) { return p->mended[i >> 3] >> (i & 7) & 1; }
static inline void lap_pager_mend(lap_pager_page_t *p, int i) { p->mended[i >> 3] |= (uint8_t)(1u << (i & 7)); }
typedef void (*lap_pager_sink_fn)(void *user, const lap_pager_page_t *page);

/* The signal as it is right now, for a picture. */
enum { LAP_PAGER_SYMBOLS = 256 };
typedef struct {
    bool carrier;               /* two tones, as a pager sender makes them */
    bool locked;                /* in the middle of a batch or a frame */
    float offset_hz, deviation_hz;
    int protocol, baud, levels; /* of the last lock, baud 0 before the first */
    uint32_t words, repaired, lost, bits_fixed;
    float quality;              /* of the last word, 0..1 */
    int8_t symbol[LAP_PAGER_SYMBOLS]; /* the last symbols, -127 lowest tone .. 127 highest */
    uint32_t symbols;           /* how many so far: the newest is at (symbols - 1) % LAP_PAGER_SYMBOLS */
} lap_pager_signal_t;

typedef struct lap_pager lap_pager_t;
size_t lap_pager_bytes(void);
void lap_pager_init(lap_pager_t *p, unsigned rate_hz, int offset_hz, int mode, lap_pager_sink_fn sink, void *user);
/* True when these samples held signs of a pager: a preamble, a sync or a valid word. */
bool lap_pager_iq(lap_pager_t *p, const int16_t *iq, int pairs);
/* Samples are missing before the next ones. A page under way is given as far as it
   came, its tones and the counts stay. */
void lap_pager_cut(lap_pager_t *p);
/* The end of a recording: reads what it still held back (a thirtieth of a second). */
void lap_pager_flush(lap_pager_t *p);
const lap_pager_signal_t *lap_pager_signal(const lap_pager_t *p);

/* From a chip that finds the sync word itself: the 64 bytes after it. Needs an
   init too, with any rate, 0 as well. */
bool lap_pager_batch(lap_pager_t *p, const uint8_t *bytes, int n, int baud, bool inverted);

/* b is a's message sent again: same receiver, same length, no sure letter
   different and half of them equal. a gets b's letters where it has gaps, and
   its sure ones for mended ones. Returns the gaps filled, -1 for another message. */
int lap_pager_same(lap_pager_page_t *a, const lap_pager_page_t *b);

/* The code by itself, BCH(31,21) and parity. From bits: 0 clean, 1 put right, -1
   no codeword. From 32 levels, first bit first, above 0 for a 1: the cheapest
   flips that make a codeword; returns how many or -1, cost is their level over
   the mean one. */
int lap_pager_code_bits(uint32_t *word);
int lap_pager_code(const float *level, uint32_t *word, float *cost);

#ifdef __cplusplus
}
#endif
#endif
