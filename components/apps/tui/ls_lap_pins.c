/* See ls_lap_pins.h. The lap_pin_* calls, the card file and the pins'
   hardware. One app context at a time holds pin hardware; it is all put back
   when that context closes. */
#include "../../../app-sdk/include/lakeshark_app.h"
#include "ls_lap_pins.h"
#include "ls_lap_context.h"
#include "ls_board.h"
#include "esp_timer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/uart.h"
/* The ADC driver is 5.6 KB the universal image does not have room for; there
   this file is a firmware module (modules.json "pins") and can only call
   what the image already links, so lap_pin_adc answers LAP_PIN_ENOTSUP. */
#if defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES && __has_include("ls_mod_config.h")
#include "ls_mod_config.h"
#endif
#ifndef LS_MOD_HAS_PINS
#define UPIN_ADC 1
#include "esp_adc/adc_oneshot.h"
#endif
#include "esp_ldo_regulator.h"
#include "esp_rom_sys.h"
#include "ls_i2c.h"
#if defined(LS_BOARD_PINS_RUNTIME) && LS_BOARD_PINS_RUNTIME
#include "ls_pins.h"
#endif
#ifdef LS_BOARD_LORA_CON1_CS
#include "ls_lora_port.h"
#endif
#endif

/* ----------------------------------------------------- what this boot uses */

#ifdef ESP_PLATFORM
static bool ldo4_on(void)
{
    static esp_ldo_channel_handle_t h;
    static bool tried;
    if (!tried) {
        tried = true;
        const esp_ldo_channel_config_t c = { .chan_id = 4, .voltage_mv = 3300 };
        if (esp_ldo_acquire_channel(&c, &h) != ESP_OK) h = NULL;
    }
    return h != NULL;
}

static const char *dyn(int g, int role)
{
    static char why[24];
#if defined(LS_BOARD_PINS_RUNTIME) && LS_BOARD_PINS_RUNTIME
    /* the Nano's wiring table: this boot's pin and the saved one */
    for (int i = 0; i < LS_PIN_COUNT; i++) {
        if (ls_pin((ls_pin_id_t)i) != g && ls_pin_next((ls_pin_id_t)i) != g) continue;
        const ls_upin_kind_t k = ls_upin_kind(role);
        if ((i == LS_PIN_IMU_SDA && k == LS_UPK_SDA) || (i == LS_PIN_IMU_SCL && k == LS_UPK_SCL)) continue;
        snprintf(why, sizeof(why), "wiring %s", ls_pin_info((ls_pin_id_t)i)->key);
        return why;
    }
#endif
#ifdef LS_BOARD_LORA_CON1_CS
    /* a LoRa module on the header: the spi.* roles are its lines */
    const ls_lora_port_t *p = ls_lora_port();
    if (p && p->header && (role < LS_UP_SPI_CS || role > LS_UP_SPI_RST) &&
        (g == p->cs || g == p->busy || g == p->rst || g == p->irq_gpio))
        return "LoRa module on the header";
#endif
    (void)role; (void)why;
    if (ls_upin_ldo4(g) && !ldo4_on()) return "needs LDO 4 at 3.3 V (held at another voltage)";
    return NULL;
}
#endif

void ls_lap_pins_boot(void)
{
#ifdef ESP_PLATFORM
    ls_upin_set_dyn(dyn);
#endif
    ls_upin_load();
}

void ls_lap_pins_note(const char *roles, char *out, size_t n)
{
    out[0] = 0;
    size_t k = 0;
    for (const char *p = roles; *p; ) {
        while (*p == ' ') p++;
        const char *s = p;
        while (*p && *p != ' ') p++;
        if (p == s) break;
        const int r = ls_upin_find(s, (size_t)(p - s));
        if (r >= 0 && ls_upin_get(r) >= 0) continue;
        if (!k) k = (size_t)snprintf(out, n, "Not mapped:");
        if (k < n) k += (size_t)snprintf(out + k, n - k, " %.*s", (int)(p - s), s);
    }
    if (k && k < n) snprintf(out + k, n - k, ". Set them in PINS.");
}

/* --------------------------------------------------------------- hardware */

static int8_t s_owner = -1;          /* context holding pin hardware, -1 none */
static uint64_t s_used;              /* GPIOs an app set up */
__attribute__((unused)) static uint64_t s_test;  /* GPIOs the PINS test set up; the host build never drives one */

#ifdef ESP_PLATFORM
#define UBIT(g) (1ULL << (g))
static void hw_release(uint64_t *mask)
{
    for (int g = 0; g <= LS_UPIN_GPIO_MAX; g++)
        if (*mask & UBIT(g)) gpio_reset_pin((gpio_num_t)g);
    *mask = 0;
}

static int hw_mode(uint64_t *mask, int g, int mode)
{
    gpio_config_t c = { .pin_bit_mask = UBIT(g) };
    c.mode = mode == LAP_PIN_OUTPUT ? GPIO_MODE_INPUT_OUTPUT
           : mode == LAP_PIN_OPEN_DRAIN ? GPIO_MODE_INPUT_OUTPUT_OD : GPIO_MODE_INPUT;
    c.pull_up_en = mode == LAP_PIN_PULLUP || mode == LAP_PIN_OPEN_DRAIN;
    c.pull_down_en = mode == LAP_PIN_PULLDOWN;
    if (gpio_config(&c) != ESP_OK) return LAP_PIN_EIO;
    *mask |= UBIT(g);
    return 0;
}

/* PWM: channels 4-7, timers 0 and 3 (the panel and keyboard backlights
   have 1 and 2). */
static struct { int8_t g, timer; uint32_t hz; } s_pwm[4] = { { -1 }, { -1 }, { -1 }, { -1 } };
static uint32_t s_timer_hz[2];
static uint8_t s_timer_users[2];

static void pwm_stop(int i)
{
    if (s_pwm[i].g < 0) return;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(4 + i), 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(4 + i));
    s_timer_users[s_pwm[i].timer]--;
    gpio_reset_pin((gpio_num_t)s_pwm[i].g);
    s_pwm[i].g = -1;
}

static int hw_pwm(int g, uint32_t hz, uint16_t duty)
{
    int i = 0;
    while (i < 4 && s_pwm[i].g != g) i++;
    if (!hz) { if (i < 4) pwm_stop(i); return 0; }
    const int bits = hz <= 2000 ? 13 : hz <= 40000 ? 10 : 7;
    if (hz > 600000) return LAP_PIN_EINVAL;
    const uint32_t d = (uint32_t)(((uint64_t)duty * ((1u << bits) - 1) + 32767) / 65535);
    if (i < 4 && s_pwm[i].hz == hz) {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(4 + i), d);
        return ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(4 + i)) == ESP_OK ? 0 : LAP_PIN_EIO;
    }
    if (i < 4) pwm_stop(i);
    for (i = 0; i < 4 && s_pwm[i].g >= 0; i++) { }
    if (i == 4) return LAP_PIN_EBUSY;
    int t = 0;
    while (t < 2 && s_timer_users[t] && s_timer_hz[t] != hz) t++;
    if (t == 2) return LAP_PIN_EBUSY;                  /* two other frequencies in use */
    const ledc_timer_t timer = t ? LEDC_TIMER_3 : LEDC_TIMER_0;
    if (!s_timer_users[t]) {
        const ledc_timer_config_t tc = { .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = (ledc_timer_bit_t)bits,
                                         .timer_num = timer, .freq_hz = hz, .clk_cfg = LEDC_AUTO_CLK };
        if (ledc_timer_config(&tc) != ESP_OK) return LAP_PIN_EINVAL;
        s_timer_hz[t] = hz;
    }
    const ledc_channel_config_t cc = { .gpio_num = g, .speed_mode = LEDC_LOW_SPEED_MODE,
                                       .channel = (ledc_channel_t)(4 + i), .timer_sel = timer, .duty = d };
    if (ledc_channel_config(&cc) != ESP_OK) return LAP_PIN_EIO;
    s_timer_users[t]++;
    s_pwm[i].g = (int8_t)g; s_pwm[i].timer = (int8_t)t; s_pwm[i].hz = hz;
    return 0;
}

static int hw_adc(int g)
{
#ifndef UPIN_ADC
    (void)g;
    return LAP_PIN_ENOTSUP;
#else
    static adc_oneshot_unit_handle_t unit[2];
    adc_unit_t u;
    adc_channel_t ch;
    if (adc_oneshot_io_to_channel(g, &u, &ch) != ESP_OK || u > ADC_UNIT_2) return LAP_PIN_EINVAL;
    if (!unit[u]) {
        const adc_oneshot_unit_init_cfg_t uc = { .unit_id = u };
        if (adc_oneshot_new_unit(&uc, &unit[u]) != ESP_OK) return LAP_PIN_EBUSY;
    }
    const adc_oneshot_chan_cfg_t cc = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12 };
    int raw = 0;
    if (adc_oneshot_config_channel(unit[u], ch, &cc) != ESP_OK || adc_oneshot_read(unit[u], ch, &raw) != ESP_OK)
        return LAP_PIN_EIO;
    return raw * 3300 / 4095;
#endif
}

/* I2C clocked by the CPU on any two pins (the P4's own controllers belong
   to the board), about 100 kHz, open drain with the internal pull-ups. */
static int8_t s_sda = -1, s_scl = -1;
static void bb_scl(int v)
{
    gpio_set_level((gpio_num_t)s_scl, v);
    esp_rom_delay_us(4);
    for (int i = 0; v && i < 250 && !gpio_get_level((gpio_num_t)s_scl); i++) esp_rom_delay_us(4);   /* stretch */
}
static void bb_sda(int v) { gpio_set_level((gpio_num_t)s_sda, v); esp_rom_delay_us(1); }
static void bb_start(void) { bb_sda(1); bb_scl(1); bb_sda(0); bb_scl(0); }
static void bb_stop(void) { bb_sda(0); bb_scl(1); bb_sda(1); }
static bool bb_write(uint8_t b)
{
    for (int i = 7; i >= 0; i--) { bb_sda((b >> i) & 1); bb_scl(1); bb_scl(0); }
    bb_sda(1);
    bb_scl(1);
    const bool ack = !gpio_get_level((gpio_num_t)s_sda);
    bb_scl(0);
    return ack;
}
static uint8_t bb_read(bool more)
{
    uint8_t b = 0;
    bb_sda(1);
    for (int i = 0; i < 8; i++) { bb_scl(1); b = (uint8_t)(b << 1 | gpio_get_level((gpio_num_t)s_sda)); bb_scl(0); }
    bb_sda(!more);
    bb_scl(1);
    bb_scl(0);
    return b;
}
static bool board_bus(int sda, int scl) { return sda == LS_BOARD_I2C_SDA_GPIO && scl == LS_BOARD_I2C_SCL_GPIO; }

static int i2c_xfer(int sda, int scl, uint8_t addr, const uint8_t *tx, size_t tn, uint8_t *rx, size_t rn)
{
    if (board_bus(sda, scl)) {
        if (!tn && !rn) return ls_i2c_probe(LS_I2C_PRIMARY, addr, 20) == ESP_OK ? 0 : LAP_PIN_EIO;
        i2c_master_dev_handle_t dev;
        if (ls_i2c_device(LS_I2C_PRIMARY, addr, 100000, &dev) != ESP_OK) return LAP_PIN_EIO;
        /* the board's controller: a read goes after a register write */
        esp_err_t e = tn && rn ? i2c_master_transmit_receive(dev, tx, tn, rx, rn, 50)
                    : rn ? ESP_ERR_NOT_SUPPORTED : i2c_master_transmit(dev, tx, tn, 50);
        i2c_master_bus_rm_device(dev);
        return e == ESP_OK ? 0 : LAP_PIN_EIO;
    }
    s_sda = (int8_t)sda; s_scl = (int8_t)scl;
    bool ok = true;
    if (tn || !rn) {
        bb_start();
        ok = bb_write((uint8_t)(addr << 1));
        for (size_t i = 0; ok && i < tn; i++) ok = bb_write(tx[i]);
    }
    if (ok && rn) {
        bb_start();
        ok = bb_write((uint8_t)(addr << 1 | 1));
        for (size_t i = 0; ok && i < rn; i++) rx[i] = bb_read(i + 1 < rn);
    }
    bb_stop();
    return ok ? 0 : LAP_PIN_EIO;
}

static int i2c_setup(uint64_t *mask, int sda, int scl)
{
    if (board_bus(sda, scl)) return 0;
    if (hw_mode(mask, sda, LAP_PIN_OPEN_DRAIN) || hw_mode(mask, scl, LAP_PIN_OPEN_DRAIN)) return LAP_PIN_EIO;
    gpio_set_level((gpio_num_t)sda, 1);
    gpio_set_level((gpio_num_t)scl, 1);
    return 0;
}
#endif

/* ------------------------------------------------------------ the test */

int ls_upin_test_level(int g, int level, int pull)
{
#ifdef ESP_PLATFORM
    if (s_owner >= 0) return LAP_PIN_EBUSY;
    if (g < 0 || ls_upin_blocked(g, level < 0 ? LS_UP_BTN1 : LS_UP_LED1)) return LAP_PIN_EINVAL;
    if (level >= 0) {
        if (!(s_test & UBIT(g)) && hw_mode(&s_test, g, LAP_PIN_OUTPUT)) return LAP_PIN_EIO;
        gpio_set_level((gpio_num_t)g, level);
        esp_rom_delay_us(5);
        return gpio_get_level((gpio_num_t)g);       /* the pad, read back */
    }
    if (hw_mode(&s_test, g, pull)) return LAP_PIN_EIO;
    return gpio_get_level((gpio_num_t)g);
#else
    /* the simulator: an output reads back what it drives, an input its pull */
    if (g < 0) return LAP_PIN_EINVAL;
    if (level < 0 && getenv("LSSIM_PINS")) {
        /* wires to look at: a button on 26, data on 32, a slow square on 53 */
        static uint32_t n;
        const uint32_t s = (uint32_t)(esp_timer_get_time() / 50000);
        if (g == 26) return s % 40 < 34;
        if (g == 32) return s % 23 < 9 ? (n = n * 1103515245u + 12345u) >> 30 & 1 : 1;
        if (g == 53) return s / 10 & 1;
    }
    return level >= 0 ? level : pull == LAP_PIN_PULLUP;
#endif
}

int ls_upin_test_adc(int g)
{
#ifdef ESP_PLATFORM
    if (s_owner >= 0) return LAP_PIN_EBUSY;
    if (g < 0 || ls_upin_blocked(g, LS_UP_ADC1)) return LAP_PIN_EINVAL;
    s_test |= UBIT(g);
    return hw_adc(g);
#else
    (void)g;
    return LAP_PIN_ENOTSUP;
#endif
}

int ls_upin_test_i2c_scan(int sda, int scl, uint8_t *found, int max)
{
#ifdef ESP_PLATFORM
    if (s_owner >= 0) return LAP_PIN_EBUSY;
    if (sda < 0 || scl < 0 || ls_upin_blocked(sda, LS_UP_I2C_SDA) || ls_upin_blocked(scl, LS_UP_I2C_SCL))
        return LAP_PIN_EINVAL;
    if (i2c_setup(&s_test, sda, scl)) return LAP_PIN_EIO;
    int n = 0;
    for (uint8_t a = 0x08; a < 0x78 && n < max; a++)
        if (board_bus(sda, scl) ? ls_i2c_probe(LS_I2C_PRIMARY, a, 10) == ESP_OK : !i2c_xfer(sda, scl, a, NULL, 0, NULL, 0))
            found[n++] = a;
    return n;
#else
    (void)found; (void)max;
    return sda < 0 || scl < 0 ? LAP_PIN_EINVAL : 0;    /* the simulator's bus is empty */
#endif
}

void ls_upin_test_end(void)
{
#ifdef ESP_PLATFORM
    hw_release(&s_test);
#endif
}

/* ------------------------------------------------------------ the calls */

static int role_pin(const char *role)
{
    if (!role) return LAP_PIN_ENOMAP;
    const int r = ls_upin_find(role, strlen(role));
    return r < 0 ? LAP_PIN_ENOMAP : ls_upin_get(r);
}

/* The pin of `role` for this context, which takes the pin hardware. */
static int take(const char *role)
{
    const int g = role_pin(role);
    if (g < 0) return LAP_PIN_ENOMAP;
    const int c = (int)ls_lap_context_index();
    if (s_owner >= 0 && s_owner != c) return LAP_PIN_EBUSY;
    s_owner = (int8_t)c;
#ifdef ESP_PLATFORM
    if (s_test) hw_release(&s_test);
#endif
    return g;
}

int lap_pin_get(const char *role) { return role_pin(role); }

#ifdef ESP_PLATFORM
static struct { int8_t sda, scl; bool open; } s_i2c;
static struct { int8_t port; } s_uart = { -1 };

int lap_pin_mode(const char *role, int mode)
{
    const int g = take(role);
    if (g < 0) return g;
    if (mode < LAP_PIN_INPUT || mode > LAP_PIN_OPEN_DRAIN) return LAP_PIN_EINVAL;
    return hw_mode(&s_used, g, mode);
}

int lap_pin_write(const char *role, int level)
{
    const int g = take(role);
    if (g < 0) return g;
    if (!(s_used & UBIT(g)) && hw_mode(&s_used, g, LAP_PIN_OUTPUT)) return LAP_PIN_EIO;
    return gpio_set_level((gpio_num_t)g, level != 0) == ESP_OK ? 0 : LAP_PIN_EIO;
}

int lap_pin_read(const char *role)
{
    const int g = take(role);
    if (g < 0) return g;
    if (!(s_used & UBIT(g)) && hw_mode(&s_used, g, LAP_PIN_PULLUP)) return LAP_PIN_EIO;
    return gpio_get_level((gpio_num_t)g);
}

int lap_pin_pwm(const char *role, uint32_t hz, uint16_t duty)
{
    const int g = take(role);
    if (g < 0) return g;
    s_used &= ~UBIT(g);                  /* LEDC owns the pad now; pwm_stop resets it */
    return hw_pwm(g, hz, duty);
}

int lap_pin_adc(const char *role)
{
    const int g = take(role);
    if (g < 0) return g;
    s_used |= UBIT(g);
    return hw_adc(g);
}

int lap_pin_i2c_open(const char *bus, uint32_t hz)
{
    (void)hz;
    char a[16], b[16];
    snprintf(a, sizeof(a), "%.10s.sda", bus ? bus : "");
    snprintf(b, sizeof(b), "%.10s.scl", bus ? bus : "");
    const int sda = take(a), scl = take(b);
    if (sda < 0) return sda;
    if (scl < 0) return scl;
    if (s_i2c.open) return LAP_PIN_EBUSY;
    const int e = i2c_setup(&s_used, sda, scl);
    if (e) return e;
    s_i2c.sda = (int8_t)sda; s_i2c.scl = (int8_t)scl; s_i2c.open = true;
    return 0;
}

int lap_pin_i2c_xfer(int h, uint8_t addr, const void *tx, size_t tn, void *rx, size_t rn)
{
    if (h != 0 || !s_i2c.open || s_owner != (int)ls_lap_context_index()) return LAP_PIN_EINVAL;
    if (addr > 0x7f || (tn && !tx) || (rn && !rx) || tn > 4096 || rn > 4096) return LAP_PIN_EINVAL;
    return i2c_xfer(s_i2c.sda, s_i2c.scl, addr, tx, tn, rx, rn);
}

int lap_pin_i2c_close(int h)
{
    if (h != 0 || !s_i2c.open) return LAP_PIN_EINVAL;
    s_i2c.open = false;
    return 0;
}

int lap_pin_uart_open(const char *port, uint32_t baud)
{
    char a[16], b[16];
    snprintf(a, sizeof(a), "%.10s.rx", port ? port : "");
    snprintf(b, sizeof(b), "%.10s.tx", port ? port : "");
    const int rx = role_pin(a), tx = role_pin(b);
    if (rx < 0 && tx < 0) return LAP_PIN_ENOMAP;
    if (s_uart.port >= 0) return LAP_PIN_EBUSY;
    if (baud < 300 || baud > 3000000) return LAP_PIN_EINVAL;
    if ((rx >= 0 && take(a) < 0) || (tx >= 0 && take(b) < 0)) return LAP_PIN_EBUSY;
    for (int u = SOC_UART_HP_NUM - 1; u > 0; u--) {      /* HP ports, never UART0 (the console) */
        if (uart_is_driver_installed((uart_port_t)u)) continue;
        const uart_config_t c = { .baud_rate = (int)baud, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                                  .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
                                  .source_clk = UART_SCLK_DEFAULT };
        if (uart_driver_install((uart_port_t)u, 1024, 0, 0, NULL, 0) != ESP_OK) continue;
        if (uart_param_config((uart_port_t)u, &c) != ESP_OK ||
            uart_set_pin((uart_port_t)u, tx >= 0 ? tx : UART_PIN_NO_CHANGE, rx >= 0 ? rx : UART_PIN_NO_CHANGE,
                         UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
            uart_driver_delete((uart_port_t)u);
            return LAP_PIN_EIO;
        }
        if (rx >= 0) s_used |= UBIT(rx);
        if (tx >= 0) s_used |= UBIT(tx);
        s_uart.port = (int8_t)u;
        return 0;
    }
    return LAP_PIN_EBUSY;
}

int lap_pin_uart_write(int h, const void *data, size_t len)
{
    if (h != 0 || s_uart.port < 0 || (len && !data)) return LAP_PIN_EINVAL;
    const int n = uart_write_bytes((uart_port_t)s_uart.port, data, len);
    return n < 0 ? LAP_PIN_EIO : n;
}

int lap_pin_uart_read(int h, void *buf, size_t cap)
{
    if (h != 0 || s_uart.port < 0 || (cap && !buf)) return LAP_PIN_EINVAL;
    const int n = uart_read_bytes((uart_port_t)s_uart.port, buf, cap, 0);
    return n < 0 ? LAP_PIN_EIO : n;
}

int lap_pin_uart_close(int h)
{
    if (h != 0 || s_uart.port < 0) return LAP_PIN_EINVAL;
    uart_driver_delete((uart_port_t)s_uart.port);
    s_uart.port = -1;
    return 0;
}

void ls_lap_pins_end(void)
{
    if (s_owner < 0 || s_owner != (int)ls_lap_context_index()) return;
    if (s_uart.port >= 0) lap_pin_uart_close(0);
    s_i2c.open = false;
    for (int i = 0; i < 4; i++) pwm_stop(i);
    hw_release(&s_used);
    s_owner = -1;
}
#else
/* The simulator: the map is real (sdcard/lakeshark/pins.txt beside it), a
   level written reads back, the ADC reads mid scale, and there is no bus. */
static uint64_t s_level;
int lap_pin_mode(const char *role, int mode)
{
    const int g = take(role);
    return g < 0 ? g : mode < LAP_PIN_INPUT || mode > LAP_PIN_OPEN_DRAIN ? LAP_PIN_EINVAL : 0;
}
int lap_pin_write(const char *role, int level)
{
    const int g = take(role);
    if (g < 0) return g;
    s_used |= 1ULL << g;
    if (level) s_level |= 1ULL << g; else s_level &= ~(1ULL << g);
    return 0;
}
int lap_pin_read(const char *role)
{
    const int g = take(role);
    return g < 0 ? g : (s_used >> g) & 1 ? (int)((s_level >> g) & 1) : 1;
}
int lap_pin_pwm(const char *role, uint32_t hz, uint16_t duty) { (void)hz; (void)duty; const int g = take(role); return g < 0 ? g : 0; }
int lap_pin_adc(const char *role) { const int g = take(role); return g < 0 ? g : 1650; }
int lap_pin_i2c_open(const char *bus, uint32_t hz) { (void)bus; (void)hz; return LAP_PIN_ENOTSUP; }
int lap_pin_i2c_xfer(int h, uint8_t a, const void *t, size_t tn, void *r, size_t rn)
{ (void)h; (void)a; (void)t; (void)tn; (void)r; (void)rn; return LAP_PIN_ENOTSUP; }
int lap_pin_i2c_close(int h) { (void)h; return LAP_PIN_EINVAL; }
int lap_pin_uart_open(const char *port, uint32_t baud) { (void)port; (void)baud; return LAP_PIN_ENOTSUP; }
int lap_pin_uart_write(int h, const void *d, size_t n) { (void)h; (void)d; (void)n; return LAP_PIN_EINVAL; }
int lap_pin_uart_read(int h, void *b, size_t n) { (void)h; (void)b; (void)n; return LAP_PIN_EINVAL; }
int lap_pin_uart_close(int h) { (void)h; return LAP_PIN_EINVAL; }
void ls_lap_pins_end(void)
{
    if (s_owner < 0 || s_owner != (int)ls_lap_context_index()) return;
    s_used = s_level = 0;
    s_owner = -1;
}
#endif
