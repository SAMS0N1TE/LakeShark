/* SPDX-License-Identifier: GPL-3.0-or-later
 * See ls_pio.h. Register map from the Diodes PI4IOE5V6408 datasheet. */
#include "ls_pio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ls_board.h"

#if defined(LS_BOARD_PIO_ADDRS) && !defined(LS_BOARD_PIO_M5IOE1)

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ls_i2c.h"

static const char *TAG = "pio";

#ifndef LS_BOARD_PIO_BUS
#define LS_BOARD_PIO_BUS LS_I2C_PRIMARY
#endif

#define I2C_HZ      400000
#define I2C_TIMEOUT 50

static const uint8_t ADDRS[] = LS_BOARD_PIO_ADDRS;
#define N_CHIPS ((int)(sizeof(ADDRS) / sizeof(ADDRS[0])))

#if defined(LS_BOARD_PIO_INIT_SEQ)
static const ls_pio_init_t INIT[] = LS_BOARD_PIO_INIT_SEQ;
#define N_INIT ((int)(sizeof(INIT) / sizeof(INIT[0])))
#else
#define N_INIT 0
static const ls_pio_init_t INIT[1];
#endif

typedef struct {
    i2c_master_dev_handle_t dev;
    bool ok;
    uint8_t dir, out, hiz, pull_en, pull_up;
} chip_t;

static chip_t s_chip[N_CHIPS];
static SemaphoreHandle_t s_lock;
static bool s_all_ok;

static esp_err_t wr(chip_t *c, uint8_t reg, uint8_t val)
{
    const uint8_t buf[2] = { reg, val };
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 3 && err != ESP_OK; i++)
        err = i2c_master_transmit(c->dev, buf, sizeof(buf), I2C_TIMEOUT);
    return err;
}

static esp_err_t rd(chip_t *c, uint8_t reg, uint8_t *val)
{
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 3 && err != ESP_OK; i++)
        err = i2c_master_transmit_receive(c->dev, &reg, 1, val, 1, I2C_TIMEOUT);
    return err;
}

/* The shadows are what the chip holds: read back, never assumed, so a chip
   that kept its state through a P4 reset is not driven to a guess. */
static esp_err_t refresh(chip_t *c)
{
    esp_err_t err = rd(c, LS_PIO_REG_DIR, &c->dir);
    if (err == ESP_OK) err = rd(c, LS_PIO_REG_OUT, &c->out);
    if (err == ESP_OK) err = rd(c, LS_PIO_REG_OUT_HIZ, &c->hiz);
    if (err == ESP_OK) err = rd(c, LS_PIO_REG_PULL_EN, &c->pull_en);
    if (err == ESP_OK) err = rd(c, LS_PIO_REG_PULL_UP, &c->pull_up);
    return err;
}

static esp_err_t chip_up(int i)
{
    chip_t *c = &s_chip[i];
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 3 && err != ESP_OK; attempt++) {
        err = ls_i2c_probe((ls_i2c_bus_id_t)LS_BOARD_PIO_BUS, ADDRS[i], I2C_TIMEOUT);
        if (err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "no expander at 0x%02X", ADDRS[i]);
        return ESP_ERR_NOT_FOUND;
    }
    if (!c->dev) {
        err = ls_i2c_device((ls_i2c_bus_id_t)LS_BOARD_PIO_BUS, ADDRS[i], I2C_HZ, &c->dev);
        if (err != ESP_OK) return err;
    }
    /* The board's own sequence, in the order its vendor writes it. */
    for (int k = 0; k < N_INIT; k++) {
        if (INIT[k].chip != i) continue;
        if (INIT[k].reg == LS_PIO_INIT_WAIT) {
            vTaskDelay(pdMS_TO_TICKS(INIT[k].value));
            continue;
        }
        if (INIT[k].reg == LS_PIO_REG_ID) {
            /* Reading the ID register clears the reset flag; writing its
               bit 0 resets the chip to its power-on state. */
            uint8_t id = 0;
            err = INIT[k].value ? wr(c, LS_PIO_REG_ID, INIT[k].value) : rd(c, LS_PIO_REG_ID, &id);
        } else {
            err = wr(c, INIT[k].reg, INIT[k].value);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "0x%02X: init write 0x%02X=0x%02X failed: %s", ADDRS[i],
                     INIT[k].reg, INIT[k].value, esp_err_to_name(err));
            return err;
        }
    }
    err = refresh(c);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "0x%02X answered but its registers did not", ADDRS[i]);
        return err;
    }
    c->ok = true;
    ESP_LOGI(TAG, "0x%02X up: dir=%02X out=%02X hiz=%02X pull=%02X/%02X", ADDRS[i],
             c->dir, c->out, c->hiz, c->pull_en, c->pull_up);
    return ESP_OK;
}

esp_err_t ls_pio_init(void)
{
    if (s_all_ok) return ESP_OK;
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    esp_err_t first = ESP_OK;
    bool all = true;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < N_CHIPS; i++) {
        if (s_chip[i].ok) continue;
        const esp_err_t err = chip_up(i);
        if (err != ESP_OK) {
            all = false;
            if (first == ESP_OK) first = err;
        }
    }
    xSemaphoreGive(s_lock);
    s_all_ok = all;
    return first;
}

bool ls_pio_ready(void) { return s_all_ok; }

static chip_t *lookup(ls_pio_t pin, int *bit)
{
    const int chip = LS_PIO_CHIP(pin);
    *bit = LS_PIO_BIT(pin);
    if (chip >= N_CHIPS || !s_chip[chip].ok || !s_lock) return NULL;
    return &s_chip[chip];
}

esp_err_t ls_pio_drive(ls_pio_t pin, bool level)
{
    int bit;
    chip_t *c = lookup(pin, &bit);
    if (!c) return ESP_ERR_INVALID_STATE;
    const uint8_t m = (uint8_t)(1u << bit);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    c->out = level ? (c->out | m) : (c->out & ~m);
    esp_err_t err = wr(c, LS_PIO_REG_OUT, c->out);
    if (err == ESP_OK && (c->hiz & m)) {
        c->hiz &= ~m;
        err = wr(c, LS_PIO_REG_OUT_HIZ, c->hiz);
    }
    if (err == ESP_OK && !(c->dir & m)) {
        c->dir |= m;
        err = wr(c, LS_PIO_REG_DIR, c->dir);
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t ls_pio_release(ls_pio_t pin, bool pull_up)
{
    int bit;
    chip_t *c = lookup(pin, &bit);
    if (!c) return ESP_ERR_INVALID_STATE;
    const uint8_t m = (uint8_t)(1u << bit);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* Pull first, then let go: the line goes from driven to pulled. */
    if (pull_up) c->pull_up |= m;
    c->pull_en = pull_up ? (c->pull_en | m) : (c->pull_en & ~m);
    esp_err_t err = wr(c, LS_PIO_REG_PULL_UP, c->pull_up);
    if (err == ESP_OK) err = wr(c, LS_PIO_REG_PULL_EN, c->pull_en);
    c->dir &= ~m;
    if (err == ESP_OK) err = wr(c, LS_PIO_REG_DIR, c->dir);
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t ls_pio_read(ls_pio_t pin, bool *level)
{
    int bit;
    chip_t *c = lookup(pin, &bit);
    if (!c || !level) return ESP_ERR_INVALID_STATE;
    uint8_t v = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const esp_err_t err = rd(c, LS_PIO_REG_IN, &v);
    xSemaphoreGive(s_lock);
    if (err == ESP_OK) *level = (v >> bit) & 1;
    return err;
}

int ls_pio_state(ls_pio_t pin)
{
    int bit;
    chip_t *c = lookup(pin, &bit);
    if (!c) return -1;
    const uint8_t m = (uint8_t)(1u << bit);
    if (!(c->dir & m) || (c->hiz & m)) return -1;
    return (c->out & m) ? 1 : 0;
}

void ls_pio_diagnostics(void)
{
    for (int i = 0; i < N_CHIPS; i++) {
        if (!s_chip[i].ok) {
            printf("pio %d: PI4IOE5V6408 at 0x%02X did not answer\n", i, ADDRS[i]);
            continue;
        }
        uint8_t in = 0;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const esp_err_t err = rd(&s_chip[i], LS_PIO_REG_IN, &in);
        xSemaphoreGive(s_lock);
        printf("pio %d: 0x%02X dir=%02X out=%02X hiz=%02X pull=%02X/%02X in=%02X%s\n", i, ADDRS[i],
               s_chip[i].dir, s_chip[i].out, s_chip[i].hiz, s_chip[i].pull_en, s_chip[i].pull_up,
               in, err == ESP_OK ? "" : " (input read failed)");
    }
#if defined(LS_BOARD_PIO_NAMES)
    static const char *const NAMES[] = LS_BOARD_PIO_NAMES;
    for (int i = 0; i < N_CHIPS && i * 8 < (int)(sizeof(NAMES) / sizeof(NAMES[0])); i++) {
        printf("pio %d bits:", i);
        for (int b = 7; b >= 0; b--) {
            const int n = i * 8 + b;
            if (n < (int)(sizeof(NAMES) / sizeof(NAMES[0])) && NAMES[n] && NAMES[n][0]) {
                const int st = ls_pio_state(LS_PIO(i, b));
                printf(" %d:%s=%s", b, NAMES[n], st < 0 ? "in" : st ? "1" : "0");
            }
        }
        printf("\n");
    }
#endif
}

int ls_pio_cmd(int argc, char **argv)
{
    if (argc == 1) {
        if (!s_all_ok) printf("pio: init %s\n", esp_err_to_name(ls_pio_init()));
        ls_pio_diagnostics();
        return 0;
    }
    if (argc == 4) {
        const int chip = atoi(argv[1]), bit = atoi(argv[2]);
        if (chip < 0 || chip >= N_CHIPS || bit < 0 || bit > 7) {
            printf("pio: chip 0-%d, bit 0-7\n", N_CHIPS - 1);
            return 1;
        }
        const ls_pio_t p = LS_PIO(chip, bit);
        esp_err_t err;
        if (!strcmp(argv[3], "hi") || !strcmp(argv[3], "1")) err = ls_pio_drive(p, true);
        else if (!strcmp(argv[3], "lo") || !strcmp(argv[3], "0")) err = ls_pio_drive(p, false);
        else if (!strcmp(argv[3], "in")) err = ls_pio_release(p, false);
        else if (!strcmp(argv[3], "pu")) err = ls_pio_release(p, true);
        else { printf("usage: pio <chip> <bit> hi|lo|in|pu\n"); return 1; }
        bool level = false;
        const esp_err_t r = ls_pio_read(p, &level);
        printf("pio %d.%d %s: %s, reads %s\n", chip, bit, argv[3], esp_err_to_name(err),
               r == ESP_OK ? (level ? "1" : "0") : esp_err_to_name(r));
        return err == ESP_OK ? 0 : 1;
    }
    printf("usage: pio | pio <chip> <bit> hi|lo|in|pu\n");
    return 1;
}

#elif !defined(LS_BOARD_PIO_M5IOE1)

esp_err_t ls_pio_init(void) { return ESP_OK; }
bool ls_pio_ready(void) { return true; }
esp_err_t ls_pio_drive(ls_pio_t pin, bool level) { (void)pin; (void)level; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_pio_release(ls_pio_t pin, bool pull_up) { (void)pin; (void)pull_up; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_pio_read(ls_pio_t pin, bool *level) { (void)pin; (void)level; return ESP_ERR_NOT_SUPPORTED; }
int ls_pio_state(ls_pio_t pin) { (void)pin; return -1; }
void ls_pio_diagnostics(void) { printf("pio: this board has no PI4IOE5V6408 expanders\n"); }
int ls_pio_cmd(int argc, char **argv) { (void)argc; (void)argv; ls_pio_diagnostics(); return 1; }

#endif
