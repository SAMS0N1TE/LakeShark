#pragma once
/* Observations are copied by value. Coordinates describe the reporting
 * receiver, never a substitute fix from the display. Times are unsigned
 * seconds UTC (0 unknown), fix_age is in seconds at receipt. */
#include <stdint.h>
enum { LAP_OBS_MC=1, LAP_OBS_MT, LAP_OBS_BEAM, LAP_OBS_LOCAL };
enum { LAP_OBS_FIX=1, LAP_OBS_WIFI, LAP_OBS_BLE, LAP_OBS_FLOOR, LAP_OBS_BURST,
       LAP_OBS_TEMP, LAP_OBS_HUM, LAP_OBS_PRESSURE, LAP_OBS_LORA, LAP_OBS_SNR };
enum { LAP_OBS_LOCATED=1, LAP_OBS_FIXED=2, LAP_OBS_REPLAY=4, LAP_OBS_UNVERIFIED=8 };
typedef struct {
    uint16_t size, version;
    uint8_t source, metric, flags, radio;
    uint64_t reporter;
    uint32_t boot, seq, subject, utc, band;
    int32_t lat_e7, lon_e7, value;
    uint16_t fix_age, error_m;
    char name[12];
} lap_observation_t;
