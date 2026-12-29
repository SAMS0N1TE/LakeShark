/* The caller holds the socket lock across this session, including setup,
   frame writes and cleanup. SX uses finite buffer packets; LR refills a
   finite packet while it transmits. */
#include "ls_deviation_timing.h"

typedef struct {
    esp_err_t (*begin)(uint32_t hz, int dbm);
    esp_err_t (*send)(const uint8_t *packed, size_t len, uint32_t limit_us, int64_t end_us);
    esp_err_t (*status)(bool *done);
    esp_err_t (*end)(void);
} deviation_radio_t;

static esp_err_t sx_voice_begin(uint32_t hz, int dbm)
{
    if (dbm != LS_DEVIATION_POWER_DBM) return ESP_ERR_INVALID_ARG;
    return sx_deviation_begin(hz);
}

static const deviation_radio_t sx_deviation = {
    sx_voice_begin, sx_deviation_send, sx_deviation_status, sx_deviation_end,
};
#if LR20XX_BACKEND_BUILT
static const deviation_radio_t lr_deviation = {
    .begin = lr_deviation_begin, .end = lr_deviation_end,
};
#endif

static struct {
    const deviation_radio_t *radio;
    int64_t end_us, ready_us, deadline_us;
    size_t buffered;
    uint8_t next[LS_DEVIATION_PACKET_MAX];
} s_deviation;

static esp_err_t deviation_cleanup(esp_err_t err)
{
    const deviation_radio_t *radio = s_deviation.radio;
    s_deviation.radio = NULL;
    s_deviation.buffered = 0;
    s_deviation.deadline_us = 0;
    const esp_err_t stopped = radio->end();
    return err == ESP_OK ? stopped : err;
}

esp_err_t ls_deviation_tx_start(uint32_t hz, int dbm)
{
    if (!ls_lora_hw_locked_by_me() || s_deviation.radio) return ESP_ERR_INVALID_STATE;
    if (hz < 150000000u + LS_DEVIATION_HZ || hz > 960000000u - LS_DEVIATION_HZ)
        return ESP_ERR_INVALID_ARG;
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

static esp_err_t deviation_wait(void)
{
    if (!s_deviation.deadline_us) return ESP_OK;
    int64_t now = esp_timer_get_time();
    const int64_t tick_us = (int64_t)portTICK_PERIOD_MS * 1000;
    const int64_t left = s_deviation.ready_us - now;
    if (left >= 2 * tick_us) {
        vTaskDelay((TickType_t)(left / tick_us - 1));
        now = esp_timer_get_time();
    }
    if (s_deviation.ready_us > now)
        esp_rom_delay_us((uint32_t)(s_deviation.ready_us - now));
    do {
        bool done = false;
        const esp_err_t err = s_deviation.radio->status(&done);
        if (err != ESP_OK) return err;
        if (done) {
            s_deviation.deadline_us = 0;
            return ESP_OK;
        }
        esp_rom_delay_us(75);
        now = esp_timer_get_time();
    } while (now < s_deviation.deadline_us);
    return ESP_ERR_TIMEOUT;
}

static esp_err_t deviation_packet(void)
{
    esp_err_t err = deviation_wait();
    if (err != ESP_OK) return err;
    const uint32_t limit = ls_deviation_timeout(s_deviation.buffered);
    if (esp_timer_get_time() + limit >= s_deviation.end_us) return ESP_ERR_TIMEOUT;
    err = s_deviation.radio->send(s_deviation.next, s_deviation.buffered, limit,
                                   s_deviation.end_us);
    if (err == ESP_OK) {
        const int64_t now = esp_timer_get_time();
        s_deviation.ready_us = now + ls_deviation_airtime(s_deviation.buffered);
        s_deviation.deadline_us = now + limit;
        s_deviation.buffered = 0;
    }
    return err;
}

esp_err_t ls_deviation_tx_feed(const uint8_t *packed, size_t len)
{
    if (!ls_lora_hw_locked_by_me() || !s_deviation.radio) return ESP_ERR_INVALID_STATE;
    if (!packed || !len) return deviation_cleanup(ESP_ERR_INVALID_ARG);
    if (esp_timer_get_time() >= s_deviation.end_us) return deviation_cleanup(ESP_ERR_TIMEOUT);
#if LR20XX_BACKEND_BUILT
    if (s_deviation.radio == &lr_deviation) {
        const esp_err_t err = lr_deviation_feed(packed, len, s_deviation.end_us);
        return err == ESP_OK ? ESP_OK : deviation_cleanup(err);
    }
#endif

    while (len) {
        size_t take = sizeof(s_deviation.next) - s_deviation.buffered;
        if (take > len) take = len;
        memcpy(s_deviation.next + s_deviation.buffered, packed, take);
        s_deviation.buffered += take;
        if (s_deviation.buffered == sizeof(s_deviation.next)) {
            const esp_err_t err = deviation_packet();
            if (err != ESP_OK) return deviation_cleanup(err);
        }
        packed += take;
        len -= take;
    }
    return ESP_OK;
}

esp_err_t ls_deviation_tx_end(void)
{
    if (!ls_lora_hw_locked_by_me()) return ESP_ERR_INVALID_STATE;
    if (!s_deviation.radio) return ESP_OK;
#if LR20XX_BACKEND_BUILT
    if (s_deviation.radio == &lr_deviation)
        return deviation_cleanup(lr_deviation_finish(s_deviation.end_us));
#endif
    esp_err_t err = s_deviation.buffered ? deviation_packet() : ESP_OK;
    if (err == ESP_OK) err = deviation_wait();
    return deviation_cleanup(err);
}

void ls_deviation_tx_abort(void)
{
    if (ls_lora_hw_locked_by_me() && s_deviation.radio)
        (void)deviation_cleanup(ESP_OK);
}
