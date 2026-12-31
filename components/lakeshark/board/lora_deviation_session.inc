/* The caller holds the socket lock across this session, including setup,
   writes and cleanup. Both radios refill one packet while it transmits, so the
   carrier never drops inside a transmission. */
#include "ls_deviation_timing.h"
#include "ls_freq_tx.h"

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

/* ls_freq_tx.h */
esp_err_t ls_freq_tx_send(uint32_t hz, int dbm, const int16_t *values, size_t n)
{
    if (!values || !n || n > LS_FREQ_TX_MAX_VALUES) return ESP_ERR_INVALID_ARG;
    if (hz < 150000000u + 62500u || hz > 960000000u - 62500u ||
        dbm < LS_DEVIATION_POWER_DBM || dbm > LS_DEVIATION_POWER_MAX_DBM) return ESP_ERR_INVALID_ARG;
    for (size_t i = 0; i < n; i++)
        if (values[i] > LS_FREQ_TX_MAX || values[i] < -LS_FREQ_TX_MAX) return ESP_ERR_INVALID_ARG;
    const UBaseType_t prio = uxTaskPriorityGet(NULL);       /* before the lock can lend one */
    ls_lora_hw_lock();
    esp_err_t err = !bound_locked() || s_chip != LS_LORA_CHIP_SX126X ? ESP_ERR_NOT_SUPPORTED :
        s_deviation.radio ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        tx_route_settle();
        err = sx_freq_begin(hz, dbm);
        if (err == ESP_OK) {
            const int64_t end = esp_timer_get_time() + n * (1000000u / LS_FREQ_TX_RATE) + 500000;
            err = ls_tx_protect(LS_TX_SOCKET, dbm, false, (uint32_t)(n * (1000000u / LS_FREQ_TX_RATE)), (uint64_t)esp_timer_get_time()) ?
                ESP_ERR_INVALID_STATE : ls_board_hw_antenna_tx_begin();
            /* 32 ms of values in store, topped up every 5: too little for a
               task behind the screen and the mesh, the carrier broke at 100 ms.
               It keeps this until the carrier is off, which came 200 ms late. */
            vTaskPrioritySet(NULL, configMAX_PRIORITIES - 2);
            if (err == ESP_OK) err = sx_freq_send(values, n, end);
            const esp_err_t stopped = sx_deviation_end();
            vTaskPrioritySet(NULL, prio);
            if (err == ESP_OK) err = stopped;
        }
    }
    ls_lora_hw_unlock();
    return err;
}
