/* See mt_region.h. Region profiles and the time-on-air rule from Meshtastic's
   firmware (RadioInterface.cpp; Copyright (C) Meshtastic LLC and
   contributors, GPL-3.0). GPL-3.0 as part of LakeShark. */
#include "mt_region.h"

/* Region bands (kHz), duty cycle, power limit (dBm), RegionCode. The first
   eight keep the order older versions saved. Argentina uses ANZ (915-928). */
const mt_region_t MT_REGIONS[] = {
    { "US",      902000,  928000, 100, 30, 0, 1 },
    { "ANZ",     915000,  928000, 100, 30, 0, 6 },
    { "EU_868",  869400,  869650,  10, 27, 0, 3 },
    { "EU_433",  433000,  434000,  10, 10, 0, 2 },
    { "NZ_865",  864000,  868000, 100, 36, 0, 11 },
    { "IN",      865000,  867000, 100, 30, 0, 10 },
    { "KR",      920000,  923000, 100, 23, 0, 7 },
    { "SG_923",  917000,  925000, 100, 20, 0, 18 },
    { "CN",      470000,  510000, 100, 19, 0, 4 },
    { "JP",      920500,  923500, 100, 13, 0, 5 },
    { "ANZ_433", 433050,  434790, 100, 14, 0, 22 },
    { "RU",      868700,  869200, 100, 20, 0, 9 },
    { "TW",      920000,  925000, 100, 27, 0, 8 },
    { "TH",      920000,  925000,  10, 27, 0, 12 },
    { "UA_433",  433000,  434700,  10, 10, 0, 14 },
    { "UA_868",  868000,  868600,   1, 14, 0, 15 },
    { "MY_433",  433000,  435000, 100, 20, 0, 16 },
    { "MY_919",  919000,  924000, 100, 27, 0, 17 },
    { "PH_433",  433000,  434700, 100, 10, 0, 19 },
    { "PH_868",  868000,  869400, 100, 14, 0, 20 },
    { "PH_915",  915000,  918000, 100, 24, 0, 21 },
    { "KZ_433",  433075,  434775, 100, 10, 0, 23 },
    { "KZ_863",  863000,  868000, 100, 30, 0, 24 },
    { "NP_865",  865000,  868000, 100, 30, 0, 25 },
    { "BR_902",  902000,  907500, 100, 30, 0, 26 },
    { "LORA_24", 2400000, 2483500, 100, 10, 1, 13 },
};
const int MT_REGION_COUNT = (int)(sizeof(MT_REGIONS) / sizeof(MT_REGIONS[0]));

uint8_t mt_region_duty_at_khz(uint32_t khz)
{
    uint8_t duty = 100;
    for (int i = 0; i < MT_REGION_COUNT; i++)
        if (khz >= MT_REGIONS[i].lo_khz && khz <= MT_REGIONS[i].hi_khz && MT_REGIONS[i].duty < duty)
            duty = MT_REGIONS[i].duty;
    return duty;
}

uint32_t mt_scan_airtime_ms(uint32_t bw_hz, uint8_t sf, uint8_t cr, uint8_t preamble, int len)
{
    if (!bw_hz || sf < 5 || sf > 12) return 0;
    const float tsym = (float)(1u << sf) * 1000.0f / (float)bw_hz;
    const int de = tsym > 16.0f;
    const int num = 8 * len - 4 * sf + 28 + 16, den = 4 * (sf - 2 * de);
    const int n = num > 0 ? (num + den - 1) / den : 0;
    return (uint32_t)((preamble + 4.25f + 8 + n * (float)(cr < 5 ? 5 : cr)) * tsym);
}
