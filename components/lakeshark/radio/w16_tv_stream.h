/* SPDX-License-Identifier: GPL-3.0-or-later
   LakeShark original. The byte stream a Meshnology W16 sends while its
   `laketv` console command runs: console text, then LAKE TV's 192-byte
   packets back to back, then text again when it ends. Pure C, so the bench
   tests it. */
#ifndef LS_W16_TV_STREAM_H
#define LS_W16_TV_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define W16_TV_WIRE 192

typedef struct {
    uint8_t buf[1024];
    size_t len;
    bool ready;        /* the receiver answered and is running */
    bool failed;       /* it answered with an error, or is busy */
    bool ended;        /* its closing line has come through */
    unsigned bad;      /* packets with a wrong checksum */
} w16_stream_t;

typedef uint32_t (*w16_crc_fn)(const uint8_t *p, size_t n);
typedef void (*w16_packet_fn)(const uint8_t *pkt, void *ctx);

static inline void w16_stream_reset(w16_stream_t *s) { memset(s, 0, sizeof(*s)); }

static inline const uint8_t *w16_find(const uint8_t *p, size_t n, const char *what)
{
    const size_t k = strlen(what);
    for (size_t i = 0; i + k <= n; i++)
        if (p[i] == (uint8_t)what[0] && !memcmp(p + i, what, k)) return p + i;
    return NULL;
}

static inline void w16_drop(w16_stream_t *s, size_t n)
{
    if (n > s->len) n = s->len;
    memmove(s->buf, s->buf + n, s->len - n);
    s->len -= n;
}

/* Text before the packets: waits for "LTV RX915 setup=<n>" and a line end. */
static inline void w16_text(w16_stream_t *s)
{
    static const char SETUP[] = "LTV RX915 setup=";
    if (w16_find(s->buf, s->len, "TV busy")) { s->failed = true; s->len = 0; return; }
    const uint8_t *at = w16_find(s->buf, s->len, SETUP);
    if (!at) {
        /* Keep enough to match a line split across two reads. */
        if (s->len > sizeof(SETUP)) w16_drop(s, s->len - sizeof(SETUP));
        return;
    }
    const size_t v = (size_t)(at - s->buf) + sizeof(SETUP) - 1;
    const uint8_t *end = v < s->len ? memchr(s->buf + v, '\n', s->len - v) : NULL;
    if (!end) return;
    if (s->buf[v] == '0' && (s->buf[v + 1] == '\r' || s->buf[v + 1] == '\n')) s->ready = true;
    else s->failed = true;
    w16_drop(s, (size_t)(end - s->buf) + 1);
}

static inline void w16_packets(w16_stream_t *s, w16_crc_fn crc, w16_packet_fn out, void *ctx)
{
    while (s->len >= 8) {
        const uint8_t *at = w16_find(s->buf, s->len, "LSTV");
        const size_t skip = at ? (size_t)(at - s->buf) : s->len;
        if (w16_find(s->buf, skip, "LTV err=")) { s->ended = true; s->len = 0; return; }
        if (!at) { w16_drop(s, s->len - 7); return; }
        if (skip) w16_drop(s, skip);
        if (s->len < W16_TV_WIRE) return;
        uint32_t want;
        memcpy(&want, s->buf + W16_TV_WIRE - 4, 4);
        if (crc(s->buf, W16_TV_WIRE - 4) != want) { s->bad++; w16_drop(s, 4); continue; }
        out(s->buf, ctx);
        w16_drop(s, W16_TV_WIRE);
    }
}

static inline void w16_stream_feed(w16_stream_t *s, const uint8_t *p, size_t n,
                                   w16_crc_fn crc, w16_packet_fn out, void *ctx)
{
    while (n && !s->ended && !s->failed) {
        size_t take = sizeof(s->buf) - s->len;
        if (take > n) take = n;
        memcpy(s->buf + s->len, p, take);
        s->len += take;
        p += take;
        n -= take;
        if (!s->ready) w16_text(s);
        if (s->ready) w16_packets(s, crc, out, ctx);
        /* A line that never ends: only noise fills the buffer. */
        if (s->len == sizeof(s->buf)) s->len = 0;
    }
}

/* The last bytes after a stop: up to 13 KB of queued packets come out first,
   then the W16's own counts, "LTV err=0 good=.. bad=.. drop=.. ...". */
typedef struct { uint8_t b[256]; size_t n; } w16_tail_t;

static inline void w16_tail_add(w16_tail_t *t, const uint8_t *p, size_t n)
{
    if (n > sizeof(t->b)) { p += n - sizeof(t->b); n = sizeof(t->b); }
    if (t->n + n > sizeof(t->b)) {
        const size_t cut = t->n + n - sizeof(t->b);
        memmove(t->b, t->b + cut, t->n - cut);
        t->n -= cut;
    }
    memcpy(t->b + t->n, p, n);
    t->n += n;
}
/* Copies the counts line, without its line end; false when it is not there. */
static inline bool w16_tail_line(const w16_tail_t *t, char *out, size_t cap)
{
    const uint8_t *at = w16_find(t->b, t->n, "LTV err=");
    if (!at || !cap) return false;
    size_t k = 0;
    for (const uint8_t *q = at; q < t->b + t->n && *q >= ' ' && *q < 127 && k + 1 < cap; q++) out[k++] = (char)*q;
    out[k] = 0;
    return true;
}

#endif
