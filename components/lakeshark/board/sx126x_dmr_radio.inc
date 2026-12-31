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

/* Hopping packets (lora_hop_radio.inc): the same session, longer and slower
 * packets, a new frequency from standby before each. */
#include "ls_hop_radio.h"
_Static_assert((int)LS_HOP_BYTES <= (int)LS_DEVIATION_PACKET_MAX, "SX hop must fit its buffer");
esp_err_t sx_hop_open(uint32_t hz, int dbm)
{
    if (s_fsk_active || s_tx_busy) return ESP_ERR_INVALID_STATE;
    return sx_deviation_configure(hz, LS_HOP_BIT_RATE, LS_HOP_DEVIATION_HZ, LS_HOP_BYTES, dbm);
}
esp_err_t sx_hop_load(uint32_t hz, const uint8_t *bits)
{
    const uint32_t steps = ls_lora_freq_steps(hz);
    const uint8_t a[4] = { (uint8_t)(steps >> 24), (uint8_t)(steps >> 16), (uint8_t)(steps >> 8), (uint8_t)steps };
    const esp_err_t err = cmd(OP_SET_RF_FREQ, a, sizeof(a), NULL, 0);
    return err == ESP_OK ? sx_deviation_preload(bits, LS_HOP_BYTES) : err;
}
