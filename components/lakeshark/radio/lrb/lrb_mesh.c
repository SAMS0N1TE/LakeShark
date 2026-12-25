#include "lrb.h"

#include <string.h>

#include "esp_timer.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "ls_radios.h"
#include "tx_protection.h"

static struct {
    ls_lora_cfg_t cfg;
    uint8_t bw;
    bool valid, rx, tx;
    int64_t tx_until;
} s_b;

static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF }, CONT[3] = { 0xFF, 0xFF, 0xFF }, NOW[3] = { 0, 0, 0 };
#define B_ERRS (LR20XX_IRQ_CRC_ERROR | LR20XX_IRQ_LORA_HDR_ERROR | LR20XX_IRQ_LEN_ERROR)

static int b_standby(void) { return lrb_hal()->standby(lrb_hal()->context); }

static int b_pkt(uint8_t len)
{
    const ls_lora_cfg_t *c = &s_b.cfg;
    const uint8_t p[4] = { (uint8_t)(c->preamble >> 8), (uint8_t)c->preamble, len,
                           (uint8_t)((c->crc_on ? 2 : 0) | (c->invert_iq ? 1 : 0)) };
    return lrb_raw_cmd(0x0221, p, 4);
}

static uint32_t b_air_us(int len)
{
    const ls_lora_cfg_t *c = &s_b.cfg;
    return s_b.valid ? ls_tx_lora_airtime((unsigned)len, c->sf, c->bw_hz, c->cr, c->preamble, c->crc_on, false) : 0;
}

static esp_err_t b_configure(const ls_lora_cfg_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    if (cfg->sf < 5 || cfg->sf > 12 || cfg->cr < 5 || cfg->cr > 8 || cfg->implicit_rx_bytes ||
        cfg->power_dbm < LR20XX_TX_POWER_MIN_DBM || cfg->power_dbm > LR20XX_TX_POWER_MAX_DBM ||
        cfg->freq_hz < LR20XX_TX_FREQ_MIN_HZ || cfg->freq_hz >= LR20XX_TX_FREQ_LIMIT_HZ)
        return ESP_ERR_INVALID_ARG;
    if (!lrb_ready()) return ESP_ERR_INVALID_STATE;
    if (s_b.tx) return ESP_ERR_INVALID_STATE;
    const lr20xx_lora_bw_t bw = lr20xx_lora_bw_nearest(cfg->bw_hz);
    const lr2021_iq_rx rx = { .frequency_hz = cfg->freq_hz, .bandwidth_hz = 31250, .path = LR2021_IQ_PATH_AUTO };
    if (lrb_configure(&rx)) return ESP_FAIL;
    s_b.cfg = *cfg;
    s_b.cfg.bw_hz = bw.hz;
    s_b.bw = bw.code;
    s_b.valid = s_b.rx = false;
    const ls_lora_cfg_t *c = &s_b.cfg;
    const uint32_t hz = lr2021_iq_correct_hz(c->freq_hz, lrb_dev()->board.freq_ppb);
    const uint8_t type = 0, f[4] = { (uint8_t)(hz >> 24), (uint8_t)(hz >> 16), (uint8_t)(hz >> 8), (uint8_t)hz };
    const uint8_t mod[2] = { (uint8_t)((c->sf << 4) | s_b.bw),
                             (uint8_t)(((c->cr - 4) << 4) | (lr20xx_lora_ldro(c->sf, c->bw_hz) ? 1 : 0)) };
    const lr20xx_pa_lf_t pa = lr20xx_pa_lf_for_dbm(c->power_dbm);
    const uint8_t sel = 0, pacfg[3] = { 0x00, (uint8_t)((pa.duty << 4) | pa.slices), 0x10 };
    const uint8_t txp[2] = { (uint8_t)pa.power, LR20XX_TX_RAMP_48US };
    static const uint8_t TOL[11] = { 0xF3, 0x0A, 0x2C, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00 };
    lrb_lock();
    int e = b_standby();
    if (!e) e = lrb_raw_cmd(0x0207, &type, 1);
    if (!e) e = lrb_raw_cmd(0x0200, f, 4);
    if (!e) e = lrb_raw_cmd(0x0220, mod, 2);
    if (!e) e = b_pkt(255);
    if (!e) e = lrb_raw_cmd(0x0223, &c->sync_word, 1);
    if (!e) e = lrb_raw_cmd(0x0105, TOL, sizeof(TOL));
    if (!e) e = lrb_raw_cmd(0x020F, &sel, 1);
    if (!e) e = lrb_raw_cmd(0x0202, pacfg, 3);
    if (!e) e = lrb_raw_cmd(0x0203, txp, 2);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    lrb_unlock();
    s_b.valid = !e;
    return e ? ESP_FAIL : ESP_OK;
}

static const ls_lora_cfg_t *b_cfg(void) { return s_b.valid ? &s_b.cfg : NULL; }

static esp_err_t b_receive(void)
{
    if (!s_b.valid || s_b.tx) return ESP_ERR_INVALID_STATE;
    lrb_lock();
    int e = b_standby();
    if (!e) e = b_pkt(255);
    if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
    lrb_unlock();
    s_b.rx = !e;
    return e ? ESP_FAIL : ESP_OK;
}

static bool b_is_receiving(void) { return s_b.rx; }
static bool b_is_transmitting(void) { return s_b.tx; }

static esp_err_t b_send(const uint8_t *data, size_t len)
{
    if (!data || !len) return ESP_ERR_INVALID_ARG;
    if (len > 255) return ESP_ERR_INVALID_SIZE;
    if (!s_b.valid || s_b.tx) return ESP_ERR_INVALID_STATE;
    const uint32_t air = b_air_us((int)len);
    if (ls_tx_protect(LS_TX_LRB, s_b.cfg.power_dbm, false, air, (uint64_t)esp_timer_get_time()))
        return ESP_ERR_INVALID_STATE;
    lrb_lock();
    int e = b_standby();
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = b_pkt((uint8_t)len);
    if (!e) e = lrb_raw_cmd(0x011F, NULL, 0);
    if (!e) e = lrb_raw_fifo_write(data, len);
    if (!e) e = lrb_raw_cmd(0x020D, NOW, 3);
    lrb_unlock();
    s_b.rx = false;
    if (e) return ESP_FAIL;
    s_b.tx = true;
    s_b.tx_until = esp_timer_get_time() + (int64_t)air + air / 4 + 1000000;
    lrb_heat_key(1, true);
    return ESP_OK;
}

static bool b_send_done(void)
{
    if (!s_b.tx) return true;
    if (!lrb_try_lock()) return false;
    uint32_t q = 0;
    const bool done = !lrb_raw_irq(&q) && (q & (LR20XX_IRQ_TX_DONE | LR20XX_IRQ_TIMEOUT));
    if (!done && esp_timer_get_time() <= s_b.tx_until) {
        lrb_unlock();
        return false;
    }
    (void)b_standby();
    (void)lrb_raw_cmd(0x0116, ALL, 4);
    lrb_unlock();
    s_b.tx = false;
    lrb_heat_key(1, false);
    return true;
}

static bool s_b_no_crc;
static bool b_no_crc(void) { return s_b_no_crc; }
static int b_poll(uint8_t *buf, size_t max, float *rssi_dbm, float *snr_db)
{
    if (!s_b.valid || !s_b.rx || !buf || !max || !lrb_try_lock()) return 0;
    uint32_t q = 0;
    int n = 0;
    if (!lrb_raw_irq(&q) && q) {
        const uint8_t c[4] = { (uint8_t)(q >> 24), (uint8_t)(q >> 16), (uint8_t)(q >> 8), (uint8_t)q };
        (void)lrb_raw_cmd(0x0116, c, 4);
        if (q & B_ERRS) {
            n = -1;
        } else if (q & LR20XX_IRQ_RX_DONE) {
            uint8_t l[2] = { 0 }, d[9] = { 0 };
            s_b_no_crc = false;
            const size_t len = lrb_raw_read(0x0212, l, 2) ? 0 : (size_t)((l[0] << 8) | l[1]);
            if (len && len <= 255) {
                n = (int)(len < max ? len : max);
                if (lrb_raw_fifo_read(buf, (size_t)n)) n = 0;
                else if (!lrb_raw_read(0x022A, d, 9)) {
                    s_b_no_crc = !(d[0] & 0x10);
                    if (snr_db) *snr_db = (float)(int8_t)d[2] / 4.0f;
                    if (rssi_dbm) *rssi_dbm = -(float)(((unsigned)d[3] << 1) | ((d[5] >> 1) & 1u)) / 2.0f;
                }
            }
        }
        if (q & (B_ERRS | LR20XX_IRQ_RX_DONE)) (void)lrb_raw_cmd(0x011E, NULL, 0);
    }
    lrb_unlock();
    return n;
}

static esp_err_t b_rssi_inst(float *dbm)
{
    if (!s_b.rx) return ESP_ERR_INVALID_STATE;
    if (!lrb_try_lock()) return ESP_ERR_TIMEOUT;
    uint8_t d[2] = { 0 };
    const int e = lrb_raw_read(0x020B, d, 2);
    lrb_unlock();
    if (e) return ESP_FAIL;
    if (dbm) *dbm = lr20xx_rssi_dbm(d[0], d[1]);
    return ESP_OK;
}

static uint32_t b_airtime_ms(int len) { return (b_air_us(len) + 999u) / 1000u; }

static esp_err_t b_park(void)
{
    if (s_b.tx) return ESP_ERR_INVALID_STATE;
    s_b.rx = false;
    if (!lrb_ready()) return ESP_OK;
    lrb_lock();
    const int e = b_standby();
    lrb_unlock();
    return e ? ESP_FAIL : ESP_OK;
}

static const char *b_chip(void) { return "LR2021"; }
static bool b_no(void) { return false; }

const ls_radio_lora_t lrb_mesh_ops = {
    .configure = b_configure, .cfg = b_cfg, .receive = b_receive, .is_receiving = b_is_receiving,
    .is_transmitting = b_is_transmitting, .send = b_send, .send_done = b_send_done, .poll = b_poll, .rx_no_crc = b_no_crc,
    .rssi_inst = b_rssi_inst, .airtime_ms = b_airtime_ms, .park = b_park, .present = lrb_ready,
    .chip_name = b_chip, .fsk_active = b_no, .modes_active = b_no, .ook_active = b_no, .scanning = b_no,
};
