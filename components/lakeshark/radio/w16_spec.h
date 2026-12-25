/* SPDX-License-Identifier: GPL-3.0-or-later
   A receive-only spectrum from the Meshnology W16 on the USB port: its own
   `survey LO HI` command, 128 levels a pass as text lines. The W16 does one
   job at a time, so this and LAKE TV take turns: opening LAKE TV ends the
   survey, and a survey asked for while LAKE TV runs waits for it to end. */
#ifndef LS_W16_SPEC_H
#define LS_W16_SPEC_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define W16_SPEC_BINS   128
#define W16_SPEC_MIN_HZ 100000u
#define W16_SPEC_MAX_HZ 200000000u       /* the widest span one survey takes */

typedef struct {
    uint32_t lo_hz, hi_hz, serial, pass_ms;
    int16_t db[W16_SPEC_BINS];           /* the W16's own scale: 0 is full */
} w16_spec_row_t;

typedef enum {
    W16_SPEC_OFF, W16_SPEC_NO_W16, W16_SPEC_WAIT_TV, W16_SPEC_STARTING, W16_SPEC_RUNNING, W16_SPEC_NO_ANSWER
} w16_spec_state_t;

/* The W16 listens through one 125 kHz filter, about 65 ms a step (62.5 kHz
   for a span under 500 kHz, so 128 columns still mean something). Where a
   column is wider than the filter the steps grow with it, at most 3.2 times:
   every column still gets a look, and a pass takes seconds, not a minute. */
static inline unsigned w16_spec_k(uint32_t span) { return span < 500000u ? 250 : 500; }
static inline unsigned w16_spec_pb(uint32_t span)
{
    const unsigned pb = span / W16_SPEC_BINS / 1250u;
    return pb < 100 ? 100 : pb > 320 ? 320 : pb;
}
static inline uint32_t w16_spec_pass_ms(uint32_t span)
{
    const uint32_t step = w16_spec_k(span) * w16_spec_pb(span) * 5u / 2u;
    return (span / step + 1) * 65u;
}

/* Asked for again on every frame that draws it; it ends by itself 2 s after
   the last ask, or at once on stop. A new span starts the pass over. */
w16_spec_state_t ls_w16_spec_ask(uint32_t lo_hz, uint32_t hi_hz);
void ls_w16_spec_stop(void);
/* The newest whole pass, once: false when `last` is already its serial. */
bool ls_w16_spec_read(w16_spec_row_t *out, uint32_t last);

/* One text stream, `SV LO HI FIRST HEX` twice a pass (columns 0 and 64, a
   byte a column, 160 = 0 dB), then `SP HZ DB MSms STEPS`. */
typedef struct {
    char line[192];
    unsigned n;
    bool cut, half;
    char said[104];                      /* its last words that were no reading */
    w16_spec_row_t row;
} w16_spec_text_t;

static inline int w16_spec_nibble(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* 1: a pass is whole in t->row. */
static inline int w16_spec_line(w16_spec_text_t *t)
{
    const char *p = strstr(t->line, "SV ");      /* the prompt may stand before it */
    char *e;
    if (!p) {
        if (strncmp(t->line, "SP ", 3)) { strncpy(t->said, t->line, sizeof(t->said) - 1); t->said[sizeof(t->said) - 1] = 0; }
        return 0;
    }
    const uint32_t lo = strtoul(p + 3, &e, 10);
    const uint32_t hi = strtoul(e, &e, 10);
    const unsigned first = (unsigned)strtoul(e, &e, 10);
    if (*e != ' ' || hi <= lo || (first != 0 && first != W16_SPEC_BINS / 2)) return 0;
    const char *hex = ++e;
    if (strspn(hex, "0123456789abcdefABCDEF") < W16_SPEC_BINS) return 0;
    if (first && (!t->half || lo != t->row.lo_hz || hi != t->row.hi_hz)) return 0;
    for (unsigned i = 0; i < W16_SPEC_BINS / 2; i++)
        t->row.db[first + i] = (int16_t)(w16_spec_nibble(hex[2 * i]) * 16 + w16_spec_nibble(hex[2 * i + 1]) - 160);
    t->row.lo_hz = lo;
    t->row.hi_hz = hi;
    t->half = !first;
    return first != 0;
}

/* Calls whole(row, ctx) for every pass that is complete. */
static inline void w16_spec_feed(w16_spec_text_t *t, const uint8_t *p, size_t n, void (*whole)(const w16_spec_row_t *, void *), void *ctx)
{
    for (size_t i = 0; i < n; i++) {
        const char c = (char)p[i];
        if (c == '\n' || c == '\r') {
            t->line[t->n] = 0;
            if (t->n && !t->cut && w16_spec_line(t)) whole(&t->row, ctx);
            t->n = 0;
            t->cut = false;
        } else if (t->n < sizeof(t->line) - 1) t->line[t->n++] = c;
        else t->cut = true;
    }
}

#ifdef __cplusplus
}
#endif
#endif
