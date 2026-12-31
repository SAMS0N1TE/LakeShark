/* Header-only recon: no payload decryption or personal content display. */
#ifndef LORAFAM_DECODE_H
#define LORAFAM_DECODE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct {
    uint32_t dest, source, id;
    uint8_t flags, channel, route, type;
    bool source_known, source_hash;
} lorafam_mesh_t;
bool lorafam_meshtastic(const uint8_t *data, size_t n, lorafam_mesh_t *out);
bool lorafam_meshcore(const uint8_t *data, size_t n, lorafam_mesh_t *out);
/* The name a MeshCore advertisement gives out in the clear, "" for none. */
void lorafam_meshcore_name(const uint8_t *data, size_t n, char *out, size_t size);
/* About how long a packet holds the channel. LoRa: Semtech's formula, a
   preamble of `preamble` symbols and an explicit header with CRC. */
uint32_t lorafam_lora_ms(unsigned sf, uint32_t bw_hz, unsigned cr, unsigned bytes, unsigned preamble);
uint32_t lorafam_zwave_ms(uint8_t rate, unsigned bytes);
uint32_t lorafam_wisun_ms(unsigned mode, bool fec, unsigned bytes);
typedef struct {
    uint32_t homeid;
    uint16_t control;
    uint8_t source, dest, type, length;
    bool dest_known, checksum_ok;
} lorafam_zwave_t;
bool lorafam_zwave(const uint8_t *data, size_t n, uint8_t rate, lorafam_zwave_t *out);
typedef struct { uint16_t length; bool crc16, whitening, mode_switch; } lorafam_phr_t;
bool lorafam_wisun_phr(uint16_t raw, lorafam_phr_t *out);
bool lorafam_wisun_mac(const uint8_t *data, size_t n, uint8_t *type);
/* Wi-SUN FAN 2-FSK without FEC, out of raw bits that follow a preamble (first
   bit in the top). lorafam_sun_next looks from *bit on for the next frame and
   moves *bit behind it; false when there is none. `n` is the PSDU length when
   it is whole and its FCS holds, -1 for a bad FCS, -2 when the bits end first
   or `psdu` is too small, -3 for a frame with FEC (its header is coded too and
   is not read). */
typedef struct { uint16_t phr, length; int n; } lorafam_sun_t;
bool lorafam_sun_next(const uint8_t *raw, size_t bytes, size_t *bit, uint8_t *psdu, size_t cap, lorafam_sun_t *out);
#endif
