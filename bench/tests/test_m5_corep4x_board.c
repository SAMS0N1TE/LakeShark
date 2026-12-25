/* CoreP4X power-up against a model of its M5IOE1 expander (0x4F) and M5PM1
   power manager (0x6E). The expander keeps its state through a chip reset, so
   the boot starts from what the maker's firmware leaves: a lit backlight and
   a live amplifier. */
#include "ls_test.h"
#include "ls_board.h"
#include "ls_board_hw.h"
#include "ls_caps.h"
#include "ls_i2c.h"
#include "ls_lora.h"
#include "ls_pins.h"
#include "ls_pio.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_ldo_regulator.h"

#include <stdint.h>
#include <string.h>

void ls_lora_hw_lock(void) {}
void ls_lora_hw_unlock(void) {}
bool ls_lora_send_done(void) { return true; }
ls_lora_chip_t ls_lora_fitted(void) { return LS_LORA_CHIP_NONE; }
bool lr20xx_stream_source2_active(void) { return false; }
esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *c, esp_ldo_channel_handle_t *out)
{
    LS_EQ_INT(c->chan_id, 4);
    LS_EQ_INT(c->voltage_mv, 3300);
    *out = (esp_ldo_channel_handle_t)(intptr_t)1;
    return ESP_OK;
}
esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t h) { (void)h; return ESP_OK; }

enum { USB = 1, SPK = 2, TP_RST = 7, BL = 8, LCD_PWR = 9, LCD_RST = 10, RAIL = 11 };
static uint8_t ioe[0x30], pmic[0x10];
static bool pmic_written[0x10];
static bool bl_was_dark, bl_relit, spk_was_off, spk_relit, reset_pushed, int_driven, usb_low;
static uint16_t pushes;             /* lines that really drive high by themselves */
static bool socket_pulled_up;       /* a module in the Wi-Fi socket */

static bool bit(int base, int b) { return ioe[base + (b >= 8)] >> (b & 7) & 1; }
static unsigned bl_level(void)      /* 0..4095 */
{
    if (!bit(0x03, BL)) return 0;
    if (ioe[0x1C] & 0x80) return (unsigned)(ioe[0x1B] | (ioe[0x1C] & 0x0F) << 8);
    return bit(0x05, BL) ? 4095 : 0;
}
static bool amp_on(void) { return bit(0x03, SPK) && bit(0x05, SPK); }

/* What the pin does. From power-on a line can be left open drain with its
   drive bit reading push-pull (seen on the board): only the pull-up lifts it. */
static bool level(int b)
{
    if (!bit(0x03, b) || !bit(0x05, b)) return false;
    return (pushes >> b & 1 && !bit(0x13, b)) || bit(0x09, b);
}

static void factory_state(void)
{
    pushes = 0x3FFF;
    memset(ioe, 0, sizeof(ioe));
    memset(pmic_written, 0, sizeof(pmic_written));
    pmic[0x06] = 0;
    ioe[0x03] = 0xFF; ioe[0x04] = 0x0F;
    ioe[0x05] = 0xFF; ioe[0x06] = 0x0F;
    ioe[0x13] = 1 << TP_RST; ioe[0x14] = 1 << (LCD_RST - 8);
    ioe[0x1B] = 0xFF; ioe[0x1C] = 0x8F;
    bl_was_dark = bl_relit = spk_was_off = spk_relit = reset_pushed = int_driven = usb_low = false;
}

esp_err_t ls_i2c_probe(ls_i2c_bus_id_t id, uint8_t addr, int timeout_ms)
{
    (void)id; (void)timeout_ms;
    return addr == 0x4F || addr == 0x6E ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t ls_i2c_device(ls_i2c_bus_id_t id, uint8_t addr, uint32_t hz, i2c_master_dev_handle_t *out)
{
    (void)id; (void)hz;
    *out = (i2c_master_dev_handle_t)(uintptr_t)addr;
    return ESP_OK;
}
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t dev) { (void)dev; return ESP_OK; }

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *buf, size_t len, int timeout_ms)
{
    (void)timeout_ms;
    LS_EQ_INT((int)len, 2);
    if ((uintptr_t)dev == 0x6E) {
        LS_CHECK(buf[0] < sizeof(pmic));
        pmic[buf[0]] = buf[1];
        pmic_written[buf[0]] = true;
        return ESP_OK;
    }
    LS_CHECK((uintptr_t)dev == 0x4F && buf[0] < sizeof(ioe));
    ioe[buf[0]] = buf[1];
    if (!bl_level()) bl_was_dark = true; else if (bl_was_dark) bl_relit = true;
    if (!amp_on()) spk_was_off = true; else if (spk_was_off) spk_relit = true;
    if ((bit(0x03, TP_RST) && !bit(0x13, TP_RST)) || (bit(0x03, LCD_RST) && !bit(0x13, LCD_RST)))
        reset_pushed = true;
    if (bit(0x03, USB) && !bit(0x05, USB)) usb_low = true;
    return ESP_OK;
}
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t tx_len,
                                      uint8_t *rx, size_t rx_len, int timeout_ms)
{
    (void)timeout_ms;
    LS_CHECK(tx_len == 1 && rx_len == 1);
    *rx = (uintptr_t)dev == 0x6E ? pmic[tx[0]] : ioe[tx[0]];
    return ESP_OK;
}

esp_err_t gpio_config(const gpio_config_t *c)
{
    if ((c->pin_bit_mask & (1ULL << 1)) && c->mode != GPIO_MODE_INPUT) int_driven = true;
    return ESP_OK;
}
esp_err_t gpio_set_level(gpio_num_t g, uint32_t level) { (void)level; if (g == 1) int_driven = true; return ESP_OK; }
esp_err_t gpio_set_direction(gpio_num_t g, int mode) { (void)g; (void)mode; return ESP_OK; }
static int last_pull = -1;
esp_err_t gpio_set_pull_mode(gpio_num_t g, gpio_pull_mode_t p) { (void)g; last_pull = (int)p; return ESP_OK; }
esp_err_t gpio_get_io_config(gpio_num_t g, gpio_io_config_t *c) { (void)g; memset(c, 0, sizeof(*c)); c->pu = 1; return ESP_OK; }
int gpio_get_level(gpio_num_t g) { (void)g; return socket_pulled_up; }

LS_CASE(corep4x_capabilities_come_from_the_variant)
{
    LS_EQ_INT(LS_HAS_TOUCH, 1);
    LS_EQ_INT(LS_BOARD_BOOT_SOUND_DEFAULT, 0);
    LS_EQ_INT(LS_BOARD_BRIGHTNESS_DEFAULT, 5);
    LS_EQ_INT(LS_HAS_USB_DIAG, 1);
    LS_EQ_INT(LS_HAS_LAKE_TV, 1);
    LS_EQ_INT(LS_TV_RX_USB, 1);
}

LS_CASE(boot_goes_dark_and_silent_at_once_and_stays_so)
{
    factory_state();
    LS_CHECK(bl_level() > 0 && amp_on());
    LS_EQ_INT(ls_board_hw_early_init(), ESP_OK);
    LS_EQ_INT((int)bl_level(), 0);
    LS_CHECK(bl_was_dark && !bl_relit);
    LS_CHECK(!amp_on() && spk_was_off && !spk_relit);
}

LS_CASE(backlight_from_a_power_on_expander_never_flashes_full)
{
    LS_EQ_INT(ls_pio_init(), ESP_OK);
    LS_EQ_INT(ls_pio_release(LS_BOARD_PIO_LCD_BL, false), ESP_OK);
    ioe[0x1B] = ioe[0x1C] = 0;                     /* PWM off, pin an input */
    bl_was_dark = bl_relit = false;
    LS_EQ_INT(ls_pio_pwm(LS_BOARD_PIO_LCD_BL, 1000, 0), ESP_OK);
    LS_CHECK(!bl_relit);
    LS_EQ_INT((int)bl_level(), 0);
    LS_EQ_INT(ls_pio_pwm(LS_BOARD_PIO_LCD_BL, 1000, 50), ESP_OK);
    LS_CHECK(bl_level() > 190 && bl_level() < 220);
}

LS_CASE(a_cold_start_lights_the_screen_and_powers_the_codec)
{
    factory_state();
    LS_EQ_INT(ls_pio_init(), ESP_OK);              /* the driver knows no line yet */
    for (int b = 0; b < 14; b++) LS_EQ_INT(ls_pio_release(LS_PIO(0, b), false), ESP_OK);
    memset(ioe, 0, sizeof(ioe));
    ioe[0x13] = 0xFF; ioe[0x14] = 0x3F;            /* power-on: all open drain */
    pushes = 0;                                    /* and staying so */
    LS_EQ_INT(ls_board_hw_early_init(), ESP_OK);
    LS_EQ_INT(ls_pio_pwm(LS_BOARD_PIO_LCD_BL, 1000, 600), ESP_OK);
    LS_CHECK(level(BL) && level(0) && level(4));
    LS_CHECK(level(LCD_PWR) && level(RAIL) && level(USB));
    LS_CHECK(!level(SPK));
}

LS_CASE(rails_come_up_and_usb_power_is_cycled)
{
    factory_state();
    LS_EQ_INT(ls_board_hw_early_init(), ESP_OK);
    LS_CHECK(pmic_written[0x09] && !pmic[0x09]);
    LS_CHECK(pmic_written[0x0A] && !pmic[0x0A]);
    LS_CHECK(pmic[0x06] & 0x08);
    LS_CHECK(usb_low && bit(0x03, USB) && bit(0x05, USB));
    LS_CHECK(bit(0x05, 0) && bit(0x05, LCD_PWR) && bit(0x05, RAIL));
}

LS_CASE(resets_are_open_drain_and_released)
{
    factory_state();
    LS_EQ_INT(ls_board_hw_early_init(), ESP_OK);
    LS_CHECK(!reset_pushed);
    LS_CHECK(bit(0x05, TP_RST) && bit(0x05, LCD_RST));
    LS_CHECK(!int_driven);                         /* the CST3530 drives it */
}

LS_CASE(the_wifi_add_on_is_found_by_its_pull_ups)
{
    factory_state();
    socket_pulled_up = false;
    LS_EQ_INT(ls_board_hw_early_init(), ESP_OK);
    LS_CHECK(!ls_board_hw_c6_fitted());
    LS_EQ_INT(last_pull, (int)GPIO_PULLUP_ONLY);   /* put back as it was */
    socket_pulled_up = true;
    LS_EQ_INT(ls_board_hw_early_init(), ESP_OK);
    LS_CHECK(ls_board_hw_c6_fitted());
}

/* The motion sensor sits on the board's own I2C pair: its default pins must
   pass, or every saved map is refused at boot. Nothing else may take them. */
LS_CASE(the_boards_own_pin_map_is_accepted)
{
    char why[80] = "";
    ls_pins_load();
    for (int i = 0; i < LS_PIN_COUNT; i++) LS_CHECK(ls_pin_check((ls_pin_id_t)i, ls_pin_next((ls_pin_id_t)i), why, sizeof(why)));
    LS_CHECK(!ls_pin_check(LS_PIN_GPS_RX, LS_BOARD_I2C_SDA_GPIO, why, sizeof(why)));
    LS_CHECK(!ls_pin_check(LS_PIN_IMU_SDA, 7, why, sizeof(why)));
}
