/* See c6_port.h. */
#include "c6_port.h"
#include <stdlib.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp32_sdio_port.h"
#include "esp_ldo_regulator.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SDIO_KHZ          4000           /* what the ROM test ran at         */

#if C6_BOARD_COREP4X
/* M5 CoreP4X with the Stamp-AddOn C6. From the maker's schematics: the
   add-on's EN and the EN of its 3.3 V converter are both GPIO42, so reset is
   power off; its IO9 (BOOT) is GPIO51 with 4.7K up to the add-on's own 3.3 V,
   so that line is pulled low or left open and never driven high. IO8 has a
   pull-up, as download mode needs. */
const char c6_port_board[] = "M5 CoreP4X";
const bool c6_port_boot_wired = true;
#define SDIO_CLK          43
#define SDIO_CMD          44
#define SDIO_D0           45
#define SDIO_D1           46
#define SDIO_D2           47
#define SDIO_D3           48
#define SDIO_PULLS        0              /* the add-on has its own, on its own rail */
#define C6_EN             GPIO_NUM_42
#define C6_BOOT           GPIO_NUM_51
#define OFF_MS            300

static void boot_line(bool low)
{
    gpio_set_level(C6_BOOT, low ? 0 : 1);        /* open drain: 1 is let go */
}
static void lines_open(void)
{
    /* and the SDIO pins: the SDMMC driver does not give them back itself */
    const gpio_config_t in = {.pin_bit_mask = 1ULL << C6_EN | 1ULL << C6_BOOT | 0x3full << SDIO_CLK, .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
}
/* The add-on's converter hangs on the board's 5 V boost. As the normal
   firmware does at every start (ls_board_hw.c, pm1_init): the power manager's
   I2C sleep and watchdog off, 5 V on. */
static bool power_on(void)
{
    const i2c_master_bus_config_t bus_cfg = {.i2c_port = I2C_NUM_0, .sda_io_num = 11, .scl_io_num = 9,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true};
    const i2c_device_config_t dev_cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x6E, .scl_speed_hz = 100000};
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t d;
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK || i2c_master_bus_add_device(bus, &dev_cfg, &d) != ESP_OK) return false;
    static const uint8_t off[2][2] = {{0x09, 0}, {0x0A, 0}};
    for (int i = 0; i < 2; i++) {
        esp_err_t e = ESP_FAIL;          /* the first transfer may only wake it */
        for (int t = 0; t < 4 && e != ESP_OK; t++) {
            e = i2c_master_transmit(d, off[i], 2, 50);
            if (e != ESP_OK) vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (e != ESP_OK) return false;
    }
    const uint8_t reg = 0x06;
    uint8_t v;
    if (i2c_master_transmit_receive(d, &reg, 1, &v, 1, 50) != ESP_OK) return false;
    const uint8_t on[2] = {reg, v | 0x08};
    return (v & 0x08) || i2c_master_transmit(d, on, 2, 50) == ESP_OK;
}
bool c6_port_begin(void)
{
    /* GPIO39-48 have no supply of their own without it. */
    static esp_ldo_channel_handle_t bank;
    const esp_ldo_channel_config_t ldo = {.chan_id = 4, .voltage_mv = 3300};
    lines_open();
    if (!bank && esp_ldo_acquire_channel(&ldo, &bank) != ESP_OK) return false;
    if (!power_on()) return false;
    vTaskDelay(pdMS_TO_TICKS(50));
    return true;
}
static void c6_hold(bool hold)
{
    gpio_set_level(C6_EN, !hold);
    const gpio_config_t out = {.pin_bit_mask = 1ULL << C6_EN, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
}
static void c6_start(bool rom)
{
    gpio_set_level(C6_BOOT, 1);
    const gpio_config_t od = {.pin_bit_mask = 1ULL << C6_BOOT, .mode = GPIO_MODE_INPUT_OUTPUT_OD};
    gpio_config(&od);
    c6_hold(true);
    boot_line(rom);
    vTaskDelay(pdMS_TO_TICKS(OFF_MS));
    c6_hold(false);
    vTaskDelay(pdMS_TO_TICKS(100));
    boot_line(false);
}
void c6_port_run(void)
{
    c6_start(false);
    lines_open();                        /* the add-on holds its own power on */
}
#else
const char c6_port_board[] = "LilyGO T-Display-P4";
const bool c6_port_boot_wired = false;
/* T-Display-P4: XL9535 on I2C port 1 (SDA 7, SCL 8) at 0x20. */
#define XL_ADDR           0x20
#define XL_SDA            7
#define XL_SCL            8
#define XL_OUT0           2              /* output port 0 register           */
#define XL_OUT1           3
#define XL_CFG0           6              /* direction, 1 = input             */
#define XL_CFG1           7
#define XL_IO0_3V3_EN     0x01u          /* port 0 bit 0, active low         */
#define XL_IO14_C6_EN     0x10u          /* port 1 bit 4                     */

/* ESP-Hosted's SDIO slot 1 pins on this board. */
#define SDIO_CLK          18
#define SDIO_CMD          19
#define SDIO_D0           14
#define SDIO_D1           15
#define SDIO_D2           16
#define SDIO_D3           17
#define SDIO_PULLS        SDMMC_SLOT_FLAG_INTERNAL_PULLUP

static i2c_master_dev_handle_t s_xl;
static esp_err_t xl_read(uint8_t reg, uint8_t *v) { return i2c_master_transmit_receive(s_xl, &reg, 1, v, 1, 100); }
static esp_err_t xl_write(uint8_t reg, uint8_t v) { const uint8_t b[] = {reg, v}; return i2c_master_transmit(s_xl, b, 2, 100); }

static esp_err_t xl_bits(uint8_t reg, uint8_t mask, bool set)
{
    uint8_t v;
    esp_err_t e = xl_read(reg, &v);
    if (e != ESP_OK) return e;
    return xl_write(reg, set ? (uint8_t)(v | mask) : (uint8_t)(v & ~mask));
}

/* EN low as an output holds the C6 in reset; released, EN is an input and the
   board's pull-up lets the C6 run (as LakeShark leaves it). */
static esp_err_t c6_hold(bool hold)
{
    if (hold) {
        esp_err_t e = xl_bits(XL_OUT1, XL_IO14_C6_EN, false);
        return e != ESP_OK ? e : xl_bits(XL_CFG1, XL_IO14_C6_EN, false);
    }
    esp_err_t e = xl_bits(XL_OUT1, XL_IO14_C6_EN, true);
    return e != ESP_OK ? e : xl_bits(XL_CFG1, XL_IO14_C6_EN, true);
}
bool c6_port_begin(void)
{
    const i2c_master_bus_config_t bus_cfg = {.i2c_port = I2C_NUM_0, .sda_io_num = XL_SDA, .scl_io_num = XL_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true};
    const i2c_device_config_t dev_cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = XL_ADDR,
        .scl_speed_hz = 100000};
    i2c_master_bus_handle_t bus;
    uint8_t probe;
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK || i2c_master_bus_add_device(bus, &dev_cfg, &s_xl) != ESP_OK ||
        xl_read(XL_OUT0, &probe) != ESP_OK)
        return false;
    /* The vendor keeps IO0 (3.3 V rail, active low) driven low; do the same so
       the C6 is powered on a board that has never run LakeShark. */
    xl_bits(XL_OUT0, XL_IO0_3V3_EN, false);
    xl_bits(XL_CFG0, XL_IO0_3V3_EN, false);
    vTaskDelay(pdMS_TO_TICKS(10));
    return true;
}
static void c6_start(bool rom)
{
    (void)rom;                           /* the button decides */
    c6_hold(true);
    vTaskDelay(pdMS_TO_TICKS(150));
    c6_hold(false);
    vTaskDelay(pdMS_TO_TICKS(100));
}
void c6_port_run(void) { c6_start(false); }
static void lines_open(void) {}
#endif

static esp_loader_port_ops_t s_ops;
static esp32_sdio_port_t s_port;
static esp_loader_t s_loader;
static esp_loader_error_t s_last_err;
static bool s_open, s_card;

static void to_rom(esp_loader_port_t *unused) { (void)unused; c6_start(true); }
static void to_app(esp_loader_port_t *unused) { (void)unused; c6_start(false); }

static esp_loader_error_t port_init(esp_loader_port_t *base)
{
    esp32_sdio_port_t *p = (esp32_sdio_port_t *)base;   /* port is the first member */
    p->_card_config = (sdmmc_host_t)SDMMC_HOST_DEFAULT();
    p->_card_config.slot = SDMMC_HOST_SLOT_1;
    p->_card_config.max_freq_khz = SDIO_KHZ;
    p->_card_config.flags = SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF;
    if (sdmmc_host_init() != ESP_OK) return ESP_LOADER_ERROR_FAIL;
    p->_host_driver_needs_deinit = true;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = SDIO_CLK; slot.cmd = SDIO_CMD;
    slot.d0 = SDIO_D0; slot.d1 = SDIO_D1; slot.d2 = SDIO_D2; slot.d3 = SDIO_D3;
    slot.flags = SDIO_PULLS;
    if (sdmmc_host_init_slot(SDMMC_HOST_SLOT_1, &slot) == ESP_OK) return ESP_LOADER_SUCCESS;
    /* the next try builds a fresh port: undo the host init here, or every
       later sdmmc_host_init() fails as already initialised */
    sdmmc_host_deinit();
    p->_host_driver_needs_deinit = false;
    return ESP_LOADER_ERROR_FAIL;
}

static void port_deinit(esp_loader_port_t *base)
{
    esp32_sdio_port_t *p = (esp32_sdio_port_t *)base;
    free(p->_card.host.dma_aligned_buffer);
    p->_card.host.dma_aligned_buffer = NULL;
    if (p->_host_driver_needs_deinit) sdmmc_host_deinit();
    p->_host_driver_needs_deinit = false;
}

static esp_loader_error_t card_init(esp_loader_port_t *base)
{
    const esp_loader_error_t e = esp32_sdio_ops.sdio_card_init(base);
    s_card = e == ESP_LOADER_SUCCESS;
    return e;
}

bool c6_port_connect(void)
{
    c6_port_close();
    s_card = false;
    s_ops = esp32_sdio_ops;
    s_ops.init = port_init;
    s_ops.deinit = port_deinit;
    s_ops.enter_bootloader = to_rom;
    s_ops.reset_target = to_app;
    s_ops.sdio_card_init = card_init;
    s_port = (esp32_sdio_port_t){.port.ops = &s_ops};
    s_last_err = esp_loader_init_sdio(&s_loader, &s_port.port);
    if (s_last_err != ESP_LOADER_SUCCESS) return false;
    s_open = true;
    esp_loader_connect_args_t args = {.sync_timeout = 1000, .trials = 3};
    s_last_err = esp_loader_connect(&s_loader, &args);
    if (s_last_err == ESP_LOADER_SUCCESS && s_loader._stub_running && s_loader._target == ESP32C6_CHIP) {
        s_loader._target_flash_size = 4u * 1024u * 1024u;    /* C6FH4; the ROM cannot autodetect over SDIO */
        return true;
    }
    return false;
}
esp_loader_t *c6_port_loader(void) { return &s_loader; }
esp_loader_error_t c6_port_error(void) { return s_last_err; }
const char *c6_port_got_to(void)
{
    if (s_loader._stub_running) return s_loader._target == ESP32C6_CHIP ? "the helper answered" : "the helper answered, but this is no ESP32-C6";
    if (s_loader._target != ESP_UNKNOWN_CHIP && s_card) return "an Espressif chip is on the bus, the helper did not answer";
    return s_card ? "something is on the bus, no chip id" : s_open ? "nothing on the bus" : "the P4's own SDIO did not start";
}
void c6_port_close(void)
{
    if (s_open) esp_loader_deinit(&s_loader);
    s_open = false;
}
bool c6_port_answers(void)
{
    c6_port_close();
    s_ops = esp32_sdio_ops;
    s_ops.init = port_init;
    s_ops.deinit = port_deinit;
    s_port = (esp32_sdio_port_t){.port.ops = &s_ops};
    s_last_err = esp_loader_init_sdio(&s_loader, &s_port.port);
    s_open = s_last_err == ESP_LOADER_SUCCESS;
    if (s_open) s_last_err = esp32_sdio_ops.sdio_card_init(&s_port.port);
    const bool yes = s_open && s_last_err == ESP_LOADER_SUCCESS;
    c6_port_close();
    lines_open();
    return yes;
}
