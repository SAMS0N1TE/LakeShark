/* LoRa packets as a radio hands them over, for the tests and the simulator:
   Meshtastic, MeshCore and LoRaWAN headers byte by byte, payloads noise. */
#ifndef LW_MAKE_H
#define LW_MAKE_H
#include "ls_lora_watch.h"
#include <string.h>
static inline void lw_8(ls_lw_packet_t *p, unsigned v) { if (p->len < 255) p->data[p->len++] = (uint8_t)v; }
static inline void lw_16(ls_lw_packet_t *p, unsigned v) { lw_8(p, v & 255); lw_8(p, v >> 8 & 255); }
static inline void lw_32(ls_lw_packet_t *p, uint32_t v) { lw_16(p, v & 0xffff); lw_16(p, v >> 16); }
static inline void lw_noise(ls_lw_packet_t *p, int n, unsigned seed) { while (n-- > 0) { seed = seed * 1103515245u + 12345u; lw_8(p, seed >> 16 & 255); } }
static inline void lw_new(ls_lw_packet_t *p, uint8_t sync, int64_t us, float rssi, float snr, int32_t fei)
{
    memset(p, 0, sizeof(*p));
    p->sync = sync; p->us = us; p->rssi = rssi; p->snr = snr; p->fei = fei; p->fei_ok = true; p->crc = true;
}
static inline void lw_meshtastic(ls_lw_packet_t *p, uint32_t from, uint32_t to, uint32_t id, int left, int of, unsigned channel, unsigned relay, int payload)
{
    lw_32(p, to); lw_32(p, from); lw_32(p, id); lw_8(p, (unsigned)(left | of << 5) | (to != 0xffffffffu ? 8 : 0)); lw_8(p, channel); lw_8(p, 0); lw_8(p, relay);
    lw_noise(p, payload, id);
}
static inline void lw_wan_up(ls_lw_packet_t *p, uint32_t dev, unsigned count, unsigned port, int payload)
{
    lw_8(p, 0x40); lw_32(p, dev); lw_8(p, 0x80); lw_16(p, count); lw_8(p, port); lw_noise(p, payload + 4, dev + count);
}
static inline void lw_wan_join(ls_lw_packet_t *p, uint64_t app, uint64_t dev, unsigned nonce)
{
    lw_8(p, 0); lw_32(p, (uint32_t)app); lw_32(p, (uint32_t)(app >> 32)); lw_32(p, (uint32_t)dev); lw_32(p, (uint32_t)(dev >> 32)); lw_16(p, nonce); lw_noise(p, 4, nonce);
}
/* type as MeshCore numbers it; `path` one-byte hashes; flooded */
static inline void lw_core(ls_lw_packet_t *p, int type, const uint8_t *path, int hops) { lw_8(p, (unsigned)type << 2 | 1); lw_8(p, (unsigned)hops); for (int i = 0; i < hops; i++) lw_8(p, path[i]); }
static inline void lw_core_advert(ls_lw_packet_t *p, uint32_t key, const uint8_t *path, int hops, int role, const char *name, double lat, double lon)
{
    lw_core(p, 4, path, hops);
    lw_8(p, key >> 24); lw_8(p, key >> 16 & 255); lw_8(p, key >> 8 & 255); lw_8(p, key & 255); lw_noise(p, 28, key);
    lw_32(p, 1766000000u); lw_noise(p, 64, key + 1);
    lw_8(p, (unsigned)role | 0x80u | (lat != 0 ? 0x10u : 0));
    if (lat != 0) { lw_32(p, (uint32_t)(int32_t)(lat * 1e6)); lw_32(p, (uint32_t)(int32_t)(lon * 1e6)); }
    while (*name) lw_8(p, (unsigned char)*name++);
}
static inline void lw_core_text(ls_lw_packet_t *p, int type, unsigned from, unsigned to, const uint8_t *path, int hops, int payload)
{
    lw_core(p, type, path, hops); lw_8(p, to); lw_8(p, from); lw_noise(p, payload + 2, from * 7 + to);
}
#endif
