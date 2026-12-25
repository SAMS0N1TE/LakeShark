/* Decode what an 802.15.4 frame says in the clear: the addressing fields common
   to beacon, data, ACK and command frames, beacon payloads (Zigbee, Thread),
   MAC commands, the Zigbee NWK header and its security header. Nothing here
   decrypts: an encrypted payload is only measured from the outside. */
#ifndef LS_IEEE802154_H
#define LS_IEEE802154_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* What the frame's own bytes prove about the stack that sent it. */
enum { LS_154_PLAIN, LS_154_ZIGBEE, LS_154_INTERPAN, LS_154_GREEN_POWER, LS_154_6LOWPAN, LS_154_THREAD };

enum { LS_154_CMD_ASSOC_REQ = 1, LS_154_CMD_ASSOC_RSP = 2, LS_154_CMD_DATA_REQ = 4, LS_154_CMD_BEACON_REQ = 7 };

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
    uint8_t kind;                   /* LS_154_ZIGBEE ... from this frame alone */
    /* NWK header options and its security header. The counter and the sender's
       IEEE address travel in the clear; the sender is the device that put the
       frame on the air (MAC source), not the one that wrote it (nwk_src). */
    bool nwk_security, nwk_from_end_device;
    bool has_nwk_dst_ext, has_nwk_src_ext, has_aux, has_aux_src;
    uint64_t nwk_dst_ext, nwk_src_ext, aux_src;
    uint32_t aux_counter;
    uint8_t aux_key_id, aux_key_seq;    /* key id 1: the network key, and which one */
    /* MAC command, when it is not encrypted */
    bool has_cmd;
    uint8_t cmd, assoc_caps, assoc_status;
    uint16_t assoc_addr;
    /* beacon */
    bool has_beacon, permit_join, pan_coordinator;
    bool has_epid, router_room, end_device_room;
    uint8_t stack_profile, nwk_version, depth, update_id;
    uint64_t epid;
    char name[17];                  /* Thread's network name */
    uint32_t gp_src;                /* Green Power source ID */
} ls_154_header_t;

static inline uint16_t ls_154_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint16_t ls_154_crc(uint16_t crc, uint8_t byte)
{
    crc ^= byte;
    for (unsigned j = 0; j < 8; j++) crc = (uint16_t)((crc >> 1) ^ ((crc & 1) ? 0x8408 : 0));
    return crc;
}

static inline bool ls_154_fcs_ok(const uint8_t *psdu, size_t len)
{
    if (!psdu || len < 2 || len > 127) return false;
    uint16_t crc = 0;
    for (size_t i = 0; i < len - 2; i++) crc = ls_154_crc(crc, psdu[i]);
    return crc == ls_154_le16(psdu + len - 2);
}

static inline uint32_t ls_154_le32(const uint8_t *p)
{
    return ls_154_le16(p) | ((uint32_t)ls_154_le16(p + 2) << 16);
}

static inline uint64_t ls_154_le64(const uint8_t *p)
{
    return ls_154_le32(p) | ((uint64_t)ls_154_le32(p + 4) << 32);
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

/* Zigbee NWK, protocol version 2. The first eight bytes are has_nwk; what follows
   is filled only as far as the frame really reaches. */
static inline void ls_154_nwk(const uint8_t *p, size_t len, ls_154_header_t *h)
{
    const uint16_t fc = ls_154_le16(p);
    h->has_nwk = true;
    h->kind = LS_154_ZIGBEE;
    h->nwk_type = fc & 3;
    h->nwk_dst = ls_154_le16(p + 2);
    h->nwk_src = ls_154_le16(p + 4);
    h->radius = p[6];
    h->nwk_seq = p[7];
    h->nwk_security = (fc & 0x200) != 0;
    h->nwk_from_end_device = (fc & 0x2000) != 0;
    p += 8;
    len -= 8;
    if (fc & 0x800) {
        if (len < 8) return;
        h->has_nwk_dst_ext = true;
        h->nwk_dst_ext = ls_154_le64(p);
        p += 8; len -= 8;
    }
    if (fc & 0x1000) {
        if (len < 8) return;
        h->has_nwk_src_ext = true;
        h->nwk_src_ext = ls_154_le64(p);
        p += 8; len -= 8;
    }
    if (fc & 0x100) {                       /* multicast control */
        if (!len) return;
        p++; len--;
    }
    if (fc & 0x400) {                       /* source route: count, index, relays */
        if (len < 2 || len < 2u + 2u * p[0]) return;
        const size_t n = 2u + 2u * p[0];
        p += n; len -= n;
    }
    if (!h->nwk_security || len < 5) return;
    const uint8_t sec = p[0];
    const size_t src = sec & 0x20 ? 8 : 0, key = ((sec >> 3) & 3) == 1 ? 1 : 0;
    if (len < 5 + src + key) return;
    h->has_aux = true;
    h->aux_key_id = (sec >> 3) & 3;
    h->aux_counter = ls_154_le32(p + 1);
    if (src) { h->has_aux_src = true; h->aux_src = ls_154_le64(p + 5); }
    if (key) h->aux_key_seq = p[5 + src];
}

/* Superframe, GTS and pending address fields, then the stack's own payload. */
static inline void ls_154_beacon(const uint8_t *p, size_t len, ls_154_header_t *h)
{
    if (len < 4) return;
    const uint16_t sf = ls_154_le16(p);
    const size_t gts = 3u + (p[2] & 7 ? 1u + 3u * (p[2] & 7) : 0u);
    if (len < gts + 1) return;
    const size_t skip = gts + 1 + 2u * (p[gts] & 7) + 8u * ((p[gts] >> 4) & 7);
    if (len < skip) return;
    h->has_beacon = true;
    h->permit_join = (sf & 0x8000) != 0;
    h->pan_coordinator = (sf & 0x4000) != 0;
    p += skip;
    len -= skip;
    if (len >= 15 && p[0] == 0) {           /* Zigbee: protocol ID 0 */
        h->kind = LS_154_ZIGBEE;
        h->stack_profile = p[1] & 15;
        h->nwk_version = p[1] >> 4;
        h->router_room = (p[2] & 4) != 0;
        h->depth = (p[2] >> 3) & 15;
        h->end_device_room = (p[2] & 0x80) != 0;
        h->has_epid = true;
        h->epid = ls_154_le64(p + 3);
        h->update_id = p[14];
    } else if (len >= 26 && p[0] == 3) {    /* Thread: ID 3, flags, name, extended PAN ID */
        h->kind = LS_154_THREAD;
        for (unsigned i = 0; i < 16 && p[2 + i]; i++)
            h->name[i] = p[2 + i] >= 0x20 && p[2 + i] < 0x7f ? (char)p[2 + i] : '?';
        h->permit_join = (p[1] & 1) != 0;   /* its superframe never says so */
        h->has_epid = true;
        for (unsigned i = 0; i < 8; i++) h->epid = h->epid << 8 | p[18 + i];
    }
}

static inline void ls_154_command(const uint8_t *p, size_t len, ls_154_header_t *h)
{
    if (!len) return;
    h->has_cmd = true;
    h->cmd = p[0];
    if (h->cmd == LS_154_CMD_ASSOC_REQ && len >= 2) h->assoc_caps = p[1];
    else if (h->cmd == LS_154_CMD_ASSOC_RSP) {
        h->assoc_status = 0xff;
        h->assoc_addr = 0xffff;
        if (len >= 4) { h->assoc_addr = ls_154_le16(p + 1); h->assoc_status = p[3]; }
    }
}

/* What an unencrypted MAC data payload is. */
static inline void ls_154_payload(const uint8_t *p, size_t len, ls_154_header_t *h)
{
    if (!len) return;
    const uint16_t nwk = len >= 2 ? ls_154_le16(p) : 0;
    /* Green Power: NWK version 3 in one byte, broadcast to every PAN. */
    if ((p[0] & 0x3f) == 0x0c && h->dst.addr_len == 2 && h->dst.pan == 0xffff && h->dst.addr == 0xffff) {
        const size_t ext = p[0] & 0x80 ? 1 : 0;
        if (len >= 5 + ext && !(ext && (p[1] & 7))) {
            h->gp_src = ls_154_le32(p + 1 + ext);
            if (h->gp_src) h->kind = LS_154_GREEN_POWER;
        }
        return;
    }
    if (len >= 2 && nwk == 0x000b) { h->kind = LS_154_INTERPAN; return; }
    /* Zigbee PRO protocol version 2, data or command, reserved bits clear. */
    if (len >= 8 && ((nwk >> 2) & 15) == 2 && (nwk & 3) <= 1 && !(nwk & 0xc000)) {
        ls_154_nwk(p, len, h);
        return;
    }
    /* 6LoWPAN: compressed IPv6 or a fragment of it. Thread's own link messages
       are UDP on port 19788, both ports spelled out. */
    if ((p[0] & 0xe0) == 0x60 || (p[0] & 0xd8) == 0xc0) {
        static const uint8_t mle[5] = {0xf0, 0x4d, 0x4c, 0x4d, 0x4c};
        h->kind = LS_154_6LOWPAN;
        for (size_t i = 0; i + sizeof mle <= len; i++)
            if (!memcmp(p + i, mle, sizeof mle)) { h->kind = LS_154_THREAD; break; }
    }
}

/* len includes the FCS. A MAC secured payload or header IE blocks the peek inside. */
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
    if (!h.security && !(fc & 0x200)) {
        if (h.type == 1) ls_154_payload(p, len, &h);
        else if (h.type == 3) ls_154_command(p, len, &h);
        else if (h.type == 0 && h.version < 2) ls_154_beacon(p, len, &h);
    }
    *out = h;
    return true;
}

/* Split what the receiver's FIFO held. It keeps no boundaries, and only the
   newest frame's length is known: an ACK that lands before the frame it answers
   was read leaves the two back to back, and a frame still arriving leaves its
   first bytes behind a whole one. The FCS finds the boundaries again.

   len[] gets the frames in order from *start; *rest is what is left after them
   (the beginning of a frame still arriving). A damaged one behind a good one is
   in len[] too, for its FCS to be counted. *start above zero or a return of
   zero means bytes that belong to no frame. */
#define LS_154_MIN 5                /* an ACK */
static inline unsigned ls_154_split(const uint8_t *b, size_t n, size_t newest,
                                    uint8_t *len, unsigned max, size_t *start, size_t *rest)
{
    unsigned count = 0;
    size_t at = 0;
    *start = 0;
    *rest = 0;
    if (!b || !max || newest < 2 || newest > 127 || n < newest) return 0;
    if (n == newest) { len[0] = (uint8_t)n; return 1; }     /* one frame, good or bad */
    while (at < n && count < max) {
        const size_t left = n - at;
        size_t take = 0;
        /* Shortest first: this CRC starts at zero, so two good frames back to
           back pass it as one long frame too. */
        uint16_t crc = 0;
        for (size_t l = 1; l <= left && l <= 127 && !take; l++) {
            ls_154_header_t h;
            crc = ls_154_crc(crc, b[at + l - 1]);           /* over its own FCS: zero */
            if (!crc && l >= LS_154_MIN && ls_154_parse(b + at, l, &h)) take = l;
        }
        if (!take) break;
        len[count++] = (uint8_t)take;
        at += take;
    }
    if (!count && ls_154_fcs_ok(b + n - newest, newest)) {  /* only the newest survives */
        *start = n - newest;
        len[0] = (uint8_t)newest;
        return 1;
    }
    /* The newest frame is whole. When no good one has its length it is damaged,
       or a damaged one stands before it: neither is a frame still arriving. */
    bool seen = !count || count == max;
    for (unsigned i = 0; i < count; i++) seen |= len[i] == newest;
    if (!seen && n - at >= newest) {
        const size_t before = n - at - newest;
        if (before >= 2 && before <= 127 && count + 2 <= max && ls_154_fcs_ok(b + n - newest, newest)) {
            len[count++] = (uint8_t)before;
            at += before;
        }
        len[count++] = (uint8_t)newest;
        at += newest;
    }
    if (count) *rest = n - at;
    return count;
}

#endif
