/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_dmr_radio_private.h"

_Static_assert(LS_DMR_RADIO_PACKET_BYTES <= LR_VOICE_FIFO, "LR packet must fit its FIFO");

static esp_err_t lr_dmr_open(uint32_t hz, int dbm)
{
    if (lr.fsk_active || lr.tx_busy) return ESP_ERR_INVALID_STATE;
    const lr_deviation_config_t cfg = { hz, LS_DMR_RADIO_BIT_RATE, LS_DMR_RADIO_DEVIATION_HZ, dbm };
    return lr_deviation_configure(&cfg);
}

static esp_err_t lr_burst_load(const uint8_t *packed, size_t bytes)
{
    if (!lr.fsk_active || lr.tx_busy || !lr20xx_tx_allowed() || !s_pa_lf || s_pa_hf)
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = lr20xx_gfsk_set_packet_fixed(0, 0, bytes);
    if (err == ESP_OK) err = lr20xx_clear_tx_fifo();
    if (err == ESP_OK) err = lr20xx_clear_irq(LR20XX_IRQ_ALL);
    const uint8_t clear[] = { 0, LR_VOICE_FIFO_UNDERFLOW };
    if (err == ESP_OK) err = lr20xx_write(LR_VOICE_FIFO_FLAGS_CLEAR, clear, sizeof(clear));
    if (err == ESP_OK) err = tx_grid_tune_locked(NULL);

    /* Each command fits the P4 CPU SPI transport, including the two-byte opcode. */
    for (size_t at = 0; err == ESP_OK && at < bytes; at += 62u) {
        const size_t left = bytes - at;
        err = lr20xx_write_tx_fifo(packed + at, left < 62u ? left : 62u);
    }
    unsigned level = 0;
    if (err == ESP_OK) err = lr_voice_fifo(&level);
    return err == ESP_OK && level != bytes ? ESP_ERR_INVALID_RESPONSE : err;
}

static esp_err_t lr_dmr_preload(const uint8_t *packed)
{
    return lr_burst_load(packed, LS_DMR_RADIO_PACKET_BYTES);
}

static esp_err_t lr_dmr_launch(uint32_t ticks, int64_t latest_us)
{
    if (!lr20xx_tx_allowed()) return ESP_ERR_INVALID_STATE;
    const uint8_t tx[] = { LR20XX_OP_SET_TX >> 8, LR20XX_OP_SET_TX & 0xff,
                           (uint8_t)(ticks >> 16), (uint8_t)(ticks >> 8), (uint8_t)ticks };
    if (ls_lora_hw_busy_level() || esp_timer_get_time() > latest_us) return ESP_ERR_TIMEOUT;
    const esp_err_t err = ls_lora_hw_transfer_bytes(tx, NULL, sizeof(tx));
    lr.tx_busy = err == ESP_OK;
    return err;
}

static esp_err_t lr_dmr_status(bool *done)
{
    lr20xx_status_t st;
    const esp_err_t err = lr20xx_get_status(&st);
    if (err != ESP_OK) return err;
    if (!lr20xx_stat_plausible(st.stat) || LR20XX_STAT_RESET_SRC(st.stat))
        return ESP_ERR_INVALID_RESPONSE;
    if (st.irq & LR20XX_IRQ_TIMEOUT) return ESP_ERR_TIMEOUT;
    *done = (st.irq & LR20XX_IRQ_TX_DONE) != 0;
    if (!*done) return ESP_OK;
    lr.tx_busy = false;
    return lr_voice_check_underrun();
}

const ls_dmr_radio_driver_t ls_dmr_radio_lr = {
    .timeout_hz = 32768,
    .open = lr_dmr_open,
    .preload = lr_dmr_preload,
    .launch = lr_dmr_launch,
    .status = lr_dmr_status,
    .close = lr_deviation_end,
};

/* Hopping packets (lora_hop_radio.inc). Loading moves the carrier onto the
 * synthesizer's grid, so the frequency goes in first. */
#include "ls_hop_radio.h"
_Static_assert((int)LS_HOP_BYTES <= (int)LR_VOICE_FIFO, "LR hop must fit its FIFO");
esp_err_t lr_hop_open(uint32_t hz, int dbm)
{
    if (lr.fsk_active || lr.tx_busy) return ESP_ERR_INVALID_STATE;
    const lr_deviation_config_t cfg = { hz, LS_HOP_BIT_RATE, LS_HOP_DEVIATION_HZ, dbm };
    return lr_deviation_configure(&cfg);
}
esp_err_t lr_hop_load(uint32_t hz, const uint8_t *bits)
{
    const esp_err_t err = lr20xx_set_rf_frequency(hz);
    return err == ESP_OK ? lr_burst_load(bits, LS_HOP_BYTES) : err;
}
