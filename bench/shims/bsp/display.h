/* Host shim. display_ctl.c only calls the BSP's brightness setter out of
   the real header, on the boards that are not the T-Display-P4. */
#ifndef LS_SHIM_BSP_DISPLAY_H
#define LS_SHIM_BSP_DISPLAY_H
#include "esp_err.h"
esp_err_t bsp_display_brightness_set(int brightness_percent);
#endif
