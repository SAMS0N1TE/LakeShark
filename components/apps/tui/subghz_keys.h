/* Flipper "key" files: a protocol, a number of bits and the key, with no
   pulses in them. The fixed-code ones are turned into pulses here, from the
   timings in the table. Rolling-code ones are only named: what they hold is
   one press that the receiver has already used up. */
#ifndef SUBGHZ_KEYS_H
#define SUBGHZ_KEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "subghz_file.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SGK_RAW,        /* recorded pulses, not a key                         */
    SGK_FIXED,      /* the same code every press: can be built and sent   */
    SGK_ROLLING,    /* a new code every press: shown, never sent          */
    SGK_OTHER,      /* a sensor, or a format with no timings here         */
} sgk_class_t;

typedef struct {
    char     proto[24];
    uint8_t  cls;           /* sgk_class_t */
    uint16_t bits;
    uint64_t key;
    uint32_t te;            /* the file's own time element, 0 without one */
    uint16_t guard, repeat; /* Guard_time and Repeat, 0 without           */
    bool     has_key;
    int      frames;        /* how often the built signal says it         */
} sgk_key_t;

sgk_class_t sgk_class(const char *proto);

/* One line of a key file. Data_RAW blocks are not kept here: see sgk_load. */
void sgk_line(sgk_key_t *k, const char *line);

/* Why this key cannot be sent, NULL when it can. */
const char *sgk_refusal(const sgk_key_t *k);

/* The pulses of a fixed-code key: marks positive, spaces negative, first a
   mark and last a space. Returns the edges, 0 when it cannot be built. */
int sgk_build(sgk_key_t *k, int32_t *edges, int cap);

/* After subghz_file_load read a file that is not RAW: reads its key, and when
   it can be sent leaves the pulses in `edges` and `f` as a RAW file would be.
   False: nothing to send, and `k` says what it is. */
bool sgk_load(const char *path, subghz_file_t *f, sgk_key_t *k, int32_t *edges,
              int cap, char *line, size_t line_len);

/* "Princeton, 24 bits, 123456" for a line of text. */
void sgk_text(const sgk_key_t *k, char *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
