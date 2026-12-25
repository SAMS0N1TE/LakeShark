/* Waveshare ESP32-P4-NANO.  Physical facts only - no capability flags, no
   policy.  ls_caps.h derives LS_HAS_* from what is declared here. */
#ifndef LS_VARIANT_P4_NANO_H
#define LS_VARIANT_P4_NANO_H

#define LS_BOARD_NAME            "ESP32-P4-NANO"
#define LS_BOARD_FLASH_MB        16

/**/
#define LS_BOARD_VBUS_EN_GPIO    46

/* IP101 Ethernet PHY on RMII 28-31/34/35/49-52 (ls_eth.c): never add-on pins. */
#define LS_BOARD_ETH_RMII        1

/* Codec, SDIO link, TF slot, DSI connector, header add-ons: shared with the
   ESP32-P4-WIFI6. */
#include "p4_ws_core.h"

#endif
