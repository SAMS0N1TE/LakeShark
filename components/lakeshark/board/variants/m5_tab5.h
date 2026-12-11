/* M5Stack Tab5, ESP32-P4 below rev 3, 16 MB flash, 32 MB PSRAM.
   Pin data from M5Stack's Tab5 docs, schematic, M5Tab5-UserDemo, esp-bsp and M5GFX. */
#ifndef LS_VARIANT_M5_TAB5_H
#define LS_VARIANT_M5_TAB5_H

#define LS_BOARD_NAME            "M5Stack Tab5"
#define LS_BOARD_FLASH_MB        16

/* Internal I2C: expanders, touch, ES8388, ES7210, BMI270, RX8130, INA226. */
#define LS_BOARD_I2C_SDA_GPIO    31
#define LS_BOARD_I2C_SCL_GPIO    32

/* Two PI4IOE5V6408 expanders (ls_pio.c).
   Chip 0 (0x43): P0 ext antenna, P1 speaker amp, P2 ext 5 V, P4 LCD reset,
                  P5 touch reset, P6 camera reset, P7 headphone detect.
   Chip 1 (0x44): P0 C6 power, P3 USB-A 5 V, P4 power off, P5 charge current,
                  P6 charge status, P7 charge enable. */
#define LS_BOARD_PIO_ADDRS       { 0x43, 0x44 }
/* Vendor init order; reg 0x00 = wait ms. The LCD reset is never driven high:
   low for 10 ms, then released to the pull-up. Charging on. */
#define LS_BOARD_PIO_INIT_SEQ { \
    { 0, 0x01, 0xFF }, { 0, 0x01, 0x00 }, \
    { 0, 0x0D, 0x7F }, { 0, 0x0B, 0x7F }, \
    { 0, 0x05, 0x66 }, { 0, 0x07, 0x00 }, \
    { 0, 0x03, 0x7F }, { 0, 0x00, 10 }, \
    { 0, 0x03, 0x6F }, { 0, 0x00, 50 }, \
    { 1, 0x01, 0xFF }, { 1, 0x01, 0x00 }, \
    { 1, 0x03, 0xB9 }, { 1, 0x07, 0x06 }, \
    { 1, 0x0D, 0xB9 }, { 1, 0x0B, 0xF9 }, \
    { 1, 0x09, 0x40 }, { 1, 0x11, 0xBF }, \
    { 1, 0x05, 0x89 }, \
}
#define LS_BOARD_PIO_NAMES { \
    "ANT_EXT", "SPK_EN", "EXT_5V", "", "LCD_RST", "TP_RST", "CAM_RST", "HP_DET", \
    "C6_PWR", "", "", "USB_5V", "PWR_OFF", "CHG_QC_N", "CHG_STAT", "CHG_EN", \
}
#define LS_BOARD_PIO_SPK_EN      LS_PIO(0, 1)
#define LS_BOARD_PIO_LCD_RST     LS_PIO(0, 4)
#define LS_BOARD_PIO_TOUCH_RST   LS_PIO(0, 5)
#define LS_BOARD_PIO_HP_DET      LS_PIO(0, 7)
#define LS_BOARD_PIO_C6_PWR      LS_PIO(1, 0)

/* 720x1280 MIPI-DSI, 2 lanes. Panel picked from the touch controller
   (ls_panel_ws.c). Backlight PWM on G22. Touch INT G23, also the GT911
   address strap. */
#if defined(CONFIG_LS_PANEL_RUNTIME) && CONFIG_LS_PANEL_RUNTIME
#define LS_BOARD_PANEL_RUNTIME   1
#define LS_BOARD_PANEL_M5        1
#endif
#define LS_BOARD_LCD_BL_GPIO     22
#define LS_BOARD_TOUCH_INT_GPIO  23
#define LS_BOARD_DEFAULT_ROTATION 1

/* ES8388 DAC, NS4150B amp on chip 0 P1. No ES7210 driver yet. */
#define LS_BOARD_CODEC_ES8388    1
#define LS_BOARD_CODEC_I2C_BUS   LS_I2C_PRIMARY
#define LS_BOARD_CODEC_I2C_ADDR  0x10
#define LS_BOARD_I2S_MCLK_GPIO   30
#define LS_BOARD_I2S_BCK_GPIO    27
#define LS_BOARD_I2S_WS_GPIO     29
#define LS_BOARD_I2S_DOUT_GPIO   26
#define LS_BOARD_I2S_DIN_GPIO    28
#define LS_BOARD_NO_MIC          1
#define LS_BOARD_PA_EN_GPIO      -1

/* microSD, 4-bit, slot 0. LDO4 at 3.3 V also feeds GPIO39-48 and is held on. */
#define LS_BOARD_SDIO_CLK_GPIO   43
#define LS_BOARD_SDIO_CMD_GPIO   44
#define LS_BOARD_SDIO_D0_GPIO    39
#define LS_BOARD_SDIO_D1_GPIO    40
#define LS_BOARD_SDIO_D2_GPIO    41
#define LS_BOARD_SDIO_D3_GPIO    42
#define LS_BOARD_SDCARD_LDO_CHAN 4

/* ESP32-C6 on SDIO slot 1 (pins in m5_tab5.defaults), reset on G15. */
#define LS_BOARD_C6_EN_GPIO      15
/* The C6 ships with M5Stack's ESP-Hosted build: the bundled image
   replaces any other version (ls_c6_update.c). */
#define LS_BOARD_C6_OTA          1
/* Touch is the only input; the USB-C console carries boot-step marks
   and a heartbeat (main/tab5_diag.c). */
#define LS_BOARD_TOUCH_ONLY      1
#define LS_BOARD_USB_DIAG        1
#define LS_BOARD_C6_VENDOR_FW    1

/* USB-A 5 V is an expander line. */
#define LS_BOARD_VBUS_EN_GPIO    -1

/* Fixed lines no add-on may take: G0/G1, C6 IO2 (14), RS485 (20, 21, 34),
   touch INT (23), USB (24, 25), straps and UART0 (35-38). */
#define LS_BOARD_OWN_GPIOS       0, 1, 14, 20, 21, 23, 24, 25, 34, 35, 36, 37, 38

/* Add-on pins below are defaults; PINS or `pin` change them. */
#define LS_BOARD_PINS_RUNTIME    1

/* GPS on Port C. */
#define LS_BOARD_GPS_UART_NUM    2
#define LS_BOARD_GPS_RX_GPIO     7
#define LS_BOARD_GPS_TX_GPIO     6
#define LS_BOARD_GPS_BAUD        115200

/* LoRa (SX1262 or LR2021) on the M5-Bus SPI pins. */
#define LS_BOARD_SPI_SCLK_GPIO   5
#define LS_BOARD_SPI_MOSI_GPIO   18
#define LS_BOARD_SPI_MISO_GPIO   19
#define LS_BOARD_LORA_CS_GPIO    4
#define LS_BOARD_LORA_BUSY_GPIO  3
#define LS_BOARD_LORA_RST_GPIO   45
#define LS_BOARD_LORA_IRQ_GPIO   16
#define LS_BOARD_LORA_MAY_BE_LR20XX 1
#define LS_BOARD_LR20XX_IRQ_DIO  11
#define LS_BOARD_LR20XX_RFSW_TABLE     { 6, 0x08 }, { 7, 0x00 }, { 8, 0x06 }, { 10, 0x08 }

/* Flipper link on Port B. */
#define LS_BOARD_LINK_RX_GPIO    17
#define LS_BOARD_LINK_TX_GPIO    52

/* Add-on ICM-20948 on Port A. */
#define LS_BOARD_IMU_I2C_ADDR    0x68
#define LS_BOARD_IMU_SDA_GPIO    53
#define LS_BOARD_IMU_SCL_GPIO    54
#define LS_BOARD_IMU_MOUNT_DEG   0

#endif
