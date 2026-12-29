/* M5Stack CoreP4X, ESP32-P4 rev 3, 16 MB flash, 32 MB PSRAM, with the 2.64"
   480x480 touch display. Pin data from M5Stack's schematic, M5GFX, M5Unified
   and M5CoreP4X-UserDemo. */
#ifndef LS_VARIANT_M5_COREP4X_H
#define LS_VARIANT_M5_COREP4X_H

#define LS_BOARD_NAME            "M5Stack CoreP4X"
#define LS_BOARD_C6_OTA          1            /* the Wi-Fi add-on's C6 has ESP-Hosted's two slots */
#define LS_BOARD_FLASH_MB        16

/* Internal I2C: M5PM1 power manager 0x6E, M5IOE1 expander 0x4F, CST3530 touch
   0x58, ES8311 0x18, ES7210 0x40, RX8130CE clock 0x32, motion sensor. */
#define LS_BOARD_I2C_SDA_GPIO    11
#define LS_BOARD_I2C_SCL_GPIO    9

/* One M5IOE1 (ls_pio_m5ioe1.c). The vendor's IO1..IO14 are bits 0..13. */
#define LS_BOARD_PIO_M5IOE1      1
#define LS_BOARD_PIO_ADDRS       { 0x4F }
#define LS_BOARD_PIO_NAMES { \
    "AUDIO", "USBA_5V", "SPK_EN", "USBC_5V", "GROVE_5V", "CHG_N", "", "TP_RST", \
    "LCD_BL", "LCD_PWR", "LCD_RST", "RAIL_3V3", "SD_DET_N", "", \
}
#define LS_BOARD_PIO_CODEC_PWR   LS_PIO(0, 0)
#define LS_BOARD_PIO_USB_VBUS    LS_PIO(0, 1)
#define LS_BOARD_PIO_SPK_EN      LS_PIO(0, 2)
#define LS_BOARD_PIO_GROVE_5V    LS_PIO(0, 4)
#define LS_BOARD_PIO_CHG_N       LS_PIO(0, 5)    /* low while charging */
#define LS_BOARD_PIO_TOUCH_RST   LS_PIO(0, 7)
#define LS_BOARD_PIO_LCD_BL      LS_PIO(0, 8)    /* PWM */
#define LS_BOARD_PIO_LCD_PWR     LS_PIO(0, 9)
#define LS_BOARD_PIO_LCD_RST     LS_PIO(0, 10)
#define LS_BOARD_PIO_RAIL_3V3    LS_PIO(0, 11)   /* M-Bus, microSD, sensors */
#define LS_BOARD_PIO_SD_DET_N    LS_PIO(0, 12)   /* low with a card in */

/* The power manager: its I2C sleep and watchdog are switched off at boot
   (ls_board_hw.c). It also reads the battery (ls_gauge.c) and owns the
   power button. */
#define LS_BOARD_PMIC_M5PM1_ADDR 0x6E
#define LS_BOARD_GAUGE_I2C_ADDR  LS_BOARD_PMIC_M5PM1_ADDR
#define LS_BOARD_GAUGE_M5PM1     1

/* ST7102 panel, 2 lanes; its reset and backlight are expander lines. Its
   glass has square corners. */
#define LS_BOARD_LCD_CORNER_R    0
#if defined(CONFIG_LS_PANEL_RUNTIME) && CONFIG_LS_PANEL_RUNTIME
#define LS_BOARD_PANEL_RUNTIME   1
#define LS_BOARD_PANEL_ST7102    1
#endif
/* CST3530 touch. It drives INT itself: nothing here may. */
#define LS_BOARD_TOUCH_CST3530   1
#define LS_BOARD_TOUCH_INT_INPUT 1
#define LS_BOARD_TOUCH_INT_GPIO  1
#define LS_BOARD_TOUCH_ONLY      1
#define LS_BOARD_SLIDES          1
#define LS_BOARD_BUILTIN_PANEL   1
/* The one USB-C port is the chip's own USB serial: boot steps and commands. */
#define LS_BOARD_USB_DIAG        1
#define LS_BOARD_USB_CONSOLE_ONLY 1

/* ES8311 output; the ES7210 microphone ADC has no driver here. */
#define LS_BOARD_CODEC_I2C_BUS   LS_I2C_PRIMARY
#define LS_BOARD_CODEC_I2C_ADDR  0x18
#define LS_BOARD_I2S_MCLK_GPIO   2
#define LS_BOARD_I2S_BCK_GPIO    6
#define LS_BOARD_I2S_WS_GPIO     4
#define LS_BOARD_I2S_DOUT_GPIO   3
#define LS_BOARD_I2S_DIN_GPIO    5
#define LS_BOARD_NO_MIC          1
#define LS_BOARD_PA_EN_GPIO      (-1)
/* Quiet at power-on; Settings > startup sound turns it on. */
/* RX8130CE clock, on the primary bus (`i2c` finds it). */
#define LS_BOARD_RTC_I2C_ADDR   0x32
#define LS_BOARD_RTC_RX8130     1
#define LS_BOARD_BOOT_SOUND_DEFAULT 0
#define LS_BOARD_BRIGHTNESS_DEFAULT 5
/* Muted is silent: the speaker amplifier has no power either. */
#define LS_BOARD_SPK_OFF_MUTED   1

/* microSD over SPI: slot 0's own pins are taken, and slot 1 is the C6's. */
#define LS_BOARD_SD_SPI_CS_GPIO   50
#define LS_BOARD_SD_SPI_MOSI_GPIO 7
#define LS_BOARD_SD_SPI_MISO_GPIO 8
#define LS_BOARD_SD_SPI_SCLK_GPIO 10
#define LS_BOARD_SDIO_CLK_GPIO   (-1)
#define LS_BOARD_SDIO_CMD_GPIO   (-1)
#define LS_BOARD_SDIO_D0_GPIO    (-1)
#define LS_BOARD_SDIO_D1_GPIO    (-1)
#define LS_BOARD_SDIO_D2_GPIO    (-1)
#define LS_BOARD_SDIO_D3_GPIO    (-1)
/* LDO4 at 3.3 V feeds pads 39-48, the C6 add-on's. */
#define LS_BOARD_SDCARD_LDO_CHAN 4

/* The ESP32-C6 is an add-on module on SDIO slot 1 (boards/m5_corep4x.defaults),
   reset on G42, which also switches its 5 V to 3.3 V converter. */
#define LS_BOARD_C6_EN_GPIO      42
/* May not be fitted: looked for at boot, and again while a wireless page is
   open, by the pull-ups its SDIO lines carry, CMD and D0. */
#define LS_BOARD_C6_OPTIONAL     1
#define LS_BOARD_C6_PROBE_GPIOS  { 44, 45 }
/* G51 is the module's boot strap: low while G42 rises and it waits for a
   download instead of starting. */
#define LS_BOARD_C6_GPIOS        { 40, W_C6 }, { 43, W_C6 }, { 44, W_C6 }, { 45, W_C6 }, \
                                 { 46, W_C6 }, { 47, W_C6 }, { 48, W_C6 }, { 51, W_C6 },

/* USB-A 5 V is an expander line. LAKE TV's receiver is a Meshnology W16
   (LR2021) in that port. */
#define LS_BOARD_VBUS_EN_GPIO    (-1)
#define LS_BOARD_TV_RX_USB       1

/* No boot button to read: G35 is Ethernet's TXD1 here. */
#define LS_BOARD_BOOT_BTN_GPIO   (-1)

/* Fixed lines no add-on may take: power manager and touch interrupts (0, 1),
   microSD (7, 8, 10, 50), I2C (9, 11), infrared (13, 49), USB (24-27),
   Ethernet (28-33, 35, 36, 41, 52), the Wi-Fi module (40, 42-48, 51). */
#define LS_BOARD_OWN_GPIOS       0, 1, 7, 8, 9, 10, 11, 13, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, \
                                 35, 36, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52

/* Add-on pins below are defaults on the M-Bus; PINS or `pin` change them. */
#define LS_BOARD_PINS_RUNTIME    1

#define LS_BOARD_SPI_SCLK_GPIO   17
#define LS_BOARD_SPI_MOSI_GPIO   20
#define LS_BOARD_SPI_MISO_GPIO   21
#define LS_BOARD_LORA_CS_GPIO    22
#define LS_BOARD_LORA_BUSY_GPIO  14
#define LS_BOARD_LORA_RST_GPIO   15
#define LS_BOARD_LORA_IRQ_GPIO   12
#define LS_BOARD_LORA_MAY_BE_LR20XX 1
#define LS_BOARD_LR20XX_IRQ_DIO  11
#define LS_BOARD_LR20XX_RFSW_TABLE     { 6, 0x08 }, { 7, 0x00 }, { 8, 0x06 }, { 10, 0x08 }

/* GPS on the Grove port. */
#define LS_BOARD_GPS_UART_NUM    2
#define LS_BOARD_GPS_RX_GPIO     18
#define LS_BOARD_GPS_TX_GPIO     16
#define LS_BOARD_GPS_BAUD        115200

/* Flipper link on the M-Bus; G37 and G38 are the UART0 console. */
#define LS_BOARD_LINK_RX_GPIO    23
#define LS_BOARD_LINK_TX_GPIO    19

/* The fitted LSM6DS3TR-C turns the screen. An add-on ICM-20948 on the same bus
   takes over when one answers: it has a compass. */
#define LS_BOARD_IMU_LSM6DS3_ADDR 0x6A
/* The glass is square: it turns to any side without a redraw, so a turn can
   be believed sooner than where it costs a rebuild. */
#define LS_BOARD_LIVE_TURN       1
#define LS_BOARD_POSE_HOLD_MS    85
#define LS_BOARD_POSE_MAX_DPS    200
#define LS_BOARD_IMU_I2C_ADDR    0x68
#define LS_BOARD_IMU_SDA_GPIO    11
#define LS_BOARD_IMU_SCL_GPIO    9
#define LS_BOARD_IMU_MOUNT_DEG   0

#endif
