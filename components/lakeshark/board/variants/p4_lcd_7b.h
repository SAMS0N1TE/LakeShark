/* Waveshare ESP32-P4-WIFI6-Touch-LCD-7B: the NANO's core pins (I2C 7/8,
   ES8311 on I2S 13/12/10/9/11, PA 53, ESP32-C6 on SDIO slot 1 with reset
   54, TF on slot 0) plus a built-in 7" 1024x600 EK79007 panel and GT911.
   Pin data from Waveshare's schematic, BSP esp32_p4_wifi6_touch_lcd_7b and
   board-manager definition. Physical facts only. */
#ifndef LS_VARIANT_P4_LCD_7B_H
#define LS_VARIANT_P4_LCD_7B_H

#define LS_BOARD_NAME            "ESP32-P4-WIFI6-Touch-LCD-7B"
#define LS_BOARD_FLASH_MB        32
/* ES8311 output only; the ES7210 microphone ADC has no driver here. */
#define LS_BOARD_NO_MIC          1

/* TF on slot 0, 43/44/39-42. Pads 39-48 run from LDO channel 4. The card's
   supply switch is GPIO45, active low, on by its pull-down. */
#define LS_BOARD_SDIO_CLK_GPIO   43
#define LS_BOARD_SDIO_CMD_GPIO   44
#define LS_BOARD_SDIO_D0_GPIO    39
#define LS_BOARD_SDIO_D1_GPIO    40
#define LS_BOARD_SDIO_D2_GPIO    41
#define LS_BOARD_SDIO_D3_GPIO    42
#define LS_BOARD_SDCARD_LDO_CHAN 4
#define LS_BOARD_SD_PWR_GPIO     45

/* Codec and GT911 on SDA7/SCL8, the bus the vendored BSP runs. */
#define LS_BOARD_I2C_FROM_BSP    1

/* Built-in 7" panel: EK79007, 2 lanes, reset on GPIO33 (held low by a
   pull-down until driven), backlight PWM on GPIO32 into the boost driver's
   feedback, so a higher duty is a dimmer screen. GT911 touch, INT not
   wired (polled), reset GPIO23 left to the chip. */
#if defined(CONFIG_LS_PANEL_RUNTIME) && CONFIG_LS_PANEL_RUNTIME
#define LS_BOARD_PANEL_RUNTIME   1
#define LS_BOARD_PANEL_WS7B      1
#endif
#define LS_BOARD_LCD_BL_GPIO     32
#define LS_BOARD_LCD_BL_INVERT   1
#define LS_BOARD_LCD_RST_GPIO    33

/* The C6 ships with the vendor's ESP-Hosted build: the bundled image
   replaces any other version (ls_c6_update.c). */
/* Touch is the only input. */
#define LS_BOARD_TOUCH_ONLY      1
/* Its own glass: the standard LakeShark shell, never the Desktop one
   (a panel that fails to start serves the plain terminal). */
#define LS_BOARD_BUILTIN_PANEL   1
#define LS_BOARD_C6_OTA          1
#define LS_BOARD_C6_VENDOR_FW    1

/* USB-A is hard-powered. */
#define LS_BOARD_VBUS_EN_GPIO    (-1)

/* Fixed lines no add-on may take: 32 kHz crystal (0, 1), C6 IO2 (6), I2C
   (7, 8), battery sense (20), CAN (21, 22), touch reset (23), USB (24, 25),
   RS485 (26, 27), panel (32, 33), boot, strap and the CH343 UART (35-38),
   C6 reset (54). */
#define LS_BOARD_OWN_GPIOS       0, 1, 6, 7, 8, 20, 21, 22, 23, 24, 25, 26, 27, 32, 33, 35, 36, 37, 38, 54

/* Add-on pins below are defaults on the two 12-pin headers (P1: 46-52,
   P3: 2-5, 28-31, 34, 36); PINS or `pin` change them. */
#define LS_BOARD_PINS_RUNTIME    1

#define LS_BOARD_LINK_RX_GPIO    28
#define LS_BOARD_LINK_TX_GPIO    29

#define LS_BOARD_GPS_UART_NUM    2
#define LS_BOARD_GPS_RX_GPIO     30
#define LS_BOARD_GPS_TX_GPIO     31
#define LS_BOARD_GPS_BAUD        115200

#define LS_BOARD_SPI_SCLK_GPIO   2
#define LS_BOARD_SPI_MOSI_GPIO   3
#define LS_BOARD_SPI_MISO_GPIO   4
#define LS_BOARD_LORA_CS_GPIO    47
#define LS_BOARD_LORA_BUSY_GPIO  48
#define LS_BOARD_LORA_RST_GPIO   5
#define LS_BOARD_LORA_IRQ_GPIO   46
#define LS_BOARD_LORA_MAY_BE_LR20XX 1
#define LS_BOARD_LR20XX_IRQ_DIO  11
#define LS_BOARD_LR20XX_RFSW_TABLE     { 6, 0x08 }, { 7, 0x00 }, { 8, 0x06 }, { 10, 0x08 }

#define LS_BOARD_IMU_I2C_ADDR    0x68
#define LS_BOARD_IMU_SDA_GPIO    7
#define LS_BOARD_IMU_SCL_GPIO    8
#define LS_BOARD_IMU_MOUNT_DEG   0

#endif
