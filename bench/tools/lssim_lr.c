/* LSSIM_LR_AIR=1 puts Meshtastic packets in front of the simulated
   LR2021, for pictures of HUNT. */
#include "lssim_lr.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <string.h>

static bool air(void) { return getenv("LSSIM_LR_AIR") != NULL; }

bool lssim_lr_scan(lssim_lr_heard_t heard)
{
    if (!air()) return false;
    static const uint32_t NODE[4] = { 0xA2C41F08u, 0x7D30B6E4u, 0x43F89A10u, 0xDA5E2277u };
    for (int i = 0; i < 26; i++) {
        const int k = i * 7 % 11 % 4, ch = i % 5 == 4 ? 6 : i % 3 == 2 ? 2 : 0;
        uint8_t d[42] = { 0xFF, 0xFF, 0xFF, 0xFF };
        for (int b = 0; b < 4; b++) { d[4 + b] = (uint8_t)(NODE[k] >> (8 * b)); d[8 + b] = (uint8_t)(i * 77 + b * 31); }
        d[12] = (uint8_t)(0x60 | (3 - i % 3)); d[13] = 8; d[15] = 0x1F;
        for (int b = 16; b < 42; b++) d[b] = (uint8_t)(b * 73 + i * 29);
        heard(ch, d, 24 + i % 5 * 4, -118.0f + k * 16 + i % 4, -6.0f + k * 4, 900 * k - 1300 + i % 3 * 60, i % 9 != 5);
    }
    return true;
}
