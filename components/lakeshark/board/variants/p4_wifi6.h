/* Waveshare ESP32-P4-WIFI6.  Physical facts only.
   Schematic (Waveshare ESP32-P4-WIFI6-datasheet.pdf): the NANO's core with
   32 MB flash, a MIPI-CSI connector and a Pico-style 40-pin header, and no
   Ethernet PHY. The USB-A host port takes VCC_5V straight, no VBUS switch. */
#ifndef LS_VARIANT_P4_WIFI6_H
#define LS_VARIANT_P4_WIFI6_H

#define LS_BOARD_NAME            "ESP32-P4-WIFI6"
#define LS_BOARD_FLASH_MB        32

#if defined(CONFIG_LS_WIFI6_DESK) && CONFIG_LS_WIFI6_DESK
/* The desk targets (boards/wifi6.defaults). */
#define LS_BOARD_VBUS_EN_GPIO    -1

/* The NANO's LoRa reset (GPIO1) and IRQ (GPIO6) are not on this header.
   GPIO49 (pin 10) and GPIO50 (pin 9) sit beside the SPI pins 4/3/2. */
#define LS_BOARD_LORA_RST_GPIO   49
#define LS_BOARD_LORA_IRQ_GPIO   50

#include "p4_ws_core.h"
#else
/* The released headless image (p4-wifi6): exactly the pins it shipped with. */
#define LS_BOARD_VBUS_EN_GPIO    46
#define LS_BOARD_LINK_RX_GPIO    33
#define LS_BOARD_LINK_TX_GPIO    32
#endif

#endif
