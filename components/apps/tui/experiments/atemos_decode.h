#ifndef ATEMOS_DECODE_H
#define ATEMOS_DECODE_H
#include <stdbool.h>
#include <stdint.h>

#define ATEMOS_SYNC  0xAAA50000u
#define ATEMOS_BODY  9
#define ATEMOS_NCH   5

typedef struct {
    uint32_t lat_raw, lon_raw;
    double lat, lon;
    float km;
    uint8_t addr, quality, behavior, battery, rate;
    bool placed;
} atemos_fix_t;

extern const uint32_t atemos_channels[ATEMOS_NCH];

uint16_t atemos_checksum(const uint8_t *b);
bool atemos_extended(const uint8_t *b);
bool atemos_position(const uint8_t *b);
bool atemos_decode(const uint8_t *b, bool have_ref, double ref_lat, double ref_lon, atemos_fix_t *f);
#endif
