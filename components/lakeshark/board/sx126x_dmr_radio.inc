/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_dmr_radio_private.h"

_Static_assert(LS_DMR_RADIO_PACKET_BYTES <= LS_DEVIATION_PACKET_MAX, "SX packet must fit its buffer");

static esp_err_t sx_dmr_open(uint32_t hz, int dbm)
{
    if (s_fsk_active || s_tx_busy) return ESP_ERR_INVALID_STATE;
    return sx_deviation_configure(hz, LS_DMR_RADIO_BIT_RATE,
                                   LS_DMR_RADIO_DEVIATION_HZ, LS_DMR_RADIO_PACKET_BYTES, dbm);
}

static esp_err_t sx_dmr_preload(const uint8_t *packed)
{
    return sx_deviation_preload(packed, LS_DMR_RADIO_PACKET_BYTES);
}

static esp_err_t sx_dmr_launch(uint32_t ticks, int64_t latest_us)
{
    const uint8_t tx[] = { OP_SET_TX, (uint8_t)(ticks >> 16), (uint8_t)(ticks >> 8), (uint8_t)ticks };
    if (ls_lora_hw_busy_level() || esp_timer_get_time() > latest_us) return ESP_ERR_TIMEOUT;
    const esp_err_t err = ls_lora_hw_transfer_bytes(tx, NULL, sizeof(tx));
    s_tx_busy = err == ESP_OK;
    return err;
}

const ls_dmr_radio_driver_t ls_dmr_radio_sx = {
    .timeout_hz = 64000,
    .open = sx_dmr_open,
    .preload = sx_dmr_preload,
    .launch = sx_dmr_launch,
    .status = sx_deviation_status,
    .close = sx_deviation_end,
};
