#ifndef LS_154_PCAP_H
#define LS_154_PCAP_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Call once on a new stream from the storage worker. Link type 195 keeps the FCS. */
static inline bool ls_154_pcap_header(FILE *file)
{
    static const uint8_t header[24] = {
        0xd4,0xc3,0xb2,0xa1, 2,0,4,0, 0,0,0,0, 0,0,0,0, 127,0,0,0, 195,0,0,0
    };
    return file && fwrite(header, 1, sizeof header, file) == sizeof header;
}

static inline bool ls_154_pcap_append(FILE *file, uint64_t wall_us, const uint8_t *psdu, size_t len)
{
    if (!file || !psdu || len < 2 || len > 127) return false;
    const uint32_t fields[] = {(uint32_t)(wall_us / 1000000), (uint32_t)(wall_us % 1000000),
                               (uint32_t)len, (uint32_t)len};
    uint8_t header[16];
    for (unsigned i = 0; i < 16; i++)
        header[i] = (uint8_t)(fields[i / 4] >> (8 * (i % 4)));
    return fwrite(header, 1, sizeof header, file) == sizeof header &&
           fwrite(psdu, 1, len, file) == len;
}

#endif
