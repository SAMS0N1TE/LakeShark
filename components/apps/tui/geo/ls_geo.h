#pragma once
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "ls_geo_grid.h"

#ifdef __cplusplus
extern "C" {
#endif
/* Task-context taps never call storage, GPS or module loading. Flags are
 * local to the receiver. AIR coordinates belong to the received target. */
enum { GEO_LISTENER=1, GEO_TARGET=2, GEO_RECEIVER=4 };
#if (defined(ESP_PLATFORM) && (CONFIG_LS_BOARD_T_DISPLAY_P4 || CONFIG_LS_PANEL_RUNTIME)) || defined(LS_OFFLINE_LAYERS)
void ls_geo_feed(unsigned series,double lat,double lon,float value,int flags);
#else
#define ls_geo_feed(...) ((void)0)
#endif
#ifdef __cplusplus
}
#endif
