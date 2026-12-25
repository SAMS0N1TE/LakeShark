/* SPDX-License-Identifier: GPL-3.0-or-later
 * Waveshare MIPI-DSI panels on the ESP32-P4-NANO's DSI connector, chosen at
 * runtime and drawn by the TUI through the same ls_panel.h framebuffer API as
 * the T-Display-P4's built-in panel (ls_panel.c).
 *
 * Panel facts are from Waveshare-ESP32-components (Apache-2.0): the
 * esp32_p4_nano BSP (2 lanes, DSI PHY on LDO3 at 2.5 V, backlight through the
 * panel's I2C bridge at 0x45, GT911 touch) and the esp_lcd_dsi, jd9365,
 * ili9881c and hx8394 drivers (timings, bridge power-up, controller
 * preambles). The controller tables are generated into ls_panel_ws_tables.h.
 * Waveshare's drivers are not linked: they open I2C with the legacy driver on
 * the codec's pins, and IDF refuses both drivers in one image.
 */
#include <math.h>

#include "ls_panel.h"
#include "ls_panel_ws.h"
#include "ls_board.h"
#include "ls_textpack.h"

#if defined(LS_BOARD_PANEL_RUNTIME)
#include "ls_i2c.h"
#include "ls_touch.h"
#include "ls_nvs_safe.h"
#include "esp_attr.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_ll.h"
#include "nvs.h"
#include "ls_panel_dsi_id.h"
#if defined(LS_BOARD_PANEL_M5)
#include "driver/ledc.h"
#include "ls_board_hw.h"
#include "ls_panel_m5_tables.h"
#elif defined(LS_BOARD_PANEL_WS7B)
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "ls_panel_ws7b_tables.h"
#elif defined(LS_BOARD_PANEL_ST7102)
#include "ls_pio.h"
#include "ls_panel_p4x_tables.h"
#else
#include "ls_panel_ws_tables.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "panel";

#define BRIDGE_ADDR 0x45

/* CTL_MCU: the adapter's MCU sets the panel up itself and no DSI command is
   sent, as the Pi kernel's panel-waveshare-dsi drives these. */
typedef enum { CTL_NONE, CTL_JD9365, CTL_ILI9881C, CTL_HX8394, CTL_ST7701, CTL_ST7123, CTL_MCU, CTL_M5, CTL_EK79007, CTL_ST7102 } ctl_t;
/* A: the TOUCH-A/B adapters (power 0x95, backlight 0x96 or 0x86).
   C: the rev-3-only DSI LCDs (power 0xC0.., backlight 0xAB inverted).
   RPI: panels that copy the official Raspberry Pi 7" display: an ATtiny at
   0x45 (ID 0xDE or 0xC3 in reg 0x80, power 0x85, backlight PWM 0x86) and a
   TC358762 DSI-to-DPI bridge set up over DSI, one lane, RGB888. Register
   facts from the Raspberry Pi kernel's panel-raspberrypi-touchscreen.
   A_VCC: the A adapter's registers with the panel supply switched on first
   (0x94 bits 0-1, the high byte of the Pi kernel waveshare-panel-regulator's
   GPIO word), then IOVCC, AVDD, a reset pulse and the backlight enable in
   0x95, the order panel-waveshare-dsi-v2 asks for them.
   M5: a board's own panel with no adapter and a PWM backlight (the Tab5 and
   the CoreP4X, reset by their expanders; the LCD-7B, reset on a GPIO). */
typedef enum { BRIDGE_A, BRIDGE_C, BRIDGE_RPI, BRIDGE_A_VCC, BRIDGE_M5 } bridge_t;

typedef struct {
    const char *name, *label;
    uint16_t w, h, mbps;
    uint8_t dpi_mhz;
    uint16_t hsync, hbp, hfp, vsync, vbp, vfp;
    ctl_t ctl;
    const uint8_t *table;
    uint16_t table_len;
    bridge_t bridge;
    uint8_t bl_reg;
    ls_panel_ws_touch_map_t touch;
    bool rev3_only;
    uint8_t lanes;                  /* 0: two */
    uint8_t rgb888;                 /* 24-bit pixels on the link */
} ws_panel_t;

#define TBL(t) (t), (uint16_t)sizeof(t)
#define NOTBL NULL, 0
/* Raw-to-native touch maps, from the BSP's touch flags undone through its
   180 degree display rotation. Unchecked on glass: 'panel touch' overrides. */
#define T_ID   { false, false, false }
#define T_180  { false, true,  true  }
#define T_SWX  { true,  true,  false }
#define T_SWY  { true,  false, true  }

#if defined(LS_BOARD_PANEL_M5)
/* Tab5 panels, 720x1280, 2 lanes, timings from M5Tab5-UserDemo. */
static const ws_panel_t CATALOG[] = {
    { "ili9881c", "Tab5 ILI9881C + GT911", 720, 1280, 730, 60, 40, 140, 40,  4, 20,  20, CTL_M5, TBL(M5_ILI9881C), BRIDGE_M5, 0, T_ID, false },
    { "st7123",   "Tab5 ST7123",           720, 1280, 965, 70,  2,  40, 40,  2,  8, 220, CTL_M5, TBL(M5_ST7123),   BRIDGE_M5, 0, T_ID, false },
    /* ST7121: 900 Mbps as M5GFX sets for these units alone; the timings are
       the same as M5GFX's. Touch and display share the chip (TDDI). */
    { "st7121",   "Tab5 ST7121",           720, 1280, 900, 70,  2,  40, 40, 20, 24, 200, CTL_M5, TBL(M5_ST7121),   BRIDGE_M5, 0, T_ID, false },
};
#elif defined(LS_BOARD_PANEL_WS7B)
/* The LCD-7B's built-in panel: 1000 Mbps x2, 52 MHz, timings from
   esp_lcd_ek79007's 60 Hz config. The BSP's touch mirror and its 180 degree
   rotation cancel: raw touch is native. */
static const ws_panel_t CATALOG[] = {
    { "ek79007", "7inch 1024x600 EK79007 + GT911", 1024, 600, 1000, 52, 10, 160, 160, 1, 23, 12, CTL_EK79007, TBL(WS7B_EK79007), BRIDGE_M5, 0, T_ID, false },
};
#elif defined(LS_BOARD_PANEL_ST7102)
/* The CoreP4X's 2.64" panel, 2 lanes, timings from M5GFX. M5GFX drives it
   with MADCTL 3 and turns picture and touch 180 degrees in software; here the
   panel's own scan is used and nothing is turned. */
static const ws_panel_t CATALOG[] = {
    { "st7102", "CoreP4X 2.64in ST7102 + CST3530", 480, 480, 600, 24, 2, 40, 40, 4, 8, 200, CTL_ST7102, TBL(P4X_ST7102), BRIDGE_M5, 0, T_ID, false },
};
#else
static const ws_panel_t CATALOG[] = {
    { "4a", "4-DSI-TOUCH-A", 480, 800, 500, 30, 12, 42, 42, 8, 2, 60, CTL_ST7701, TBL(WS_ST7701_4A), BRIDGE_A, 0x96, T_ID, false },
    { "10.1a", "10.1-DSI-TOUCH-A",   800, 1280, 1500, 80, 20,  20, 40,  4, 10, 30, CTL_JD9365,   TBL(WS_JD9365_101A), BRIDGE_A, 0x96, T_ID,  false },
    { "101m",  "101M-8001280-IPS-CT-K", 800, 1280, 1500, 80, 20, 20, 40, 4, 10, 30, CTL_JD9365,  TBL(WS_JD9365_101A), BRIDGE_A, 0x86, T_ID,  false },
    { "8a",    "8-DSI-TOUCH-A",      800, 1280, 1500, 80, 20,  20, 40,  4, 10, 30, CTL_JD9365,   TBL(WS_JD9365_8A),   BRIDGE_A, 0x96, T_180, false },
    { "7a",    "7-DSI-TOUCH-A",      720, 1280, 1000, 80, 50, 239, 33, 30, 20,  2, CTL_ILI9881C, TBL(WS_ILI9881C_7A), BRIDGE_A, 0x96, T_ID,  false },
    { "5a",    "5-DSI-TOUCH-A",      720, 1280,  700, 58, 20,  20, 40,  4, 10, 24, CTL_HX8394,   TBL(WS_HX8394_5A),   BRIDGE_A, 0x96, T_180, false },
    { "10.1b", "10.1-DSI-TOUCH-B",   720, 1280, 1200, 70, 50,  50, 50,  4, 12, 26, CTL_JD9365,   TBL(WS_JD9365_101B), BRIDGE_A, 0x96, T_ID,  false },
    { "9b",    "9-DSI-TOUCH-B",      720, 1280, 1200, 70, 50,  50, 50,  4, 12, 26, CTL_JD9365,   TBL(WS_JD9365_9B),   BRIDGE_A, 0x96, T_ID,  false },
    { "2.8",   "2.8inch DSI LCD",    480,  640, 1500, 48, 150, 150, 50, 150, 50, 150, CTL_NONE, NOTBL, BRIDGE_C, 0xAB, T_SWX, true },
    { "3.4c",  "3.4inch DSI LCD (C)", 800, 800, 1500, 48,  6,  40, 120,  4, 12, 16, CTL_NONE,   NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "4c",    "4inch DSI LCD (C)",  720,  720, 1500, 48, 200, 32, 120, 16,  4,  8, CTL_NONE,   NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "4",     "4inch DSI LCD",      480,  800, 1500, 48, 100, 150, 150, 100, 20, 20, CTL_NONE, NOTBL, BRIDGE_C, 0xAB, T_SWY, true },
    { "5d",    "5inch DSI LCD (D)",  720, 1280, 1500, 80, 100, 100, 80, 20, 20, 20, CTL_NONE,   NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "6.25",  "6.25inch DSI LCD",   720, 1560, 1500, 48, 50,  50, 50, 20, 20, 20, CTL_NONE,    NOTBL, BRIDGE_C, 0xAB, T_180, true },
    /* Sitronix ST7123 (display and touch in one part; touch at 0x55, not
       driven yet). Timings from Espressif's esp_lcd_st7123 60 Hz config. */
    { "6.25a", "6.25-DSI-TOUCH-A (ST7123)", 720, 1560, 1300, 78, 2, 40, 40, 2, 4, 320, CTL_ST7123, TBL(WS_ST7123_625), BRIDGE_A_VCC, 0x96, T_ID, false },
    /* 6.25inch DSI LCD (B): mode, 2 lanes and RGB888 from the Pi kernel's
       panel-waveshare-dsi (waveshare,6.25inch-b-panel): 83.333 MHz, h 50/50/50,
       v 9/9/9, no DSI commands. */
    { "6.25b", "6.25inch DSI LCD (B)", 720, 1560, 1250, 83, 50, 50, 50, 9, 9, 9, CTL_MCU, NOTBL, BRIDGE_C, 0xAB, T_180, true, 2, 1 },
    { "5c",    "5inch DSI LCD (C)", 1024,  600, 1500, 48, 100, 100, 100, 10, 10, 10, CTL_NONE,  NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "7c",    "7inch DSI LCD (C)", 1024,  600, 1500, 48, 100, 100, 100, 10, 10, 10, CTL_NONE,  NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "7.9",   "7.9inch DSI LCD",    400, 1280, 1200, 48, 30,  40, 40, 10, 20, 20, CTL_NONE,    NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "7e",    "7inch DSI LCD (E)", 1280,  800, 1250, 80, 40, 156, 20, 40, 48, 40, CTL_NONE,    NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "8c",    "8inch DSI LCD (C)", 1280,  800, 1250, 80, 40, 156, 20, 40, 48, 40, CTL_NONE,    NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "10.1c", "10.1inch DSI LCD (C)", 1280, 800, 1250, 80, 40, 156, 20, 40, 48, 40, CTL_NONE,  NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "8.8",   "8.8inch DSI LCD",    480, 1920, 1500, 48, 50,  50, 50, 20, 20, 20, CTL_NONE,    NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "11.9",  "11.9inch DSI LCD",   320, 1480, 1500, 48, 60,  60, 60, 20, 20, 20, CTL_NONE,    NOTBL, BRIDGE_C, 0xAB, T_180, true },
    { "7h",    "7inch DSI LCD (H)", 1280,  720, 1500, 80, 64,  64, 64, 64, 64, 64, CTL_NONE,    NOTBL, BRIDGE_C, 0xAB, T_180, true },
    /* 800x480 at 25.98 MHz (htotal 849, vtotal 510): the official display's
       mode. The lane rate is a starting point; 'panel mbps' tunes it. */
    { "4.3",   "4.3inch DSI LCD (Pi 7in protocol)", 800, 480, 650, 26, 2, 46, 1, 2, 21, 7, CTL_NONE, NOTBL, BRIDGE_RPI, 0x86, T_ID, false, 1 },
};
#endif
#define N_PANELS (sizeof(CATALOG) / sizeof(CATALOG[0]))

/* No glass at all: only a cell grid, so the TUI runs and its only
   screen is a terminal on another machine (ls_rterm: 'term serial', 'term
   net on'). Its size is the grid's: 'panel term <cols>x<rows>' saves one, in
   cells; term size can also choose the font's device pixel metrics. */
#define TERM_CW    10
#define TERM_CH    17
#define TERM_COLS  118
#define TERM_ROWS  28
#define TERM_COLS_MAX 384          /* 'panel term' and 'term size' stop here */
#define TERM_ROWS_MAX 112
/* Portrait is its own size, not the landscape one on its side: turned, a
   wide grid came out as a tall one no screen was laid out for. 510x1200 is
   the portrait the UI was drawn for (the T-Display's 52x70, near enough). */
#define TERM_PORTRAIT_W 510
#define TERM_PORTRAIT_H 1200
static ws_panel_t VIRTUAL = { .name = "term", .label = "no display: remote terminal only",
                              .w = TERM_COLS * TERM_CW, .h = TERM_ROWS * TERM_CH, .touch = T_ID };
static uint16_t s_term_land_w = TERM_COLS * TERM_CW, s_term_land_h = TERM_ROWS * TERM_CH;
/* The terminal-only view as one word, w << 16 | h: the UI task turns it while
   console commands read it, and two separate halves could pair a portrait
   width with a landscape height. */
static uint32_t s_term_wh;
static portMUX_TYPE s_term_mux = portMUX_INITIALIZER_UNLOCKED;
static int s_term_cols = TERM_COLS, s_term_rows = TERM_ROWS;
static int s_term_cw = TERM_CW, s_term_ch = TERM_CH;

static const ws_panel_t *find_panel(const char *name)
{
    for (size_t i = 0; name && i < N_PANELS; i++)
        if (!strcasecmp(name, CATALOG[i].name)) return &CATALOG[i];
    if (name && !strcasecmp(name, VIRTUAL.name)) return &VIRTUAL;
    return NULL;
}

/* ------------------------------------------------------------- settings -- */

#define NVS_NS     "ls_panel"
#define TMAP_SET   0x80

typedef struct {
    bool write;
    char model[12];
    uint8_t tmap;       /* TMAP_SET | swap | mirror x << 1 | mirror y << 2 */
    uint16_t mbps;      /* lane rate override, 0 = the panel's own */
    uint16_t tcols; uint8_t trows; /* the terminal-only grid, 0 = TERM_COLS x TERM_ROWS */
    uint32_t wb;        /* white balance r << 16 | g << 8 | b in percent, 0 = off */
#if defined(LS_BOARD_PANEL_ST7102)
    uint8_t madctl;     /* 0x80 | scan order (0-3), 0 = the panel's own */
#endif
} saved_t;

/* Read by the UI on every cell colour; one word so a change is never half seen. */
static volatile uint32_t s_wb;
uint32_t ls_panel_white_balance(void) { return s_wb; }
void ls_tui_invalidate(void) __attribute__((weak));

static esp_err_t saved_job(void *ctx)
{
    saved_t *s = ctx;
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, s->write ? NVS_READWRITE : NVS_READONLY, &h);
    if (e != ESP_OK) return e;
    if (s->write) {
        e = s->model[0] ? nvs_set_str(h, "model", s->model) : nvs_erase_key(h, "model");
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        if (e == ESP_OK) e = s->tmap ? nvs_set_u8(h, "tmap", s->tmap) : nvs_erase_key(h, "tmap");
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        if (e == ESP_OK) e = s->mbps ? nvs_set_u16(h, "mbps", s->mbps) : nvs_erase_key(h, "mbps");
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        if (e == ESP_OK) e = s->tcols ? nvs_set_u16(h, "tcols", s->tcols) : nvs_erase_key(h, "tcols");
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        if (e == ESP_OK) e = s->trows ? nvs_set_u8(h, "trows", s->trows) : nvs_erase_key(h, "trows");
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        if (e == ESP_OK) e = s->wb ? nvs_set_u32(h, "wb", s->wb) : nvs_erase_key(h, "wb");
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
#if defined(LS_BOARD_PANEL_ST7102)
        if (e == ESP_OK) e = s->madctl ? nvs_set_u8(h, "madctl", s->madctl) : nvs_erase_key(h, "madctl");
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
#endif
        if (e == ESP_OK) e = nvs_commit(h);
    } else {
        size_t n = sizeof(s->model);
        if (nvs_get_str(h, "model", s->model, &n) != ESP_OK) s->model[0] = 0;
        if (nvs_get_u8(h, "tmap", &s->tmap) != ESP_OK) s->tmap = 0;
        if (nvs_get_u16(h, "mbps", &s->mbps) != ESP_OK) s->mbps = 0;
        if (nvs_get_u16(h, "tcols", &s->tcols) != ESP_OK) {
            uint8_t old = 0; /* migrate the original one-byte value */
            nvs_get_u8(h, "tcols", &old); s->tcols = old;
        }
        if (s->tcols > TERM_COLS_MAX) s->tcols = 0;
        if (nvs_get_u8(h, "trows", &s->trows) != ESP_OK || s->trows > TERM_ROWS_MAX) s->trows = 0;
        if (nvs_get_u32(h, "wb", &s->wb) != ESP_OK) s->wb = 0;
#if defined(LS_BOARD_PANEL_ST7102)
        if (nvs_get_u8(h, "madctl", &s->madctl) != ESP_OK) s->madctl = 0;
#endif
    }
    nvs_close(h);
    return e;
}

static void saved_read(saved_t *s)
{
    memset(s, 0, sizeof(*s));
    if (ls_nvs_run(saved_job, s, 0) != ESP_OK) { s->model[0] = 0; s->tmap = 0; }
}

static esp_err_t saved_write(saved_t *s)
{
    s->write = true;
    return ls_nvs_run(saved_job, s, 0);
}

/* --------------------------------------------------------------- bridge -- */

static i2c_master_dev_handle_t s_bridge;

static esp_err_t bridge_open(void)
{
    if (s_bridge) return ESP_OK;
    esp_err_t e = ls_i2c_probe(LS_I2C_PRIMARY, BRIDGE_ADDR, 30);
    if (e != ESP_OK) return e;
    return ls_i2c_device(LS_I2C_PRIMARY, BRIDGE_ADDR, 100000, &s_bridge);
}

static esp_err_t bridge_write(uint8_t reg, uint8_t value)
{
    const uint8_t b[2] = { reg, value };
    return i2c_master_transmit(s_bridge, b, sizeof(b), 50);
}

static esp_err_t bridge_read(uint8_t reg, uint8_t *value);

/* The adapter's power-up, as each Waveshare driver sends it before any DSI
   traffic, then the second they wait for the panel to come up. */
static esp_err_t bridge_power_up(const ws_panel_t *p)
{
    static const uint8_t A[][2] = { {0x95, 0x11}, {0x95, 0x17}, {0x96, 0x00}, {0x96, 0xFF} };
    static const uint8_t C[][2] = { {0xC0, 0x01}, {0xC2, 0x01}, {0xAC, 0x01},
                                    {0xAB, 0x00}, {0xAA, 0x01}, {0xAD, 0x01} };
    if (p->bridge == BRIDGE_A_VCC) {
        /* {register, value, ms after}: 0x94 is rewritten with each 0x95 step,
           as the regulator driver writes its whole GPIO word every time. */
        static const uint8_t V[][3] = {
            {0x94, 0x03, 0}, {0x95, 0x00, 20},              /* panel VCC */
            {0x94, 0x03, 0}, {0x95, 0x10, 20},              /* IOVCC */
            {0x94, 0x03, 0}, {0x95, 0x11, 60},              /* AVDD, reset held */
            {0x94, 0x03, 0}, {0x95, 0x13, 120},             /* reset released */
            {0x94, 0x03, 0}, {0x95, 0x17, 0},               /* backlight enable */
            {0x96, 0x00, 0}, {0x96, 0xFF, 0},
        };
        for (size_t i = 0; i < sizeof(V) / sizeof(V[0]); i++) {
            esp_err_t e = bridge_write(V[i][0], V[i][1]);
            if (e != ESP_OK) return e;
            if (V[i][2]) vTaskDelay(pdMS_TO_TICKS(V[i][2]));
        }
        uint8_t id = 0, size = 0, ver = 0;
        if (bridge_read(0x98, &id) == ESP_OK && bridge_read(0x97, &size) == ESP_OK &&
            bridge_read(0x99, &ver) == ESP_OK)
            ESP_LOGI(TAG, "0x45 adapter: hw id 0x%02X, size %u, mcu version 0x%02X", id, size, ver);
        return ESP_OK;
    }
    const uint8_t (*seq)[2] = p->bridge == BRIDGE_A ? A : C;
    const size_t n = p->bridge == BRIDGE_A ? sizeof(A) / sizeof(A[0]) : sizeof(C) / sizeof(C[0]);
    for (size_t i = 0; i < n; i++) {
        esp_err_t e = bridge_write(seq[i][0], seq[i][1]);
        if (e != ESP_OK) return e;
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
    return ESP_OK;
}

static esp_err_t bridge_read(uint8_t reg, uint8_t *value)
{
    return i2c_master_transmit_receive(s_bridge, &reg, 1, value, 1, 50);
}

/* Official-display ATtiny: check the ID, power the bridge, wait for it. */
static esp_err_t rpi_power_up(void)
{
    uint8_t id = 0;
    esp_err_t e = bridge_read(0x80, &id);
    if (e != ESP_OK) return e;
    if (id != 0xDE && id != 0xC3) {
        ESP_LOGE(TAG, "0x45 ID 0x%02X is not a Pi 7in display controller (0xDE or 0xC3)", id);
        return ESP_ERR_NOT_FOUND;
    }
    if ((e = bridge_write(0x85, 0)) != ESP_OK) return e;   /* off first, as the Pi does */
    vTaskDelay(pdMS_TO_TICKS(30));
    if ((e = bridge_write(0x86, 0)) != ESP_OK) return e;
    if (id == 0xDE) {
        /* first firmware: one power register, then wait for the bridge */
        vTaskDelay(pdMS_TO_TICKS(95));
        if ((e = bridge_write(0x85, 1)) != ESP_OK) return e;
        vTaskDelay(pdMS_TO_TICKS(25));
        uint8_t portb = 0;
        for (int i = 0; i < 100 && !(portb & 1); i++) {
            if (bridge_read(0x82, &portb) != ESP_OK) portb = 0;
            if (!(portb & 1)) vTaskDelay(pdMS_TO_TICKS(1));
        }
        ESP_LOGI(TAG, "Pi display controller ID 0x%02X, power %s", id, (portb & 1) ? "up" : "not confirmed");
        return ESP_OK;
    }
    /* 0xC3 firmware, as the Pi kernel's attiny regulator drives it: ports
       instead of the power register. PORTA bit 2 orientation, PORTB bit 7
       LCD main power, PORTC bit 0 backlight LED enable, then PORTC bits 1-3
       release the touch, LCD and bridge resets; one bridge register (0x047C)
       is cleared through the controller's own write path. */
    static const uint8_t SEQ[][2] = {
        { 0x83, 0x00 }, { 0x81, 0x04 }, { 0x82, 0x80 }, { 0x83, 0x01 },
    };
    for (size_t i = 0; i < sizeof(SEQ) / sizeof(SEQ[0]); i++) {
        if ((e = bridge_write(SEQ[i][0], SEQ[i][1])) != ESP_OK) return e;
        vTaskDelay(pdMS_TO_TICKS(i == 3 ? 80 : 10));
    }
    if ((e = bridge_write(0x83, 0x0F)) != ESP_OK) return e;   /* LED on, resets released */
    vTaskDelay(pdMS_TO_TICKS(10));
    static const uint8_t BRIDGE_REG[][2] = { { 0x8D, 0x04 }, { 0x8C, 0x7C }, { 0x90, 0x00 }, { 0x91, 0x00 } };
    for (size_t i = 0; i < sizeof(BRIDGE_REG) / sizeof(BRIDGE_REG[0]); i++) {
        if ((e = bridge_write(BRIDGE_REG[i][0], BRIDGE_REG[i][1])) != ESP_OK) return e;
        vTaskDelay(pdMS_TO_TICKS(8));
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_LOGI(TAG, "Pi display controller ID 0x%02X: ports set, backlight enabled, resets released", id);
    return ESP_OK;
}

/* A DSI generic long write (0x29), sent in LP mode through the host's generic
   FIFO: the TC358762 takes its registers this way, not as DCS writes. */
static esp_err_t dsi_generic_write(const uint8_t *p, size_t n)
{
    dsi_host_dev_t *host = MIPI_DSI_LL_GET_HOST(0);
    const int64_t deadline = esp_timer_get_time() + 50000;
    mipi_dsi_host_ll_set_gen_long_wr_speed_mode(host, MIPI_DSI_LL_TRANS_SPEED_LP);
    for (size_t i = 0; i < n; i += 4) {
        uint32_t w = 0;
        memcpy(&w, p + i, n - i < 4 ? n - i : 4);
        while (mipi_dsi_host_ll_gen_is_write_fifo_full(host))
            if (!ls_panel_id_wait(deadline)) return ESP_ERR_TIMEOUT;
        mipi_dsi_host_ll_gen_write_payload_fifo(host, w);
    }
    while (mipi_dsi_host_ll_gen_is_cmd_fifo_full(host))
        if (!ls_panel_id_wait(deadline)) return ESP_ERR_TIMEOUT;
    mipi_dsi_host_ll_gen_set_packet_header(host, 0, MIPI_DSI_DT_GENERIC_LONG_WRITE,
                                           (uint8_t)(n >> 8), (uint8_t)n);
    while (!mipi_dsi_host_ll_gen_is_cmd_fifo_empty(host))
        if (!ls_panel_id_wait(deadline)) return ESP_ERR_TIMEOUT;
    return ESP_OK;
}

static esp_err_t tc358762_write(uint16_t reg, uint32_t value)
{
    const uint8_t b[6] = { reg & 0xFF, reg >> 8, value & 0xFF, (value >> 8) & 0xFF,
                           (value >> 16) & 0xFF, value >> 24 };
    return dsi_generic_write(b, sizeof(b));
}

/* The bridge set-up the Pi sends: one lane, then PPI and DSI started. */
static esp_err_t tc358762_init(void)
{
    static const struct { uint16_t reg; uint32_t value; } SETUP[] = {
        { 0x0210, 0x03 },        /* DSI_LANEENABLE: clock + D0 */
        { 0x0164, 0x05 },        /* PPI_D0S_CLRSIPOCOUNT */
        { 0x0168, 0x05 },        /* PPI_D1S_CLRSIPOCOUNT */
        { 0x0144, 0x00 },        /* PPI_D0S_ATMR */
        { 0x0148, 0x00 },        /* PPI_D1S_ATMR */
        { 0x0114, 0x03 },        /* PPI_LPTXTIMECNT */
        { 0x0450, 0x00 },        /* SPICMR */
        { 0x0420, 0x00100150 },  /* LCDCTRL */
        { 0x0464, 0x040F },      /* SYSCTRL */
    };
    esp_err_t e;
    for (size_t i = 0; i < sizeof(SETUP) / sizeof(SETUP[0]); i++)
        if ((e = tc358762_write(SETUP[i].reg, SETUP[i].value)) != ESP_OK) return e;
    vTaskDelay(pdMS_TO_TICKS(100));
    if ((e = tc358762_write(0x0104, 0x01)) != ESP_OK) return e;   /* PPI_STARTPPI */
    if ((e = tc358762_write(0x0204, 0x01)) != ESP_OK) return e;   /* DSI_STARTDSI */
    vTaskDelay(pdMS_TO_TICKS(100));
    return ESP_OK;
}

#if defined(LS_BOARD_PANEL_M5) || defined(LS_BOARD_PANEL_WS7B)
#ifndef LS_BOARD_LCD_BL_INVERT
#define LS_BOARD_LCD_BL_INVERT 0
#endif
/* LEDC on the backlight pin, above hearing (M5GFX runs it at 44.1 kHz). */
static esp_err_t m5_backlight(unsigned percent)
{
    static bool ready;
    esp_err_t e;
    if (!ready) {
        const ledc_timer_config_t t = {
            .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
            .timer_num = LEDC_TIMER_2, .freq_hz = 25000, .clk_cfg = LEDC_AUTO_CLK,
        };
        if ((e = ledc_timer_config(&t)) != ESP_OK) return e;
        const ledc_channel_config_t c = {
            .gpio_num = LS_BOARD_LCD_BL_GPIO, .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = LEDC_CHANNEL_2, .timer_sel = LEDC_TIMER_2, .duty = 0,
            .flags.output_invert = LS_BOARD_LCD_BL_INVERT,
        };
        if ((e = ledc_channel_config(&c)) != ESP_OK) return e;
        ready = true;
    }
    const uint32_t duty = (uint32_t)(percent > 100 ? 100 : percent) * 1023u / 100u;
    if ((e = ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2, duty)) != ESP_OK) return e;
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2);
}
#elif defined(LS_BOARD_PANEL_ST7102)
/* The expander's own PWM, at the 1 kHz M5GFX uses. */
static esp_err_t m5_backlight(unsigned percent)
{
    return ls_pio_pwm(LS_BOARD_PIO_LCD_BL, 1000, (percent > 100 ? 100 : percent) * 10);
}
#endif

static esp_err_t bridge_brightness(const ws_panel_t *p, unsigned percent)
{
#if defined(LS_BOARD_PANEL_M5) || defined(LS_BOARD_PANEL_WS7B) || defined(LS_BOARD_PANEL_ST7102)
    if (p->bridge == BRIDGE_M5) return m5_backlight(percent);
#endif
    if (!s_bridge) return ESP_ERR_INVALID_STATE;
    const uint8_t v = (uint8_t)((percent * 255 + 50) / 100);
    if (p->bridge != BRIDGE_C) return bridge_write(p->bl_reg, v);
    /* C adapters take the level (inverted) and then 0xAA = 1 to apply it,
       as the Pi kernel's panel-waveshare-dsi writes them every time. */
    esp_err_t e = bridge_write(p->bl_reg, (uint8_t)(0xFF - v));
    return e == ESP_OK ? bridge_write(0xAA, 0x01) : e;
}

/* ---------------------------------------------------------------- panel -- */

static const ws_panel_t *s_model;
static esp_lcd_dsi_bus_handle_t s_bus;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static esp_ldo_channel_handle_t s_ldo;
static uint16_t *s_frames[2];
static const unsigned s_back = 1;
static uint32_t s_refresh_count, s_last_refresh_us, s_max_gap_us, s_late_frames;
static uint32_t s_frame_us;
static ls_panel_ws_touch_map_t s_tmap;
static bool s_tried;
static esp_err_t s_result = ESP_ERR_NOT_FOUND;

static bool IRAM_ATTR refresh_done(esp_lcd_panel_handle_t panel,
    esp_lcd_dpi_panel_event_data_t *event, void *ctx)
{
    (void)panel; (void)event; (void)ctx;
    const uint32_t now = (uint32_t)esp_timer_get_time(), previous = s_last_refresh_us;
    s_last_refresh_us = now;
    if (previous) {
        const uint32_t gap = now - previous;
        if (gap > __atomic_load_n(&s_max_gap_us, __ATOMIC_RELAXED))
            __atomic_store_n(&s_max_gap_us, gap, __ATOMIC_RELAXED);
        if (gap > s_frame_us * 3 / 2) __atomic_add_fetch(&s_late_frames, 1, __ATOMIC_RELAXED);
    }
    __atomic_add_fetch(&s_refresh_count, 1, __ATOMIC_RELEASE);
    return false;
}

/* IDF waits on a full command FIFO with no time limit: a panel that never
   lets the link drain froze the boot (11-29). Wait here with a limit first,
   so a wrong panel choice ends in the terminal fallback instead. */
static esp_err_t tx(uint8_t cmd, const uint8_t *data, size_t n)
{
    dsi_host_dev_t *host = MIPI_DSI_LL_GET_HOST(0);
    const int64_t deadline = esp_timer_get_time() + 200000;
    while (mipi_dsi_host_ll_gen_is_cmd_fifo_full(host) || (n && mipi_dsi_host_ll_gen_is_write_fifo_full(host))) {
        if (esp_timer_get_time() > deadline) {
            ESP_LOGE(TAG, "DSI command 0x%02X: the link does not drain (wrong panel?)", cmd);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
    return esp_lcd_panel_io_tx_param(s_io, cmd, data, n);
}

static esp_err_t send_table(const uint8_t *t, size_t len)
{
    for (size_t i = 0; i + 3 <= len; ) {
        const uint8_t cmd = t[i], n = t[i + 1], delay = t[i + 2];
        if (i + 3 + n > len) return ESP_ERR_INVALID_SIZE;
        esp_err_t e = tx(cmd, n ? &t[i + 3] : NULL, n);
        if (e != ESP_OK) return e;
        if (delay) vTaskDelay(pdMS_TO_TICKS(delay));
        i += 3 + n;
    }
    return ESP_OK;
}

/* Logged, never required: a panel that does not answer a read still runs. */
static void log_ids(const char *what, uint8_t a, uint8_t b, uint8_t c)
{
    uint8_t x = 0, y = 0, z = 0;
    const bool ok = ls_panel_read_dcs(a, &x) && ls_panel_read_dcs(b, &y) && ls_panel_read_dcs(c, &z);
    if (ok) ESP_LOGI(TAG, "%s ID %02X %02X %02X", what, x, y, z);
    else ESP_LOGW(TAG, "%s ID read got no answer", what);
}

/* Each controller's own preamble ahead of its table, as Waveshare's driver
   sends it: 2 lanes, RGB565, no mirroring. */
static esp_err_t controller_init(const ws_panel_t *p)
{
    static const uint8_t madctl = 0x00, colmod = 0x55;
    esp_err_t e;
    if (p->ctl == CTL_MCU) return ESP_OK;                    /* the MCU did it */
    if (p->ctl == CTL_ST7102) {                              /* st7102_start does the rest */
        e = tx(0x01, NULL, 0);
        vTaskDelay(pdMS_TO_TICKS(120));
        return e;
    }
    if (p->ctl == CTL_M5) {
        /* Vendor list, then RGB order and 16-bit pixels. */
        if ((e = send_table(p->table, p->table_len)) != ESP_OK) return e;
        if ((e = tx(0x36, &madctl, 1)) != ESP_OK) return e;
        return tx(0x3A, &colmod, 1);
    }
    e = tx(0x01, NULL, 0);                                   /* software reset */
    if (e != ESP_OK) return e;
    vTaskDelay(pdMS_TO_TICKS(p->ctl == CTL_NONE || p->ctl == CTL_ST7123 || p->ctl == CTL_EK79007 ? 120 : 20));
    switch (p->ctl) {
    case CTL_ILI9881C: {
        static const uint8_t page1[] = { 0x98, 0x81, 0x01 }, page0[] = { 0x98, 0x81, 0x00 };
        static const uint8_t lanes = 0x03;                   /* PAD_CONTROL: 2 lanes */
        if ((e = tx(0xFF, page1, 3)) != ESP_OK) return e;
        log_ids("ILI9881C", 0x00, 0x01, 0x02);
        if ((e = tx(0xB7, &lanes, 1)) != ESP_OK) return e;
        if ((e = tx(0xFF, page0, 3)) != ESP_OK) return e;
        if ((e = tx(0x11, NULL, 0)) != ESP_OK) return e;
        vTaskDelay(pdMS_TO_TICKS(120));
        if ((e = tx(0x36, &madctl, 1)) != ESP_OK) return e;
        if ((e = tx(0x3A, &colmod, 1)) != ESP_OK) return e;
        break;
    }
    case CTL_JD9365: {
        static const uint8_t user_page = 0x00, lanes = 0x01;  /* DSI_INT0: 2 lanes */
        log_ids("JD9365", 0xDA, 0xDB, 0xDC);
        if ((e = tx(0xE0, &user_page, 1)) != ESP_OK) return e;
        if ((e = tx(0x36, &madctl, 1)) != ESP_OK) return e;
        if ((e = tx(0x3A, &colmod, 1)) != ESP_OK) return e;
        if ((e = tx(0x80, &lanes, 1)) != ESP_OK) return e;
        break;
    }
    case CTL_HX8394: {
        static const uint8_t lanes = 0x61;                   /* 0xBA: 2 lanes */
        if ((e = tx(0x11, NULL, 0)) != ESP_OK) return e;
        vTaskDelay(pdMS_TO_TICKS(120));
        if ((e = tx(0x36, &madctl, 1)) != ESP_OK) return e;
        if ((e = tx(0x3A, &colmod, 1)) != ESP_OK) return e;
        if ((e = tx(0xBA, &lanes, 1)) != ESP_OK) return e;
        break;
    }
    case CTL_ST7701: {
        /* ST7701 user page, RGB order and 16-bit pixels before vendor table. */
        static const uint8_t page[] = {0x77, 0x01, 0x00, 0x00, 0x00};
        if ((e = tx(0xFF, page, sizeof(page))) != ESP_OK) return e;
        if ((e = tx(0x36, &madctl, 1)) != ESP_OK) return e;
        if ((e = tx(0x3A, &colmod, 1)) != ESP_OK) return e;
        break;
    }
    case CTL_MCU:
    case CTL_ST7102:
        return ESP_OK;
    case CTL_M5:
    case CTL_EK79007:              /* its table selects 2 lanes first; no COLMOD, as its driver */
    case CTL_ST7123:
        /* No preamble: the table unlocks the vendor pages (0x60 71 23 ..),
           locks them again and ends with sleep out and display on. The DSI
           packet type carries the pixel format, as Espressif's driver relies on. */
        break;
    case CTL_NONE: {
        /* The bridge has set the panel up; it only needs waking. */
        if ((e = tx(0x36, &madctl, 1)) != ESP_OK) return e;
        static const uint8_t wake[] = { 0x11, 0, 120, 0x29, 0, 20 };
        return send_table(wake, sizeof(wake));
    }
    }
    return send_table(p->table, p->table_len);
}

#if defined(LS_BOARD_PANEL_ST7102)
static uint8_t s_madctl;
/* The ST7102 takes its table with the video stream already running (M5GFX). */
static esp_err_t st7102_start(const ws_panel_t *p, uint8_t madctl)
{
    static const uint8_t colmod = 0x55, te_off = 0x00;
    esp_err_t e = send_table(p->table, p->table_len);
    if (e == ESP_OK) e = tx(0x3A, &colmod, 1);
    if (e == ESP_OK) e = tx(0x36, &madctl, 1);
    if (e == ESP_OK) e = tx(0x29, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    if (e == ESP_OK) e = tx(0x35, &te_off, 1);
    s_madctl = madctl;
    return e;
}
#endif

static void release_all(void)
{
    if (s_panel) { esp_lcd_panel_del(s_panel); s_panel = NULL; }
    if (s_io) { esp_lcd_panel_io_del(s_io); s_io = NULL; }
    if (s_bus) { esp_lcd_del_dsi_bus(s_bus); s_bus = NULL; }
    if (s_ldo) { esp_ldo_release_channel(s_ldo); s_ldo = NULL; }
}

#if defined(LS_BOARD_PANEL_ST7102)
/* The scan order turns the picture, not the touch: its map follows, unless
   one was saved. */
static ls_panel_ws_touch_map_t st7102_touch(uint8_t madctl)
{
    return (ls_panel_ws_touch_map_t){ false, madctl >> 1 & 1, madctl & 1 };
}
#endif

static esp_err_t bring_up(const ws_panel_t *p, unsigned mbps, uint8_t madctl)
{
    (void)madctl;
    const bool rpi = p->bridge == BRIDGE_RPI;
    const unsigned lanes = p->lanes ? p->lanes : 2;
    if (!mbps) mbps = p->mbps;
    esp_err_t err;
#define TRY(call) do { err = (call); if (err != ESP_OK) { ESP_LOGE(TAG, "%s: %s failed: %s", p->name, #call, esp_err_to_name(err)); goto fail; } } while (0)
    const bool m5 = p->bridge == BRIDGE_M5;
    if (!m5 && bridge_open() != ESP_OK) {
        ESP_LOGW(TAG, "%s saved, but nothing answers at 0x%02X: no panel on the DSI connector",
                 p->name, BRIDGE_ADDR);
        return ESP_ERR_NOT_FOUND;
    }
#if CONFIG_ESP32P4_REV_MIN_FULL < 300
    if (p->rev3_only) {
        ESP_LOGE(TAG, "%s needs ESP32-P4 rev 3 or later (Waveshare)", p->name);
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif
    if (m5) TRY(bridge_brightness(p, 0));                    /* PWM up, dark */
#if defined(LS_BOARD_PANEL_WS7B) && defined(LS_BOARD_LCD_RST_GPIO)
    if (m5) {
        /* Held in reset by its pull-down until driven: low 10 ms, high,
           then 120 ms before the first command. */
        const gpio_config_t rst = { .pin_bit_mask = 1ULL << LS_BOARD_LCD_RST_GPIO, .mode = GPIO_MODE_OUTPUT };
        TRY(gpio_config(&rst));
        gpio_set_level((gpio_num_t)LS_BOARD_LCD_RST_GPIO, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level((gpio_num_t)LS_BOARD_LCD_RST_GPIO, 1);
        vTaskDelay(pdMS_TO_TICKS(120));
    }
#endif                                                       /* the others: ls_board_hw.c did it */
    else if (rpi) TRY(rpi_power_up());
    else TRY(bridge_power_up(p));
    esp_ldo_channel_config_t ldo = { .chan_id = 3, .voltage_mv = 2500 };
    TRY(esp_ldo_acquire_channel(&ldo, &s_ldo));
    esp_lcd_dsi_bus_config_t bus = {
        .bus_id = 0, .num_data_lanes = lanes,
        .phy_clk_src = 0,                 /* 0: IDF picks the source this chip revision has */
        .lane_bit_rate_mbps = mbps,
    };
    TRY(esp_lcd_new_dsi_bus(&bus, &s_bus));
    esp_lcd_dbi_io_config_t io = { .virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8 };
    TRY(esp_lcd_new_panel_io_dbi(s_bus, &io, &s_io));
    if (rpi) TRY(tc358762_init());
    else TRY(controller_init(p));
    esp_lcd_dpi_panel_config_t dpi = {
        .dpi_clk_src = 0,
        .dpi_clock_freq_mhz = p->dpi_mhz,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        /* the TC358762 takes 24-bit pixels; the DSI bridge widens them */
        .out_color_format = (rpi || p->rgb888) ? LCD_COLOR_FMT_RGB888 : LCD_COLOR_FMT_RGB565,
        .num_fbs = 2,
        .video_timing = {
            .h_size = p->w, .v_size = p->h,
            .hsync_pulse_width = p->hsync, .hsync_back_porch = p->hbp, .hsync_front_porch = p->hfp,
            .vsync_pulse_width = p->vsync, .vsync_back_porch = p->vbp, .vsync_front_porch = p->vfp,
        },
    };
    TRY(esp_lcd_new_panel_dpi(s_bus, &dpi, &s_panel));
    TRY(esp_lcd_panel_init(s_panel));
#if defined(LS_BOARD_PANEL_ST7102)
    TRY(st7102_start(p, madctl));
#endif
    s_frame_us = (uint32_t)((uint64_t)(p->w + p->hsync + p->hbp + p->hfp) *
                            (p->h + p->vsync + p->vbp + p->vfp) / p->dpi_mhz);
    /* Dark until the TUI's first frame is up and it sets a level. */
    (void)bridge_brightness(p, 0);
    if (rpi) (void)bridge_write(0x81, 0x04);                 /* PORTA: default orientation */
    ESP_LOGI(TAG, "%s (%s %s) %ux%u scanning, %u Mbps x%u, %u MHz",
             p->name, (m5 && p->ctl != CTL_EK79007) ? "M5Stack" : "Waveshare", p->label, p->w, p->h, mbps, lanes, p->dpi_mhz);
    return ESP_OK;
fail:
    release_all();
    return err;
#undef TRY
}

esp_err_t ls_panel_test_start(void)
{
    /* The saved choice is read at the UI's start, after settings are up. */
    return ESP_OK;
}

/* Preserve the requested shape while staying inside the pixel allocation.
   This also bounds a saved grid before the preferred font has been loaded. */
static void term_fit_pixels(int *cols, int *rows, int cw, int ch)
{
    const int c = *cols, r = *rows;
    while ((size_t)*cols * *rows * cw * ch > LS_TERM_PIXEL_MAX) {
        if (*cols * r > *rows * c) --*cols;
        else --*rows;
    }
}

static esp_err_t virtual_up(void)
{
    saved_t sv;
    saved_read(&sv);
    int cols = sv.tcols ? sv.tcols : TERM_COLS, rows = sv.trows ? sv.trows : TERM_ROWS;
    s_term_cols = cols; s_term_rows = rows;
    term_fit_pixels(&cols, &rows, TERM_CW, TERM_CH);
    s_term_land_w = VIRTUAL.w = (uint16_t)(cols * TERM_CW);
    s_term_land_h = VIRTUAL.h = (uint16_t)(rows * TERM_CH);
    __atomic_store_n(&s_term_wh, (uint32_t)VIRTUAL.w << 16 | VIRTUAL.h, __ATOMIC_RELEASE);
    /* Cells are the screen. A PNG request lends its exact-size destination
       to the UI for one paint; there is no persistent virtual pixel buffer. */
    s_model = &VIRTUAL;
    s_tmap = VIRTUAL.touch;
    ESP_LOGI(TAG, "no display: the screen is served to a terminal ('term serial', 'term net on')");
    return s_result = ESP_OK;
}

#if defined(LS_BOARD_PANEL_M5)
/* Panel from the touch chip: ST at 0x55 (fw 1 ST7121, 3 ST7123), GT911
   ILI9881C, nothing ILI9881C. */
static const ws_panel_t *m5_detect(void)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        for (int i = 0; i < 30; i++) {
            uint8_t fw = 0, addr = 0;
            char id[5] = {0};
            uint16_t xr = 0, yr = 0;
            if (ls_touch_st71xx_fw(&fw) == ESP_OK) {
                ESP_LOGI(TAG, "Tab5: ST touch firmware %u: %s panel", fw, fw == 1 ? "ST7121" : "ST7123");
                return find_panel(fw == 1 ? "st7121" : "st7123");
            }
            if (ls_touch_gt911_info(&addr, id, &xr, &yr) == ESP_OK) {
                ESP_LOGI(TAG, "Tab5: GT%s touch at 0x%02X: ILI9881C panel", id, addr);
                return find_panel("ili9881c");
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (attempt == 0) {
            ESP_LOGW(TAG, "Tab5: no touch controller answered; resetting it once");
            (void)ls_board_hw_touch_reset();
        }
    }
    ESP_LOGW(TAG, "Tab5: still no touch answer; trying the ILI9881C. 'panel set st7123' or 'st7121' if the glass stays dark");
    return find_panel("ili9881c");
}
#endif

esp_err_t ls_panel_start(void)
{
    if (s_frames[s_back]) return ESP_OK;
    if (s_tried) return s_result;
    s_tried = true;
    saved_t sv;
    saved_read(&sv);
    s_wb = sv.wb;
    const ws_panel_t *p = find_panel(sv.model);
    bool detected = false;
    if (!strcmp(sv.model, "none")) return s_result = ESP_ERR_NOT_FOUND;
    if (p == &VIRTUAL) return virtual_up();
#if defined(LS_BOARD_PANEL_M5)
    if (!p) p = m5_detect();          /* every boot unless one is saved: never stored */
#elif defined(LS_BOARD_PANEL_WS7B)
    if (!p) p = find_panel("ek79007");  /* the board's own glass */
#elif defined(LS_BOARD_PANEL_ST7102)
    if (!p) p = find_panel("st7102");
#endif
    if (!p) {
        ESP_LOGI(TAG, "no saved panel: scanning adapter and GT911");
        if (bridge_open() == ESP_OK) {
            /* TOUCH-A power is needed before the touch controller answers. */
            const ws_panel_t *candidate = find_panel("4a");
            uint8_t addr = 0;
            char id[5] = {0};
            uint16_t xr = 0, yr = 0;
            if (bridge_power_up(candidate) == ESP_OK &&
                ls_touch_gt911_info(&addr, id, &xr, &yr) == ESP_OK) {
                ESP_LOGI(TAG, "scan: GT%s range %ux%u", id, xr, yr);
                /* This experimental release targets 4-DSI-TOUCH-A. Other
                   equal-size panels cannot be distinguished by GT911 alone. */
                if ((xr == 480 && yr == 800) || (xr == 800 && yr == 480)) p = candidate;
                else {
                    unsigned matches = 0;
                    for (size_t i = 0; i < N_PANELS; i++) {
                        const ws_panel_t *q = &CATALOG[i];
#if CONFIG_ESP32P4_REV_MIN_FULL < 300
                        if (q->rev3_only) continue;
#endif
                        if ((q->w == xr && q->h == yr) || (q->w == yr && q->h == xr)) {
                            p = q; matches++;
                        }
                    }
                    if (matches != 1) p = NULL;
                }
            }
        }
        if (!p) {
            /* Nothing on the connector: run the UI for a terminal instead of
               not at all. 'panel none' turns that off, for the plain headless board. */
            ESP_LOGW(TAG, "panel scan: no supported unambiguous answer. Use panel scan / panel list / panel set <name>");
            return virtual_up();
        }
        detected = true;
        sv.tmap = 0;
        sv.mbps = 0;
    }
    s_tmap = (sv.tmap & TMAP_SET)
        ? (ls_panel_ws_touch_map_t){ sv.tmap & 1, (sv.tmap >> 1) & 1, (sv.tmap >> 2) & 1 }
        : p->touch;
#if defined(LS_BOARD_PANEL_ST7102)
    if (!(sv.tmap & TMAP_SET)) s_tmap = st7102_touch(sv.madctl & 3);
    esp_err_t err = bring_up(p, sv.mbps, sv.madctl & 3);
#else
    esp_err_t err = bring_up(p, sv.mbps, 0);
#endif
    if (err != ESP_OK) {
        /* A saved panel that is not plugged in today: the terminal still works. */
        ESP_LOGW(TAG, "display init failed: %s; serving a terminal instead", esp_err_to_name(err));
        return virtual_up();
    }
    err = esp_lcd_dpi_panel_get_frame_buffer(s_panel, 2, (void **)&s_frames[0], (void **)&s_frames[1]);
    if (err != ESP_OK) {
        s_frames[0] = s_frames[1] = NULL;
        ESP_LOGE(TAG, "no framebuffers: %s", esp_err_to_name(err));
        release_all();
        return s_result = err;
    }
    const esp_lcd_dpi_panel_event_callbacks_t cb = { .on_refresh_done = refresh_done };
    if (esp_lcd_dpi_panel_register_event_callbacks(s_panel, &cb, NULL) != ESP_OK)
        ESP_LOGW(TAG, "refresh count unavailable");
    s_model = p;
    if (detected) {
        snprintf(sv.model, sizeof(sv.model), "%s", p->name);
        esp_err_t saved = saved_write(&sv);
        ESP_LOGI(TAG, "auto-selected %s; NVS save: %s", p->label, esp_err_to_name(saved));
    }
    return s_result = ESP_OK;
}

static void geometry(int *w, int *h)
{
    int gw = s_model->w, gh = s_model->h;
    if (s_model == &VIRTUAL) {
        const uint32_t v = __atomic_load_n(&s_term_wh, __ATOMIC_ACQUIRE);
        gw = (int)(v >> 16);
        gh = (int)(v & 0xFFFF);
    }
    if (w) *w = gw;
    if (h) *h = gh;
}

bool ls_panel_fb(ls_panel_fb_t *out)
{
    if (!out || !s_model || (s_model != &VIRTUAL && !s_frames[s_back])) return false;
    out->pixels = s_frames[s_back];
    geometry(&out->width, &out->height);
    return true;
}

bool ls_panel_ws_term_pixels(uint16_t *pixels, int w, int h)
{
    if (s_model != &VIRTUAL) return false;
    int width, height;
    taskENTER_CRITICAL(&s_term_mux);
    geometry(&width, &height);
    const bool fits = !pixels || (w == width && h == height);
    if (fits) s_frames[s_back] = pixels;
    taskEXIT_CRITICAL(&s_term_mux);
    return fits;
}

#if defined(LS_BOARD_LIVE_TURN)
/* Callers always draw upright into s_frames[s_back]. Upright, that is also
   the frame the glass scans; turned, the glass scans the other one and every
   changed row is turned into it by the PPA. */
#include "driver/ppa.h"
#include "ls_panel_turn.h"
#include "freertos/semphr.h"
static ppa_client_handle_t s_ppa;
static SemaphoreHandle_t s_ppa_done;
static bool s_ppa_stuck;            /* a job never came back: the CPU turns from here on */
static int s_turn;
static uint32_t s_turn_us, s_turn_max_us, s_turn_fail;

static bool IRAM_ATTR turn_done(ppa_client_handle_t c, ppa_event_data_t *e, void *user)
{
    (void)c; (void)e; (void)user;
    BaseType_t woke = pdFALSE;
    xSemaphoreGiveFromISR(s_ppa_done, &woke);
    return woke == pdTRUE;
}

static esp_err_t turn_open(void)
{
    if (s_ppa) return ESP_OK;
    if (!s_ppa_done && !(s_ppa_done = xSemaphoreCreateBinary())) return ESP_ERR_NO_MEM;
    const ppa_client_config_t c = { .oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1,
                                    .data_burst_length = PPA_DATA_BURST_LENGTH_64 };
    const ppa_event_callbacks_t cb = { .on_trans_done = turn_done };
    esp_err_t e = ppa_register_client(&c, &s_ppa);
    if (e == ESP_OK && (e = ppa_client_register_event_callbacks(s_ppa, &cb)) != ESP_OK) ppa_unregister_client(s_ppa);
    if (e != ESP_OK) { ESP_LOGE(TAG, "turn: no PPA: %s", esp_err_to_name(e)); s_ppa = NULL; }
    return e;
}

static esp_err_t turn_rows_cpu(int quarter, int y0, int y1)
{
    const int n = s_model->w;
    const ls_turn_rect_t to = ls_turn_rows(quarter, n, y0, y1);
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < n; x++) {
            int gx, gy;
            ls_turn_point(quarter, n, x, y, &gx, &gy);
            s_frames[!s_back][gy * n + gx] = s_frames[s_back][y * n + x];
        }
    return esp_lcd_panel_draw_bitmap(s_panel, 0, to.y, n, to.y + to.h, s_frames[!s_back]);
}

/* The task that moves a sheet is the one that reads the glass, so a wait here
   without an end would take touch with it. */
static esp_err_t turn_rows(int quarter, int y0, int y1)
{
    static const ppa_srm_rotation_angle_t ANGLE[4] = {        /* counter-clockwise */
        PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_90,
        PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_270 };
    const int n = s_model->w;
    if (s_ppa_stuck) return turn_rows_cpu(quarter, y0, y1);
    ls_turn_blocks(n, &y0, &y1);
    const ls_turn_rect_t to = ls_turn_rows(quarter, n, y0, y1);
    const int64_t t0 = esp_timer_get_time();
    const ppa_srm_oper_config_t op = {
        .in = { .buffer = s_frames[s_back], .pic_w = n, .pic_h = n, .block_w = n, .block_h = y1 - y0,
                .block_offset_y = y0, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
        .out = { .buffer = s_frames[!s_back], .buffer_size = (uint32_t)n * n * 2, .pic_w = n, .pic_h = n,
                 .block_offset_x = to.x, .block_offset_y = to.y, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
        .rotation_angle = ANGLE[quarter & 3],
        .scale_x = 1, .scale_y = 1,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    xSemaphoreTake(s_ppa_done, 0);
    esp_err_t e = ppa_do_scale_rotate_mirror(s_ppa, &op);
    if (e == ESP_OK && xSemaphoreTake(s_ppa_done, pdMS_TO_TICKS(250)) != pdTRUE) {
        s_ppa_stuck = true;
        s_turn_fail++;
        ESP_LOGE(TAG, "turn: the pixel engine stopped on rows %d-%d at %d degrees", y0, y1, quarter * 90);
        e = turn_rows_cpu(quarter, y0, y1);
    }
    s_turn_us = (uint32_t)(esp_timer_get_time() - t0);
    if (s_turn_us > s_turn_max_us) s_turn_max_us = s_turn_us;
    if (e != ESP_OK) s_turn_fail++;
    return e;
}

esp_err_t ls_panel_ws_turn(int quarter)
{
    quarter &= 3;
    if (!s_panel || !s_model || s_model->w != s_model->h || !s_frames[0] || !s_frames[1])
        return ESP_ERR_NOT_SUPPORTED;
    if (quarter == s_turn) return ESP_OK;
    const int n = s_model->w;
    if (quarter) {
        esp_err_t e = turn_open();
        if (e == ESP_OK) e = turn_rows(quarter, 0, n);
        if (e != ESP_OK) return e;
    }
    s_turn = quarter;
    return esp_lcd_panel_draw_bitmap(s_panel, 0, 0, n, n, s_frames[quarter ? !s_back : s_back]);
}

/* 'panel turn': every pixel of the glass against the upright picture. */
static void turn_report(void)
{
    const int n = s_model ? s_model->w : 0;
    unsigned wrong = 0;
    if (s_turn && n)
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++) {
                int gx, gy;
                ls_turn_point(s_turn, n, x, y, &gx, &gy);
                wrong += s_frames[s_back][y * n + x] != s_frames[!s_back][gy * n + gx];
            }
    printf("panel: turn %d, last %lu us, max %lu us, failed %lu, wrong pixels %u\n", s_turn * 90,
           (unsigned long)s_turn_us, (unsigned long)s_turn_max_us, (unsigned long)s_turn_fail, wrong);
    s_turn_max_us = 0;
}

/* 'panel turn sweep': every height a sheet can have, at all three turns, into
   the frame the glass is not scanning. Only upright, when that one is free. */
static void turn_sweep(void)
{
    if (s_turn) { puts("panel: stand the board upright first"); return; }
    if (!s_panel || turn_open() != ESP_OK) { puts("panel: no pixel engine"); return; }
    unsigned done = 0;
    for (int q = 1; q < 4 && !s_turn && !s_ppa_stuck; q++)
        for (int h = 1; h <= s_model->h && !s_turn && !s_ppa_stuck; h++) {
            done += turn_rows(q, h & 1 ? 0 : s_model->h - h, h & 1 ? h : s_model->h) == ESP_OK;
            if (!(h & 15)) vTaskDelay(1);
        }
    printf("panel: %u of %d turns done, %s, max %lu us\n", done, 3 * s_model->h,
           s_ppa_stuck ? "ENGINE STUCK" : "engine fine", (unsigned long)s_turn_max_us);
}
#endif

void ls_panel_fb_present(void)
{
    if (s_model) ls_panel_fb_present_rows(0, s_model->h);
}

void ls_panel_fb_present_rows(int y0, int y1)
{
    if (!s_panel || !s_model || !s_frames[s_back]) return;
    if (y0 < 0) y0 = 0;
    if (y1 > s_model->h) y1 = s_model->h;
    if (y1 <= y0) return;
#if defined(LS_BOARD_LIVE_TURN)
    if (s_turn) (void)turn_rows(s_turn, y0, y1);
    else
#endif
    esp_lcd_panel_draw_bitmap(s_panel, 0, y0, s_model->w, y1, s_frames[s_back]);
    /* 'tui cast' sends the rows a frame changed (main/ls_cast.c). */
    extern void ls_cast_rows(int y0, int y1) __attribute__((weak));
    if (ls_cast_rows) ls_cast_rows(y0, y1);
}

uint32_t ls_panel_refresh_count(void)
{
    return __atomic_load_n(&s_refresh_count, __ATOMIC_ACQUIRE);
}

void ls_panel_diagnostics(void)
{
    const uint32_t a = ls_panel_refresh_count();
    vTaskDelay(pdMS_TO_TICKS(1000));
    const uint32_t b = ls_panel_refresh_count();
    printf("panel: %s, %lu refreshes, %lu in the last second, framebuffer %s\n",
           s_model ? s_model->name : "none", (unsigned long)b, (unsigned long)(b - a),
           s_frames[s_back] ? "ready" : "missing");
    printf("panel: late=%lu max_gap=%lu us expected=%lu us\n",
           (unsigned long)__atomic_load_n(&s_late_frames, __ATOMIC_RELAXED),
           (unsigned long)__atomic_load_n(&s_max_gap_us, __ATOMIC_RELAXED),
           (unsigned long)s_frame_us);
}

static unsigned s_level;
static bool s_blanked;

esp_err_t ls_panel_set_brightness(unsigned percent)
{
    if (!s_model) return ESP_ERR_INVALID_STATE;
    if (s_model == &VIRTUAL) return ESP_OK;
    if (s_blanked) return ESP_OK;
    if (percent && percent < 5) percent = 5;
    if (percent > 100) percent = 100;
    s_level = percent;
    return bridge_brightness(s_model, percent);
}

esp_err_t ls_panel_blank(unsigned fade_ms)
{
    if (!s_model) return ESP_ERR_INVALID_STATE;
    if (s_model == &VIRTUAL || s_blanked) return ESP_OK;
    const unsigned steps = fade_ms >= 40 ? 8 : 1, from = s_level ? s_level : 5;
    for (unsigned i = 1; i < steps; i++) {
        ls_panel_set_brightness(from - from * i / steps);
        vTaskDelay(pdMS_TO_TICKS(fade_ms / steps));
    }
    esp_err_t e = bridge_brightness(s_model, 0);
    s_blanked = true;
    s_level = 0;
    if (s_model->bridge == BRIDGE_RPI) return e == ESP_OK ? bridge_write(0x85, 0) : e;
    if (s_model->ctl == CTL_MCU) return e;                  /* its MCU owns the panel */
    if (e == ESP_OK && s_io) e = tx(0x28, NULL, 0);          /* display off */
    return e;
}

const char *ls_panel_ws_name(void) { return s_model ? s_model->name : NULL; }
/* "7inch ...", "CoreP4X 2.64in ...", "5-DSI-TOUCH-A": the number before "in" or
   "-DSI" is the diagonal. "Tab5 ..." says it in its own way. */
int ls_panel_ws_dpi(void)
{
    if (!s_model || s_model == &VIRTUAL) return 0;
    const char *p = s_model->label;
    if (!strncmp(p, "Tab5", 4)) return 294;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') continue;
        int hundredths = 0, unit = 100;
        for (; *p >= '0' && *p <= '9'; p++) hundredths = hundredths * 10 + (*p - '0') * 100;
        if (*p == '.') for (p++; *p >= '0' && *p <= '9'; p++) hundredths += (*p - '0') * (unit /= 10);
        if (hundredths && (!strncmp(p, "in", 2) || !strncmp(p, "-DSI", 4)))
            return (int)(sqrtf((float)s_model->w * s_model->w + (float)s_model->h * s_model->h) * 100.0f / (float)hundredths);
        if (!*p) break;
    }
    return 0;
}

bool ls_panel_ws_term_resize(int cols, int rows, int cw, int ch)
{
    if (s_model != &VIRTUAL || cols < 40 || rows < 12 || cols > TERM_COLS_MAX || rows > TERM_ROWS_MAX ||
        cw < 1 || ch < 1 || cw > 15 || ch > 26 || (size_t)cols * rows * cw * ch > LS_TERM_PIXEL_MAX) return false;
    const uint16_t w = (uint16_t)(cols * cw), h = (uint16_t)(rows * ch);
    taskENTER_CRITICAL(&s_term_mux);
    if (s_frames[s_back] || (w == s_term_land_w && h == s_term_land_h && cw == s_term_cw && ch == s_term_ch)) {
        taskEXIT_CRITICAL(&s_term_mux);
        return false; /* one on-demand paint owns the current geometry */
    }
    s_term_cols = cols; s_term_rows = rows;
    s_term_cw = cw; s_term_ch = ch;
    s_term_land_w = VIRTUAL.w = w;
    s_term_land_h = VIRTUAL.h = h;
    __atomic_store_n(&s_term_wh, (uint32_t)w << 16 | h, __ATOMIC_RELEASE);
    taskEXIT_CRITICAL(&s_term_mux);
    saved_t sv;                         /* and the next start comes up the same size */
    saved_read(&sv);
    sv.tcols = (uint16_t)cols;
    sv.trows = (uint8_t)rows;
    saved_write(&sv);
    return true;
}

void ls_panel_ws_term_refont(int cw, int ch)
{
    int cols = s_term_cols, rows = s_term_rows;
    term_fit_pixels(&cols, &rows, cw, ch);
    ls_panel_ws_term_resize(cols, rows, cw, ch);
}

bool ls_panel_ws_term_view(bool portrait)
{
    if (s_model != &VIRTUAL) return false;
    const uint16_t w = portrait ? TERM_PORTRAIT_W : s_term_land_w;
    const uint16_t h = portrait ? TERM_PORTRAIT_H : s_term_land_h;
    __atomic_store_n(&s_term_wh, (uint32_t)w << 16 | h, __ATOMIC_RELEASE);
    return true;
}

bool ls_panel_ws_size(int *w, int *h)
{
    if (!s_model) return false;
    geometry(w, h);
    return true;
}

bool ls_panel_ws_touch_map(ls_panel_ws_touch_map_t *out)
{
    if (!s_model || !out) return false;
#if defined(LS_BOARD_LIVE_TURN)
    *out = ls_turn_touch(s_turn, s_tmap);
#else
    *out = s_tmap;
#endif
    return true;
}

/* -------------------------------------------------------------- console -- */

static void print_list(void)
{
#if defined(LS_BOARD_PANEL_M5)
    printf("panel: Tab5 panels this build drives (name  size  part):\n");
#elif defined(LS_BOARD_PANEL_WS7B)
    printf("panel: LCD-7B panel this build drives (name  size  part):\n");
#elif defined(LS_BOARD_PANEL_ST7102)
    printf("panel: CoreP4X panel this build drives (name  size  part):\n");
#else
    printf("panel: Waveshare DSI panels this build drives (name  size  part):\n");
#endif
    for (size_t i = 0; i < N_PANELS; i++) {
        const ws_panel_t *p = &CATALOG[i];
        printf("  %-6s %4ux%-4u %s%s\n", p->name, p->w, p->h, p->label,
               p->rev3_only ? "  (P4 rev 3)" : "");
    }
    int vw = VIRTUAL.w, vh = VIRTUAL.h;              /* the landscape size, or the view in use */
    if (s_model == &VIRTUAL) geometry(&vw, &vh);
    printf("  %-6s %4ux%-4u %s\n", VIRTUAL.name, (unsigned)vw, (unsigned)vh, VIRTUAL.label);
}

static void print_scan(void)
{
#if defined(LS_BOARD_PANEL_M5)
    uint8_t fw = 0;
    if (ls_touch_st71xx_fw(&fw) == ESP_OK)
        printf("panel: ST touch at 0x55, firmware %u: %s\n", fw, fw == 1 ? "st7121" : fw == 3 ? "st7123" : "unknown, st7123 likely");
    else
        printf("panel: no ST touch at 0x55\n");
#endif
    const bool bridge = ls_i2c_probe(LS_I2C_PRIMARY, BRIDGE_ADDR, 30) == ESP_OK;
    printf("panel: adapter at 0x%02X: %s\n", BRIDGE_ADDR, bridge ? "present" : "none");
    uint8_t addr = 0;
    char id[5] = {0};
    uint16_t xr = 0, yr = 0;
    if (ls_touch_gt911_info(&addr, id, &xr, &yr) != ESP_OK) {
        printf("panel: no GT911 touch at 0x5D or 0x14\n");
        return;
    }
    printf("panel: touch GT%s at 0x%02X, range %ux%u\n", id, addr, xr, yr);
    int matches = 0;
    for (size_t i = 0; i < N_PANELS; i++) {
        const ws_panel_t *p = &CATALOG[i];
        if ((p->w == xr && p->h == yr) || (p->w == yr && p->h == xr)) {
            printf("panel:   fits %s (%s)\n", p->name, p->label);
            matches++;
        }
    }
    if (!matches) printf("panel:   no listed panel has that size\n");
}

static int cmd_panel(int argc, char **argv)
{
    saved_t sv;
    saved_read(&sv);
    if (argc < 2 || !strcmp(argv[1], "status")) {
        printf("panel: saved %s, running %s", sv.model[0] ? sv.model : "none",
               s_model ? s_model->name : "none");
        if (s_model) {
            int gw, gh;
            geometry(&gw, &gh);
            printf(" %ux%u", (unsigned)gw, (unsigned)gh);
        }
        else if (s_tried && s_result != ESP_ERR_NOT_FOUND) printf(" (%s)", esp_err_to_name(s_result));
        printf("\npanel: touch map swap=%d mirror_x=%d mirror_y=%d%s\n", s_tmap.swap_xy,
               s_tmap.mirror_x, s_tmap.mirror_y, (sv.tmap & TMAP_SET) ? " (saved)" : "");
        if (s_model) ls_panel_diagnostics();
        puts("usage: panel [status|list|scan|set <name>|none|term <cols>x<rows>|touch <swap> <mx> <my>|touch default|mbps <n|default>|bright <0-100>|wb <r> <g> <b>]");
        return 0;
    }
    if (!strcmp(argv[1], "list")) { print_list(); return 0; }
    if (!strcmp(argv[1], "scan")) { print_scan(); return 0; }
    if (!strcmp(argv[1], "none")) {
        snprintf(sv.model, sizeof(sv.model), "none");
        esp_err_t e = saved_write(&sv);
        printf("panel: %s - reboot to stop using the display\n", e == ESP_OK ? "disabled" : esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    }
    if (!strcmp(argv[1], "set") && argc == 3) {
        const ws_panel_t *p = find_panel(argv[2]);
        if (!p) { printf("panel: '%s' is not listed; 'panel list'\n", argv[2]); return 1; }
#if CONFIG_ESP32P4_REV_MIN_FULL < 300
        if (p->rev3_only) { printf("panel: %s needs an ESP32-P4 rev 3 build\n", p->name); return 1; }
#endif
        snprintf(sv.model, sizeof(sv.model), "%s", p->name);
        sv.tmap = 0;                                         /* back to the panel's own map */
        esp_err_t e = saved_write(&sv);
        if (e != ESP_OK) { printf("panel: save failed: %s\n", esp_err_to_name(e)); return 1; }
        printf("panel: saved %s (%s, %ux%u) - reboot to use it\n", p->name, p->label, p->w, p->h);
        return 0;
    }
    if (!strcmp(argv[1], "touch") && (argc == 3 || argc == 5)) {
        if (argc == 3 && !strcmp(argv[2], "default")) sv.tmap = 0;
        else if (argc == 5)
            sv.tmap = TMAP_SET | (atoi(argv[2]) ? 1 : 0) | (atoi(argv[3]) ? 2 : 0) | (atoi(argv[4]) ? 4 : 0);
        else { puts("usage: panel touch <swap 0|1> <mirror_x 0|1> <mirror_y 0|1> | panel touch default"); return 1; }
        esp_err_t e = saved_write(&sv);
        if (e == ESP_OK) {
            const ws_panel_t *p = s_model ? s_model : find_panel(sv.model);
            s_tmap = (sv.tmap & TMAP_SET)
                ? (ls_panel_ws_touch_map_t){ sv.tmap & 1, (sv.tmap >> 1) & 1, (sv.tmap >> 2) & 1 }
                : (p ? p->touch : (ls_panel_ws_touch_map_t)T_ID);
        }
        printf("panel: touch map %s, in use now\n", e == ESP_OK ? "saved" : esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    }
#if defined(LS_BOARD_PANEL_M5)
    if (!strcmp(argv[1], "touchraw") && argc <= 3) {
        /* Sample the driver's snapshot at 10 Hz. An unchanged seq means
           the same report is displayed again. */
        int n = argc == 3 ? atoi(argv[2]) : 20;
        if (n < 1) n = 1;
        if (n > 300) n = 300;
        for (int i = 0; i < n; i++) {
            ls_st_report_t report;
            const esp_err_t e = ls_touch_st71xx_snapshot(&report);
            if (e != ESP_OK) { printf("touchraw: %s\n", esp_err_to_name(e)); return 1; }
            printf("touchraw %3d: adv=0x%02X max=%u seq=%lu", i, report.adv, report.slots,
                   (unsigned long)report.seq);
            for (unsigned k = 0; k < report.slots; k++) {
                const uint8_t *q = report.records[k];
                printf("  [%u]%s x=%u y=%u a=%u", k, (q[0] & 0x80) ? "V" : "-",
                       (unsigned)((q[0] & 0x3F) << 8 | q[1]), (unsigned)(q[2] << 8 | q[3]), q[4]);
            }
            printf("\n");
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        ls_touch_stats_t t;
        ls_touch_stats(&t);
        printf("touchraw: reads %lu fails %lu events %lu contacts %u at %u,%u resting set aside %lu\n",
               (unsigned long)t.reads, (unsigned long)t.fails, (unsigned long)t.events, (unsigned)t.contacts,
               (unsigned)t.raw_x, (unsigned)t.raw_y, (unsigned long)t.rests);
        return 0;
    }
#endif
#if defined(LS_BOARD_PANEL_ST7102)
#if defined(LS_BOARD_LIVE_TURN)
    if (!strcmp(argv[1], "turn") && argc == 2) { turn_report(); return 0; }
    if (!strcmp(argv[1], "turn") && !strcmp(argv[2], "sweep")) { turn_sweep(); return 0; }
#endif
    if (!strcmp(argv[1], "madctl") && argc <= 3) {
        /* Which way round the glass scans: 0-3, live and saved. */
        if (argc == 2) { printf("panel: madctl %u%s\n", s_madctl, sv.madctl ? " (saved)" : " (default)"); return 0; }
        const bool def = !strcmp(argv[2], "default");
        const int v = def ? 0 : atoi(argv[2]);
        if (v < 0 || v > 3 || !s_io) { puts("usage: panel madctl <0-3|default>"); return 1; }
        s_madctl = (uint8_t)v;
        esp_err_t e = tx(0x36, &s_madctl, 1);
        sv.madctl = def ? 0 : (uint8_t)(0x80 | v);
        if (!(sv.tmap & TMAP_SET)) s_tmap = st7102_touch(s_madctl);
        if (e == ESP_OK) e = saved_write(&sv);
        printf("panel: madctl %d: %s\n", v, esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    }
#endif
    if (!strcmp(argv[1], "reg") && (argc == 3 || argc == 4)) {
        /* bench poking of the panel adapter at 0x45: read, or write a byte */
        if (bridge_open() != ESP_OK) { puts("panel: nothing at 0x45"); return 1; }
        const uint8_t reg = (uint8_t)strtoul(argv[2], NULL, 0);
        esp_err_t e;
        if (argc == 4) e = bridge_write(reg, (uint8_t)strtoul(argv[3], NULL, 0));
        uint8_t v = 0;
        e = bridge_read(reg, &v);
        printf("panel: 0x45 reg 0x%02X = 0x%02X (%s)\n", reg, v, esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    }
    if (!strcmp(argv[1], "mbps") && argc == 3) {
        /* DSI lane rate for the saved panel; bridges such as the TC358762
           only lock inside a window, so this is tuned on the bench */
        const int v = strcmp(argv[2], "default") ? atoi(argv[2]) : 0;
        if (v && (v < 80 || v > 1500)) { puts("panel: mbps 80-1500, or default"); return 1; }
        sv.mbps = (uint16_t)v;
        esp_err_t e = saved_write(&sv);
        printf("panel: lane rate %s%s - reboot to use it\n", v ? argv[2] : "default",
               e == ESP_OK ? "" : " (save failed)");
        return e == ESP_OK ? 0 : 1;
    }
    if (!strcmp(argv[1], "wb") && argc >= 2 && argc <= 5) {
        /* White balance for the UI's colours, percent per channel. Applied
           live; maps and pictures draw their own pixels and keep theirs. */
        if (argc == 5) {
            const int r = atoi(argv[2]), g = atoi(argv[3]), b = atoi(argv[4]);
            if (r < 20 || r > 100 || g < 20 || g > 100 || b < 20 || b > 100) {
                puts("panel: wb <r> <g> <b>, each 20-100 percent"); return 1;
            }
            sv.wb = (r == 100 && g == 100 && b == 100) ? 0 : ((uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b);
        } else if (argc == 3 && !strcmp(argv[2], "default")) sv.wb = 0;
        else if (argc != 2) { puts("usage: panel wb [<r> <g> <b> | default]"); return 1; }
        esp_err_t e = ESP_OK;
        if (argc > 2) {
            s_wb = sv.wb;
            e = saved_write(&sv);
            if (ls_tui_invalidate) ls_tui_invalidate();
        }
        const uint32_t w = sv.wb ? sv.wb : 0x646464;
        printf("panel: white balance r %u g %u b %u%s\n", (unsigned)(w >> 16 & 0xFF), (unsigned)(w >> 8 & 0xFF),
               (unsigned)(w & 0xFF), e == ESP_OK ? "" : " (save failed)");
        return e == ESP_OK ? 0 : 1;
    }
    if (!strcmp(argv[1], "bright") && argc == 3) {
        esp_err_t e = ls_panel_set_brightness((unsigned)atoi(argv[2]));
        printf("panel: brightness %s\n", esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    }
    if (!strcmp(argv[1], "term") && argc <= 3) {
        /* The terminal-only screen's grid. It also chooses that screen, as
           'panel set term' does: asking for a size is asking to use it. */
        if (argc == 2) {
            printf("panel: terminal grid %ux%u%s\n", sv.tcols ? sv.tcols : TERM_COLS,
                   sv.trows ? sv.trows : TERM_ROWS, sv.tcols ? " (saved)" : " (default)");
            puts("usage: panel term <cols>x<rows> (40-384 x 12-112) | panel term default");
            return 0;
        }
        int c = 0, r = 0;
        if (!strcmp(argv[2], "default")) sv.tcols = sv.trows = 0;
        else if (sscanf(argv[2], "%dx%d", &c, &r) == 2 && c >= 40 && c <= TERM_COLS_MAX && r >= 12 && r <= TERM_ROWS_MAX) {
            sv.tcols = (uint16_t)c;
            sv.trows = (uint8_t)r;
        } else {
            puts("panel: term <cols>x<rows>, 40-384 columns by 12-112 rows, or default");
            return 1;
        }
        snprintf(sv.model, sizeof(sv.model), "%s", VIRTUAL.name);
        esp_err_t e = saved_write(&sv);
        if (e != ESP_OK) { printf("panel: save failed: %s\n", esp_err_to_name(e)); return 1; }
        printf("panel: terminal grid %ux%u saved - reboot to use it\n", sv.tcols ? sv.tcols : TERM_COLS,
               sv.trows ? sv.trows : TERM_ROWS);
        return 0;
    }
    puts("usage: panel [status|list|scan|set <name>|none|term <cols>x<rows>|touch <swap> <mx> <my>|touch default|mbps <n|default>|bright <0-100>|wb <r> <g> <b>]");
    return 1;
}

void ls_panel_ws_register_console(void)
{
    static const esp_console_cmd_t cmd = {
        .command = "panel",
        .help = LS_TXT(con_ls_panel_ws_panel_help, "DSI display on the connector: status, list, scan, set <name>, none, term <cols>x<rows>, touch map, bright"),
        .hint = LS_TXT(con_ls_panel_ws_panel_hint, "[status|list|scan|set <name>|none|term <c>x<r>|touch ..|bright <n>]"),
        .func = &cmd_panel,
    };
    esp_console_cmd_register(&cmd);
}

#else
bool ls_panel_ws_term_pixels(uint16_t *pixels, int w, int h) { (void)pixels; (void)w; (void)h; return false; }
const char *ls_panel_ws_name(void) { return NULL; }
int ls_panel_ws_dpi(void) { return 0; }
bool ls_panel_ws_size(int *w, int *h) { (void)w; (void)h; return false; }
void ls_panel_ws_term_refont(int cw, int ch) { (void)cw; (void)ch; }
bool ls_panel_ws_term_view(bool portrait) { (void)portrait; return false; }
bool ls_panel_ws_term_resize(int cols, int rows, int cw, int ch) { (void)cols; (void)rows; (void)cw; (void)ch; return false; }
bool ls_panel_ws_touch_map(ls_panel_ws_touch_map_t *out) { (void)out; return false; }
void ls_panel_ws_register_console(void) {}
#endif
