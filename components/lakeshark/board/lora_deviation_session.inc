/* The caller holds the socket lock across this session, including setup,
   writes and cleanup. Both radios refill one packet while it transmits, so the
   carrier never drops inside a transmission. */
#include "ls_deviation_timing.h"

typedef struct {
    esp_err_t (*begin)(uint32_t hz, int dbm);
    esp_err_t (*feed)(const uint8_t *packed, size_t len, int64_t end_us);
    esp_err_t (*finish)(int64_t end_us);
    esp_err_t (*end)(void);
} deviation_radio_t;

static const deviation_radio_t sx_deviation = {
    sx_deviation_begin, sx_deviation_feed, sx_deviation_finish, sx_deviation_end,
};
#if LR20XX_BACKEND_BUILT
static const deviation_radio_t lr_deviation = {
    lr_deviation_begin, lr_deviation_feed, lr_deviation_finish, lr_deviation_end,
};
#endif

static struct {
    const deviation_radio_t *radio;
    int64_t end_us;
} s_deviation;

static esp_err_t deviation_cleanup(esp_err_t err)
{
    const deviation_radio_t *radio = s_deviation.radio;
    s_deviation.radio = NULL;
    const esp_err_t stopped = radio->end();
    return err == ESP_OK ? stopped : err;
}

esp_err_t ls_deviation_tx_start(uint32_t hz, int dbm)
{
    if (!ls_lora_hw_locked_by_me() || s_deviation.radio) return ESP_ERR_INVALID_STATE;
    if (hz < 150000000u + LS_DEVIATION_HZ || hz > 960000000u - LS_DEVIATION_HZ)
        return ESP_ERR_INVALID_ARG;
    if (dbm < LS_DEVIATION_POWER_DBM || dbm > LS_DEVIATION_POWER_MAX_DBM) return ESP_ERR_INVALID_ARG;
    if (!bound_locked()) return ESP_ERR_NOT_SUPPORTED;

    const deviation_radio_t *radio = NULL;
    if (s_chip == LS_LORA_CHIP_SX126X) radio = &sx_deviation;
#if LR20XX_BACKEND_BUILT
    if (s_chip == LS_LORA_CHIP_LR20XX) radio = &lr_deviation;
#endif
    if (!radio) return ESP_ERR_NOT_SUPPORTED;
    tx_route_settle();
    esp_err_t err = radio->begin(hz, dbm);
    if (err != ESP_OK) return err;
    s_deviation.radio = radio;
    s_deviation.end_us = esp_timer_get_time() + LS_DEVIATION_SESSION_US;
    err = ls_board_hw_antenna_tx_begin();
    return err == ESP_OK ? ESP_OK : deviation_cleanup(err);
}

esp_err_t ls_deviation_tx_feed(const uint8_t *packed, size_t len)
{
    if (!ls_lora_hw_locked_by_me() || !s_deviation.radio) return ESP_ERR_INVALID_STATE;
    if (!packed || !len) return deviation_cleanup(ESP_ERR_INVALID_ARG);
    if (esp_timer_get_time() >= s_deviation.end_us) return deviation_cleanup(ESP_ERR_TIMEOUT);
    const esp_err_t err = s_deviation.radio->feed(packed, len, s_deviation.end_us);
    return err == ESP_OK ? ESP_OK : deviation_cleanup(err);
}

esp_err_t ls_deviation_tx_end(void)
{
    if (!ls_lora_hw_locked_by_me()) return ESP_ERR_INVALID_STATE;
    if (!s_deviation.radio) return ESP_OK;
    return deviation_cleanup(s_deviation.radio->finish(s_deviation.end_us));
}

void ls_deviation_tx_abort(void)
{
    if (ls_lora_hw_locked_by_me() && s_deviation.radio)
        (void)deviation_cleanup(ESP_OK);
}
