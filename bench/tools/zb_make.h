/* 802.15.4 and Zigbee frames as a radio hands them over, for the tests and
   the simulator: the bytes a real network of this shape sends, checksum last. */
#ifndef ZB_MAKE_H
#define ZB_MAKE_H
#include <stdint.h>
#include <stddef.h>

typedef struct { uint8_t p[127]; size_t n; } zb_bytes_t;
static inline void zb_8(zb_bytes_t *b, unsigned v) { if (b->n < 125) b->p[b->n++] = (uint8_t)v; }
static inline void zb_16(zb_bytes_t *b, unsigned v) { zb_8(b, v & 255); zb_8(b, v >> 8 & 255); }
static inline void zb_64(zb_bytes_t *b, uint64_t v) { for (int i = 0; i < 8; i++) zb_8(b, (unsigned)(v >> (8 * i)) & 255); }
static inline void zb_close(zb_bytes_t *b)
{
    uint16_t crc = 0;
    for (size_t i = 0; i < b->n; i++) {
        crc ^= b->p[i];
        for (int k = 0; k < 8; k++) crc = (uint16_t)((crc >> 1) ^ ((crc & 1) ? 0x8408 : 0));
    }
    b->p[b->n] = crc & 255; b->p[b->n + 1] = crc >> 8;
    b->n += 2;
}
/* The MAC header with short addresses in one network. type 1 data, 3 command. */
static inline void zb_mac(zb_bytes_t *b, unsigned type, unsigned seq, unsigned pan, unsigned dst, unsigned src, int ack, int sealed)
{
    b->n = 0;
    zb_16(b, type | (sealed ? 8u : 0) | (ack ? 0x20u : 0) | 0x40u | 0x8800u);
    zb_8(b, seq); zb_16(b, pan); zb_16(b, dst); zb_16(b, src);
}
/* A Zigbee packet: hop from `via` to `to`, made by `src` for `dst`, sealed as every home network is. */
static inline void zb_packet(zb_bytes_t *b, unsigned seq, unsigned pan, unsigned to, unsigned via, unsigned dst, unsigned src,
                             unsigned radius, uint64_t src_ext, uint32_t counter, int payload)
{
    zb_mac(b, 1, seq, pan, to, via, to < 0xfff8, 0);
    zb_16(b, 0x0008u | 0x0200u | (src_ext ? 0x1000u : 0));
    zb_16(b, dst); zb_16(b, src); zb_8(b, radius); zb_8(b, seq * 7 & 255);
    if (src_ext) zb_64(b, src_ext);
    zb_8(b, 0x28); zb_16(b, counter & 0xffff); zb_16(b, counter >> 16);
    zb_64(b, via == src && src_ext ? src_ext : 0x00158d0000000000ULL | via);      /* whoever sends this hop */
    zb_8(b, 0);
    for (int i = 0; i < payload + 4; i++) zb_8(b, (counter * 31 + (unsigned)i * 97) & 255);
    zb_close(b);
}
static inline void zb_beacon(zb_bytes_t *b, unsigned seq, unsigned pan, unsigned src, int hub, int joinable, int depth, uint64_t ext_pan)
{
    b->n = 0;
    zb_16(b, 0x8000u);
    zb_8(b, seq); zb_16(b, pan); zb_16(b, src);
    zb_16(b, 0x0fffu | (hub ? 0x4000u : 0) | (joinable ? 0x8000u : 0));
    zb_8(b, 0); zb_8(b, 0);
    zb_8(b, 0); zb_8(b, 0x22); zb_8(b, 0x84u | (unsigned)depth << 3);
    zb_64(b, ext_pan);
    zb_8(b, 255); zb_16(b, 0xffff); zb_8(b, 0);
    zb_close(b);
}
static inline void zb_poll(zb_bytes_t *b, unsigned seq, unsigned pan, unsigned parent, unsigned src) { zb_mac(b, 3, seq, pan, parent, src, 1, 0); zb_8(b, 4); zb_close(b); }
static inline void zb_ack(zb_bytes_t *b, unsigned seq) { b->n = 0; zb_16(b, 2); zb_8(b, seq); zb_close(b); }
/* Thread and the like: the MAC itself is sealed, extended addresses. */
static inline void zb_sealed_mac(zb_bytes_t *b, unsigned seq, unsigned pan, uint64_t dst, uint64_t src, int payload)
{
    b->n = 0;
    zb_16(b, 1u | 8u | 0x20u | 0x40u | 0x0c00u | 0xc000u | 0x1000u);
    zb_8(b, seq); zb_16(b, pan); zb_64(b, dst); zb_64(b, src);
    zb_8(b, 0x0d); zb_16(b, seq); zb_16(b, 0); zb_8(b, 1);
    for (int i = 0; i < payload + 4; i++) zb_8(b, (seq * 13 + (unsigned)i * 53) & 255);
    zb_close(b);
}
#endif
