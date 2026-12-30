/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_dmr_radio_private.h"

enum {
    DMR_SLOT_US = 30000,
    DMR_LAUNCH_TOLERANCE_US = 100,
    DMR_WATCHDOG_GUARD_US = 250,
    DMR_POLL_US = 100,
};

static const ls_dmr_radio_driver_t *s_dmr_driver;
static bool s_dmr_preloaded, s_dmr_direct;
static int s_dmr_power_dbm;

static void dmr_radio_wait_step(int64_t left)
{
    const int64_t tick_us = (int64_t)portTICK_PERIOD_MS * 1000;
    if (left >= 2 * tick_us) vTaskDelay(1);
    else {
        /* Recheck the clock close to launch. An interrupt during the last
         * full delay otherwise consumes the entire 100 us tolerance. */
        const int64_t step = left < 2 * DMR_POLL_US ? 10 : DMR_POLL_US;
        esp_rom_delay_us((uint32_t)(left < step ? left : step));
    }
}

/* The start command is due to within a fraction of a 208 us symbol. An
 * ordinary transfer goes by DMA and waits for the cache lock, which a
 * display refresh can hold for 200 us and more. Hold the bus from before
 * the wait and send the command from the CPU registers. */
static void dmr_radio_release(void)
{
    if (s_dmr_direct) (void)ls_lora_hw_capture_fast(false);
    s_dmr_direct = false;
}

static esp_err_t dmr_radio_finish(esp_err_t err)
{
    dmr_radio_release();
    const ls_dmr_radio_driver_t *driver = s_dmr_driver;
    s_dmr_driver = NULL;
    s_dmr_preloaded = false;
    const esp_err_t close = driver->close();
    return err == ESP_OK ? close : err;
}

esp_err_t ls_dmr_radio_begin(uint32_t hz)
{
    return ls_dmr_radio_begin_power(hz, LS_DMR_RADIO_POWER_DBM);
}

esp_err_t ls_dmr_radio_begin_power(uint32_t hz, int dbm)
{
    if (!ls_lora_hw_locked_by_me() || s_dmr_driver) return ESP_ERR_INVALID_STATE;
    if (hz < 150000000u + LS_DMR_RADIO_DEVIATION_HZ || hz > 960000000u - LS_DMR_RADIO_DEVIATION_HZ)
        return ESP_ERR_INVALID_ARG;
    if (dbm < LS_DMR_RADIO_MIN_POWER_DBM || dbm > LS_DMR_RADIO_MAX_POWER_DBM)
        return ESP_ERR_INVALID_ARG;
    if (!bound_locked()) return ESP_ERR_NOT_SUPPORTED;

    const ls_dmr_radio_driver_t *driver = NULL;
    if (s_chip == LS_LORA_CHIP_SX126X) driver = &ls_dmr_radio_sx;
#if LR20XX_BACKEND_BUILT
    if (s_chip == LS_LORA_CHIP_LR20XX) driver = &ls_dmr_radio_lr;
#endif
    if (!driver) return ESP_ERR_NOT_SUPPORTED;

    tx_route_settle();
    const esp_err_t err = driver->open(hz, dbm);
    if (err == ESP_OK) {
        s_dmr_driver = driver;
        s_dmr_power_dbm = dbm;
    }
    return err;
}

esp_err_t ls_dmr_radio_prepare(const uint8_t *packed, size_t len)
{
    if (!ls_lora_hw_locked_by_me() || !s_dmr_driver) return ESP_ERR_INVALID_STATE;
    if (!packed || len != LS_DMR_RADIO_PACKET_BYTES) return dmr_radio_finish(ESP_ERR_INVALID_ARG);
    const esp_err_t err = s_dmr_driver->preload(packed);
    if (err != ESP_OK) return dmr_radio_finish(err);
    s_dmr_preloaded = true;
    return ESP_OK;
}

esp_err_t ls_dmr_radio_send_at(int64_t launch_us, int64_t deadline_us,
                              ls_dmr_radio_cancel_fn cancelled, void *context)
{
    if (!ls_lora_hw_locked_by_me() || !s_dmr_driver) return ESP_ERR_INVALID_STATE;
    if (!s_dmr_preloaded) return dmr_radio_finish(ESP_ERR_INVALID_STATE);
    if (launch_us < 0 || deadline_us <= launch_us ||
        deadline_us - launch_us < LS_DMR_RADIO_AIRTIME_US + DMR_WATCHDOG_GUARD_US)
        return dmr_radio_finish(ESP_ERR_INVALID_ARG);
    if (cancelled && cancelled(context)) return dmr_radio_finish(ESP_ERR_INVALID_STATE);
    if (esp_timer_get_time() - launch_us > DMR_LAUNCH_TOLERANCE_US)
        return dmr_radio_finish(ESP_ERR_TIMEOUT);

    if (ls_tx_protect(LS_TX_SOCKET, s_dmr_power_dbm, false, DMR_SLOT_US, esp_timer_get_time()))
        return dmr_radio_finish(ESP_ERR_INVALID_STATE);
    esp_err_t err = ls_board_hw_antenna_tx_begin();
    if (err != ESP_OK) return dmr_radio_finish(err);
    s_dmr_direct = ls_lora_hw_launch_begin();

    int64_t now;
    for (;;) {
        if (cancelled && cancelled(context)) return dmr_radio_finish(ESP_ERR_INVALID_STATE);
        now = esp_timer_get_time();
        if (now >= launch_us) break;
        dmr_radio_wait_step(launch_us - now);
    }
    const int64_t remaining = deadline_us - now;
    if (now - launch_us > DMR_LAUNCH_TOLERANCE_US || remaining <= DMR_WATCHDOG_GUARD_US)
        return dmr_radio_finish(ESP_ERR_TIMEOUT);

    /* Round down and leave time for SPI and command processing. The chip
     * also exits TX on packet completion if the host is late to poll it. */
    const uint32_t hz = s_dmr_driver->timeout_hz;
    const int64_t max_us = remaining < DMR_SLOT_US ? remaining : DMR_SLOT_US;
    const uint32_t ticks = (uint32_t)((uint64_t)(max_us - DMR_WATCHDOG_GUARD_US) * hz / 1000000u);
    if ((uint64_t)ticks * 1000000u < (uint64_t)LS_DMR_RADIO_AIRTIME_US * hz)
        return dmr_radio_finish(ESP_ERR_TIMEOUT);

    s_dmr_preloaded = false;
    const int64_t likely_done = now + LS_DMR_RADIO_AIRTIME_US;
    err = s_dmr_driver->launch(ticks, launch_us + DMR_LAUNCH_TOLERANCE_US);
    dmr_radio_release();
    if (err != ESP_OK) return dmr_radio_finish(err);
    for (;;) {
        if (cancelled && cancelled(context)) return dmr_radio_finish(ESP_ERR_INVALID_STATE);
        now = esp_timer_get_time();
        if (now >= deadline_us) return dmr_radio_finish(ESP_ERR_TIMEOUT);
        bool done = false;
        err = s_dmr_driver->status(&done);
        if (err != ESP_OK) return dmr_radio_finish(err);
        now = esp_timer_get_time();
        if (now >= deadline_us) return dmr_radio_finish(ESP_ERR_TIMEOUT);
        if (done) {
            ls_board_hw_antenna_tx_end();
            return ESP_OK;
        }
        const int64_t left = (now < likely_done ? likely_done : deadline_us) - now;
        dmr_radio_wait_step(left);
    }
}

esp_err_t ls_dmr_radio_end(void)
{
    if (!ls_lora_hw_locked_by_me()) return ESP_ERR_INVALID_STATE;
    return s_dmr_driver ? dmr_radio_finish(ESP_OK) : ESP_OK;
}
