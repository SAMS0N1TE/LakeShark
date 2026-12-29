/* LR2021 GFSK packet handler with framing and whitening disabled. */
#include "ls_deviation_timing.h"

enum {
    LR_VOICE_FIFO = 256,
    LR_VOICE_REFILL = LR_VOICE_FIFO / 2,
    /* A new fixed packet briefly drops the carrier. Use the full 16-bit
       length and refill in place. The FIFO, input watchdog and session
       limit still bound the stream. Release drains only queued audio. */
    LR_VOICE_PACKET = UINT16_MAX,
    LR_VOICE_FIFO_FLAGS_CLEAR = 0x0114,
    LR_VOICE_FIFO_FLAGS = 0x011b,
    LR_VOICE_FIFO_LEVEL = 0x011d,
    LR_VOICE_FIFO_UNDERFLOW = 0x20,
};
static struct {
    unsigned length, queued;
    int64_t deadline_us;
} s_lr_voice;

typedef struct {
    uint32_t hz, bitrate, deviation;
    int dbm;
} lr_deviation_config_t;

static esp_err_t lr_prepare_deviation(const void *arg)
{
    const lr_deviation_config_t *cfg = arg;
    esp_err_t err = setup_radio(LR20XX_PKT_TYPE_GFSK, cfg->hz);
    if (err == ESP_OK) {
        const lr20xx_rx_bw_t bw = lr20xx_fsk_rx_bw(125000);
        err = step_lr(lr20xx_gfsk_set_modulation(cfg->bitrate, 0, bw.index,
                                               cfg->deviation), "SetGfskModulationParams");
    }
    if (err == ESP_OK) err = lr20xx_dcdc_workaround_set();
    if (err == ESP_OK) {
        const uint8_t sync[9] = { [8] = 0x80 };
        err = step_lr(lr20xx_write(LR20XX_OP_SET_GFSK_SYNC, sync, sizeof(sync)), "SetGfskSyncword");
    }
    if (err == ESP_OK) err = step_lr(lr20xx_set_pa_lf(cfg->dbm), "SetPaLf");
    if (err == ESP_OK) err = step_lr(lr20xx_set_standby(true), "SetStandby");
    const uint8_t fallback_xosc = 0x02;
    if (err == ESP_OK)
        err = step_lr(lr20xx_write(LR20XX_OP_SET_FALLBACK, &fallback_xosc, 1), "SetRxTxFallbackMode");
    return err;
}

static esp_err_t lr_deviation_configure(const lr_deviation_config_t *cfg)
{
    if (!s_bound || !s_info.lr2021 || !tx_hz_ok(cfg->hz)) return ESP_ERR_NOT_SUPPORTED;
    esp_err_t err = session_begin(lr_prepare_deviation, cfg);
    if (err == ESP_OK) {
        lr.fsk_active = true;
        s_lr_voice.length = s_lr_voice.queued = 0;
    }
    return err;
}

esp_err_t lr_deviation_begin(uint32_t hz, int dbm)
{
    if (dbm != LS_DEVIATION_POWER_DBM && dbm != 0) return ESP_ERR_INVALID_ARG;
    const lr_deviation_config_t cfg = { hz, LS_DEVIATION_BIT_RATE, LS_DEVIATION_HZ, dbm };
    return lr_deviation_configure(&cfg);
}

static esp_err_t lr_voice_check_underrun(void)
{
    uint8_t flags[2] = {0};
    const esp_err_t err = lr20xx_read(LR_VOICE_FIFO_FLAGS, NULL, 0, flags, sizeof(flags));
    if (err != ESP_OK) return err;
    return (flags[1] & LR_VOICE_FIFO_UNDERFLOW) ? ESP_ERR_TIMEOUT : ESP_OK;
}

static esp_err_t lr_voice_key(unsigned len, int64_t end_us)
{
    if (!lr20xx_tx_allowed() || !s_pa_lf || s_pa_hf) return ESP_ERR_INVALID_STATE;
    esp_err_t err = step_lr(lr20xx_gfsk_set_packet_fixed(0, 0, (uint16_t)len), "SetGfskPacketParams");
    if (err == ESP_OK) err = lr20xx_clear_irq(LR20XX_IRQ_ALL);
    const uint8_t clear_fifo_flags[2] = {0, LR_VOICE_FIFO_UNDERFLOW};
    if (err == ESP_OK)
        err = lr20xx_write(LR_VOICE_FIFO_FLAGS_CLEAR, clear_fifo_flags, sizeof(clear_fifo_flags));
    if (err == ESP_OK) err = tx_grid_tune_locked(NULL);
    if (err != ESP_OK) return err;

    const uint32_t limit = ls_deviation_timeout(len);
    s_lr_voice.deadline_us = esp_timer_get_time() + limit;
    if (s_lr_voice.deadline_us >= end_us) return ESP_ERR_TIMEOUT;
    const uint32_t ticks = ls_deviation_ticks(limit, 32768);
    const uint8_t args[] = { (uint8_t)(ticks >> 16), (uint8_t)(ticks >> 8), (uint8_t)ticks };
    err = step_lr(lr20xx_write(LR20XX_OP_SET_TX, args, sizeof(args)), "SetTx");
    lr.tx_busy = err == ESP_OK;
    return err;
}

static esp_err_t lr_voice_fifo(unsigned *level)
{
    uint8_t answer[2] = {0};
    const esp_err_t err = lr20xx_read(LR_VOICE_FIFO_LEVEL, NULL, 0, answer, sizeof(answer));
    if (err != ESP_OK) return err;
    *level = ((unsigned)answer[0] << 8) | answer[1];
    return *level <= LR_VOICE_FIFO ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t lr_voice_wait(bool complete)
{
    do {
        if (complete) {
            lr20xx_status_t st;
            const esp_err_t err = lr20xx_get_status(&st);
            if (err != ESP_OK) return err;
            if (!lr20xx_stat_plausible(st.stat) || LR20XX_STAT_RESET_SRC(st.stat))
                return ESP_ERR_INVALID_RESPONSE;
            if (st.irq & LR20XX_IRQ_TIMEOUT) return ESP_ERR_TIMEOUT;
            if (st.irq & LR20XX_IRQ_TX_DONE) {
                lr.tx_busy = false;
                return lr_voice_check_underrun();
            }
        } else {
            unsigned level;
            const esp_err_t err = lr_voice_fifo(&level);
            if (err != ESP_OK) return err;
            if (!level) {
                /* The last byte may already be in the modulator. */
                esp_rom_delay_us(2 * ls_deviation_airtime(1));
                return ESP_OK;
            }
        }
        vTaskDelay(1);
    } while (esp_timer_get_time() < s_lr_voice.deadline_us);
    return ESP_ERR_TIMEOUT;
}

esp_err_t lr_deviation_feed(const uint8_t *data, size_t len, int64_t end_us)
{
    while (len) {
        const int64_t now = esp_timer_get_time();
        if (now >= end_us || (lr.tx_busy && now >= s_lr_voice.deadline_us)) return ESP_ERR_TIMEOUT;
        if (s_lr_voice.queued == s_lr_voice.length) {
            if (lr.tx_busy) {
                const esp_err_t err = lr_voice_wait(true);
                if (err != ESP_OK) return err;
            }
            const int64_t left = end_us - esp_timer_get_time() - LS_DEVIATION_PACKET_MARGIN_US - 25000;
            if (left < (int64_t)ls_deviation_airtime(1)) return ESP_ERR_TIMEOUT;
            const unsigned bytes = (unsigned)(left / ls_deviation_airtime(1));
            s_lr_voice.length = bytes > LR_VOICE_PACKET ? LR_VOICE_PACKET : bytes;
            s_lr_voice.queued = 0;
            const esp_err_t err = lr20xx_clear_tx_fifo();
            if (err != ESP_OK) return err;
        }

        unsigned level = s_lr_voice.queued;
        if (lr.tx_busy) {
            const esp_err_t err = lr_voice_fifo(&level);
            if (err != ESP_OK) return err;
            if (!level) return ESP_ERR_TIMEOUT;  /* Feeder lost its on-air lead. */
        }
        unsigned take = s_lr_voice.length - s_lr_voice.queued;
        if (take > len) take = (unsigned)len;
        const unsigned room = LR_VOICE_FIFO - level;
        const unsigned minimum = take > LR_VOICE_REFILL ? LR_VOICE_REFILL : take;
        /* Before SetTx, finish prefill even when only a few bytes fit. */
        if (lr.tx_busy && room < minimum) {
            vTaskDelay(1);
            continue;
        }
        if (take > room) take = room;
        if (take > LS_DEVIATION_PACKET_MAX) take = LS_DEVIATION_PACKET_MAX;
        esp_err_t err = lr20xx_write_tx_fifo(data, take);
        /* The FIFO can run dry between the level read and this write. */
        if (err == ESP_OK && lr.tx_busy) err = lr_voice_check_underrun();
        if (err != ESP_OK) return err;

        data += take;
        len -= take;
        s_lr_voice.queued += take;
        if (!lr.tx_busy && (s_lr_voice.queued == LR_VOICE_FIFO || s_lr_voice.queued == s_lr_voice.length)) {
            const esp_err_t keyed = lr_voice_key(s_lr_voice.length, end_us);
            if (keyed != ESP_OK) return keyed;
        }
    }
    return ESP_OK;
}

esp_err_t lr_deviation_finish(int64_t end_us)
{
    if (!s_lr_voice.queued) return ESP_OK;
    if (!lr.tx_busy) {
        const esp_err_t err = lr_voice_key(s_lr_voice.queued, end_us);
        if (err != ESP_OK) return err;
        return lr_voice_wait(true);
    }
    /* Ending a partial packet deliberately drains the FIFO before standby. */
    return lr_voice_wait(s_lr_voice.length == s_lr_voice.queued);
}

esp_err_t lr_deviation_end(void)
{
    esp_err_t err = step_lr(lr20xx_set_standby(false), "SetStandby");
    if (err == ESP_OK) err = step_lr(lr20xx_clear_tx_fifo(), "ClearTxFifo");
    if (err == ESP_OK) err = step_lr(lr20xx_set_fallback_standby_rc(), "SetRxTxFallbackMode");
    if (err != ESP_OK) (void)ls_lora_hw_reset();
    lr.tx_busy = false;
    ls_board_hw_antenna_tx_end();
    const esp_err_t restored = lr_fsk_end();
    return err == ESP_OK ? restored : err;
}

#if LS_BOARD_DEVIATION
#include "lr2021_dmr_radio.inc"
#endif
