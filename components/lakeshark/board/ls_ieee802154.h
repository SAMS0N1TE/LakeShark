/* Decode the addressing fields common to beacon, data, ACK and command frames. */
#ifndef LS_IEEE802154_H
#define LS_IEEE802154_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t addr;
    uint16_t pan;
    uint8_t addr_len;
    bool has_pan;
} ls_154_endpoint_t;

typedef struct {
    ls_154_endpoint_t dst, src;
    uint8_t type, version, seq;
    bool security, pending, ack_request, pan_compression, has_seq;
    uint8_t body;           /* where what follows the addresses starts */
    bool has_nwk;
    uint8_t nwk_type, radius, nwk_seq;
    uint16_t nwk_dst, nwk_src;
} ls_154_header_t;

static inline uint16_t ls_154_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline bool ls_154_fcs_ok(const uint8_t *psdu, size_t len)
{
    if (!psdu || len < 2 || len > 127) return false;
    uint16_t crc = 0;
    for (size_t i = 0; i < len - 2; i++) {
        crc ^= psdu[i];
        for (unsigned j = 0; j < 8; j++)
            crc = (crc >> 1) ^ ((crc & 1) ? 0x8408 : 0);
    }
    return crc == ls_154_le16(psdu + len - 2);
}

static inline bool ls_154_endpoint(const uint8_t **p, size_t *left, unsigned mode,
                                   bool pan, ls_154_endpoint_t *e)
{
    e->addr_len = mode == 3 ? 8 : mode;
    size_t n = (pan ? 2u : 0u) + e->addr_len;
    if (*left < n) return false;
    if (pan) {
        e->has_pan = true;
        e->pan = ls_154_le16(*p);
        *p += 2;
    }
    for (unsigned i = 0; i < e->addr_len; i++)
        e->addr |= (uint64_t)*(*p)++ << (8 * i);
    *left -= n;
    return true;
}

/* len includes the FCS. A MAC secured payload or header IE blocks the NWK peek. */
static inline bool ls_154_parse(const uint8_t *p, size_t len, ls_154_header_t *out)
{
    if (!p || !out || len < 4 || len > 127) return false;
    ls_154_header_t h = {0};
    uint16_t fc = ls_154_le16(p);
    unsigned dst = (fc >> 10) & 3, src = (fc >> 14) & 3;
    h.type = fc & 7;
    h.version = (fc >> 12) & 3;
    h.security = (fc & 8) != 0;
    h.pending = (fc & 16) != 0;
    h.ack_request = (fc & 32) != 0;
    h.pan_compression = (fc & 64) != 0;
    h.has_seq = (fc & 0x100) == 0;
    if (h.type > 3 || h.version == 3 || src == 1 || dst == 1) return false;
    if (h.version < 2 && ((fc & 0x300) || (h.pan_compression && !(src && dst))))
        return false;
    const uint8_t *const first = p;
    p += 2;
    len -= 4;
    if (h.has_seq) {
        if (!len) return false;
        h.seq = *p++;
        len--;
    }
    bool dp = dst != 0, sp = src && !h.pan_compression;
    if (h.version == 2) {
        /* 2015 Table 7-2 has special rows for zero or two extended addresses. */
        if (!src) dp = (dst != 0) != h.pan_compression;
        if (dst == 3 && src == 3) {
            dp = !h.pan_compression;
            sp = false;
        }
    }
    if (!ls_154_endpoint(&p, &len, dst, dp, &h.dst) ||
        !ls_154_endpoint(&p, &len, src, sp, &h.src)) return false;
    h.body = (uint8_t)(p - first);
    if (dst && src && h.pan_compression && dp) {
        h.src.pan = h.dst.pan;
        h.src.has_pan = true;
    }
    if (h.type == 1 && !h.security && !(fc & 0x200) && len >= 8) {
        uint16_t nwk = ls_154_le16(p);
        /* Zigbee PRO protocol version 2, data or command, reserved bits clear. */
        if (((nwk >> 2) & 15) == 2 && (nwk & 3) <= 1 && !(nwk & 0xc000)) {
            h.has_nwk = true;
            h.nwk_type = nwk & 3;
            h.nwk_dst = ls_154_le16(p + 2);
            h.nwk_src = ls_154_le16(p + 4);
            h.radius = p[6];
            h.nwk_seq = p[7];
        }
    }
    *out = h;
    return true;
}

#endif
