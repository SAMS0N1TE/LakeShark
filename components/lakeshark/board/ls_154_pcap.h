#ifndef LS_154_PCAP_H
#define LS_154_PCAP_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Link type 283, IEEE802_15_4_TAP: each frame carries the channel it was heard
   on, its level and LQI in front of the PSDU, FCS kept. A scan's sixteen
   channels share one file, so without the channel they cannot be told apart. */
#define LS_154_TAP 36           /* header 4, then FCS type, channel, RSS and LQI at 8 each */

/* Call once on a new stream from the storage worker. */
static inline bool ls_154_pcap_header(FILE *file)
{
    static const uint8_t header[24] = {
        0xd4,0xc3,0xb2,0xa1, 2,0,4,0, 0,0,0,0, 0,0,0,0, 0,1,0,0, 0x1b,1,0,0
    };
    return file && fwrite(header, 1, sizeof header, file) == sizeof header;
}

/* rssi_half_dbm 0: not measured, so no level and no LQI are written. */
static inline bool ls_154_pcap_append(FILE *file, uint64_t wall_us, const uint8_t *psdu, size_t len,
                                      uint8_t channel, int16_t rssi_half_dbm, uint8_t lqi)
{
    if (!file || !psdu || len < 2 || len > 127) return false;
    /* TLVs: type and length little endian, the value padded to four bytes. */
    uint8_t tap[LS_154_TAP] = {
        0, 0, 20, 0,
        0, 0, 1, 0, 1, 0, 0, 0,                 /* FCS type: 16-bit CRC */
        3, 0, 3, 0, channel, 0, 0, 0,           /* channel, page 0 */
    };
    size_t n = 20;
    if (rssi_half_dbm) {
        const float dbm = rssi_half_dbm * 0.5f;
        uint32_t bits;
        memcpy(&bits, &dbm, sizeof bits);
        const uint8_t level[16] = {
            1, 0, 4, 0, (uint8_t)bits, (uint8_t)(bits >> 8), (uint8_t)(bits >> 16), (uint8_t)(bits >> 24),
            10, 0, 1, 0, lqi, 0, 0, 0,
        };
        memcpy(tap + n, level, sizeof level);
        n += sizeof level;
        tap[2] = (uint8_t)n;
    }
    const uint32_t fields[] = {(uint32_t)(wall_us / 1000000), (uint32_t)(wall_us % 1000000),
                               (uint32_t)(n + len), (uint32_t)(n + len)};
    uint8_t header[16];
    for (unsigned i = 0; i < 16; i++)
        header[i] = (uint8_t)(fields[i / 4] >> (8 * (i % 4)));
    return fwrite(header, 1, sizeof header, file) == sizeof header &&
           fwrite(tap, 1, n, file) == n && fwrite(psdu, 1, len, file) == len;
}

#endif
