/* SD apps and the header pins (napp_core.h, fw 0.12.0): pins by role, GPIO,
 * PWM, I2C and a UART on whatever pins the pin map gives those roles. What an
 * app set up is let go when it is unloaded (napp_hw_release). */
#include "node.h"
#include "node_napp.h"
#include "node_pins.h"
#include "node_sound.h"
#include <stdio.h>
#include <string.h>
#include "node_ui.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/uart.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define NAPP_UART UART_NUM_2   /* UART1 is the GPS */
#define PWM_N 2
#define SOUND_OWNER (-2)
#define I2C_DEVS 8

static int8_t gpio_owner[49];           /* slot + 1 that set the pin up, 0: none */
static bool gpio_out[49];
static struct { int8_t gpio, owner; } pwm[PWM_N] = {{-1, -1}, {-1, -1}};
static int uart_owner = -1;
static struct { uint8_t addr; i2c_master_dev_handle_t dev; } i2c_dev[I2C_DEVS];
static uint32_t warned[32];             /* per slot: roles already said to be unmapped */
static SemaphoreHandle_t mu;
static StaticSemaphore_t mu_storage;
static int active_buzzer = -1;

void napp_hw_init(void) { mu = xSemaphoreCreateMutexStatic(&mu_storage); }
static void lock(void) { xSemaphoreTake(mu, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(mu); }
static bool sound_owns(int p)
{
    if(active_buzzer == p) return true;
    for(int i = 0; i < PWM_N; i++)
        if(pwm[i].gpio == p && pwm[i].owner == SOUND_OWNER) return true;
    return false;
}

int napp_pin(const char *role)
{
    const int r = pins_find(role);
    const int p = pins_get(r);
    const int s = napp_slot();
    if(p < 0 && s >= 0 && s < 32 && !(warned[s] & (1u << (r < 0 ? 31 : r)))) {
        warned[s] |= 1u << (r < 0 ? 31 : r);
        if(r < 0) node_emit("AN app %s: no pin role %s in this firmware", napp_slot_name(s), role ? role : "?");
        else node_emit("AN app %s: pin role %s is not mapped (SETTINGS > PINS, or pins set %s PIN)", napp_slot_name(s), role, role);
    }
    return p;
}

/* a role an app may drive itself */
static int digital(const char *role, bool out)
{
    const int r = pins_find(role);
    if(r < 0) return -1;
    const int k = PIN_ROLES[r].kind;
    if(r == PR_KEYS_PRESS || k == PK_ADC || k == PK_SDA || k == PK_SCL || k == PK_RX || k == PK_TX) return -1;
    if(out && k == PK_IN) return -1;
    return napp_pin(role);
}

int napp_gpio_mode(const char *role, int mode)
{
    const bool out = mode == NAPP_PIN_OUT || mode == NAPP_PIN_OUT_OD;
    const int p = digital(role, out);
    if(p < 0 || p > 48) return -1;
    const gpio_config_t c = {.pin_bit_mask = 1ULL << p,
                             .mode = mode == NAPP_PIN_OUT ? GPIO_MODE_INPUT_OUTPUT : mode == NAPP_PIN_OUT_OD ? GPIO_MODE_INPUT_OUTPUT_OD : GPIO_MODE_INPUT,
                             .pull_up_en = mode == NAPP_PIN_IN_UP || mode == NAPP_PIN_OUT_OD,
                             .pull_down_en = mode == NAPP_PIN_IN_DOWN};
    lock();
    if(sound_owns(p) || gpio_config(&c) != ESP_OK) { unlock(); return -1; }
    gpio_owner[p] = (int8_t)(napp_slot() + 1);
    gpio_out[p] = out;
    unlock();
    return p;
}

int napp_gpio_set(const char *role, int level)
{
    const int p = pins_get(pins_find(role));
    if(p < 0 || p > 48 || !gpio_out[p] || gpio_owner[p] != napp_slot() + 1) return -1;
    return gpio_set_level(p, level ? 1 : 0) == ESP_OK ? 0 : -1;
}

int napp_gpio_get(const char *role)
{
    const int p = napp_pin(role);
    return p < 0 ? -1 : gpio_get_level(p);
}

static int pwm_set_locked(int p, int owner, uint32_t hz, unsigned duty)
{
    if(p < 0) return -1;
    int c = -1;
    for(int i = 0; i < PWM_N && c < 0; i++) if(pwm[i].gpio == p) c = i;
    if(active_buzzer == p || (c >= 0 && pwm[c].owner != owner)) return -3;
    if(owner == SOUND_OWNER && duty && gpio_owner[p]) return -3;
    if(!duty) {
        if(c >= 0) { ledc_stop(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(LEDC_CHANNEL_6 + c), 0); pwm[c].gpio = -1; pwm[c].owner = -1; }
        return 0;
    }
    if(hz < 20 || hz > 40000) return -2;
    for(int i = 0; i < PWM_N && c < 0; i++) if(pwm[i].gpio < 0) c = i;
    if(c < 0) return -3;
    /* 10 bits: 20 Hz .. 40 kHz on the 80 MHz clock */
    const ledc_timer_config_t t = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                                   .timer_num = (ledc_timer_t)(LEDC_TIMER_2 + c), .freq_hz = hz, .clk_cfg = LEDC_AUTO_CLK};
    if(ledc_timer_config(&t) != ESP_OK) return -4;
    const uint32_t full = 1u << 10;
    const ledc_channel_config_t ch = {.gpio_num = p, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = (ledc_channel_t)(LEDC_CHANNEL_6 + c),
                                      .timer_sel = (ledc_timer_t)(LEDC_TIMER_2 + c), .duty = full * duty / 1000, .hpoint = 0};
    if(ledc_channel_config(&ch) != ESP_OK) return -5;
    pwm[c].gpio = (int8_t)p;
    pwm[c].owner = (int8_t)owner;
    return 0;
}

int napp_pwm(const char *role, uint32_t hz, unsigned duty)
{
    const int r = pins_find(role);
    if(r < 0 || PIN_ROLES[r].kind == PK_IN) return -1;
    const int p = digital(role, true);
    lock();
    const int result = pwm_set_locked(p, napp_slot(), hz, duty > 1000 ? 1000 : duty);
    unlock();
    return result;
}

/* The native sound player and PIN DEMO share the PWM slots and GPIO lock.
   A native note releases its slot as soon as it finishes. */
int hw_buzzer_output(int pin, bool active, uint16_t hz, unsigned duty)
{
    static int idle_pin = -1;
    int result = -1;
    lock();
    if(active_buzzer >= 0 && (active_buzzer != pin || !active || !hz || !duty)) {
        gpio_set_level(active_buzzer, 0);
        active_buzzer = -1;
    }
    for(int i = 0; i < PWM_N; i++) {
        const int p = pwm[i].gpio;
        if(p >= 0 && pwm[i].owner == SOUND_OWNER && (p != pin || active || !hz || !duty)) {
            pwm_set_locked(p, SOUND_OWNER, 0, 0);
            /* Disconnect the LEDC matrix route before this slot can drive an SD app. */
            gpio_set_level(p, 0);
            esp_rom_gpio_connect_out_signal(p, SIG_GPIO_OUT_IDX, false, false);
        }
    }
    if(idle_pin >= 0 && idle_pin != pin && !gpio_owner[idle_pin]) {
        bool used = false;
        for(int i = 0; i < PWM_N; i++) used |= pwm[i].gpio == idle_pin;
        if(!used) gpio_set_direction(idle_pin, GPIO_MODE_DISABLE);
        idle_pin = -1;
    }
    if(pin < 0 || !hz || !duty || gpio_owner[pin]) goto done;
    if(active) {
        if(active_buzzer == pin) { result = 0; goto done; }
        for(int i = 0; i < PWM_N; i++) if(pwm[i].gpio == pin) goto done;
        gpio_set_level(pin, 0);
        const gpio_config_t c = {.pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_OUTPUT};
        if(gpio_config(&c) != ESP_OK) goto done;
        result = gpio_set_level(pin, 1) == ESP_OK ? 0 : -1;
        if(!result) active_buzzer = pin;
    } else {
        result = pwm_set_locked(pin, SOUND_OWNER, hz, duty);
    }
    if(!result) idle_pin = pin;
done:
    unlock();
    return result;
}

int hw_buzzer_pwm_signal(int pin)
{
    int signal = -1;
    lock();
    for(int i = 0; i < PWM_N; i++)
        if(pwm[i].gpio == pin && pwm[i].owner == SOUND_OWNER)
            signal = LEDC_LS_SIG_OUT0_IDX + LEDC_CHANNEL_6 + i;
    unlock();
    return signal;
}

static i2c_master_dev_handle_t dev_for(uint8_t addr)
{
    i2c_master_bus_handle_t bus = pins_i2c_bus(PB_USER);
    if(!bus) return NULL;
    for(int i = 0; i < I2C_DEVS; i++) if(i2c_dev[i].dev && i2c_dev[i].addr == addr) return i2c_dev[i].dev;
    for(int i = 0; i < I2C_DEVS; i++) {
        if(i2c_dev[i].dev) continue;
        const i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 400000};
        if(i2c_master_bus_add_device(bus, &dc, &i2c_dev[i].dev) != ESP_OK) { i2c_dev[i].dev = NULL; return NULL; }
        i2c_dev[i].addr = addr;
        return i2c_dev[i].dev;
    }
    /* full: the oldest goes (devices are cheap handles) */
    i2c_master_bus_rm_device(i2c_dev[0].dev);
    memmove(&i2c_dev[0], &i2c_dev[1], sizeof(i2c_dev[0]) * (I2C_DEVS - 1));
    i2c_dev[I2C_DEVS - 1].dev = NULL;
    return dev_for(addr);
}

int napp_i2c(uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn)
{
    if(addr > 0x7F) return -1;
    if(napp_pin("i2c_sda") < 0 || napp_pin("i2c_scl") < 0) return -2;
    lock();
    i2c_master_dev_handle_t d = dev_for(addr);
    esp_err_t e = ESP_FAIL;
    if(d) {
        if(wn && rn) e = i2c_master_transmit_receive(d, w, wn, r, rn, 50);
        else if(wn) e = i2c_master_transmit(d, w, wn, 50);
        else if(rn) e = i2c_master_receive(d, r, rn, 50);
        else e = ESP_OK;
    }
    unlock();
    return !d ? -3 : e == ESP_OK ? 0 : -4;
}

bool napp_i2c_probe(uint8_t addr)
{
    i2c_master_bus_handle_t bus = pins_i2c_bus(PB_USER);
    return bus && addr <= 0x7F && i2c_master_probe(bus, addr, 20) == ESP_OK;
}

int napp_uart_open(unsigned baud)
{
    const int rx = napp_pin("uart_rx"), tx = napp_pin("uart_tx");
    if(rx < 0 && tx < 0) return -1;
    lock();
    if(uart_owner >= 0) { const int o = uart_owner; unlock(); return o == napp_slot() ? 0 : -2; }
    const uart_config_t c = {.baud_rate = (int)baud, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                             .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    esp_err_t e = uart_driver_install(NAPP_UART, 2048, 0, 0, NULL, 0);
    if(!e) e = uart_param_config(NAPP_UART, &c);
    if(!e) e = uart_set_pin(NAPP_UART, tx >= 0 ? tx : UART_PIN_NO_CHANGE, rx >= 0 ? rx : UART_PIN_NO_CHANGE,
                            UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if(e) { uart_driver_delete(NAPP_UART); unlock(); return -3; }
    uart_owner = napp_slot();
    unlock();
    return 0;
}

int napp_uart_read(void *buf, unsigned n, unsigned ms)
{
    if(uart_owner < 0) return -1;
    return uart_read_bytes(NAPP_UART, buf, n, pdMS_TO_TICKS(ms));
}

int napp_uart_write(const void *buf, unsigned n)
{
    if(uart_owner < 0) return -1;
    return uart_write_bytes(NAPP_UART, buf, n);
}

static void uart_close_locked(void)
{
    if(uart_owner < 0) return;
    uart_driver_delete(NAPP_UART);
    uart_owner = -1;
}
void napp_uart_close(void)
{
    lock();
    if(uart_owner == napp_slot()) uart_close_locked();
    unlock();
}

void napp_hw_release(int slot)
{
    lock();
    if(uart_owner == slot) uart_close_locked();
    for(int i = 0; i < PWM_N; i++)
        if(pwm[i].gpio >= 0 && pwm[i].owner == slot) {
            ledc_stop(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(LEDC_CHANNEL_6 + i), 0);
            pwm[i].gpio = -1;
            pwm[i].owner = -1;
        }
    for(int p = 0; p <= 48; p++)
        if(gpio_owner[p] == slot + 1) { gpio_reset_pin(p); gpio_owner[p] = 0; gpio_out[p] = false; }
    if(slot >= 0 && slot < 32) warned[slot] = 0;
    unlock();
}

/* the roles in an app's manifest that the map leaves off: said when it is loaded */
void napp_hw_manifest(int slot, const uint8_t *img, size_t len)
{
    char roles[160];
    if(pins_elf_roles(img, len, roles, sizeof(roles)) != 1) return;
    unsigned missing = 0;
    for(char *t = strtok(roles, " "); t; t = strtok(NULL, " ")) {
        const int r = pins_find(t);
        if(r < 0) { node_emit("AN app %s: needs pin role %s, which this firmware does not know", napp_slot_name(slot), t); missing++; }
        else if(pins_get(r) < 0) {
            node_emit("AN app %s: needs pin role %s, not mapped (SETTINGS > PINS, or pins set %s PIN)", napp_slot_name(slot), t, t);
            if(slot >= 0 && slot < 32) warned[slot] |= 1u << r;
            missing++;
        }
    }
    if(missing) {
        char l[32];
        snprintf(l, sizeof(l), "%.8s: %u PIN%s UNSET", napp_slot_name(slot), missing & 0xFF, missing == 1 ? "" : "S");
        ui_log(l);
    }
}
