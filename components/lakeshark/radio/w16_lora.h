/* SPDX-License-Identifier: GPL-3.0-or-later
   MESH listening through the Meshnology W16 on the USB port: its own `mesh`
   command, each packet back as text lines. Receive only: send() refuses, and
   nothing here ever writes the W16's `tx` or `mesh arm`. */
#ifndef LS_W16_LORA_H
#define LS_W16_LORA_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "ls_radios.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The W16 as MESH's radio: NULL with a LoRa part on the board, or no W16. */
const ls_radio_lora_t *ls_w16_lora(void);

#define W16_LORA_MAX 255
typedef struct { uint16_t len; float rssi, snr; uint8_t data[W16_LORA_MAX]; } w16_lora_pkt_t;

/* `MR SEQ TAG HZ RSSI SNR LEN CRC MS`, then `MD SEQ K HEX` with 96 bytes a
   part. A packet counts once every part is in and its CRC agrees. */
typedef struct {
    char line[240];
    unsigned n;
    bool cut, open, on_air;
    unsigned seq, next, at;
    uint16_t crc;
    w16_lora_pkt_t pkt;
} w16_lora_text_t;

static inline uint16_t w16_lora_crc(const uint8_t *b, unsigned n)
{
    uint16_t c = 0xFFFF;
    while (n--) { c ^= (uint16_t)(*b++ << 8); for (int k = 0; k < 8; k++) c = (uint16_t)(c & 0x8000 ? c << 1 ^ 0x1021 : c << 1); }
    return c;
}
static inline int w16_lora_nibble(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* 1: t->pkt is whole. */
static inline int w16_lora_line(w16_lora_text_t *t)
{
    char *p, *e;
    if (strstr(t->line, "OK mesh")) { t->on_air = true; return 0; }
    if ((p = strstr(t->line, "MR "))) {
        t->open = false;
        t->seq = (unsigned)strtoul(p + 3, &e, 10);
        if (*e != ' ' || !(e = strchr(e + 1, ' '))) return 0;      /* the preset's tag */
        (void)strtoul(e, &e, 10);
        t->pkt.rssi = strtof(e, &e);
        t->pkt.snr = strtof(e, &e);
        const unsigned long len = strtoul(e, &e, 10);
        t->crc = (uint16_t)strtoul(e, &e, 16);
        if (!len || len > W16_LORA_MAX) return 0;
        t->pkt.len = (uint16_t)len;
        t->next = 1;
        t->at = 0;
        t->open = true;
        return 0;
    }
    if (!(p = strstr(t->line, "MD ")) || !t->open) return 0;
    const unsigned seq = (unsigned)strtoul(p + 3, &e, 10), k = (unsigned)strtoul(e, &e, 10);
    if (seq != t->seq || k != t->next || *e != ' ') { t->open = false; return 0; }
    const unsigned left = t->pkt.len - t->at, n = left < 96 ? left : 96;
    e++;
    for (unsigned i = 0; i < n; i++) {
        const int h = w16_lora_nibble(e[2 * i]), l = h < 0 ? -1 : w16_lora_nibble(e[2 * i + 1]);
        if (l < 0) { t->open = false; return 0; }
        t->pkt.data[t->at + i] = (uint8_t)(h << 4 | l);
    }
    t->at += n;
    t->next++;
    if (t->at < t->pkt.len) return 0;
    t->open = false;
    return w16_lora_crc(t->pkt.data, t->pkt.len) == t->crc;
}

static inline void w16_lora_feed(w16_lora_text_t *t, const uint8_t *p, size_t n, void (*whole)(const w16_lora_pkt_t *, void *), void *ctx)
{
    for (size_t i = 0; i < n; i++) {
        const char c = (char)p[i];
        if (c == '\n' || c == '\r') {
            t->line[t->n] = 0;
            if (t->n && !t->cut && w16_lora_line(t)) whole(&t->pkt, ctx);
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
