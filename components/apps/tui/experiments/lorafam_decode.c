/* Wire facts: meshtastic/firmware src/mesh/RadioInterface.h,
   meshcore-dev/MeshCore src/Packet.{h,cpp}, zwave-js/core protocol/MPDU.ts
   (US classic header) and SDS13782 CRC, IEEE 802.15.4 SUN FSK PHR masks
   as documented by Wireshark packet-silabs-dch.c. Parsers are independent,
   bounded and return header guesses, never decrypted content. */
#include "lorafam_decode.h"
#include <string.h>
static uint32_t le32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }
bool lorafam_meshtastic(const uint8_t *p, size_t n, lorafam_mesh_t *out)
{
    if (!p || !out || n < 16 || n > 255 || !le32(p+4) || !le32(p+8)) return false;
    memset(out, 0, sizeof(*out));
    out->dest = le32(p); out->source = le32(p+4); out->id = le32(p+8);
    out->flags = p[12]; out->channel = p[13]; out->source_known = true;
    return true;
}
bool lorafam_meshcore(const uint8_t *p, size_t n, lorafam_mesh_t *out)
{
    if (!p || !out || n < 3 || n > 255 || (p[0] >> 6)) return false;
    const uint8_t route = p[0] & 3, type = (p[0] >> 2) & 15;
    const size_t path_at = (route == 0 || route == 3) ? 5 : 1;
    if (path_at >= n || (p[path_at] >> 6) == 3) return false;
    const size_t path_bytes = (p[path_at] & 63) * ((p[path_at] >> 6) + 1u);
    const size_t payload = path_at + 1 + path_bytes;
    if (path_bytes > 64 || payload >= n || n - payload > 184) return false;
    memset(out, 0, sizeof(*out)); out->route = route; out->type = type;
    /* Advertisements carry a public key; use its prefix as a bounded node
       key. Direct encrypted packets expose only a one-byte source hash. */
    if (type == 4 && n - payload >= 32) {
        out->source = le32(p+payload); out->source_known = true;
    } else if ((type == 0 || type == 1 || type == 2 || type == 8) && n - payload >= 4) {
        out->dest = p[payload]; out->source = p[payload+1];
        out->source_known = true; out->source_hash = true;
    }
    return true;
}
bool lorafam_zwave(const uint8_t *p, size_t n, uint8_t rate, lorafam_zwave_t *out)
{
    const size_t fcs = rate == 3 ? 2 : 1;
    if (!p || !out || rate < 1 || rate > 3 || n < 9+fcs || n > 255 || p[7] != n) return false;
    memset(out, 0, sizeof(*out));
    out->homeid = ((uint32_t)p[0]<<24) | ((uint32_t)p[1]<<16) | ((uint32_t)p[2]<<8) | p[3];
    out->source = p[4]; out->control = ((uint16_t)p[5]<<8) | p[6];
    out->type = p[5] & 15; out->length = p[7];
    /* Multicast has a node mask rather than a destination byte. */
    if (out->type == 1 || out->type == 3 || out->type == 5 || out->type == 8) {
        out->dest = p[8]; out->dest_known = true;
    }
    if (fcs == 1) {
        uint8_t sum = 0xff;
        for (size_t i = 0; i < n-1; i++) sum ^= p[i];
        out->checksum_ok = sum == p[n-1];
    } else {
        uint16_t crc = 0x1d0f;
        for (size_t i = 0; i < n-2; i++) {
            crc ^= (uint16_t)p[i] << 8;
            for (unsigned b = 0; b < 8; b++) crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
        }
        out->checksum_ok = crc == (uint16_t)((p[n-2]<<8) | p[n-1]);
    }
    return true;
}
bool lorafam_wisun_phr(uint16_t raw, lorafam_phr_t *out)
{
    if (!out || (raw & 0x6000)) return false;
    out->mode_switch = !!(raw & 0x8000);
    out->length = out->mode_switch ? 0 : raw & 0x07ff;
    out->crc16 = !!(raw & 0x1000); out->whitening = !!(raw & 0x0800);
    return out->mode_switch || out->length >= (out->crc16 ? 2 : 4);
}
static unsigned raw_bit(const uint8_t *p, size_t at) { return p[at >> 3] >> (7 - (at & 7)) & 1; }
static bool sun_fcs(const uint8_t *p, size_t n, bool crc16)
{
    if (crc16) {
        uint16_t c = 0;
        for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int b = 0; b < 8; b++) c = (uint16_t)(c >> 1 ^ (c & 1 ? 0x8408 : 0)); }
        return c == 0;                     /* over the FCS as well */
    }
    uint32_t c = 0xffffffffu;
    size_t body = n - 4;
    /* A body under four octets is filled up with zeros for the sum. */
    for (size_t i = 0; i < (body < 4 ? 4 : body); i++) { c ^= i < body ? p[i] : 0; for (int b = 0; b < 8; b++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0); }
    return ~c == le32(p + body);
}
bool lorafam_sun_next(const uint8_t *raw, size_t bytes, size_t *bit, uint8_t *psdu, size_t cap, lorafam_sun_t *out)
{
    const size_t end = bytes * 8;
    uint32_t last = *bit ? 0 : 0x00555555u;       /* the preamble the radio matched */
    size_t at = *bit;
    for (; at < end; ) {
        last = last << 1 | raw_bit(raw, at++);
        if (last != 0x5555904Eu && last != 0x55556F4Eu) continue;
        memset(out, 0, sizeof(*out));
        if (last == 0x55556F4Eu) { *bit = end; out->n = -3; return true; }
        out->n = -2;
        *bit = end;
        if (at + 16 > end) return true;
        for (int i = 0; i < 16; i++) out->phr = (uint16_t)(out->phr << 1 | raw_bit(raw, at++));
        lorafam_phr_t phr;
        if (!lorafam_wisun_phr(out->phr, &phr)) { *bit = at; out->n = -1; return true; }
        out->length = phr.length;
        if (phr.mode_switch) return true;         /* what follows has another speed */
        if (at + phr.length * 8u > end || phr.length > cap) return true;
        /* PN9, x9 + x5 + 1 from all ones; the PSDU goes out low bit first. */
        unsigned pn = 0x1ff;
        for (size_t i = 0; i < phr.length; i++) {
            uint8_t v = 0;
            for (int b = 0; b < 8; b++) {
                const unsigned w = (pn ^ pn >> 5) & 1;
                pn = pn >> 1 | w << 8;
                v |= (uint8_t)((raw_bit(raw, at++) ^ (phr.whitening ? w : 0)) << b);
            }
            psdu[i] = v;
        }
        *bit = at;
        out->n = sun_fcs(psdu, phr.length, phr.crc16) ? phr.length : -1;
        return true;
    }
    *bit = end;
    return false;
}
bool lorafam_wisun_mac(const uint8_t *p, size_t n, uint8_t *type)
{
    if (!p || !type || n < 2) return false;
    const uint16_t fcf = p[0] | ((uint16_t)p[1]<<8);
    const unsigned version = (fcf >> 12) & 3, dest = (fcf >> 10) & 3, src = (fcf >> 14) & 3;
    if (version > 2 || dest == 1 || src == 1 || (fcf & 7) > 3) return false;
    if (!(fcf & 0x100) && n < 3) return false;
    *type = fcf & 7;
    return true;
}
void lorafam_meshcore_name(const uint8_t *p, size_t n, char *out, size_t size)
{
    if (!size) return;
    out[0] = 0;
    lorafam_mesh_t m;
    if (!lorafam_meshcore(p, n, &m) || m.type != 4 || !m.source_known) return;
    const size_t path_at = (m.route == 0 || m.route == 3) ? 5 : 1;
    size_t at = path_at + 1 + (p[path_at] & 63) * ((p[path_at] >> 6) + 1u);
    at += 32 + 4 + 64;                 /* key, time, signature */
    if (at >= n) return;
    const uint8_t flags = p[at++];
    if (!(flags & 0x80)) return;       /* no name in it */
    at += (flags & 0x10 ? 8 : 0) + (flags & 0x20 ? 2 : 0) + (flags & 0x40 ? 2 : 0);
    size_t k = 0;
    while (at < n && k + 1 < size && p[at]) { out[k++] = p[at] >= 32 && p[at] < 127 ? (char)p[at] : '?'; at++; }
    out[k] = 0;
}
uint32_t lorafam_lora_ms(unsigned sf, uint32_t bw_hz, unsigned cr, unsigned bytes, unsigned preamble)
{
    if (sf < 5 || sf > 12 || !bw_hz) return 0;
    if (cr < 1 || cr > 4) cr = 1;
    const uint64_t symbol_us = ((uint64_t)1000000 << sf) / bw_hz;
    const unsigned low = symbol_us > 16000 ? 2 : 0;
    const int bits = 8 * (int)bytes - 4 * (int)sf + 28 + 16;
    const unsigned per = 4 * (sf - low);
    const unsigned body = 8 + (bits > 0 ? ((unsigned)bits + per - 1) / per * (cr + 4) : 0);
    return (uint32_t)((symbol_us * (4 * preamble + 17 + 4 * body) / 4 + 500) / 1000);
}
uint32_t lorafam_zwave_ms(uint8_t rate, unsigned bytes)
{
    /* 9.6, 40 and 100 kbps, their shortest preambles and the start byte. */
    static const struct { uint32_t bps, extra; } R[] = {{9600, 11}, {40000, 11}, {100000, 26}};
    if (rate < 1 || rate > 3) return 0;
    return ((bytes + R[rate - 1].extra) * 8000 + R[rate - 1].bps / 2) / R[rate - 1].bps;
}
uint32_t lorafam_wisun_ms(unsigned mode, bool fec, unsigned bytes)
{
    static const uint32_t BPS[] = {50000, 100000, 150000};
    if (mode > 2) return 0;
    return ((10 + (bytes + 2) * (fec ? 2 : 1)) * 8000 + BPS[mode] / 2) / BPS[mode];
}
