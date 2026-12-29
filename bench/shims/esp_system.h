#ifndef LS_SHIM_ESP_SYSTEM_H
#define LS_SHIM_ESP_SYSTEM_H

#ifdef __cplusplus
extern "C" {
#endif

void esp_restart(void);
#if CONFIG_LS_C6_SDR
#include "lap/esp_system.h"
#endif

#ifdef __cplusplus
}
#endif

#endif
