/* An SX1262 going through a list of LoRa channels, on a made up radio: one
   sender with a 16 symbol preamble, heard only by a receiver on its channel. */
#include "ls_test.h"
#include "ls_lora_hop.h"
#include "ls_lora.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

void ls_shim_time_set(int64_t us);
void ls_shim_time_advance(int64_t us);
int64_t esp_timer_get_time(void);

static ls_lora_chip_t fitted = LS_LORA_CHIP_SX126X;
static ls_lora_cfg_t cfg_now;
static bool have_cfg, receiving, dead, bare, bad;
static unsigned configures, hops, lr_runs, hop_fails;
static uint32_t cal_lo, cal_hi;
/* the sender */
static uint32_t air_hz; static uint8_t air_sf, air_sync; static int64_t air_from, air_every; static unsigned air_left;
static int64_t tuned_at;
static uint8_t delivered;

static double sym_us(uint8_t sf, uint32_t bw) { return (double)(1u << sf) * 1e6 / bw; }
static int64_t air_us(void) { return (int64_t)((16 + 4.25 + 40) * sym_us(air_sf, 62500)); }

ls_lora_chip_t ls_lora_fitted(void) { return fitted; }
uint32_t ls_lora_fitted_caps(void) { return fitted == LS_LORA_CHIP_LR20XX ? LS_LORA_CAP_CHIP_PROGRAMS : 0; }
esp_err_t ls_lora_start(void) { return ESP_OK; }
const ls_lora_cfg_t *ls_lora_cfg(void) { return have_cfg ? &cfg_now : NULL; }
void ls_lora_cfg_default(ls_lora_cfg_t *c) { memset(c, 0, sizeof(*c)); c->freq_hz = 915000000; c->sf = 7; c->bw_hz = 125000; c->cr = 5; c->preamble = 8; c->cal_min_mhz = 902; c->cal_max_mhz = 928; }
static void tuned(void) { tuned_at = esp_timer_get_time(); receiving = true; delivered = 0; }
esp_err_t ls_lora_configure(const ls_lora_cfg_t *c)
{
    ++configures; cfg_now = *c; have_cfg = true; receiving = false; cal_lo = c->cal_min_mhz; cal_hi = c->cal_max_mhz;
    LS_CHECK(cal_lo < cal_hi);
    ls_shim_time_advance(5000);
    return dead ? ESP_FAIL : ESP_OK;
}
esp_err_t ls_lora_receive(void) { tuned(); return ESP_OK; }
bool ls_lora_is_receiving(void) { return receiving; }
esp_err_t ls_lora_rx_hop(const ls_lora_cfg_t *c)
{
    if (dead) return ESP_FAIL;
    if (hop_fails) { --hop_fails; return ESP_ERR_TIMEOUT; }
    const uint32_t mhz = c->freq_hz / 1000000u;
    if (mhz < cal_lo || mhz >= cal_hi || cfg_now.implicit_rx_bytes) return ESP_ERR_NOT_SUPPORTED;
    ++hops; cfg_now = *c; ls_shim_time_advance(500); tuned();
    return ESP_OK;
}
/* The frame on the air now, or NULL: where it began. */
static int64_t frame(void)
{
    const int64_t t = esp_timer_get_time();
    if (t < air_from) return -1;
    const int64_t k = (t - air_from) / air_every;
    if (k >= (int64_t)air_left) return -1;
    const int64_t at = air_from + k * air_every;
    return t < at + air_us() + 20000 ? at : -1;
}
int ls_lora_rx_peek(void)
{
    if (!receiving) return -1;
    const int64_t at = frame(), t = esp_timer_get_time();
    if (at < 0 || delivered || cfg_now.freq_hz != air_hz || cfg_now.sf != air_sf || cfg_now.bw_hz != 62500 || cfg_now.sync_word != air_sync) return 0;
    const double s = sym_us(air_sf, 62500);
    const int64_t from = tuned_at > at ? tuned_at : at;
    if (from > at + (int64_t)(12 * s)) return 0;                /* too little of the preamble was left */
    return (t >= from + (int64_t)(4 * s) ? LS_LORA_PREAMBLE : 0) | (t >= at + (int64_t)(28 * s) ? LS_LORA_HEADER : 0) |
           (t >= at + air_us() ? LS_LORA_END : 0);
}
int ls_lora_poll(uint8_t *b, size_t n, float *r, float *s)
{
    if (!(ls_lora_rx_peek() & LS_LORA_END)) return 0;
    delivered = 1;
    if (bad) return -1;
    LS_CHECK(n >= 40); memset(b, 0xA5, 40); *r = -88; *s = 7;
    return 40;
}
bool ls_lora_rx_no_crc(void) { return bare; }
uint32_t ls_lora_airtime_ms(int len) { return (uint32_t)(sym_us(cfg_now.sf, cfg_now.bw_hz) * (20 + len) / 1000); }
esp_err_t lr20xx_chip_lora_scan(const lr20xx_chip_scan_cfg_t *c, lr20xx_chip_scan_sink_t s, void *x, lr20xx_chip_scan_stats_t *st, lr20xx_chip_result_t *o)
{ (void)c; (void)s; (void)x; (void)st; (void)o; ++lr_runs; return ESP_OK; }
esp_err_t lr20xx_chip_scan_counters_locked(lr20xx_chip_scan_stats_t *s) { (void)s; ++lr_runs; return ESP_OK; }
void vTaskDelay(TickType_t t) { ls_shim_time_advance((int64_t)(t ? t : 1) * 1000 * portTICK_PERIOD_MS); }

typedef struct { int64_t until; unsigned got, ch, len; lr20xx_chip_packet_t last; } sink_t;
static bool sink(void *ctx, const lr20xx_chip_packet_t *p)
{
    sink_t *k = ctx;
    if (p) { ++k->got; k->ch = p->channel; k->len = p->len; k->last = *p; LS_EQ_INT(0xA5, p->data[39]); }
    return esp_timer_get_time() < k->until;
}
static void reset(void)
{
    ls_shim_time_set(1000000);
    fitted = LS_LORA_CHIP_SX126X; have_cfg = receiving = dead = bare = bad = false;
    configures = hops = lr_runs = hop_fails = 0; cal_lo = cal_hi = 0;
    air_sf = 7; air_sync = 0x12; air_hz = 910525000; air_from = 1200000; air_every = 700000; air_left = 100; delivered = 0;
}
static lr20xx_chip_chan_t chans[8];
static lr20xx_chip_scan_cfg_t plan(unsigned n)
{
    for (unsigned i = 0; i < 8; i++) chans[i] = (lr20xx_chip_chan_t){ .hz = 908525000 + i * 1000000, .bw_hz = 62500, .sf = 7 };
    return (lr20xx_chip_scan_cfg_t){ .chans = chans, .n = (uint8_t)n, .sync_word = 0x12 };
}

LS_CASE(the_lr2021_scans_by_itself)
{
    reset(); fitted = LS_LORA_CHIP_LR20XX;
    lr20xx_chip_scan_cfg_t c = plan(3); sink_t k = { .until = 2000000 }; lr20xx_chip_scan_stats_t s;
    LS_EQ_INT(ESP_OK, ls_lora_multi_scan(&c, sink, &k, &s)); LS_EQ_INT(ESP_OK, ls_lora_multi_scan_counters(&s));
    LS_EQ_UINT(2, lr_runs); LS_EQ_UINT(0, hops); LS_CHECK(ls_lora_multi_scan_ok());
}
LS_CASE(refuses_what_the_chip_cannot_tune)
{
    reset();
    lr20xx_chip_scan_cfg_t c = plan(3); sink_t k = { .until = 2000000 };
    chans[2].hz = 2440000000u; LS_EQ_INT(ESP_ERR_INVALID_ARG, ls_lora_multi_scan(&c, sink, &k, NULL));
    c = plan(0); LS_EQ_INT(ESP_ERR_INVALID_ARG, ls_lora_multi_scan(&c, sink, &k, NULL));
    LS_EQ_UINT(0, configures);
}
/* Three channels at SF7/62.5k take about 35 ms a round, under a 16 symbol
   preamble's 33 ms plus what a hop may still catch: nearly everything lands. */
LS_CASE(hears_a_sender_on_one_of_three_channels)
{
    reset(); have_cfg = true; ls_lora_cfg_default(&cfg_now); cfg_now.freq_hz = 906875000; cfg_now.implicit_rx_bytes = 9; receiving = true;
    lr20xx_chip_scan_cfg_t c = plan(3); sink_t k = { .until = 40000000 }; lr20xx_chip_scan_stats_t s;
    LS_EQ_INT(ESP_OK, ls_lora_multi_scan(&c, sink, &k, &s));
    printf("three channels: %u of 55, %u passes, %u cads, %u falses\n", k.got, s.passes, s.cads, s.falses);
    LS_CHECK(k.got >= 45); LS_EQ_UINT(k.got, s.packets); LS_EQ_UINT(2, k.ch); LS_EQ_UINT(40, k.len);
    LS_CHECK(k.last.crc_ok && k.last.no_fei && !k.last.no_crc && k.last.rssi_dbm == -88);
    LS_CHECK(s.passes > 500);
    /* The mesh's settings are back, and it hears again. */
    LS_EQ_UINT(906875000, cfg_now.freq_hz); LS_EQ_UINT(9, cfg_now.implicit_rx_bytes); LS_CHECK(receiving);
}
LS_CASE(a_plan_over_two_bands_is_calibrated_for_each)
{
    reset(); air_hz = 869525000; air_every = 300000;
    lr20xx_chip_scan_cfg_t c = plan(2); chans[0].hz = 433175000; chans[1].hz = 869525000;
    sink_t k = { .until = 20000000 }; lr20xx_chip_scan_stats_t s;
    LS_EQ_INT(ESP_OK, ls_lora_multi_scan(&c, sink, &k, &s));
    LS_CHECK(k.got >= 40); LS_EQ_UINT(1, k.ch); LS_CHECK(configures > 100); LS_EQ_UINT(0, hops);
    LS_CHECK(!receiving);                               /* nobody was listening before */
}
LS_CASE(bad_packets_are_counted_and_bare_ones_marked)
{
    reset(); bad = true;
    lr20xx_chip_scan_cfg_t c = plan(3); sink_t k = { .until = 10000000 }; lr20xx_chip_scan_stats_t s;
    LS_EQ_INT(ESP_OK, ls_lora_multi_scan(&c, sink, &k, &s));
    LS_EQ_UINT(0, k.got); LS_CHECK(s.rx_lost >= 8); LS_EQ_UINT(0, s.packets);
    reset(); bare = true; k = (sink_t){ .until = 5000000 };
    LS_EQ_INT(ESP_OK, ls_lora_multi_scan(&c, sink, &k, &s));
    LS_CHECK(k.got && k.last.no_crc && !k.last.crc_ok);
}
LS_CASE(a_short_fault_passes_and_a_dead_radio_ends_it)
{
    reset(); hop_fails = 4;
    lr20xx_chip_scan_cfg_t c = plan(3); sink_t k = { .until = 5000000 }; lr20xx_chip_scan_stats_t s;
    LS_EQ_INT(ESP_OK, ls_lora_multi_scan(&c, sink, &k, &s)); LS_CHECK(k.got);
    reset(); hop_fails = 1000; k = (sink_t){ .until = 5000000 };
    LS_EQ_INT(ESP_ERR_TIMEOUT, ls_lora_multi_scan(&c, sink, &k, &s)); LS_CHECK(esp_timer_get_time() < 2000000);
    reset(); dead = true;
    LS_EQ_INT(ESP_FAIL, ls_lora_multi_scan(&c, sink, &k, &s));
}
