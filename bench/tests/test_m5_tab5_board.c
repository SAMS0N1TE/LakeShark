/* Tab5 boot against a model of its two PI4IOE5V6408 expanders: checks the
   line levels, not the calls. */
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
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdbool.h>
#include <string.h>
#include <time.h>

/* ---- the radio lock the antenna path takes; no radio here */
void ls_lora_hw_lock(void) {}
void ls_lora_hw_unlock(void) {}
bool ls_lora_send_done(void) { return true; }
ls_lora_chip_t ls_lora_fitted(void) { return LS_LORA_CHIP_NONE; }
bool lr20xx_stream_source2_active(void) { return false; }

/* ---- the bench's vTaskDelay really sleeps: time the pulses on the clock */
static unsigned now_ms_fn(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned)(t.tv_sec * 1000u + t.tv_nsec / 1000000);
}
#define now_ms now_ms_fn()

/* ---- GPIO: only the touch INT line (GPIO23) matters */
static bool int_out, int_level, int_pullup;
esp_err_t gpio_config(const gpio_config_t *c)
{
    if (c->pin_bit_mask & (1ULL << LS_BOARD_TOUCH_INT_GPIO)) {
        int_out = c->mode == GPIO_MODE_OUTPUT || c->mode == GPIO_MODE_INPUT_OUTPUT;
        int_pullup = c->pull_up_en;
    }
    return ESP_OK;
}
esp_err_t gpio_set_level(gpio_num_t g, uint32_t level)
{
    if (g == LS_BOARD_TOUCH_INT_GPIO) int_level = level != 0;
    return ESP_OK;
}
esp_err_t gpio_set_direction(gpio_num_t g, int mode) { (void)g; (void)mode; return ESP_OK; }
int gpio_get_level(gpio_num_t g) { (void)g; return 1; }
esp_err_t gpio_set_pull_mode(gpio_num_t g, gpio_pull_mode_t p) { (void)g; (void)p; return ESP_OK; }
static bool int_driven_high(void) { return int_out && int_level; }

/* ---- LDO */
static int ldo_chan, ldo_mv, ldo_calls;
esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *c, esp_ldo_channel_handle_t *out)
{
    ldo_chan = c->chan_id;
    ldo_mv = c->voltage_mv;
    ldo_calls++;
    *out = (esp_ldo_channel_handle_t)(intptr_t)1;
    return ESP_OK;
}
esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t h) { (void)h; return ESP_OK; }

/* ---- two PI4IOE5V6408 register files */
typedef struct {
    uint8_t addr;
    bool present;
    uint8_t reg[0x14];
} pio_chip_t;
static pio_chip_t chip[2] = { { .addr = 0x43 }, { .addr = 0x44 } };

static void por(pio_chip_t *c)
{
    memset(c->reg, 0, sizeof(c->reg));
    c->reg[LS_PIO_REG_ID] = 0xA2;          /* device ID bits, reset flag */
    c->reg[LS_PIO_REG_OUT_HIZ] = 0xFF;     /* outputs high-Z at power-on */
    c->reg[LS_PIO_REG_PULL_EN] = 0xFF;     /* pulls enabled ... */
    c->reg[LS_PIO_REG_PULL_UP] = 0x00;     /* ... as pull-downs */
    c->reg[LS_PIO_REG_INT_MASK] = 0xFF;
}

/* What a line actually does: 1 high, 0 low, -1 floating. `driven` says
   whether the chip is pushing it. */
static int line(const pio_chip_t *c, int bit, bool *driven)
{
    const uint8_t m = (uint8_t)(1u << bit);
    const bool out = (c->reg[LS_PIO_REG_DIR] & m) && !(c->reg[LS_PIO_REG_OUT_HIZ] & m);
    if (driven) *driven = out;
    if (out) return (c->reg[LS_PIO_REG_OUT] & m) ? 1 : 0;
    if (c->reg[LS_PIO_REG_PULL_EN] & m) return (c->reg[LS_PIO_REG_PULL_UP] & m) ? 1 : 0;
    return -1;
}

/* Watchers run after every write. */
static bool lcd_driven_high;
static int lcd_prev = -2;
static unsigned lcd_low_since, lcd_low_ms;
static bool lcd_released;
static int lcd_pulses;            /* high to low, after the line first came up */
static int tp_prev = -2;
static int tp_rises, tp_rises_int_high;
static int writes;

static void watch(void)
{
    bool driven = false;
    const int lcd = line(&chip[0], 4, &driven);
    if (lcd == 1 && driven) lcd_driven_high = true;
    if (lcd == 0 && lcd_prev != 0) lcd_low_since = now_ms;
    if (lcd == 0 && lcd_prev == 1) lcd_pulses++;
    if (lcd == 1 && lcd_prev == 0) {
        lcd_low_ms = now_ms - lcd_low_since;
        lcd_released = !driven;
    }
    lcd_prev = lcd;
    const int tp = line(&chip[0], 5, NULL);
    if (tp == 1 && tp_prev == 0) {
        tp_rises++;
        if (int_driven_high()) tp_rises_int_high++;
    }
    tp_prev = tp;
}

static pio_chip_t *by_dev(i2c_master_dev_handle_t d)
{
    const uint8_t a = (uint8_t)(intptr_t)d;
    for (int i = 0; i < 2; i++) if (chip[i].addr == a) return &chip[i];
    return NULL;
}

esp_err_t ls_i2c_probe(ls_i2c_bus_id_t b, uint8_t a, int t)
{
    (void)t;
    LS_EQ_INT(b, LS_I2C_PRIMARY);
    for (int i = 0; i < 2; i++) if (chip[i].addr == a) return chip[i].present ? ESP_OK : ESP_ERR_NOT_FOUND;
    return ESP_ERR_NOT_FOUND;
}
esp_err_t ls_i2c_device(ls_i2c_bus_id_t b, uint8_t a, uint32_t hz, i2c_master_dev_handle_t *out)
{
    (void)b; (void)hz;
    *out = (i2c_master_dev_handle_t)(intptr_t)a;
    return ESP_OK;
}
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d) { (void)d; return ESP_OK; }
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *buf, size_t n, int t)
{
    (void)t;
    pio_chip_t *c = by_dev(d);
    if (!c || !c->present) return ESP_FAIL;
    LS_EQ_INT((int)n, 2);
    writes++;
    if (buf[0] == LS_PIO_REG_ID) {
        if (buf[1] & 1) por(c);            /* software reset */
    } else if (buf[0] < sizeof(c->reg) && buf[0] != LS_PIO_REG_IN && buf[0] != LS_PIO_REG_INT_STAT) {
        c->reg[buf[0]] = buf[1];
    }
    watch();
    return ESP_OK;
}
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *tx, size_t nt,
                                      uint8_t *rx, size_t nr, int t)
{
    (void)t;
    pio_chip_t *c = by_dev(d);
    if (!c || !c->present) return ESP_FAIL;
    LS_EQ_INT((int)nt, 1);
    LS_EQ_INT((int)nr, 1);
    const uint8_t r = tx[0];
    if (r == LS_PIO_REG_IN) {
        uint8_t v = 0;
        for (int b = 0; b < 8; b++) if (line(c, b, NULL) == 1) v |= (uint8_t)(1u << b);
        *rx = v;
    } else {
        *rx = r < sizeof(c->reg) ? c->reg[r] : 0;
    }
    return ESP_OK;
}

/* Boots once for every case: first with chip 1 missing, then the retry. */
static esp_err_t missing_boot, first_boot;
static bool ready_while_missing;
static bool booted;
static void boot_once(void)
{
    if (booted) return;
    booted = true;
    for (int i = 0; i < 2; i++) { chip[i].present = true; por(&chip[i]); }
    chip[1].present = false;
    missing_boot = ls_board_hw_early_init();
    ready_while_missing = ls_pio_ready();
    chip[1].present = true;
    first_boot = ls_board_hw_early_init();
}

LS_CASE(tab5_capabilities_come_from_the_variant)
{
    LS_EQ_INT(LS_HAS_TOUCH, 1);           /* touch reset on chip 0 P5 */
    LS_EQ_INT(LS_HAS_C6, 1);              /* GPIO15 */
    LS_EQ_INT(LS_HAS_C6_OTA, 0);          /* the factory C6 image has no second slot */
    LS_EQ_INT(LS_HAS_SDIO, 1);
    LS_EQ_INT(LS_HAS_IO_EXPANDER, 0);     /* not the XL9535 path */
    LS_EQ_INT(LS_HAS_KEYBOARD, 0);
    LS_CHECK(ls_pins_runtime());
}

LS_CASE(boot_leaves_both_expanders_in_the_vendor_state)
{
    boot_once();
    LS_EQ_INT(first_boot, ESP_OK);
    LS_CHECK(ls_pio_ready());
    LS_EQ_INT(chip[0].reg[LS_PIO_REG_DIR], 0x6F);       /* LCD reset left to the pull-up */
    LS_EQ_INT(chip[0].reg[LS_PIO_REG_OUT], 0x66);
    LS_EQ_INT(chip[0].reg[LS_PIO_REG_OUT_HIZ], 0x00);
    LS_EQ_INT(chip[0].reg[LS_PIO_REG_PULL_UP], 0x7F);
    LS_EQ_INT(chip[1].reg[LS_PIO_REG_DIR], 0xB9);
    LS_EQ_INT(chip[1].reg[LS_PIO_REG_OUT], 0x89);       /* C6 power, USB-A 5 V, charging */
    LS_EQ_INT(chip[1].reg[LS_PIO_REG_OUT_HIZ], 0x06);
    LS_EQ_INT(chip[1].reg[LS_PIO_REG_INT_MASK], 0xBF);  /* charge status interrupt only */

    /* What the lines do, read through the model. */
    LS_EQ_INT(line(&chip[0], 1, NULL), 1);   /* speaker amp on */
    LS_EQ_INT(line(&chip[0], 4, NULL), 1);   /* LCD out of reset */
    LS_EQ_INT(line(&chip[0], 5, NULL), 1);   /* touch out of reset */
    LS_EQ_INT(line(&chip[1], 0, NULL), 1);   /* C6 powered */
    LS_EQ_INT(line(&chip[1], 4, NULL), 0);   /* power-off pulse line idle low */
    LS_EQ_INT(line(&chip[1], 7, NULL), 1);   /* charging enabled */

    /* The driver's shadow agrees with the chip. */
    LS_EQ_INT(ls_pio_state(LS_BOARD_PIO_C6_PWR), 1);
    LS_EQ_INT(ls_pio_state(LS_BOARD_PIO_LCD_RST), -1);
    LS_EQ_INT(ls_pio_state(LS_BOARD_PIO_SPK_EN), 1);
}

LS_CASE(lcd_reset_is_pulsed_low_and_never_driven_high)
{
    boot_once();
    LS_CHECK_MSG(!lcd_driven_high, "the LCD reset was pushed high: the vendor never drives it");
    LS_CHECK(lcd_released);
    LS_CHECK_MSG(lcd_low_ms >= 9, "LCD reset low for less than the vendor's 10 ms");
}

LS_CASE(touch_reset_rises_while_int_is_held_high)
{
    boot_once();
    LS_CHECK(tp_rises >= 1);
    LS_EQ_INT(tp_rises_int_high, tp_rises);
    LS_CHECK_MSG(!int_out, "GPIO23 left as an output after boot: the touch interrupt needs it as input");
    LS_CHECK(int_pullup);

    /* A later touch reset (the panel driver's) keeps the strap too. */
    const int before = tp_rises;
    LS_EQ_INT(ls_board_hw_touch_reset(), ESP_OK);
    LS_EQ_INT(tp_rises, before + 1);
    LS_EQ_INT(tp_rises_int_high, tp_rises);
    LS_CHECK(!int_out);
    LS_EQ_INT(line(&chip[0], 5, NULL), 1);
}

LS_CASE(ldo4_held_on_for_gpio39_to_48)
{
    boot_once();
    LS_EQ_INT(ldo_chan, 4);
    LS_EQ_INT(ldo_mv, 3300);
    const int n = ldo_calls;
    LS_EQ_INT(ls_board_hw_early_init(), ESP_OK);     /* a second call keeps the one handle */
    LS_EQ_INT(ldo_calls, n);
}

LS_CASE(a_missing_expander_is_reported_and_retried)
{
    boot_once();
    LS_EQ_INT(missing_boot, ESP_ERR_NOT_FOUND);
    LS_CHECK(!ready_while_missing);
    LS_EQ_INT(first_boot, ESP_OK);
    /* The retry did not pulse the LCD reset a second time. */
    LS_EQ_INT(lcd_pulses, 1);
    /* After boot the lines can be driven: C6 power off and back on. */
    LS_EQ_INT(ls_pio_drive(LS_BOARD_PIO_C6_PWR, false), ESP_OK);
    LS_EQ_INT(line(&chip[1], 0, NULL), 0);
    LS_EQ_INT(ls_pio_drive(LS_BOARD_PIO_C6_PWR, true), ESP_OK);
    LS_EQ_INT(line(&chip[1], 0, NULL), 1);
}

LS_CASE(board_c6_control_is_gpio15)
{
    LS_EQ_INT(LS_BOARD_C6_EN_GPIO, 15);
    LS_EQ_INT(ls_board_hw_c6_enable(true), ESP_OK);
}

LS_CASE(default_addon_pins_pass_and_board_lines_are_refused)
{
    int table[LS_PIN_COUNT];
    for (int i = 0; i < LS_PIN_COUNT; i++) table[i] = ls_pin_default((ls_pin_id_t)i);
    LS_EQ_INT(table[LS_PIN_GPS_RX], 7);
    LS_EQ_INT(table[LS_PIN_LORA_RST], 45);
    LS_EQ_INT(table[LS_PIN_LINK_TX], 52);
    char why[48];
    for (int i = 0; i < LS_PIN_COUNT; i++)
        LS_CHECK_MSG(ls_pins_check_in(table, (ls_pin_id_t)i, why, sizeof(why)), why);

    static const int own[] = { 37, 22, 15, 43, 30, 14, 0, 12, 23, 31, 24 };
    for (unsigned i = 0; i < sizeof(own) / sizeof(own[0]); i++)
        LS_CHECK_MSG(ls_pin_board_own(own[i]), "a board line was offered to add-ons");
    static const int free_pins[] = { 7, 6, 5, 18, 19, 4, 3, 45, 16, 53, 54, 17, 52, 2, 46, 47, 48 };
    for (unsigned i = 0; i < sizeof(free_pins) / sizeof(free_pins[0]); i++)
        LS_CHECK_MSG(!ls_pin_board_own(free_pins[i]), "an add-on pin is marked as the board's");

    /* Moving the GPS onto the backlight is refused with a reason. */
    table[LS_PIN_GPS_RX] = 22;
    LS_CHECK(!ls_pins_check_in(table, LS_PIN_GPS_RX, why, sizeof(why)));
    LS_CHECK(strstr(why, "board") != NULL);
    /* Onto a free header pin it is fine. */
    table[LS_PIN_GPS_RX] = 47;
    LS_CHECK(ls_pins_check_in(table, LS_PIN_GPS_RX, why, sizeof(why)));
}
