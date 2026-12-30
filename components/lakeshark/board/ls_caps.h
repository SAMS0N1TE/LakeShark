/* Derived board capabilities. */

#ifndef LS_CAPS_H
#define LS_CAPS_H

#if defined(LS_BOARD_BATTERY_ADC_CHANNEL) && defined(LS_BOARD_BATTERY_DIVIDER)
#define LS_HAS_BATTERY_ADC 1
#else
#define LS_HAS_BATTERY_ADC 0
#endif

/* LS_BOARD_PANEL_RUNTIME: a DSI panel chosen on the console (ls_panel_ws.c).
   The TUI is built in, but the board keeps its headless behaviour
   (LS_HAS_DISPLAY stays 0): with no panel saved nothing changes. */
#if defined(LS_BOARD_PANEL_RM69A10) || defined(LS_BOARD_PANEL_HI8561) || \
    defined(LS_BOARD_PANEL_RUNTIME)
#define LS_HAS_COMPACT_UI 1
#else
#define LS_HAS_COMPACT_UI 0
#endif

#ifndef LS_BOARD_H
#error "include ls_board.h, not ls_caps.h directly"
#endif

/* The smaller handheld app slots trade some UI code speed for flash space. */
#if defined(CONFIG_LS_BOARD_T_DISPLAY_P4) && CONFIG_LS_BOARD_T_DISPLAY_P4
#define LS_UI_SIZE_OPTIMIZED 1
#else
#define LS_UI_SIZE_OPTIMIZED 0
#endif

/* Native guests share the second application slot with rollback updates.
   The launcher also checks the panel and partition map at runtime. */
#if defined(CONFIG_LS_BOARD_T_DISPLAY_P4) && CONFIG_LS_BOARD_T_DISPLAY_P4 && \
    defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE) && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#define LS_HAS_NATIVE_GUESTS 1
#else
#define LS_HAS_NATIVE_GUESTS 0
#endif

/* On the small-slot build the world catalog lives in the TILES module. */
#if LS_UI_SIZE_OPTIMIZED && defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES
#define LS_TILES_MODULE_BUILD 1
#else
#define LS_TILES_MODULE_BUILD 0
#endif

/* CartoCore and cell-map storage are enabled on this board profile. */
#if (defined(CONFIG_LS_BOARD_T_DISPLAY_P4) && CONFIG_LS_BOARD_T_DISPLAY_P4) || defined(LS_BOARD_PANEL_RUNTIME)   /* and a Nano with the TUI */
#define LS_HAS_CARTOCORE 1
#else
#define LS_HAS_CARTOCORE 0
#endif

/* MAP leaves more DMA space for the SD bounce buffer on the square handheld.
   Its image also carries the coastline for offline use (apps/CMakeLists.txt). */
#if defined(CONFIG_LS_BOARD_M5_COREP4X)
#define LS_MAP_DMA_KEEP_KB 36
#define LS_HAS_EMBEDDED_COAST 1
#else
#define LS_MAP_DMA_KEEP_KB 24
#define LS_HAS_EMBEDDED_COAST 0
#endif

/* The Wi-Fi 6 profile can afford an unpacked priority plane. */
#if defined(CONFIG_LS_BOARD_P4_WIFI6) && CONFIG_LS_BOARD_P4_WIFI6
#define LS_MAP_BYTE_PRIORITY 1
#else
#define LS_MAP_BYTE_PRIORITY 0
#endif

/* LAKE TV, the FLRC television receiver (scr_tv.c). The packets come from
   the board's own LR2021 (board/lr2021_tv.inc, the T-Display-P4 family) or,
   with LS_TV_RX_USB, from a Meshnology W16 on the USB host port
   (radio/w16_tv.c, the CoreP4X). Its H.264 decoder
   (components/lakeshark/tinyh264) is linked only here. */
#if defined(LS_BOARD_TV_RX_USB) && LS_BOARD_TV_RX_USB
#define LS_HAS_LAKE_TV 1
#define LS_TV_RX_USB   1
#elif defined(CONFIG_LS_BOARD_T_DISPLAY_P4) && CONFIG_LS_BOARD_T_DISPLAY_P4
#define LS_HAS_LAKE_TV 1
#define LS_TV_RX_USB   0
#else
#define LS_HAS_LAKE_TV 0
#define LS_TV_RX_USB   0
#endif

/* A W16 on the USB host port: the CoreP4X's only sub-GHz radio, or a second
   receiver beside the T-Display-P4's own (the "w16" module). */
#if LS_TV_RX_USB || (defined(CONFIG_LS_BOARD_T_DISPLAY_P4) && CONFIG_LS_BOARD_T_DISPLAY_P4 && defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES)
#define LS_W16_HOST 1
#else
#define LS_W16_HOST 0
#endif

/* The screen dims and goes dark on its own out of the box (the T-Display);
   other compact boards leave that to the user. */
#if defined(CONFIG_LS_BOARD_T_DISPLAY_P4) && CONFIG_LS_BOARD_T_DISPLAY_P4
#define LS_HAS_AUTODIM_DEFAULT 1
#else
#define LS_HAS_AUTODIM_DEFAULT 0
#endif

/* A software-controlled VBUS switch.  This is what lets a wedged RTL dongle
   be power-cycled and re-enumerated without touching the hardware. */
#if defined(LS_BOARD_VBUS_EN_GPIO) && (LS_BOARD_VBUS_EN_GPIO >= 0)
#define LS_HAS_VBUS_CTRL     1
#else
#define LS_HAS_VBUS_CTRL     0
#endif

/* A panel is physically present.  This is a HARDWARE fact and is NOT the
   same question as "does this build draw a GUI" - a headless build on a
   board that has a panel is a legitimate configuration.  Use LS_USE_DISPLAY
   for the build question. */
#if defined(LS_BOARD_LCD_H_RES)
#define LS_HAS_DISPLAY       1
#else
#define LS_HAS_DISPLAY       0
#endif

/* Either kind of pin counts, the same way fixed the RF switch. */

#if defined(LS_BOARD_TOUCH_RST_GPIO) || defined(LS_BOARD_XL_TOUCH_RST) || defined(LS_BOARD_PIO_TOUCH_RST)
#define LS_HAS_TOUCH         1
#else
#define LS_HAS_TOUCH         0
#endif

/* One keyboard capability, from either physical fact. */

#if defined(LS_BOARD_KEYBOARD_I2C_ADDR) ||     (defined(LS_BOARD_KEYPAD_INT_GPIO) && (LS_BOARD_KEYPAD_INT_GPIO >= 0))
#define LS_HAS_KEYBOARD      1
#else
#define LS_HAS_KEYBOARD      0
#endif

#if defined(LS_BOARD_HAS_PWR_BTN) && LS_BOARD_HAS_PWR_BTN
#define LS_HAS_POWER_BTN     1
#elif defined(LS_BOARD_PWR_BTN_GPIO) && (LS_BOARD_PWR_BTN_GPIO >= 0)
#define LS_HAS_POWER_BTN     1
#else
#define LS_HAS_POWER_BTN     0
#endif

/* The ESP32-C6 companion radio, held in reset until enabled.

   Same fault as LS_HAS_TOUCH above and the same fix. This board's C6 enable
   is expander IO14, LS_BOARD_C6_EN_GPIO is explicitly -1, and ls_board_hw.c
   releases the part through the expander at every boot - so the flag said
   there was no co-processor on a board that powers one up before the console
   appears. */
#if (defined(LS_BOARD_C6_EN_GPIO) && (LS_BOARD_C6_EN_GPIO >= 0)) || \
    defined(LS_BOARD_XL_C6_EN)
#define LS_HAS_C6            1
#else
#define LS_HAS_C6            0
#endif

/* The C6 runs a two-slot ESP-Hosted image and can take an application
   update over SDIO: the T-Display-P4, and boards whose vendor C6 build keeps
   ESP-Hosted's default two-slot layout (LS_BOARD_C6_OTA). */
#if LS_HAS_C6 && ((defined(CONFIG_LS_BOARD_T_DISPLAY_P4) && CONFIG_LS_BOARD_T_DISPLAY_P4) || \
    defined(LS_BOARD_C6_OTA)) && defined(CONFIG_LS_C6_LINK) && CONFIG_LS_C6_LINK
#define LS_HAS_C6_OTA        1
#else
#define LS_HAS_C6_OTA        0
#endif

/* Touch is the board's only input: a missing or silent controller is
   probed and reopened (main/compact_ui.cpp touch_task). */
#if defined(LS_BOARD_TOUCH_ONLY)
#define LS_HAS_TOUCH_RECOVER 1
#else
#define LS_HAS_TOUCH_RECOVER 0
#endif

/* Slide controls: a sheet behind each edge of a screen too small for the
   apps' own button decks (tui/ls_slide.h). */
#if defined(LS_BOARD_SLIDES)
#define LS_HAS_SLIDES 1
#elif !defined(LS_HAS_SLIDES)   /* the simulator has them (ls_slide.h) */
#define LS_HAS_SLIDES 0
#endif

/* LakeShark Desktop, the shell for a PC viewer: runtime-panel boards
   without glass of their own (the Nano). */
#if defined(CONFIG_LS_PANEL_RUNTIME) && CONFIG_LS_PANEL_RUNTIME && !defined(LS_BOARD_BUILTIN_PANEL)
#define LS_HAS_DESK          1
#else
#define LS_HAS_DESK          0
#endif

/* Boot-step marks and a heartbeat on the USB-C console (main/tab5_diag.c). */
#if defined(LS_BOARD_USB_DIAG)
#define LS_HAS_USB_DIAG      1
#else
#define LS_HAS_USB_DIAG      0
#endif

/* SDIO bus to the C6 / SD card. */
#if defined(LS_BOARD_SDIO_CLK_GPIO)
#define LS_HAS_SDIO          1
#else
#define LS_HAS_SDIO          0
#endif

/* Both handhelds reset the digital system on shutdown to recover SDMMC. */
#if LS_HAS_SDIO && (CONFIG_LS_BOARD_T_DISPLAY_P4 || CONFIG_LS_BOARD_M5_COREP4X)
#define LS_HAS_SDIO_SYSTEM_RESET 1
#else
#define LS_HAS_SDIO_SYSTEM_RESET 0
#endif

/* Guard the shared card and radio boot sequence on the T-Display. */
#if LS_HAS_SDIO && defined(CONFIG_LS_BOARD_T_DISPLAY_P4) && CONFIG_LS_BOARD_T_DISPLAY_P4
#define LS_HAS_SDIO_BOOT_WATCHDOG 1
#else
#define LS_HAS_SDIO_BOOT_WATCHDOG 0
#endif

/* I2C GPIO expander holding rails and resets.

   A board declares one by giving both an address and a bus.  On the
   T-Display-P4 this is not an optional peripheral: the 3V3 rail, both
   resets, audio power, USB PHY power and the C6 enable are all behind it,
   so a build that cannot reach the expander reaches almost nothing. */
#if defined(LS_BOARD_IO_EXPANDER_ADDR) && defined(LS_BOARD_IO_EXPANDER_BUS)
#define LS_HAS_IO_EXPANDER   1
#else
#define LS_HAS_IO_EXPANDER   0
#endif

#if CONFIG_LS_C6_SDR && CONFIG_ESP_HOSTED_SLAVE_RESET_ONLY_IF_NECESSARY && \
    ((LS_HAS_IO_EXPANDER && defined(LS_BOARD_XL_C6_EN)) || CONFIG_LS_BOARD_M5_COREP4X)
#define LS_HAS_C6_HOST_REJOIN 1
#else
#define LS_HAS_C6_HOST_REJOIN 0
#endif

/* Second I2C bus.  The shared LS_BOARD_I2C_* pins are one bus; a
   board with a codec or a sensor on a separate bus declares this too. */
#if defined(LS_BOARD_I2C2_SDA_GPIO) && defined(LS_BOARD_I2C2_SCL_GPIO)
#define LS_HAS_I2C2          1
#else
#define LS_HAS_I2C2          0
#endif

/* I2S codec for audio out. */

#if defined(LS_BOARD_NO_AUDIO) && LS_BOARD_NO_AUDIO
#define LS_HAS_AUDIO         0
#elif defined(LS_BOARD_I2S_BCK_GPIO)
#define LS_HAS_AUDIO         1
#else
#define LS_HAS_AUDIO         0
#endif

/* UART to a Flipper control head. */
#if defined(LS_BOARD_LINK_RX_GPIO) && defined(LS_BOARD_LINK_TX_GPIO)
#define LS_HAS_LINK_UART     1
#else
#define LS_HAS_LINK_UART     0
#endif

/* LoRa transceiver (Semtech SX1262 / LR2021 class).  Long-range narrowband,
   its own ISM regime, TX-capable, on a bus and RF path distinct from any
   sub-GHz FSK radio the board might also carry.  Kept separate from
   LS_HAS_SUBGHZ_TX on purpose - different silicon, different bus, different
   legal envelope - see in variants/t_display_p4.h. */
#if defined(LS_BOARD_LORA_CS_GPIO) && (LS_BOARD_LORA_CS_GPIO >= 0)
#define LS_HAS_LORA          1
#else
#define LS_HAS_LORA          0
#endif

#if LS_HAS_LORA && defined(CONFIG_LS_LRB) && CONFIG_LS_LRB
#define LS_LORA_RADIOS       2
#elif LS_HAS_LORA
#define LS_LORA_RADIOS       1
#else
#define LS_LORA_RADIOS       0
#endif

/* The LoRa driver needs a select, a busy line and a way to reset the part:
   an expander line (T-Display-P4) or a plain GPIO (a module on a header). */
#if defined(LS_BOARD_LORA_CS_GPIO) && defined(LS_BOARD_LORA_BUSY_GPIO) && \
    (defined(LS_BOARD_XL_RADIO_RST) || defined(LS_BOARD_LORA_RST_GPIO))
#define LS_LORA_WIRED        1
#else
#define LS_LORA_WIRED        0
#endif

/* The LoRa socket may hold an LR20xx (LR2021 class) part instead of an
   SX1262. Which one is a RUNTIME fact, resolved by ls_lora_start(); this flag
   only says the LR20xx driver is compiled in and probed first, so an image for
   a board that cannot take one carries none of it. Behaviour must not branch
   on it outside board/: ask ls_lora_caps() what the radio can do. */
#if LS_HAS_LORA && defined(LS_BOARD_LORA_MAY_BE_LR20XX) && LS_BOARD_LORA_MAY_BE_LR20XX
#define LS_HAS_LORA_LR20XX_PROBE 1
#else
#define LS_HAS_LORA_LR20XX_PROBE 0
#endif

/* Sub-GHz TX-capable ISM transceiver (TI CC1101 class).  This is the
   capability the REC app cares about: on every board so far REC has only
   ever been able to receive and replay through a separate HackRF, so the
   presence of an on-board TX-capable ISM radio changes what REC can do. */
#if defined(LS_BOARD_CC1101_CS_GPIO) && (LS_BOARD_CC1101_CS_GPIO >= 0)
#define LS_HAS_SUBGHZ_TX     1
#else
#define LS_HAS_SUBGHZ_TX     0
#endif

/* NFC reader/writer (ST ST25R3916 class). */
#if defined(LS_BOARD_NFC_CS_GPIO) && (LS_BOARD_NFC_CS_GPIO >= 0)
#define LS_HAS_NFC           1
#else
#define LS_HAS_NFC           0
#endif

/* RF antenna switch (SKY13453 class).  When present, code must select the
   antenna path before transmitting - LakeShark otherwise transmits into
   whichever path the switch defaulted to at boot. */
/* Either kind of pin counts. */

#if (defined(LS_BOARD_RF_SW_GPIO) && (LS_BOARD_RF_SW_GPIO >= 0)) ||     defined(LS_BOARD_XL_RF_SW_VCTL)
#define LS_HAS_RF_SWITCH     1
#else
#define LS_HAS_RF_SWITCH     0
#endif

/* Battery-backed real-time clock. */

#if defined(LS_BOARD_RTC_I2C_ADDR)
#define LS_HAS_RTC           1
#else
#define LS_HAS_RTC           0
#endif

#if defined(LS_BOARD_GAUGE_I2C_ADDR)
#define LS_HAS_GAUGE         1
#else
#define LS_HAS_GAUGE         0
#endif

/* A nine-axis inertial sensor on I2C: accelerometer, gyroscope and
   magnetometer. Derived from the address alone, which is the whole of what
   distinguishes a board that has one - unlike LS_HAS_TOUCH, which derives
   from a reset GPIO this board cannot define because the reset is an
   expander pin, and therefore reads 0 on a board whose touch works. */
#if defined(LS_BOARD_IMU_I2C_ADDR)
#define LS_HAS_IMU           1
#else
#define LS_HAS_IMU           0
#endif

/* A haptic driver on I2C, and a motor on the other side of it.

   Derived from the address for the same reason LS_HAS_IMU is: the address is
   the whole of what distinguishes a board that has one. The resonant
   frequency is a separate board fact and has no default - a board that
   declares the part declares what it is driving. */
#if defined(LS_BOARD_HAPTIC_I2C_ADDR)
#define LS_HAS_HAPTIC        1
#else
#define LS_HAS_HAPTIC        0
#endif

/* A microphone into the codec's ADC. Derived from the data-in pin,
   because that is the whole of what a board needs to have one: the codec is
   already there for output and capture is the same part in a different
   mode. */
#if defined(LS_BOARD_NO_MIC) && LS_BOARD_NO_MIC
#define LS_HAS_MIC           0   /* a data-in pin, but no microphone codec fitted */
#elif defined(LS_BOARD_I2S_DIN_GPIO)
#define LS_HAS_MIC           1
#else
#define LS_HAS_MIC           0
#endif

/* A panel is driven only by the character-grid UI. */
#if LS_HAS_DISPLAY && LS_HAS_COMPACT_UI
#define LS_USE_DISPLAY       1
#else
#define LS_USE_DISPLAY       0
#endif

/* LakeShark LR (CONFIG_LS_LR2021_ONLY): LR2021 boards only. No USB host or
   dongle drivers, no SX1262 driver, and no apps that need a dongle. */
#if defined(CONFIG_LS_LR2021_ONLY) && CONFIG_LS_LR2021_ONLY
#define LS_LR_EDITION_BUILD  1
#define LS_LR_EDITION        1
#define LS_HAS_USB_SDR       0
#define LS_HAS_SX126X        0
#else
/* LS_LR_EDITION_BUILD: the dongle code is not in the image (preprocessor).
   LS_LR_EDITION: the board runs without dongles right now. In the universal
   image that is a boot-time fact (the owner set 'board usb off'; auto is on
   for every board with the port), so it is an expression, not a
   constant: use it in if (), never in #if. */
#define LS_LR_EDITION_BUILD  0
#define LS_HAS_USB_SDR       1
#define LS_HAS_SX126X        1
#if defined(CONFIG_LS_TDP4_UNIVERSAL) && CONFIG_LS_TDP4_UNIVERSAL
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
bool ls_profile_usb_host(void);
#ifdef __cplusplus
}
#endif
#define LS_LR_EDITION        (!ls_profile_usb_host())
#else
#define LS_LR_EDITION        0
#endif
#endif

#endif
