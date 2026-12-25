#ifndef LS_BOARD_H
#define LS_BOARD_H

/* The board layer. */

#include "sdkconfig.h"

/* ---- Which board.  LS_BOARD_SELECTED says whether the choice was explicit;
   main.cpp uses it to shout when an sdkconfig has no CONFIG_LS_BOARD_* line
   at all and silently fell back to the NANO pin map.  Deriving it here means
   adding a board does not require editing that diagnostic. */
#if defined(CONFIG_LS_BOARD_P4_WIFI6)
#include "variants/p4_wifi6.h"
#define LS_BOARD_SELECTED 1
#if defined(CONFIG_LS_WIFI6_DESK) && CONFIG_LS_WIFI6_DESK
/* The desk image has its own folder: the NANO's minus Ethernet, 32 MB. */
#define LS_BOARD_OTA_DIR   "/p4wifi6/"
#define LS_BOARD_OTA_NAME  "ESP32-P4-WIFI6"
#endif
#elif defined(CONFIG_LS_BOARD_P4_TOUCH_LCD_4B)
#include "variants/p4_touch_lcd_4b.h"
#define LS_BOARD_SELECTED 1
#elif defined(CONFIG_LS_BOARD_P4_TOUCH_LCD_43)
#include "variants/p4_touch_lcd_43.h"
#define LS_BOARD_SELECTED 1
#elif defined(CONFIG_LS_BOARD_P4_NANO)
#include "variants/p4_nano.h"
#define LS_BOARD_SELECTED 1
/* Its own update folder and manifest board name (ls_ota.c, ls_profile.c):
   until 3.2.0 it fell through to the T-Display ones and a check offered it
   the T-Display image. Boards without these use their edition's folder. */
#define LS_BOARD_OTA_DIR   "/p4nano/"
#define LS_BOARD_OTA_NAME  "ESP32-P4-NANO"
#elif defined(CONFIG_LS_BOARD_P4_LCD_7B)
#include "variants/p4_lcd_7b.h"
#define LS_BOARD_SELECTED 1
/* Its own update folder per P4 revision: no image runs on both. */
#if CONFIG_ESP32P4_REV_MIN_FULL >= 300
#define LS_BOARD_OTA_DIR   "/p4lcd7b/"
#define LS_BOARD_OTA_NAME  "ESP32-P4-WIFI6-Touch-LCD-7B"
#else
#define LS_BOARD_OTA_DIR   "/p4lcd7bv1/"
#define LS_BOARD_OTA_NAME  "ESP32-P4-WIFI6-Touch-LCD-7B-V1"
#endif
#define LS_BOARD_DESK_NAME "ESP32-P4-WIFI6-Touch-LCD-7B"
#elif defined(CONFIG_LS_BOARD_M5_TAB5)
#include "variants/m5_tab5.h"
#define LS_BOARD_SELECTED 1
/* Its own update folder. */
#define LS_BOARD_OTA_DIR   "/m5tab5/"
#define LS_BOARD_OTA_NAME  "M5Stack-Tab5"
#define LS_BOARD_DESK_NAME "M5Stack Tab5"
#elif defined(CONFIG_LS_BOARD_M5_COREP4X)
#include "variants/m5_corep4x.h"
#define LS_BOARD_SELECTED 1
/* Its own update folder. */
#define LS_BOARD_OTA_DIR   "/m5corep4x/"
#define LS_BOARD_OTA_NAME  "M5Stack-CoreP4X"
#define LS_BOARD_DESK_NAME "M5Stack CoreP4X"
#elif defined(CONFIG_LS_BOARD_T_DISPLAY_P4)
#include "variants/t_display_p4.h"
#define LS_BOARD_SELECTED 1
#else
/* No board chosen.  Fall back to the NANO so a stray build still
   links, but mark it so the boot log can say so in the loudest terms. */
#include "variants/p4_nano.h"
#define LS_BOARD_SELECTED 0
#endif

/* Glass with rounded corners says how round; the rest are square. */
#ifndef LS_BOARD_LCD_CORNER_R
#define LS_BOARD_LCD_CORNER_R    0
#endif
#ifndef LS_BOARD_I2C_SDA_GPIO
#define LS_BOARD_I2C_SDA_GPIO    7
#endif
#ifndef LS_BOARD_I2C_SCL_GPIO
#define LS_BOARD_I2C_SCL_GPIO    8
#endif

#ifndef LS_BOARD_I2S_MCLK_GPIO
#define LS_BOARD_I2S_MCLK_GPIO   13
#endif
#ifndef LS_BOARD_I2S_BCK_GPIO
#define LS_BOARD_I2S_BCK_GPIO    12
#endif
#ifndef LS_BOARD_I2S_WS_GPIO
#define LS_BOARD_I2S_WS_GPIO     10
#endif
#ifndef LS_BOARD_I2S_DOUT_GPIO
#define LS_BOARD_I2S_DOUT_GPIO   9
#endif
#ifndef LS_BOARD_I2S_DIN_GPIO
#define LS_BOARD_I2S_DIN_GPIO    11
#endif
#ifndef LS_BOARD_PA_EN_GPIO
#define LS_BOARD_PA_EN_GPIO      53
#endif

#ifndef LS_BOARD_C6_EN_GPIO
#define LS_BOARD_C6_EN_GPIO      54
#endif

#ifndef LS_BOARD_SDIO_CLK_GPIO
#define LS_BOARD_SDIO_CLK_GPIO   18
#endif
#ifndef LS_BOARD_SDIO_CMD_GPIO
#define LS_BOARD_SDIO_CMD_GPIO   19
#endif
#ifndef LS_BOARD_SDIO_D0_GPIO
#define LS_BOARD_SDIO_D0_GPIO    14
#endif
#ifndef LS_BOARD_SDIO_D1_GPIO
#define LS_BOARD_SDIO_D1_GPIO    15
#endif
#ifndef LS_BOARD_SDIO_D2_GPIO
#define LS_BOARD_SDIO_D2_GPIO    16
#endif
#ifndef LS_BOARD_SDIO_D3_GPIO
#define LS_BOARD_SDIO_D3_GPIO    17
#endif

/* The startup sound until one is chosen: 0 off, 1 tone, 2 voice. */
#ifndef LS_BOARD_BRIGHTNESS_DEFAULT
#define LS_BOARD_BRIGHTNESS_DEFAULT 80
#endif
#ifndef LS_BOARD_BOOT_SOUND_DEFAULT
#define LS_BOARD_BOOT_SOUND_DEFAULT 1
#endif

#ifndef LS_BOARD_BOOT_BTN_GPIO
#define LS_BOARD_BOOT_BTN_GPIO   35
#endif

/* A build may override the variant's VBUS pin from sdkconfig - that
   is how lcd43_gui.defaults asserts -1.  Applied after the variant so the
   explicit build-time choice wins. */
#ifdef CONFIG_LS_VBUS_EN_GPIO
#undef  LS_BOARD_VBUS_EN_GPIO
#define LS_BOARD_VBUS_EN_GPIO    CONFIG_LS_VBUS_EN_GPIO
#endif

#include "ls_caps.h"

#endif
