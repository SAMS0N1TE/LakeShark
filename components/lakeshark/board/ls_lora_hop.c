/* See ls_lora_hop.h. */
#include "ls_lora_hop.h"
#include "ls_lora.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

/* The SX1262 raises "preamble" within four symbols (LS_DUALMESH.md); one more
   for a hop that lands inside one. Mesh preambles are 16 or 32 symbols. */
enum { DETECT_SYMBOLS = 5, HOLD_SYMBOLS = 44, MAX_FAULTS = 8 };

static lr20xx_chip_scan_stats_t s_stats;

static bool is_sx(void) { return ls_lora_fitted() == LS_LORA_CHIP_SX126X; }
bool ls_lora_multi_scan_ok(void) { return is_sx() || (ls_lora_fitted_caps() & LS_LORA_CAP_CHIP_PROGRAMS) != 0; }

static esp_err_t go(ls_lora_cfg_t *c, const lr20xx_chip_chan_t *ch, uint8_t sync)
{
    c->freq_hz = ch->hz; c->bw_hz = ch->bw_hz; c->sf = ch->sf; c->sync_word = sync;
    esp_err_t err = ls_lora_rx_hop(c);
    if (err != ESP_ERR_NOT_SUPPORTED) return err;
    /* Outside the stretch the last calibration covered. */
    c->cal_min_mhz = (uint16_t)(ch->hz / 4000000u * 4u);
    c->cal_max_mhz = (uint16_t)(c->cal_min_mhz + 32u);
    err = ls_lora_configure(c);
    return err == ESP_OK ? ls_lora_receive() : err;
}

/* One look at a channel: 1 with a packet's length in *len (negative for a bad
   one), 0 for nothing, -1 for a fault. */
static int look(const lr20xx_chip_chan_t *ch, uint8_t *buf, size_t cap, int *len, float *rssi, float *snr)
{
    const int64_t symbol = ((int64_t)1000000 << ch->sf) / ch->bw_hz;
    int64_t until = esp_timer_get_time() + DETECT_SYMBOLS * symbol;
    bool held = false, header = false;
    for (;;) {
        vTaskDelay(1);
        const int f = ls_lora_rx_peek();
        if (f < 0) return -1;
        if (f & LS_LORA_END) {
            /* The pin behind the poll is read over an expander and may lag. */
            for (int i = 0; i < 20; i++) {
                *len = ls_lora_poll(buf, cap, rssi, snr);
                if (*len) return 1;
                vTaskDelay(1);
            }
            return 0;
        }
        if (!held && (f & (LS_LORA_PREAMBLE | LS_LORA_HEADER))) {
            held = true; s_stats.cads++;
            until = esp_timer_get_time() + HOLD_SYMBOLS * symbol;
        }
        if (!header && (f & LS_LORA_HEADER)) { header = true; until = esp_timer_get_time() + (ls_lora_airtime_ms(255) + 50) * 1000LL; }
        if (esp_timer_get_time() < until) continue;
        if (header) s_stats.rx_lost++;
        else if (held) s_stats.falses++;
        return 0;
    }
}

static esp_err_t hop_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_chip_scan_sink_t sink, void *ctx)
{
    ls_lora_cfg_t saved, c;
    const bool had = ls_lora_cfg() != NULL, rx = ls_lora_is_receiving();
    if (had) saved = *ls_lora_cfg(); else ls_lora_cfg_default(&saved);
    c = saved;
    c.implicit_rx_bytes = 0; c.crc_on = true; c.invert_iq = false; c.cr = 5; c.preamble = 16;
    uint8_t buf[255];
    int faults = 0;
    esp_err_t err = ls_lora_configure(&c);          /* an implicit header before would refuse every hop */
    for (unsigned i = 0; err == ESP_OK; i = (i + 1) % cfg->n) {
        if (!sink(ctx, NULL)) break;
        int len = 0; float rssi = 0, snr = 0;
        const esp_err_t moved = go(&c, &cfg->chans[i], cfg->sync_word);
        const int got = moved == ESP_OK ? look(&cfg->chans[i], buf, sizeof(buf), &len, &rssi, &snr) : -1;
        if (i + 1u == cfg->n) s_stats.passes++;
        if (got < 0) {
            /* A part being reset for somebody else comes back; a dead one does not. */
            if (++faults > MAX_FAULTS) err = moved != ESP_OK ? moved : ESP_FAIL;
            else vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        faults = 0;
        if (!got) continue;
        if (len < 0) { s_stats.rx_lost++; continue; }
        s_stats.packets++;
        const bool bare = ls_lora_rx_no_crc();
        const lr20xx_chip_packet_t p = { .channel = (uint8_t)i, .len = (uint8_t)len, .crc_ok = !bare, .no_crc = bare, .no_fei = true,
                                         .rssi_dbm = rssi, .snr_db = snr, .data = buf };
        if (!sink(ctx, &p)) break;
    }
    const esp_err_t back = ls_lora_configure(&saved);
    if (back == ESP_OK && rx) (void)ls_lora_receive();
    return err != ESP_OK ? err : back;
}

esp_err_t ls_lora_multi_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_chip_scan_sink_t sink, void *ctx,
                             lr20xx_chip_scan_stats_t *stats)
{
    if (!cfg || !cfg->chans || !cfg->n || cfg->n > 32 || !sink) return ESP_ERR_INVALID_ARG;
    if (!is_sx()) return lr20xx_chip_lora_scan(cfg, sink, ctx, stats, NULL);
    for (unsigned i = 0; i < cfg->n; i++)
        if (cfg->chans[i].hz < LS_LORA_RX_MIN_HZ || cfg->chans[i].hz > LS_LORA_RX_NARROW_MAX_HZ || !cfg->chans[i].bw_hz ||
            cfg->chans[i].sf < 5 || cfg->chans[i].sf > 12) return ESP_ERR_INVALID_ARG;
    memset(&s_stats, 0, sizeof(s_stats));
    esp_err_t err = ls_lora_start();
    if (err == ESP_OK) err = hop_scan(cfg, sink, ctx);
    if (stats) *stats = s_stats;
    return err;
}

esp_err_t ls_lora_multi_scan_counters(lr20xx_chip_scan_stats_t *stats)
{
    if (!is_sx()) return lr20xx_chip_scan_counters_locked(stats);
    *stats = s_stats;
    return ESP_OK;
}
