#include "ls_reset.h"

#include <stdint.h>
#include "esp_attr.h"

#define MARK 0x4c535255u

/* Two words, one the other's inverse: noise does not pass for them. */
RTC_NOINIT_ATTR static uint32_t s_mark[2];
static esp_reset_reason_t s_reason;
static bool s_read, s_cut;

esp_reset_reason_t ls_reset_reason(void)
{
    if (!s_read) {
        const bool ran = s_mark[0] == MARK && s_mark[1] == ~MARK;
        s_reason = esp_reset_reason();
        s_cut = s_reason == ESP_RST_WDT && !ran;
        if (s_cut) s_reason = ESP_RST_POWERON;
        s_mark[0] = MARK;
        s_mark[1] = ~MARK;
        s_read = true;
    }
    return s_reason;
}

bool ls_reset_power_cut(void)
{
    (void)ls_reset_reason();
    return s_cut;
}
