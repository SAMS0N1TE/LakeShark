/* Why this run began. esp_reset_reason(), except that a power cut is one.

   Coming up from no power, the chip's own watchdog can restart it once before
   the firmware runs (a slow supply, flash not awake yet), and the chip then
   reports only the watchdog. RTC memory tells the two apart: it lives through
   a watchdog reset and not through a power cut. So a watchdog reset that finds
   no mark of an earlier run in it was a power-on, and nothing crashed. */
#ifndef LS_RESET_H
#define LS_RESET_H

#include <stdbool.h>
#include "esp_system.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The same answer for the whole run; the first call, early in boot, also
   leaves this run's mark. Any task after that. */
esp_reset_reason_t ls_reset_reason(void);

/* The chip said watchdog and RTC memory said power cut. */
bool ls_reset_power_cut(void);

#ifdef __cplusplus
}
#endif
#endif
