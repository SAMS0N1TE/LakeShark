/* See ls_gauge.h. Register map from the vendor driver, not memory. */
#include "ls_gauge.h"
#include "ls_gauge_soc.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ls_board.h"
#include "ls_i2c.h"
#include "ls_nvs_safe.h"
#include "ls_textpack.h"

static const char *TAG = "ls_gauge";

#if LS_HAS_GAUGE

#define REG_TEMPERATURE  0x06
#define REG_VOLTAGE      0x08
#define REG_STATUS       0x0A
#define REG_CURRENT      0x0C
#define REG_REMAINING    0x10
#define REG_FULL         0x12
#define REG_SOC          0x2C

/* A low-priority worker owns cache refresh; drawing never touches I2C.
   Voltage and current every FAST_MS feed the filter, so one loaded sample
   is a fraction of a point and not the number on the screen; the slow
   registers (temperature, the gauge's own estimate, capacity) every SAMPLE_MS. */
#define FAST_MS   5000
#define SAMPLE_MS 30000
static i2c_master_dev_handle_t s_dev;
static bool s_present;
static ls_gauge_t s_cache;
static int64_t s_cache_us;
static TaskHandle_t s_sampler;
static portMUX_TYPE s_cache_mux = portMUX_INITIALIZER_UNLOCKED;
static ls_batt_filter_t s_filter;       /* the sampler's alone */

static bool rd16(uint8_t reg, uint16_t *out);

/* The filter's view of one sample, into what every screen reads. */
static void publish(ls_gauge_t *g, int64_t now, int64_t last)
{
    const float dt = last ? (float)(now - last) / 1e6f : 0.0f;
    g->percent = (uint8_t)ls_batt_filter_step(&s_filter, g->millivolts, g->milliamps, dt);
    g->state = s_filter.state;
    g->charging = s_filter.state == LS_BATT_CHARGING;
    g->full = s_filter.state == LS_BATT_FULL;
    g->plugged = g->charging || g->full || s_filter.state == LS_BATT_PLUGGED;
#if defined(LS_BOARD_GAUGE_M5PM1)
    g->full = false;        /* a full cell and none fitted read alike here: it is on USB */
#endif
    portENTER_CRITICAL(&s_cache_mux);
    s_cache = *g;
    s_cache_us = now;
    portEXIT_CRITICAL(&s_cache_mux);
}

static void gauge_sampler(void *arg)
{
    (void)arg;
    ls_batt_filter_init(&s_filter);
    ls_gauge_t g;
    memset(&g, 0, sizeof(g));
    int64_t last = 0;
    int slow = 0;
    for (;;) {
        /* Flash erase can suspend the gauge while it owns the touch bus.
           Leave the cached reading in place during cleanup. Bound the wait
           so a continuous writer cannot prevent battery updates. */
        for (int retry = 0; last && retry < 16 && ls_nvs_active(); ++retry)
            vTaskDelay(pdMS_TO_TICKS(250));
        bool ok;
        if (slow == 0) {
            ls_gauge_t full;
            ok = ls_gauge_read(&full) == ESP_OK;
            if (ok) g = full;
        } else {
            /* Keep the slow fields from the last full read. */
            uint16_t v = 0;
            ok = rd16(REG_VOLTAGE, &v) && v;
            if (ok) {
                g.millivolts = v;
                g.present = true;
                if (rd16(REG_CURRENT, &v)) g.milliamps = (int16_t)v;
            }
        }
        if (ok) {
            const int64_t now = esp_timer_get_time();
            publish(&g, now, last);
            last = now;
        }
        /* Keep the last good sample on a transient bus error. */
        slow = (slow + 1) % (SAMPLE_MS / FAST_MS);
        vTaskDelay(pdMS_TO_TICKS(FAST_MS));
    }
}

#if defined(LS_BOARD_GAUGE_M5PM1)
#include "ls_pio.h"
/* The M5PM1 measures voltages only: battery at 0x22, USB input at 0x24, both
   millivolts. There is no current, so the charger's status line and the input
   stand in for its sign, which is all ls_batt_classify reads. */
static bool pm1_rd16(uint8_t reg, uint16_t *out)
{
    uint8_t v[2] = { 0, 0 };
    if (ls_i2c_primary_read(s_dev, &reg, 1, v, sizeof(v), 100) != ESP_OK) return false;
    *out = (uint16_t)(v[0] | v[1] << 8);
    return true;
}
static bool rd16(uint8_t reg, uint16_t *out)
{
    if (!s_dev) return false;
    if (reg == REG_VOLTAGE) return pm1_rd16(0x22, out);
    if (reg != REG_CURRENT) return false;
    uint16_t vin = 0;
    bool chg_n = true;
    if (!pm1_rd16(0x24, &vin)) return false;
    (void)ls_pio_read(LS_BOARD_PIO_CHG_N, &chg_n);
    *out = (uint16_t)(int16_t)(vin < 4000 ? -100 : chg_n ? 0 : 30);
    return true;
}
#else
static bool rd16(uint8_t reg, uint16_t *out)
{
    if (!s_dev) return false;
    uint8_t v[2] = { 0, 0 };
    if (ls_i2c_primary_read(s_dev, &reg, 1, v, sizeof(v), 100) != ESP_OK)
        return false;
    /* Little endian on the wire, per the datasheet's word commands. */
    *out = (uint16_t)(v[0] | (v[1] << 8));
    return true;
}
#endif

esp_err_t ls_gauge_start(void)
{
    if (s_present) {
        if (!s_sampler && xTaskCreate(gauge_sampler, "gauge", 3072, NULL, 1,
                                     &s_sampler) != pdPASS) return ESP_ERR_NO_MEM;
        return ESP_OK;
    }

    esp_err_t err = ls_i2c_device(LS_I2C_PRIMARY, LS_BOARD_GAUGE_I2C_ADDR,
                                  100 * 1000, &s_dev);
    if (err != ESP_OK) return err;

    err = ls_i2c_probe(LS_I2C_PRIMARY, LS_BOARD_GAUGE_I2C_ADDR, 100);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no ACK at 0x%02X", LS_BOARD_GAUGE_I2C_ADDR);
        return ESP_ERR_NOT_FOUND;
    }

    uint16_t mv = 0;
    if (!rd16(REG_VOLTAGE, &mv) || mv == 0) {
        ESP_LOGW(TAG, "answered at 0x%02X but reports no pack voltage",
                 LS_BOARD_GAUGE_I2C_ADDR);
        return ESP_ERR_INVALID_STATE;
    }

    s_present = true;
#if defined(LS_BOARD_GAUGE_M5PM1)
    ESP_LOGI(TAG, "battery %u mV (M5PM1)", (unsigned)mv);
#else
    ESP_LOGI(TAG, "BQ27220 up, %u mV", (unsigned)mv);
#endif
    return ls_gauge_start();
}

bool ls_gauge_present(void) { return s_present; }

esp_err_t ls_gauge_read(ls_gauge_t *out)
{
    if (!s_present) { esp_err_t e = ls_gauge_start(); if (e != ESP_OK) return e; }
    if (!out) return ESP_ERR_INVALID_ARG;

    memset(out, 0, sizeof(*out));
    uint16_t v = 0;

    if (!rd16(REG_VOLTAGE, &v)) return ESP_FAIL;
    out->millivolts = v;

    if (rd16(REG_CURRENT, &v))   out->milliamps = (int16_t)v;
    if (rd16(REG_SOC, &v))       out->learned_percent = (uint8_t)(v > 100 ? 100 : v);
    if (rd16(REG_REMAINING, &v)) out->remaining_mah = v;
    if (rd16(REG_FULL, &v))      out->full_mah = v;
    if (rd16(REG_TEMPERATURE, &v)) {
        /* 0.1 K on the wire. 2731 is 0 C. */
        out->temp_c10 = (int16_t)((int32_t)v - 2731);
    }

    out->present  = true;
    out->percent  = (uint8_t)ls_batt_instant(out->millivolts, out->milliamps);
    out->state    = (uint8_t)ls_batt_classify(out->millivolts, out->milliamps);
    out->charging = out->state == LS_BATT_CHARGING;
    out->full     = out->state == LS_BATT_FULL;
    out->plugged  = out->state != LS_BATT_DISCHARGING;
#if defined(LS_BOARD_GAUGE_M5PM1)
    out->full     = false;
    out->volts_only = true;
#endif
    return ESP_OK;
}

bool ls_gauge_get(ls_gauge_t *out)
{
    if (!out) return false;
    portENTER_CRITICAL(&s_cache_mux);
    *out = s_cache;
    portEXIT_CRITICAL(&s_cache_mux);
    return out->present;
}

bool ls_gauge_peek(int16_t *milliamps, int64_t *age_us)
{
    portENTER_CRITICAL(&s_cache_mux);
    const ls_gauge_t cache = s_cache;
    const int64_t at = s_cache_us;
    portEXIT_CRITICAL(&s_cache_mux);
    if (!cache.present || cache.volts_only) return false;
    if (milliamps) *milliamps = cache.milliamps;
    if (age_us) *age_us = esp_timer_get_time() - at;
    return true;
}

void ls_gauge_diagnostics(void)
{
    ls_gauge_t g;
    esp_err_t err = ls_gauge_read(&g);
    if (err == ESP_ERR_INVALID_STATE) {
        LS_PRINTF(t_ls_gauge_gauge_answers_at_0x, "gauge: answers at 0x%02X but reports no pack - is a battery "
               "connected?\n", LS_BOARD_GAUGE_I2C_ADDR);
        return;
    }
    if (err != ESP_OK) {
        LS_PRINTF(t_ls_gauge_gauge_not_answering_at, "gauge: not answering at 0x%02X (%s)\n",
               LS_BOARD_GAUGE_I2C_ADDR, esp_err_to_name(err));
        return;
    }
    static const char *const STATE[] = { "?", "on battery", "charging", "on USB, not charging", "on USB, full" };
    ls_gauge_t shown;
    const bool have = ls_gauge_get(&shown);
    if (g.volts_only) {
        printf("gauge: %u mV  %s  shown %u%%  this sample %u%%  (no current sensor on this board)\n", (unsigned)g.millivolts,
               STATE[g.state < 5 ? g.state : 0], (unsigned)(have ? shown.percent : g.percent), (unsigned)g.percent);
        return;
    }
    LS_PRINTF(t_ls_gauge_gauge_u_mv_d, "gauge: %u mV  %d mA  %s  shown %u%%  this sample %u%%  (gauge learned %u%%)  "
           "%d.%d C  %u/%u mAh\n",
           (unsigned)g.millivolts, (int)g.milliamps, STATE[g.state < 5 ? g.state : 0],
           (unsigned)(have ? shown.percent : g.percent), (unsigned)g.percent,
           (unsigned)g.learned_percent,
           g.temp_c10 / 10, (g.temp_c10 < 0 ? -g.temp_c10 : g.temp_c10) % 10,
           (unsigned)g.remaining_mah, (unsigned)g.full_mah);
    LS_PRINTF(t_ls_gauge_gauge_the_percentage_is, "gauge: the percentage is the rest voltage (%d mV) on an NMC curve, "
           "smoothed: down only on battery, up only charging, 100 when the charger is done\n",
           g.milliamps > 0 ? g.millivolts - g.milliamps * LS_GAUGE_CHARGE_MOHM / 1000
                           : ls_gauge_rest_mv(g.millivolts, g.milliamps));
}

#else  /* board declares no gauge */

esp_err_t ls_gauge_start(void) { return ESP_ERR_NOT_SUPPORTED; }
bool      ls_gauge_present(void) { return false; }
esp_err_t ls_gauge_read(ls_gauge_t *o) { (void)o; return ESP_ERR_NOT_SUPPORTED; }
bool      ls_gauge_get(ls_gauge_t *o) { (void)o; return false; }
bool      ls_gauge_peek(int16_t *ma, int64_t *age) { (void)ma; (void)age; return false; }
void      ls_gauge_diagnostics(void) { printf("gauge: board declares none\n"); }

#endif
