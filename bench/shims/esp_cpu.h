#ifndef LS_SHIM_ESP_CPU_H
#define LS_SHIM_ESP_CPU_H

#include <stdint.h>

/* The bench has no CPU cycle counter. Firmware stamps SPI reads with it
   (lr20xx_read_stamped); a count that only moves forward is enough to link
   and keep differences non-negative. */
static inline uint32_t esp_cpu_get_cycle_count(void)
{
    static uint32_t n;
    return ++n;
}

#endif
