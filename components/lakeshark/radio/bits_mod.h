#ifndef LS_BITS_MOD_H
#define LS_BITS_MOD_H
#include <stddef.h>
#include <stdint.h>

enum { BITS_MOD_FSK = 1, BITS_MOD_GFSK, BITS_MOD_OOK };

typedef struct {
    uint32_t rate, bitrate, deviation;
    int32_t offset;
    uint8_t modulation, bt_tenths, amplitude;
} bits_mod_t;

/* Both input and packet output are MSB first. */
size_t bits_mod_pairs(uint32_t rate, uint32_t bitrate, uint32_t nbits);
size_t bits_mod_iq(const bits_mod_t *cfg, const uint8_t *bits, uint32_t nbits,
                    int8_t *iq, size_t capacity);
/* The sync prefix leaves a whole number of payload bytes. */
uint8_t bits_mod_sync_len(uint32_t nbits);
/* Returns the payload byte count and its left-aligned prefix. */
size_t bits_mod_split(const uint8_t *bits, uint32_t nbits, uint8_t sync_bits,
                      uint32_t *sync, uint8_t *payload);
/* Nine SetGfskSyncWord bytes, right aligned with MSB-first order selected. */
void bits_mod_lr_sync(uint32_t prefix, uint8_t sync_bits, uint8_t out[9]);
#endif
