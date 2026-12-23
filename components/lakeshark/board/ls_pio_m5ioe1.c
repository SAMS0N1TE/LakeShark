/* SPDX-License-Identifier: GPL-3.0-or-later
 * ls_pio.h over one M5Stack M5IOE1 (LS_BOARD_PIO_M5IOE1): 14 lines, open
 * drain or push-pull, and four PWM outputs. Register facts from M5Stack's
 * M5IOE1 driver (MIT) and M5GFX. */
#include "ls_pio.h"
#include "ls_board.h"

#if defined(LS_BOARD_PIO_M5IOE1)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ls_i2c.h"

static const char *TAG = "pio";

#define I2C_HZ      100000
#define I2C_TIMEOUT 50
#define N_BITS      14

/* Each register is a low byte for IO1..IO8 and the next one for IO9..IO14.
   Mode 1 is output, drive 1 is open drain. */
#define R_MODE    0x03
#define R_OUT     0x05
#define R_IN      0x07
#define R_PU      0x09
#define R_DRV     0x13
#define R_PWM1    0x1B
#define R_I2C_CFG 0x23
#define R_PWM_HZ  0x25

static const uint8_t ADDRS[] = LS_BOARD_PIO_ADDRS;
#define ADDR (ADDRS[0])
static i2c_master_dev_handle_t s_dev;
static SemaphoreHandle_t s_lock;
static bool s_ok;
static uint16_t s_mode, s_out, s_pu, s_drv, s_pwm_hz;
static uint16_t s_weak;            /* driven high, low until the pull-up came on */

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    const uint8_t buf[2] = { reg, val };
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 3 && err != ESP_OK; i++)
        err = i2c_master_transmit(s_dev, buf, sizeof(buf), I2C_TIMEOUT);
    return err;
}

static esp_err_t rd16(uint8_t reg, uint16_t *out)
{
    uint8_t v[2] = { 0, 0 };
    for (int b = 0; b < 2; b++) {
        const uint8_t r = (uint8_t)(reg + b);
        esp_err_t err = ESP_FAIL;
        for (int i = 0; i < 3 && err != ESP_OK; i++)
            err = i2c_master_transmit_receive(s_dev, &r, 1, &v[b], 1, I2C_TIMEOUT);
        if (err != ESP_OK) return err;
    }
    *out = (uint16_t)(v[0] | v[1] << 8);
    return ESP_OK;
}

/* The byte of a register pair that holds this bit. */
static esp_err_t put(uint8_t reg, uint16_t shadow, int bit)
{
    return bit >= 8 ? wr(reg + 1, (uint8_t)(shadow >> 8)) : wr(reg, (uint8_t)shadow);
}

static void set(uint16_t *shadow, int bit, bool on)
{
    *shadow = (uint16_t)(on ? *shadow | 1u << bit : *shadow & ~(1u << bit));
}

static esp_err_t chip_up(void)
{
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 5 && err != ESP_OK; attempt++) {
        err = ls_i2c_probe(LS_I2C_PRIMARY, ADDR, I2C_TIMEOUT);
        if (err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "no M5IOE1 at 0x%02X", ADDR);
        return ESP_ERR_NOT_FOUND;
    }
    if (!s_dev && (err = ls_i2c_device(LS_I2C_PRIMARY, ADDR, I2C_HZ, &s_dev)) != ESP_OK) return err;
    /* Its I2C sleeps when idle and then misses the transfer that wakes it. */
    err = wr(R_I2C_CFG, 0x00);
    if (err == ESP_OK) err = rd16(R_MODE, &s_mode);
    if (err == ESP_OK) err = rd16(R_OUT, &s_out);
    if (err == ESP_OK) err = rd16(R_PU, &s_pu);
    if (err == ESP_OK) err = rd16(R_DRV, &s_drv);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "0x%02X answered but its registers did not", ADDR);
        return err;
    }
    s_ok = true;
    ESP_LOGI(TAG, "M5IOE1 0x%02X up: mode=%04X out=%04X drv=%04X", ADDR, s_mode, s_out, s_drv);
    return ESP_OK;
}

esp_err_t ls_pio_init(void)
{
    if (s_ok) return ESP_OK;
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const esp_err_t err = s_ok ? ESP_OK : chip_up();
    xSemaphoreGive(s_lock);
    return err;
}

bool ls_pio_ready(void) { return s_ok; }

static bool usable(ls_pio_t pin) { return s_ok && LS_PIO_CHIP(pin) == 0 && LS_PIO_BIT(pin) < N_BITS; }

/* From a cold start every line is open drain, and clearing the drive bit while
   the line is an input reads back as done but leaves some lines unable to go
   high: a dark backlight and no codec. So the bit is cleared again once the
   line is an output, and a high level gets the pull-up as well. A chip reset
   does not show this, only power off and on. */
static esp_err_t output(ls_pio_t pin, bool level, bool open_drain)
{
    if (!usable(pin)) return ESP_ERR_INVALID_STATE;
    const int bit = LS_PIO_BIT(pin);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool first = !(s_mode >> bit & 1) || (!open_drain && (s_drv >> bit & 1));
    esp_err_t err = ESP_OK;
    if (open_drain || first) { set(&s_drv, bit, true); err = put(R_DRV, s_drv, bit); }
    set(&s_out, bit, level);
    if (err == ESP_OK) err = put(R_OUT, s_out, bit);
    set(&s_mode, bit, true);
    if (err == ESP_OK) err = put(R_MODE, s_mode, bit);
    if (!open_drain) {
        set(&s_drv, bit, false);
        if (err == ESP_OK) err = put(R_DRV, s_drv, bit);
        if (level && !(s_pu >> bit & 1)) {
            uint16_t in = 0;
            vTaskDelay(pdMS_TO_TICKS(2));
            if (err == ESP_OK && rd16(R_IN, &in) == ESP_OK) set(&s_weak, bit, !(in >> bit & 1));
        }
        set(&s_pu, bit, level);
        if (err == ESP_OK) err = put(R_PU, s_pu, bit);
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t ls_pio_drive(ls_pio_t pin, bool level) { return output(pin, level, false); }
esp_err_t ls_pio_open_drain(ls_pio_t pin, bool level) { return output(pin, level, true); }

esp_err_t ls_pio_release(ls_pio_t pin, bool pull_up)
{
    if (!usable(pin)) return ESP_ERR_INVALID_STATE;
    const int bit = LS_PIO_BIT(pin);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    set(&s_pu, bit, pull_up);
    esp_err_t err = put(R_PU, s_pu, bit);
    set(&s_mode, bit, false);
    if (err == ESP_OK) err = put(R_MODE, s_mode, bit);
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t ls_pio_read(ls_pio_t pin, bool *level)
{
    if (!usable(pin) || !level) return ESP_ERR_INVALID_STATE;
    uint16_t v = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const esp_err_t err = rd16(R_IN, &v);
    xSemaphoreGive(s_lock);
    if (err == ESP_OK) *level = (v >> LS_PIO_BIT(pin)) & 1;
    return err;
}

int ls_pio_state(ls_pio_t pin)
{
    if (!usable(pin) || !(s_mode >> LS_PIO_BIT(pin) & 1)) return -1;
    return s_out >> LS_PIO_BIT(pin) & 1;
}

esp_err_t ls_pio_pwm(ls_pio_t pin, unsigned hz, unsigned permille)
{
    /* PWM1..PWM4 come out on IO9, IO8, IO11, IO10. */
    static const uint8_t BIT[4] = { 8, 7, 10, 9 };
    if (!usable(pin)) return ESP_ERR_INVALID_STATE;
    int ch = -1;
    for (int i = 0; i < 4; i++) if (BIT[i] == LS_PIO_BIT(pin)) ch = i;
    if (ch < 0 || !hz || hz > 0xFFFF) return ESP_ERR_NOT_SUPPORTED;
    if (permille > 1000) permille = 1000;
    const unsigned duty = permille * 4095u / 1000u;
    /* The PWM first and the pin after it: the other way round a dark
       backlight flashes at full. */
    esp_err_t err = ESP_OK;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (hz != s_pwm_hz) {
        err = wr(R_PWM_HZ, (uint8_t)hz);
        if (err == ESP_OK) err = wr(R_PWM_HZ + 1, (uint8_t)(hz >> 8));
        if (err == ESP_OK) s_pwm_hz = (uint16_t)hz;
    }
    if (err == ESP_OK) err = wr((uint8_t)(R_PWM1 + 2 * ch), (uint8_t)duty);
    if (err == ESP_OK) err = wr((uint8_t)(R_PWM1 + 2 * ch + 1), (uint8_t)(0x80 | duty >> 8));
    xSemaphoreGive(s_lock);
    if (err == ESP_OK && ls_pio_state(pin) != 1) err = ls_pio_drive(pin, true);
    set(&s_weak, LS_PIO_BIT(pin), false);         /* a dimmed line reads low by itself */
    return err;
}

void ls_pio_diagnostics(void)
{
    if (!s_ok) { printf("pio: M5IOE1 at 0x%02X did not answer\n", ADDR); return; }
    uint16_t in = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const esp_err_t err = rd16(R_IN, &in);
    xSemaphoreGive(s_lock);
    printf("pio: M5IOE1 0x%02X mode=%04X out=%04X drv=%04X in=%04X%s\n", ADDR, s_mode, s_out, s_drv,
           in, err == ESP_OK ? "" : " (input read failed)");
    static const char *const NAMES[N_BITS] = LS_BOARD_PIO_NAMES;
    for (int b = 0; b < N_BITS; b++) {
        if (!NAMES[b] || !NAMES[b][0]) continue;
        const int st = ls_pio_state(LS_PIO(0, b));
        printf("  %2d %-9s %s reads %d%s\n", b, NAMES[b], st < 0 ? "in  " : st ? "hi  " : "lo  ", in >> b & 1,
               s_weak >> b & 1 ? "  (needed its pull-up)" : "");
    }
}

int ls_pio_cmd(int argc, char **argv)
{
    if (argc == 1) {
        if (!s_ok) printf("pio: init %s\n", esp_err_to_name(ls_pio_init()));
        ls_pio_diagnostics();
        return 0;
    }
    const int bit = argc == 4 ? atoi(argv[2]) : -1;
    if (argc != 4 || atoi(argv[1]) || bit < 0 || bit >= N_BITS) {
        printf("usage: pio | pio 0 <bit 0-%d> hi|lo|in|pu\n", N_BITS - 1);
        return 1;
    }
    const ls_pio_t p = LS_PIO(0, bit);
    esp_err_t err;
    if (!strcmp(argv[3], "hi")) err = ls_pio_drive(p, true);
    else if (!strcmp(argv[3], "lo")) err = ls_pio_drive(p, false);
    else if (!strcmp(argv[3], "in")) err = ls_pio_release(p, false);
    else if (!strcmp(argv[3], "pu")) err = ls_pio_release(p, true);
    else { printf("usage: pio 0 <bit> hi|lo|in|pu\n"); return 1; }
    bool level = false;
    const esp_err_t r = ls_pio_read(p, &level);
    printf("pio 0.%d %s: %s, reads %s\n", bit, argv[3], esp_err_to_name(err),
           r == ESP_OK ? (level ? "1" : "0") : esp_err_to_name(r));
    return err == ESP_OK ? 0 : 1;
}

#endif
