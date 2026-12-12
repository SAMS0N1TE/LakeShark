/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PAGERS_DECODER_H
#define PAGERS_DECODER_H
#include <stdbool.h>
#include <stdint.h>

enum { PAGER_POCSAG, PAGER_FLEX };
enum { PAGER_ALL, PAGER_512, PAGER_1200, PAGER_2400, PAGER_1600_2,
       PAGER_3200_2, PAGER_3200_4, PAGER_6400_4 };
#define PAGER_TEXT_MAX 256
typedef struct {
    uint64_t address;
    uint16_t baud;
    uint8_t protocol, function, levels;
    char type, text[PAGER_TEXT_MAX];
} pager_page_t;
typedef void (*pager_sink_fn)(void *, const pager_page_t *);

/* One receiver per app. Reset on every stream seam. Feed returns fresh
   preamble, sync or codeword evidence for the scanner. */
void pager_decoder_reset(unsigned rate, int mode, pager_sink_fn sink, void *user);
bool pager_decoder_iq(const int16_t *iq, int pairs);
/* FM BCH(31,21) and parity. Returns 0 clean, 1 corrected, -1 invalid. */
int pager_check_codeword(uint32_t *cw);
void pager_poc_reset(float rate, pager_sink_fn sink, void *user);
bool pager_poc_feed(const float *audio, int n, int mode);
bool pager_poc_batch(const uint8_t *bytes, int n, int baud, bool inverted);
void pager_poc_flush(void);
void pager_flex_reset(float rate, pager_sink_fn sink, void *user);
bool pager_flex_feed(const float *audio, int n, int mode);
#endif
