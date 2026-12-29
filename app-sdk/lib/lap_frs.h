/* US FRS channel centres, 47 CFR 95.563. Receive presets only. */
#pragma once
#include <stdint.h>
static inline uint32_t lap_frs_hz(int ch)
{
    if (ch<1 || ch>22) return 0;
    if (ch<=7) return 462562500u+(ch-1)*25000u;
    if (ch<=14) return 467562500u+(ch-8)*25000u;
    return 462550000u+(ch-15)*25000u;
}
