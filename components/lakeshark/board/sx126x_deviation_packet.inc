/* The SX1262 FSK session behind DMR bursts and the FM and P25 carrier. */
#include "ls_deviation_timing.h"
#ifndef LS_DMR_RADIO_HOST_TEST
static esp_err_t sx_voice_stop(void);
#else
static esp_err_t sx_voice_stop(void) { return ESP_OK; }
#endif

static esp_err_t sx_deviation_configure(uint32_t hz, unsigned bitrate, unsigned deviation,
                                        uint8_t bytes, int dbm)
{
    if (s_cw_active) return ESP_ERR_INVALID_STATE;
    const ls_fsk_cfg_t cfg = {
        .freq_hz = hz,
        .bitrate = bitrate,
        .deviation_hz = deviation,
        .bandwidth_hz = bitrate + 2 * deviation > 117300 ? 234300 : 117300,
        .power_dbm = dbm,
        .payload_bytes = bytes,
        .raw_fsk_tx = true,
    };
    esp_err_t err = sx_fsk_begin(&cfg);
    if (err != ESP_OK) return err;
    const uint8_t fallback_xosc = 0x30, standby = STANDBY_XOSC;
    err = cmd(OP_SET_FALLBACK, &fallback_xosc, 1, NULL, 0);
    if (err == ESP_OK) err = cmd(OP_SET_STANDBY, &standby, 1, NULL, 0);
    if (err != ESP_OK) (void)sx_deviation_end();
    return err;
}

static esp_err_t sx_deviation_preload(const uint8_t *data, size_t len)
{
    if (!s_fsk_active || s_tx_busy) return ESP_ERR_INVALID_STATE;
    esp_err_t err = clear_irq(0xffff);
    if (err == ESP_OK) err = fsk_packet_params((uint8_t)len);
    uint8_t *packet = ls_lora_hw_pkt();
    if (err == ESP_OK) {
        packet[0] = OP_WRITE_BUFFER;
        packet[1] = 0;
        memcpy(packet + 2, data, len);
        if (!ls_lora_hw_wait_not_busy(20)) return ESP_ERR_TIMEOUT;
        spi_transaction_t fifo = { .length = (len + 2) * 8, .tx_buffer = packet };
        err = ls_lora_hw_transmit(&fifo);
    }
    return err;
}

esp_err_t sx_deviation_status(bool *done)
{
    uint16_t irq = 0;
    esp_err_t err = get_irq(&irq);
    if (err != ESP_OK) return err;
    if (irq & IRQ_TIMEOUT) return ESP_ERR_TIMEOUT;
    *done = (irq & IRQ_TX_DONE) != 0;
    if (*done) s_tx_busy = false;
    return ESP_OK;
}

esp_err_t sx_deviation_end(void)
{
    const esp_err_t lasted = sx_voice_stop();
    const uint8_t standby = STANDBY_RC;
    const esp_err_t err = cmd(OP_SET_STANDBY, &standby, 1, NULL, 0);
    if (err != ESP_OK) (void)ls_lora_hw_reset();
    s_tx_busy = false;
    ls_board_hw_antenna_tx_end();
    const esp_err_t restored = sx_fsk_end();
    return err != ESP_OK ? err : restored != ESP_OK ? restored : lasted;
}

#ifndef LS_DMR_RADIO_HOST_TEST
#include "sx126x_voice_carrier.inc"
#endif

#if LS_BOARD_DEVIATION
#include "sx126x_dmr_radio.inc"
#endif
