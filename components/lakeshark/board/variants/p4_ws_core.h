/* Waveshare ESP32-P4 core boards: the ESP32-P4-NANO and the ESP32-P4-WIFI6.
   Physical facts the two share, from both schematics: ES8311 codec on
   SDA7/SCL8 (I2S 9-13, PA GPIO53), C6/C5 companion on SDIO 18/19/14-17 with
   reset GPIO54, TF card on 39-44 behind LDO 4 and a GPIO45 power switch, a
   bare 2-lane DSI connector with its adapter and touch on SDA7/SCL8.
   The board's own header (p4_nano.h, p4_wifi6.h) names it, sets its flash,
   and may set any #ifndef default below before including this file. */
#ifndef LS_VARIANT_P4_WS_CORE_H
#define LS_VARIANT_P4_WS_CORE_H

/* ES8311 speaker codec only; the BSP's ES7210 microphone part is not fitted
   (the on-board mic goes to the ES8311's own input). */
#define LS_BOARD_NO_MIC          1

/* TF slot on IDF slot 0, 43/44/39-42 (Waveshare BSP esp32_p4_nano.h). The
   shared default 18/19/14-17 is the C6 link on slot 1. Those pins sit on the
   VDD_IO_5 rail that the chip's LDO channel 4 feeds; nothing else powers it
   on these headless boards, so ls_sdcard turns it on. */
#define LS_BOARD_SDIO_CLK_GPIO   43
#define LS_BOARD_SDIO_CMD_GPIO   44
#define LS_BOARD_SDIO_D0_GPIO    39
#define LS_BOARD_SDIO_D1_GPIO    40
#define LS_BOARD_SDIO_D2_GPIO    41
#define LS_BOARD_SDIO_D3_GPIO    42
#define LS_BOARD_SDCARD_LDO_CHAN 4
/* Driving GPIO45 (a LoRa reset on it, 2026-11-06) made every TF read time
   out (0x107) until the next boot: treat it as the card's, never an add-on's. */
#define LS_BOARD_SD_PWR_GPIO     45

/* The codec, a DSI panel's adapter (0x45) and its GT911 all sit on SDA7/SCL8,
   where the vendored BSP already runs I2C1; ls_i2c shares that bus. */
#define LS_BOARD_I2C_FROM_BSP    1

/* MIPI-DSI connector, 2 lanes, no reset or backlight pin: a Waveshare DSI
   panel is chosen on the console ('panel') and driven by ls_panel_ws.c. */
#if defined(CONFIG_LS_PANEL_RUNTIME) && CONFIG_LS_PANEL_RUNTIME
#define LS_BOARD_PANEL_RUNTIME   1
#endif

/**/
#define LS_BOARD_LINK_RX_GPIO    33
#define LS_BOARD_LINK_TX_GPIO    32

/* Waveshare L76K GPS module on the header, the same GPIOs as the
   T-Display-P4's L76K: module TX -> GPIO22, module RX <- GPIO23, VCC 3V3,
   GND, PPS -> GPIO5 (not read yet). The module ships at 9600; ls_gps raises
   it to 115200. */
#define LS_BOARD_GPS_UART_NUM    2
#define LS_BOARD_GPS_RX_GPIO     22
#define LS_BOARD_GPS_TX_GPIO     23
#define LS_BOARD_GPS_BAUD        115200

/* Add-on pins below are defaults only: the PINS app (or the `pin` console
   command) saves others to NVS and they apply at the next boot. */
#define LS_BOARD_PINS_RUNTIME    1

/* A LoRa module (LR2021 first, then SX1262) on the header, its own SPI bus
   (SPI2). No expander on these boards: reset and IRQ are plain GPIOs and the
   LR2021 interrupt word is polled over SPI. */
#define LS_BOARD_SPI_SCLK_GPIO   2
#define LS_BOARD_SPI_MOSI_GPIO   3
#define LS_BOARD_SPI_MISO_GPIO   4
#define LS_BOARD_LORA_CS_GPIO    47
#define LS_BOARD_LORA_BUSY_GPIO  48
#ifndef LS_BOARD_LORA_RST_GPIO
#define LS_BOARD_LORA_RST_GPIO   1     /* not 45: SD card errors followed its reset pulse */
#endif
#ifndef LS_BOARD_LORA_IRQ_GPIO
#define LS_BOARD_LORA_IRQ_GPIO   6
#endif
#define LS_BOARD_LORA_MAY_BE_LR20XX 1
/* LilyGO LR2021 module tables, as on the T-Display-P4 socket. `lora port`
   changes them (dio=, rfsw=, tcxo=) for another module. */
#define LS_BOARD_LR20XX_IRQ_DIO  11
#define LS_BOARD_LR20XX_RFSW_TABLE     { 6, 0x08 }, { 7, 0x00 }, { 8, 0x06 }, { 10, 0x08 }

/* Nine-axis IMU (ICM-20948) on I2C. Default: the board bus SDA7/SCL8,
   shared with the codec. Other pins get their own controller (I2C1). */
#define LS_BOARD_IMU_I2C_ADDR    0x68
#define LS_BOARD_IMU_SDA_GPIO    7
#define LS_BOARD_IMU_SCL_GPIO    8
#define LS_BOARD_IMU_MOUNT_DEG   0

#endif
