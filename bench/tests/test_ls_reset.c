/* A power cut is told from a real watchdog reset by what RTC memory kept. */
#include "ls_test.h"
#include <string.h>
#include "../../components/lakeshark/core/ls_reset.c"

static esp_reset_reason_t s_chip;
esp_reset_reason_t esp_reset_reason(void) { return s_chip; }

static esp_reset_reason_t boot(esp_reset_reason_t chip, bool power_was_off)
{
    if (power_was_off) { s_mark[0] = 0x91c2a7f3u; s_mark[1] = 0x00b4d517u; }
    s_read = s_cut = false;
    s_chip = chip;
    return ls_reset_reason();
}

LS_CASE(power_cut_the_chip_calls_a_watchdog)
{
    LS_EQ_INT(boot(ESP_RST_WDT, true), ESP_RST_POWERON);
    LS_CHECK(ls_reset_power_cut());
    LS_EQ_INT(ls_reset_reason(), ESP_RST_POWERON);      /* the same all run long */
}

LS_CASE(real_watchdog_is_still_one)
{
    (void)boot(ESP_RST_POWERON, true);
    LS_EQ_INT(boot(ESP_RST_WDT, false), ESP_RST_WDT);
    LS_CHECK(!ls_reset_power_cut());
    LS_EQ_INT(boot(ESP_RST_WDT, false), ESP_RST_WDT);   /* and the one after it */
    (void)boot(ESP_RST_WDT, true);
    LS_EQ_INT(boot(ESP_RST_WDT, false), ESP_RST_WDT);   /* after a cut too */
}

LS_CASE(every_other_reason_passes_through)
{
    for (int r = ESP_RST_UNKNOWN; r <= ESP_RST_CPU_LOCKUP; r++) {
        if (r == ESP_RST_WDT) continue;
        LS_EQ_INT(boot((esp_reset_reason_t)r, true), r);
        LS_CHECK(!ls_reset_power_cut());
        LS_EQ_INT(boot((esp_reset_reason_t)r, false), r);
    }
}

LS_CASE(noise_does_not_pass_for_a_mark)
{
    static const uint32_t N[][2] = { { 0, 0 }, { ~0u, ~0u }, { MARK, MARK }, { ~MARK, MARK }, { MARK, 0 } };
    for (unsigned i = 0; i < sizeof(N) / sizeof(N[0]); i++) {
        s_mark[0] = N[i][0]; s_mark[1] = N[i][1];
        s_read = false; s_chip = ESP_RST_WDT;
        LS_EQ_INT(ls_reset_reason(), ESP_RST_POWERON);
    }
}
