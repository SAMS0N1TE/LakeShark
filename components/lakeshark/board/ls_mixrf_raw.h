#pragma once
/* What an app may say to the keyboard's chips itself (lap_mixrf_spi), and the
   queue it goes through to the radio worker. Shared with the simulator, so
   the same bytes are refused there.

   Reading is free. Writing is for receiving: nothing that keys a transmitter,
   fills a transmit buffer, answers by itself, moves a power setting, or
   changes the pins the worker listens on. One access a transaction, because a
   chip takes the next byte after a short one for a new command. */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "ls_mixrf.h"

static inline bool mixrf_raw_cc(const uint8_t *b, unsigned n)
{
    const unsigned reg = b[0] & 0x3f, last = reg + n - 2;
    const bool rd = b[0] & 0x80, burst = b[0] & 0x40;
    if (reg >= 0x30 && reg <= 0x3d) {
        if (burst) return rd && n == 2;                         /* a status register, one at a time */
        return n == 1 && (reg == 0x33 || reg == 0x34 || reg == 0x36 || reg == 0x3a || reg == 0x3b || reg == 0x3d);
    }                                                           /* SCAL SRX SIDLE SFRX SFTX SNOP; read bit or not */
    if (n < 2 || (!burst && n != 2)) return false;
    if (reg >= 0x3e) return rd && (reg == 0x3f || n <= 9);      /* PATABLE and RX FIFO: read only */
    if (rd) return last <= 0x2e;
    if (reg < 0x03 || last > 0x2e || (reg <= 0x22 && last >= 0x22)) return false;     /* GDO pins, PA index */
    if (reg <= 0x17 && last >= 0x17) {                          /* MCSM1: after a packet, idle or receive on */
        const unsigned off = b[1 + 0x17 - reg] >> 2 & 3;
        if (off == 1 || off == 2) return false;
    }
    return true;
}
static inline bool mixrf_raw_nrf(const uint8_t *b, unsigned n)
{
    const unsigned reg = b[0] & 0x1f;
    if (b[0] < 0x20) return n >= 2 && n <= 6;
    if (b[0] == 0x61) return n >= 2 && n <= 33;                 /* a received payload */
    if (b[0] == 0x60) return n == 2;
    if (b[0] == 0xe1 || b[0] == 0xe2 || b[0] == 0xff) return n == 1;
    if (b[0] >= 0x40 || n < 2) return false;
    if (reg == 0x0a || reg == 0x0b) return n <= 6;              /* RX addresses; TX_ADDR is not one */
    if (n != 2) return false;
    switch (reg) {
    case 0x00: return b[1] & 1;                                 /* CONFIG: a receiver, always */
    case 0x01: case 0x1c: case 0x1d: return b[1] == 0;          /* it answers nothing by itself */
    case 0x06: return (b[1] & 0x96) == 0x06;                    /* no test carrier, the power as it is */
    case 0x02: case 0x03: case 0x05: case 0x07: return true;
    default: return (reg >= 0x0c && reg <= 0x0f) || (reg >= 0x11 && reg <= 0x16);
    }
}
static inline bool mixrf_raw_nfc(const uint8_t *b, unsigned n)
{
    if (n < 2) return false;
    if (b[0] == 0x9f) return true;                              /* its FIFO */
    if (b[0] == 0xfb) return n >= 3 && (b[1] & 0xc0) == 0x40 && (b[1] & 0x3f) + n - 3 <= 0x3f;
    const unsigned last = (b[0] & 0x3f) + n - 2;
    if ((b[0] & 0xc0) == 0x40) return last <= 0x3f;
    return (b[0] >= 0x0b && last <= 0x0e && b[0] <= 0x0e) ||    /* the receiver */
           (b[0] >= 0x2a && last <= 0x2b && b[0] <= 0x2b);      /* and when a field counts as one */
}
static inline bool mixrf_raw_ok(unsigned radio, const uint8_t *b, unsigned n)
{
    return radio == LS_MIXRF_SUBGHZ ? mixrf_raw_cc(b, n) : radio == LS_MIXRF_24G ? mixrf_raw_nrf(b, n) :
           radio == LS_MIXRF_NFC && mixrf_raw_nfc(b, n);
}

/* The queue. Under the driver's lock, all of it. */
enum { RAW_FREE, RAW_WAIT, RAW_BUSY, RAW_DONE, RAW_FAILED };
typedef struct {
    int serial;
    struct { int ticket; uint8_t state, radio, n, b[LS_MIXRF_RAW_MAX]; } e[8];
} mixrf_raw_t;
static inline int raw_put(mixrf_raw_t *q, unsigned radio, const uint8_t *tx, unsigned n)
{
    for (int i = 0; i < 8; i++) if (q->e[i].state == RAW_FREE) {
        q->serial = q->serial % 0x3fffffff + 1;
        q->e[i].ticket = q->serial;
        q->e[i].radio = (uint8_t)radio;
        q->e[i].n = (uint8_t)n;
        memcpy(q->e[i].b, tx, n);
        q->e[i].state = RAW_WAIT;
        return q->serial;
    }
    return 0;
}
/* The oldest waiting one, so they reach the chips in the order they came. */
static inline int raw_next(mixrf_raw_t *q)
{
    int at = -1;
    for (int i = 0; i < 8; i++)
        if (q->e[i].state == RAW_WAIT && (at < 0 || q->e[i].ticket < q->e[at].ticket)) at = i;
    if (at >= 0) q->e[at].state = RAW_BUSY;
    return at;
}
static inline int raw_take(mixrf_raw_t *q, int ticket, uint8_t *rx, unsigned cap)
{
    for (int i = 0; i < 8; i++) if (q->e[i].state != RAW_FREE && q->e[i].ticket == ticket) {
        if (q->e[i].state == RAW_WAIT || q->e[i].state == RAW_BUSY) return 0;
        const int n = q->e[i].state == RAW_DONE ? q->e[i].n : -1;
        if (n > 0) memcpy(rx, q->e[i].b, (unsigned)n < cap ? (unsigned)n : cap);
        q->e[i].state = RAW_FREE;
        return n;
    }
    return -1;
}
/* The app let go of these radios: nobody will ask any more. */
static inline void raw_drop(mixrf_raw_t *q, unsigned radios)
{
    for (int i = 0; i < 8; i++) if (q->e[i].radio & radios) { q->e[i].state = RAW_FREE; q->e[i].ticket = 0; }
}
