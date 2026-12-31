/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_hop_radio.h"
#ifndef LS_DMR_RADIO_HOST_TEST
#include "settings.h"
#endif

static struct { const ls_dmr_radio_driver_t *driver; bool sx; int dbm; } s_hop;

static esp_err_t hop_close(esp_err_t err)
{
    const ls_dmr_radio_driver_t *driver = s_hop.driver;
    s_hop.driver = NULL;
    (void)driver->close();                      /* also takes the antenna back */
    return err;
}

esp_err_t ls_hop_tx_begin(uint32_t hz, int dbm)
{
    if (!ls_lora_hw_locked_by_me() || s_hop.driver) return ESP_ERR_INVALID_STATE;
    if (hz < 150003000u || hz > 959997000u || dbm < LS_DMR_RADIO_MIN_POWER_DBM || dbm > LS_DMR_RADIO_MAX_POWER_DBM)
        return ESP_ERR_INVALID_ARG;
    if (!bound_locked()) return ESP_ERR_NOT_SUPPORTED;
    tx_route_settle();
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    s_hop.sx = s_chip == LS_LORA_CHIP_SX126X;
    if (s_hop.sx) {
        err = sx_hop_open(hz, dbm);
        if (err == ESP_OK) s_hop.driver = &ls_dmr_radio_sx;
    }
#if LR20XX_BACKEND_BUILT
    else if (s_chip == LS_LORA_CHIP_LR20XX) {
        err = lr_hop_open(hz, dbm);
        if (err == ESP_OK) s_hop.driver = &ls_dmr_radio_lr;
    }
#endif
    if (err != ESP_OK) return err;
    s_hop.dbm = dbm;
    err = ls_board_hw_antenna_tx_begin();
    return err == ESP_OK ? ESP_OK : hop_close(err);
}

esp_err_t ls_hop_tx_send(uint32_t hz, const uint8_t *bits, int64_t launch_us, int *late_us)
{
    if (!ls_lora_hw_locked_by_me() || !s_hop.driver) return ESP_ERR_INVALID_STATE;
    if (esp_timer_get_time() > launch_us + LS_HOP_LATE_US) return ESP_ERR_TIMEOUT;
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    if (s_hop.sx) err = sx_hop_load(hz, bits);
#if LR20XX_BACKEND_BUILT
    else {
        /* 2.4 ms lie between the end of one packet and the start of the next.
           At the command clock and by DMA the load alone took 2.3 to 3.2. */
        s_dmr_direct = ls_lora_hw_load_begin();
        err = lr_hop_load(hz, bits);
    }
#endif
    if (err != ESP_OK) { dmr_radio_release(); return hop_close(err); }
    if (ls_tx_protect(LS_TX_SOCKET, s_hop.dbm, false, LS_HOP_AIR_US + 4000, esp_timer_get_time())) {
        dmr_radio_release();
        return hop_close(ESP_ERR_INVALID_STATE);
    }
    if (!s_dmr_direct) s_dmr_direct = ls_lora_hw_launch_begin();
    int64_t now;
    while ((now = esp_timer_get_time()) < launch_us) dmr_radio_wait_step(launch_us - now);
    if (late_us) *late_us = (int)(now - launch_us);
    if (now > launch_us + LS_HOP_LATE_US) {
        dmr_radio_release();
        return ESP_ERR_TIMEOUT;
    }
    const uint32_t ticks = (uint32_t)((uint64_t)(LS_HOP_AIR_US + 2000) * s_hop.driver->timeout_hz / 1000000u);
    err = s_hop.driver->launch(ticks, launch_us + LS_HOP_LATE_US + 50);
    dmr_radio_release();
    if (err != ESP_OK) return hop_close(err);
    const int64_t due = now + LS_HOP_AIR_US;
    for (;;) {
        now = esp_timer_get_time();
        if (now < due) { dmr_radio_wait_step(due - now); continue; }
        bool done = false;
        err = s_hop.driver->status(&done);
        if (err != ESP_OK) return hop_close(err);
        if (done) return ESP_OK;
        if (now > due + 3000) return hop_close(ESP_ERR_TIMEOUT);
        esp_rom_delay_us(50);
    }
}

float ls_hop_tx_trim(uint32_t hz)
{
#if LR20XX_BACKEND_BUILT && !defined(LS_DMR_RADIO_HOST_TEST)
    if (s_chip == LS_LORA_CHIP_LR20XX) {
        lr20xx_tx_grid_t g;
        lr20xx_tx_grid_for(hz, settings_get_lr_fcorr_ppb(), &g);
        return (float)((double)hz - g.nearest_hz);
    }
#endif
    (void)hz;
    return 0;
}

esp_err_t ls_hop_tx_end(void)
{
    if (!ls_lora_hw_locked_by_me()) return ESP_ERR_INVALID_STATE;
    return s_hop.driver ? hop_close(ESP_OK) : ESP_OK;
}
