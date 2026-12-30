/* Host equivalent of the ROM CRC on the serial I/Q record. */
#pragma once
#include <stdint.h>

static inline uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *bytes, uint32_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *bytes++;
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
    }
    return ~crc;
}
