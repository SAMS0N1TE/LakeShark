/* DECT on the air, the pure part: carriers, the S-field search, the A-field
   and its R-CRC, and what a base broadcasts about itself. From ETSI
   EN 300 175-2, -3 and -6. Shared by `lrb dect` (radio/lrb) and the DECT app.

   Only the A-field is ever collected: 64 bits, sent in clear, 32 bits into a
   burst. The B-field behind it, where speech is, is not kept by anything here.

   Bits are GFSK at 1.152 Mbit/s, 11520 to a frame of 10 ms, 480 to a slot.
   No radio, clock or screen. Tests: bench/tests/test_dect.c. */
#ifndef LS_DECT_H
#define LS_DECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_DECT_BPS 1152000u
#define LS_DECT_DEV 288000u
#define LS_DECT_SLOT 480u          /* bits */
#define LS_DECT_SLOTS 24
#define LS_DECT_FRAME (LS_DECT_SLOT * LS_DECT_SLOTS)

/* 32 bits of preamble and sync: a base's, and a handset's, its inverse. */
#define LS_DECT_S_RFP 0xAAAAE98Au
#define LS_DECT_S_PP  0x55551675u

/* US DECT 6.0 has five carriers, up from 1921.536 MHz; Europe ten, numbered
   down from 1897.344 MHz. */
#define LS_DECT_CARS 10
static inline int ls_dect_cars(bool eu) { return eu ? 10 : 5; }
uint32_t ls_dect_hz(bool eu, int c);

typedef struct {
    uint32_t w;              /* last 32 bits, newest in bit 0 */
    uint64_t a;              /* A-field being collected */
    int need;                /* A-field bits still to come, 0 = searching */
    bool pp;                 /* it follows a handset's S-field */
    uint32_t rfps, pps;      /* S-fields found */
} ls_dect_sr_t;
/* An A-field is whole, right or damaged; `bits` of the chunk were used. */
typedef void (*ls_dect_a_fn)(void *ctx, const ls_dect_sr_t *s, size_t bits);
/* Demodulated bits, the first on the air in bit 7. One bit of the S-field may
   be wrong. */
void ls_dect_feed(ls_dect_sr_t *s, const uint8_t *d, size_t n, ls_dect_a_fn got, void *ctx);

/* The R-CRC of an A-field's first 48 bits, last bit inverted as it is sent. */
uint16_t ls_dect_rcrc(uint64_t a48);
static inline bool ls_dect_ok(uint64_t a) { return (uint16_t)a == ls_dect_rcrc(a >> 16); }

/* The tail: what kind (the header's TA bits) and its 40 bits. */
enum { LS_DECT_CT0 = 0, LS_DECT_CT1 = 1, LS_DECT_NT_FREE = 2, LS_DECT_NT = 3, LS_DECT_QT = 4, LS_DECT_MT = 6, LS_DECT_PT = 7 };
static inline unsigned ls_dect_ta(uint64_t a) { return (unsigned)(a >> 61) & 7u; }
static inline uint64_t ls_dect_tail(uint64_t a) { return (a >> 16) & 0xFFFFFFFFFFull; }

/* An RFPI taken apart. */
typedef struct {
    char cls;                /* 'A'..'E', '?' */
    uint16_t maker;          /* EMC, EIC or POC: who gave the number out; 0 with class D, E */
    uint32_t number;         /* the fixed part's own */
    uint8_t part;            /* RPN: which of its radios */
    uint8_t part_bits;
} ls_dect_id_t;
ls_dect_id_t ls_dect_id(uint64_t rfpi);

/* Qt static system information (heads 0 and 1): the slot this very burst is
   in, the carriers the base may use (bit 9 is carrier 0) and the one it says
   it is on. False for any other tail. */
bool ls_dect_static(uint64_t tail, int *slot, unsigned *cars, int *cn);
/* Qt fixed part capabilities (head 3): higher layer bits. */
#define LS_DECT_HLC_ADPCM   0x8000u
#define LS_DECT_HLC_GAP     0x4000u
#define LS_DECT_HLC_AUTH    0x0800u
#define LS_DECT_HLC_CIPHER  0x0400u
#define LS_DECT_HLC_LOCREG  0x0200u
#define LS_DECT_HLC_PAIRING 0x0008u
static inline bool ls_dect_caps(uint64_t tail, uint16_t *hlc) { if ((tail >> 36) != 3) return false; *hlc = (uint16_t)tail; return true; }

#ifdef __cplusplus
}
#endif
#endif
