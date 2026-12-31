#ifndef LAP_METER_H
#define LAP_METER_H

#include "../include/lakeshark_app.h"

typedef enum {
    LAP_METER_S, LAP_METER_T, LAP_METER_CA, LAP_METER_CB, LAP_METER_PROFILES
} lap_meter_profile_t;

typedef enum {
    LAP_METER_SECURITY_UNKNOWN, LAP_METER_CLEAR, LAP_METER_ENCRYPTED
} lap_meter_security_t;

typedef struct {
    char maker[4];      /* EN 13757 manufacturer code */
    uint8_t type;       /* link-layer device type */
    lap_meter_security_t security;
} lap_meter_metadata_t;

/* Link-layer M-field followed by A-field, in wire byte order. Keep in RAM
   for equality checks; display only lap_meter_address_suffix(). */
typedef struct {
    uint8_t bytes[8];
} lap_meter_address_t;

/* Build a fixed-size FSK receive request for either packet radio. Zero bytes
   selects the short length probe. A request larger than the SDK FIFO fails. */
bool lap_meter_config(lap_meter_profile_t profile, unsigned bytes, lap_packet_config_t *out);

/* Input starts immediately after the profile's sync. A positive return is
   the full on-air byte count, excluding sync. Format A checks the header
   CRC. Format B only reads L. This result is a tuning hint, not metadata. */
unsigned lap_meter_probe(lap_meter_profile_t profile, const uint8_t *data, size_t bytes);

/* Requires the exact on-air byte count. Checks every CRC and returns only
   anonymous header fields. It never interprets the application payload. */
bool lap_meter_decode(lap_meter_profile_t profile, const uint8_t *data, size_t bytes,
                      lap_meter_metadata_t *out);
/* Same validation, with the optional link header address for grouping.
   Both outputs, when supplied, are cleared on failure. */
bool lap_meter_decode_link(lap_meter_profile_t profile, const uint8_t *data, size_t bytes,
                           lap_meter_metadata_t *out, lap_meter_address_t *address);
/* Last three decimal digits of the little-endian packed BCD identification
   number, or -1 if the identifier is not decimal. Keep leading zeros in UI. */
int lap_meter_address_suffix(const lap_meter_address_t *address);
const char *lap_meter_type(uint8_t type);

#endif
