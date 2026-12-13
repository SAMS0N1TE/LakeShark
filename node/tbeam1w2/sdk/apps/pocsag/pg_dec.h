/* SPDX-License-Identifier: GPL-3.0-only
 * Native-stream port of LakeShark's components/lakeshark/apps/fm/pocsag.h. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PG_TEXT_MAX 256  /* includes NUL, as in the P4 PAGERS app */

typedef struct pocsag_ctx pocsag_ctx_t;
typedef struct {
    uint32_t capcode, len, fixes; /* decoded characters, corrected bits in address + message */
    uint8_t func;
    char kind;
    const char *text;            /* borrowed for the callback, NULL unless opted in */
} pg_dec_page_t;
typedef void (*pocsag_page_fn)(void *user, const pg_dec_page_t *page);
typedef struct {
    uint32_t syncs, batches, codewords, fixed, bad;
    bool synced;
} pg_dec_stats_t;

pocsag_ctx_t *pocsag_create_sink(pocsag_page_fn sink, void *user);
void pocsag_destroy(pocsag_ctx_t *c);
void pocsag_text(pocsag_ctx_t *c, bool on);
/* Stream gaps discard alignment and unfinished pages, keeping counters. */
void pocsag_seam(pocsag_ctx_t *c);
void pocsag_polarity(pocsag_ctx_t *c, unsigned polarity); /* 0 auto, 1 normal, 2 invert */
/* At a clean squelch end, deliver a last page that ended at a batch edge. */
void pocsag_end_burst(pocsag_ctx_t *c);
/* Clock-recovered FIFO bytes, MSB first, including the restored sync word. */
void pocsag_process_bits(pocsag_ctx_t *c, const uint8_t *data, size_t n);
const pg_dec_stats_t *pocsag_stats(const pocsag_ctx_t *c);
/* Returns the number of corrected bits (0..2), or -1 on an uncorrectable word. */
int pocsag_check_codeword(uint32_t *cw);
