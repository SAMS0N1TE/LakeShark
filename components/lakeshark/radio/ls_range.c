/* LR2021 round trip ranging on radio A (datasheet RTToF section). */
#include "ls_range.h"

#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_board_hw.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "tx_protection.h"

bool ls_mesh_radio_hold(bool hold) __attribute__((weak));
bool ls_mesh_radio_held(void) __attribute__((weak));

#define RNG_BW       500000u
#define RNG_SYMS     8u
#define IRQ_RESP     (1u << 28)
#define IRQ_DISCARD  (1u << 29)
#define IRQ_VALID    (1u << 30)
#define IRQ_TIMEOUT  (1u << 31)
#define PLL_FRAC     0xF40144u   /* its low 7 bits must be 0 while ranging */

/* The answer's fixed delay at 500 kHz, by spreading factor. Any value works
   as long as both sides agree; these put the zero near the antenna. */
#define DELAY_SF7    20567u
#define DELAY_SF10   19959u

static ls_range_cfg_t s_cfg;
static bool s_on, s_hold;

static esp_err_t put(uint16_t op, const uint8_t *a, size_t n)
{
    const esp_err_t e = lr20xx_write(op, a, n);
    return e == ESP_OK ? lr20xx_check_last_ok() : e;
}

static void be32(uint8_t *p, uint32_t v)
{ p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

bool ls_range_supported(void)
{
    lr20xx_info_t i;
    return ls_lora_chip() == LS_LORA_CHIP_LR20XX && lr20xx_bound_info(&i) && i.lr2021;
}

static esp_err_t listen(void)
{
    static const uint8_t all[4] = { 0xFF, 0xFF, 0xFF, 0xFF }, cont[3] = { 0xFF, 0xFF, 0xFF };
    esp_err_t e = lr20xx_write(0x0116, all, 4);
    if (e == ESP_OK) e = lr20xx_write(0x020C, cont, 3);
    return e;
}

static esp_err_t program(void)
{
    const uint8_t type = 4, prm = RNG_SYMS;
    const uint8_t sf = s_cfg.far ? 10 : 7;
    uint8_t a[5], b[4], d[4];
    be32(a, s_cfg.pair); a[4] = 4;               /* whole address checked */
    be32(b, s_cfg.pair);
    be32(d, s_cfg.far ? DELAY_SF10 : DELAY_SF7);
    esp_err_t e = lr20xx_set_standby(true);
    if (e == ESP_OK) e = put(0x0207, &type, 1);
    if (e == ESP_OK) e = lr20xx_lora_set_modulation(sf, lr20xx_lora_bw_nearest(RNG_BW).code, 1, false);
    if (e == ESP_OK) e = lr20xx_lora_set_packet(12, 0, false, true, false);
    if (e == ESP_OK) e = put(0x0278, a, 5);
    if (e == ESP_OK) e = put(0x0279, b, 4);
    if (e == ESP_OK) e = put(0x027B, d, 4);
    if (e == ESP_OK) e = put(0x027C, &prm, 1);
    if (e == ESP_OK) e = lr20xx_write_reg_mask32(PLL_FRAC, 0x7F, 0);
    return e;
}

esp_err_t ls_range_begin(const ls_range_cfg_t *cfg)
{
    if (!cfg || cfg->dbm < -9 || cfg->dbm > 22) return ESP_ERR_INVALID_ARG;
    if (s_on) return ESP_ERR_INVALID_STATE;
    if (!ls_range_supported()) return ESP_ERR_NOT_SUPPORTED;
    s_cfg = *cfg;
    if (!s_cfg.hz) s_cfg.hz = 915000000u;
    /* The app on the screen asks, so this is a foreground hold: the background
       one is refused unless a built-in radio screen is open. */
    if (ls_mesh_radio_hold && ls_mesh_radio_held) {
        ls_mesh_radio_hold(true);
        bool held = false;
        for (int i = 0; i < 150 && !(held = ls_mesh_radio_held()); i++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!held) { ls_mesh_radio_hold(false); return ESP_ERR_INVALID_STATE; }
        s_hold = true;
    }
    /* A session in the driver's own terms: it sets the frequency, the
       amplifier and the calibration, and marks the radio as taken. */
    const ls_fsk_cfg_t f = { .freq_hz = s_cfg.hz, .bitrate = 50000, .deviation_hz = 25000, .bandwidth_hz = 117300,
                             .sync_word = 0x2DD4, .sync_bits = 16, .payload_bytes = 16, .preamble_bits = 32,
                             .power_dbm = s_cfg.dbm };
    esp_err_t e = ls_board_hw_antenna_tx_begin();
    const bool ant = e == ESP_OK;
    if (e == ESP_OK) e = ls_lora_fsk_begin(&f);
    const bool fsk = e == ESP_OK;
    if (e == ESP_OK) e = program();
    if (e == ESP_OK) e = listen();
    if (e != ESP_OK) {
        if (fsk) { (void)lr20xx_set_standby(true); (void)ls_lora_fsk_end(); }
        if (ant) ls_board_hw_antenna_tx_end();
        if (s_hold) { ls_mesh_radio_hold(false); s_hold = false; }
        return e;
    }
    s_on = true;
    return ESP_OK;
}

esp_err_t ls_range_ask(ls_range_hit_t *out)
{
    if (!s_on || !out) return ESP_ERR_INVALID_STATE;
    const uint32_t air_us = s_cfg.far ? 45000 : 6000;
    if (ls_tx_protect(LS_TX_SOCKET, s_cfg.dbm, false, air_us, esp_timer_get_time())) return ESP_ERR_NOT_ALLOWED;
    esp_err_t e = lr20xx_set_standby(true);
    if (e == ESP_OK) e = lr20xx_clear_irq(0xFFFFFFFFu);
    if (e == ESP_OK) e = lr20xx_set_tx();
    uint32_t irq = 0;
    const int64_t t0 = esp_timer_get_time();
    while (e == ESP_OK && esp_timer_get_time() - t0 < (s_cfg.far ? 200000 : 60000)) {
        lr20xx_status_t st;
        if (lr20xx_get_status(&st) == ESP_OK && (st.irq & (IRQ_VALID | IRQ_TIMEOUT))) { irq = st.irq; break; }
        vTaskDelay(1);
    }
    if (e == ESP_OK && (irq & IRQ_VALID)) {
        const uint8_t kind = 0;
        uint8_t r[4] = { 0 };
        e = lr20xx_read(0x027A, &kind, 1, r, sizeof r);
        int32_t raw = (int32_t)((uint32_t)r[0] << 16 | (uint32_t)r[1] << 8 | r[2]);
        if (raw & 0x800000) raw -= 0x1000000;
        out->counts = raw;
        out->rssi_dbm = -(float)r[3] / 2.0f;
    } else if (e == ESP_OK) e = ESP_ERR_TIMEOUT;
    (void)lr20xx_set_standby(true);
    const esp_err_t back = listen();
    return e != ESP_OK ? e : back;
}

unsigned ls_range_answered(void)
{
    if (!s_on) return 0;
    lr20xx_status_t st;
    if (lr20xx_get_status(&st) != ESP_OK) return 0;
    const uint32_t q = st.irq & (IRQ_RESP | IRQ_DISCARD);
    if (q) (void)lr20xx_clear_irq(q);
    return (q & IRQ_RESP) ? 1 : 0;
}

void ls_range_end(void)
{
    if (!s_on) return;
    s_on = false;
    (void)lr20xx_set_standby(true);
    (void)ls_lora_fsk_end();
    ls_board_hw_antenna_tx_end();
    if (s_hold) { ls_mesh_radio_hold(false); s_hold = false; }
}
