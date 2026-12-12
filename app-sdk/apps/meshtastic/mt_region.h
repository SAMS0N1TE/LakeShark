#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One region as Meshtastic defines it: band, duty cycle (% of an hour, 100 =
   none), power limit, wide = 2.4 GHz LoRa (bandwidths x3.25), and its
   RegionCode. The array keeps the order older versions of this app saved. */
typedef struct { const char *name; uint32_t lo_khz, hi_khz; uint8_t duty, power_dbm, wide, code; } mt_region_t;
extern const mt_region_t MT_REGIONS[];
extern const int MT_REGION_COUNT;
uint8_t mt_region_duty_at_khz(uint32_t khz);
/* Time on air of one packet of len bytes (explicit header, CRC on). */
uint32_t mt_scan_airtime_ms(uint32_t bw_hz, uint8_t sf, uint8_t cr, uint8_t preamble, int len);

#ifdef __cplusplus
}
#endif
