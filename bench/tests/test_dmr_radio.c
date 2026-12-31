/* SPDX-License-Identifier: GPL-3.0-or-later */
#define LS_DMR_RADIO_HOST_TEST 1
#include "ls_dmr_radio_private.h"
#include "ls_deviation_timing.h"

#include <assert.h>
#include <string.h>

#define LR20XX_BACKEND_BUILT 1
#define portTICK_PERIOD_MS 1
#define LR20XX_STAT_RESET_SRC(stat) ((stat) & 1u)

enum {
    LS_LORA_CHIP_SX126X, LS_LORA_CHIP_LR20XX, LS_TX_SOCKET,
    OP_SET_FALLBACK = 0x93, OP_SET_STANDBY = 0x80, OP_WRITE_BUFFER = 0x0e, OP_SET_TX = 0x83, OP_SET_RF_FREQ = 0x86,
    STANDBY_XOSC = 1, STANDBY_RC = 0, IRQ_TIMEOUT = 0x200, IRQ_TX_DONE = 1,
    LR20XX_PKT_TYPE_GFSK = 0, LR20XX_OP_SET_GFSK_SYNC = 0x0244, LR20XX_OP_SET_FALLBACK = 0x0206,
    LR20XX_OP_SET_TX = 0x020d, LR20XX_IRQ_TX_DONE = 1u << 19, LR20XX_IRQ_TIMEOUT = 1u << 21,
};
#define LR20XX_IRQ_ALL UINT32_MAX

typedef struct {
    uint32_t freq_hz, bitrate, deviation_hz, bandwidth_hz;
    int power_dbm;
    uint8_t payload_bytes;
    bool raw_fsk_tx;
} ls_fsk_cfg_t;
typedef struct { size_t length; const uint8_t *tx_buffer; } spi_transaction_t;
typedef struct { uint8_t index; } lr20xx_rx_bw_t;
typedef struct { uint16_t stat; uint32_t irq; } lr20xx_status_t;

static struct { bool fsk_active, tx_busy; } lr;
static struct { bool lr2021; } s_info = { .lr2021 = true };
static bool s_bound = true, s_pa_lf = true, s_pa_hf, s_cw_active, s_fsk_active, s_tx_busy;
static int s_chip;
static struct {
    int64_t now, first_launch, launched, finishes, expires, cancel_at;
    unsigned keys, resets, closes, grants, writes, route_delay, configures;
    int power_dbm;
    uint8_t fifo[LS_DEVIATION_PACKET_MAX], frame[LS_DEVIATION_PACKET_MAX + 2];
    size_t loaded, length, emitted;
    bool locked, wired, routed, busy, xosc, keyed, done, timeout;
    bool bad_load, lost_spitx, hang, bad_status, standby_fails, deny, tx_disabled;
} f;

/* What the packets now under test look like: DMR bursts, or LONG hops. */
static struct { uint32_t hz, rate, dev, bytes, air, budget; } want =
    { 433920000u, LS_DMR_RADIO_BIT_RATE, 3600u, LS_DMR_RADIO_PACKET_BYTES, LS_DMR_RADIO_AIRTIME_US, 30000 };
static uint32_t tuned;

static void standby(void) { f.keyed = false; }

static void advance(uint32_t us)
{
    f.now += us;
    if (!f.keyed) return;
    if (!f.hang && f.now >= f.finishes && f.finishes < f.expires) {
        f.emitted = f.length;
        f.done = true;
        standby();
    } else if (f.now >= f.expires) {
        f.timeout = true;
        standby();
    }
}

static int64_t esp_timer_get_time(void) { return f.now; }
static void esp_rom_delay_us(uint32_t us) { advance(us); }
static void vTaskDelay(unsigned ticks) { advance(ticks * 1000u); }
static bool ls_lora_hw_locked_by_me(void) { return f.locked; }
static bool ls_lora_hw_try_lock(void) { assert(!f.locked); return f.locked = true; }
static bool s_direct, s_no_direct;
static bool ls_lora_hw_launch_begin(void) { assert(f.locked && !s_direct); return s_direct = !s_no_direct; }
static bool ls_lora_hw_load_begin(void) { assert(f.locked && !s_direct); return s_direct = !s_no_direct; }
static esp_err_t ls_lora_hw_capture_fast(bool on) { assert(!on && s_direct); s_direct = false; return ESP_OK; }
static void ls_lora_hw_unlock(void) { assert(f.locked && !s_direct); f.locked = false; }
static bool ls_lora_hw_wait_not_busy(int ms) { (void)ms; return !f.busy; }
static int ls_lora_hw_busy_level(void) { return f.busy; }
static bool bound_locked(void) { return f.wired; }
static void tx_route_settle(void) { assert(!f.keyed); }
static uint8_t *ls_lora_hw_pkt(void) { return f.frame; }
static esp_err_t ls_lora_hw_reset(void) { ++f.resets; standby(); return ESP_OK; }
static void ls_board_hw_antenna_tx_end(void) { assert(!f.keyed); f.routed = false; }
static esp_err_t ls_board_hw_antenna_tx_begin(void)
{
    assert(!f.keyed);
    advance(f.route_delay);
    f.routed = true;
    return ESP_OK;
}

static int ls_tx_protect(int which, int power, bool continuous, uint32_t budget, int64_t now)
{
    assert(which == LS_TX_SOCKET && f.configures == 1 && power == f.power_dbm);
    assert(!continuous && budget == want.budget && now == f.now);
    ++f.grants;
    return f.deny;
}

static esp_err_t ls_lora_hw_transfer_bytes(const uint8_t *tx, uint8_t *rx, size_t n)
{
    assert(s_direct == !s_no_direct);          /* the start never waits for a cache sync */
    assert(!rx && f.routed && f.xosc && !f.keyed && f.loaded == f.length);
    assert(f.length == want.bytes && !f.done && !f.timeout);
    if (s_chip == LS_LORA_CHIP_SX126X) assert(n == 4 && tx[0] == OP_SET_TX);
    else assert(n == 5 && tx[0] == 2 && tx[1] == 0x0d);
    const uint32_t ticks = ((uint32_t)tx[n - 3] << 16) | ((uint32_t)tx[n - 2] << 8) | tx[n - 1];
    const uint32_t hz = s_chip == LS_LORA_CHIP_SX126X ? 64000u : 32768u;
    const uint32_t window = (uint32_t)((uint64_t)ticks * 1000000u / hz);
    assert(window >= want.air && window < want.budget);
    if (!f.keys) f.first_launch = f.now;
    f.launched = f.now;
    advance(50);
    f.keyed = true;
    f.finishes = f.now + want.air;
    f.expires = f.now + window;
    ++f.keys;
    return f.lost_spitx ? ESP_FAIL : ESP_OK;
}

static esp_err_t ls_lora_hw_transmit(const spi_transaction_t *transaction)
{
    assert(!s_direct);
    const uint8_t *bytes = transaction->tx_buffer;
    assert(transaction->length == (want.bytes + 2u) * 8u);
    assert(bytes[0] == OP_WRITE_BUFFER && !bytes[1] && !f.keyed);
    memcpy(f.fifo, bytes + 2, want.bytes);
    f.loaded = want.bytes;
    ++f.writes;
    advance(1000);
    return f.bad_load ? ESP_FAIL : ESP_OK;
}

static esp_err_t sx_fsk_begin(const ls_fsk_cfg_t *cfg)
{
    assert(!s_fsk_active && cfg->raw_fsk_tx);
    assert(cfg->freq_hz == want.hz && cfg->bitrate == want.rate);
    assert(cfg->deviation_hz == want.dev && cfg->payload_bytes == want.bytes);
    f.power_dbm = cfg->power_dbm;
    ++f.configures;
    s_fsk_active = true;
    return ESP_OK;
}

static esp_err_t sx_fsk_end(void) { s_fsk_active = false; ++f.closes; return ESP_OK; }
static esp_err_t sx_deviation_end(void);
static esp_err_t cmd(unsigned op, const uint8_t *data, size_t n, void *out, size_t read)
{
    if (op == OP_SET_RF_FREQ) {
        assert(!out && !read && n == 4 && !f.keyed && f.xosc);
        tuned = (uint32_t)data[0] << 24 | (uint32_t)data[1] << 16 | (uint32_t)data[2] << 8 | data[3];
        advance(60);
        return ESP_OK;
    }
    assert(!out && !read && n == 1);
    if (op == OP_SET_FALLBACK) assert(data[0] == 0x30);
    else {
        assert(op == OP_SET_STANDBY);
        if (data[0] == STANDBY_RC && f.standby_fails) return ESP_FAIL;
        f.xosc = data[0] == STANDBY_XOSC;
        standby();
    }
    return ESP_OK;
}

static esp_err_t clear_irq(unsigned clear)
{ assert(clear); f.done = f.timeout = false; return ESP_OK; }
static esp_err_t fsk_packet_params(uint8_t n)
{ assert(n == want.bytes); f.length = n; return ESP_OK; }
static esp_err_t xfer(const uint8_t *data, uint8_t *out, size_t n)
{ return ls_lora_hw_transfer_bytes(data, out, n); }
static esp_err_t get_irq(uint16_t *irq)
{
    advance(40);
    *irq = f.done ? IRQ_TX_DONE : f.timeout ? IRQ_TIMEOUT : 0;
    return f.bad_status ? ESP_FAIL : ESP_OK;
}

static esp_err_t step_lr(esp_err_t err, const char *name) { assert(name); return err; }
static esp_err_t setup_radio(unsigned mode, uint32_t hz)
{ assert(mode == LR20XX_PKT_TYPE_GFSK && hz == want.hz); return ESP_OK; }
static lr20xx_rx_bw_t lr20xx_fsk_rx_bw(uint32_t bw) { assert(bw == 125000u); return (lr20xx_rx_bw_t){3}; }
static esp_err_t lr20xx_gfsk_set_modulation(uint32_t rate, unsigned shape, uint8_t bw, uint32_t dev)
{ assert(rate == want.rate && !shape && bw == 3 && dev == want.dev); return ESP_OK; }
static esp_err_t lr20xx_dcdc_workaround_set(void) { return ESP_OK; }
static esp_err_t lr20xx_set_pa_lf(int dbm)
{
    f.power_dbm = dbm;
    ++f.configures;
    return ESP_OK;
}
static bool tx_hz_ok(uint32_t hz) { return hz == want.hz; }
static bool lr20xx_tx_allowed(void) { return !f.tx_disabled; }
static esp_err_t tx_grid_tune_locked(void *arg) { assert(!arg && !f.keyed); return ESP_OK; }
static bool lr20xx_stat_plausible(uint16_t st) { return st == 0x44; }
static esp_err_t lr_fsk_end(void) { lr.fsk_active = false; ++f.closes; return ESP_OK; }
static esp_err_t session_begin(esp_err_t (*start)(const void *), const void *arg)
{ assert(!lr.fsk_active); return start(arg); }
static esp_err_t lr20xx_set_standby(bool xosc)
{
    if (!xosc && f.standby_fails) return ESP_FAIL;
    f.xosc = xosc;
    standby();
    return ESP_OK;
}

static esp_err_t lr20xx_set_fallback_standby_rc(void) { assert(!f.keyed); return ESP_OK; }
static esp_err_t lr20xx_gfsk_set_packet_fixed(unsigned preamble, unsigned detect, uint16_t n)
{ assert(!preamble && !detect && n == want.bytes && !f.keyed); f.length = n; return ESP_OK; }
static esp_err_t lr20xx_clear_tx_fifo(void) { assert(!f.keyed); f.loaded = 0; return ESP_OK; }
static esp_err_t lr20xx_clear_irq(uint32_t clear) { return clear_irq(clear); }
static esp_err_t lr20xx_write_tx_fifo(const uint8_t *data, size_t len)
{
    assert(!f.keyed && len && len <= 62 && f.loaded + len <= f.length);
    memcpy(f.fifo + f.loaded, data, len);
    f.loaded += len;
    ++f.writes;
    advance((uint32_t)(len + 2u) * 4u);
    return f.bad_load ? ESP_FAIL : ESP_OK;
}

static esp_err_t lr20xx_get_status(lr20xx_status_t *status)
{
    advance(40);
    *status = (lr20xx_status_t){ .stat = 0x44, .irq = f.done ? LR20XX_IRQ_TX_DONE : f.timeout ? LR20XX_IRQ_TIMEOUT : 0 };
    return f.bad_status ? ESP_FAIL : ESP_OK;
}

static esp_err_t lr20xx_read(uint16_t op, const void *args, size_t len, uint8_t *out, size_t n)
{
    assert(!args && !len && n == 2);
    if (op == 0x011b) { out[0] = 0x20; out[1] = 0; }
    else { assert(op == 0x011d); out[0] = 0; out[1] = (uint8_t)f.loaded; }
    return ESP_OK;
}

static esp_err_t lr20xx_write(unsigned op, const uint8_t *args, size_t n)
{
    if (op == LR20XX_OP_SET_GFSK_SYNC) assert(n == 9 && args[8] == 0x80);
    else if (op == LR20XX_OP_SET_FALLBACK) assert(n == 1 && args[0] == 2);
    else { assert(op == 0x0114 && n == 2 && !args[0] && args[1] == 0x20); }
    return ESP_OK;
}

static uint32_t ls_lora_freq_steps(uint32_t hz) { return hz; }
static esp_err_t lr20xx_set_rf_frequency(uint32_t hz) { assert(!f.keyed && f.xosc); tuned = hz; advance(60); return ESP_OK; }

#include "sx126x_deviation_packet.inc"
#include "lr2021_deviation_packet.inc"
#include "sx126x_dmr_radio.inc"
#include "lr2021_dmr_radio.inc"
#include "lora_dmr_radio.inc"
#include "lora_hop_radio.inc"
#include "ls_dmr_worker.c"

static uint8_t pattern[LS_DMR_RADIO_PACKET_BYTES];

static bool cancel(void *context) { assert(context == &f); return f.now >= f.cancel_at; }

static void reset(int chip)
{
    memset(&f, 0, sizeof(f));
    f.locked = f.wired = true;
    f.cancel_at = INT64_MAX;
    s_chip = chip;
}

static void begin(int chip)
{
    reset(chip);
    assert(ls_dmr_radio_begin(433920000u) == ESP_OK);
    assert(f.power_dbm == -9);
}

static void queued(void)
{
    assert(ls_dmr_radio_prepare(pattern, sizeof(pattern)) == ESP_OK);
    assert(!f.keyed && f.loaded == sizeof(pattern));
    assert(!memcmp(f.fifo, pattern, sizeof(pattern)));
}

static void test_power(int chip)
{
    reset(chip);
    assert(ls_dmr_radio_begin_power(433920000u, LS_DMR_RADIO_MIN_POWER_DBM - 1) == ESP_ERR_INVALID_ARG);
    assert(ls_dmr_radio_begin_power(433920000u, LS_DMR_RADIO_MAX_POWER_DBM + 1) == ESP_ERR_INVALID_ARG);
    assert(!f.configures && !f.grants && !f.keys);

    for (int dbm = LS_DMR_RADIO_MIN_POWER_DBM; dbm <= LS_DMR_RADIO_MAX_POWER_DBM; ++dbm) {
        reset(chip);
        assert(ls_dmr_radio_begin_power(433920000u, dbm) == ESP_OK);
        assert(f.power_dbm == dbm);
        queued();
        assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_OK);
        assert(f.keys == 1 && f.grants == 1);
        assert(ls_dmr_radio_end() == ESP_OK && f.closes == 1);
    }
}

static void test_backend(int chip)
{
    begin(chip);
    queued();
    assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_OK);
    assert(f.launched == 5000 && f.emitted == sizeof(pattern) && f.expires < 35000);
    assert(f.keys == 1 && f.grants == 1 && !f.keyed && !f.routed);
    queued();
    assert(ls_dmr_radio_send_at(65000, 95000, cancel, &f) == ESP_OK);
    assert(f.launched == 65000 && f.keys == 2 && f.now < 95000);
    assert(f.writes == (chip == LS_LORA_CHIP_SX126X ? 2u : 8u));
    assert(ls_dmr_radio_end() == ESP_OK && f.closes == 1);

    begin(chip);
    queued();
    assert(ls_dmr_radio_send_at(1, 30001, cancel, &f) == ESP_ERR_TIMEOUT);
    assert(!f.keys && !f.routed && f.closes == 1);

    begin(chip);
    queued();
    f.busy = true;
    assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_ERR_TIMEOUT);
    assert(!f.keys && !f.routed && f.closes == 1);

    begin(chip);
    queued();
    assert(ls_dmr_radio_send_at(5000, 33334, cancel, &f) == ESP_ERR_INVALID_ARG);
    assert(!f.keys && !f.routed && f.closes == 1);

    begin(chip);
    queued();
    f.route_delay = 6000;
    assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_ERR_TIMEOUT);
    assert(!f.keys && !f.routed && f.closes == 1);

    begin(chip);
    queued();
    f.cancel_at = 3500;
    assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_ERR_INVALID_STATE);
    assert(!f.keys && !f.routed && f.closes == 1);

    begin(chip);
    queued();
    f.cancel_at = 10000;
    assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_ERR_INVALID_STATE);
    assert(f.keys == 1 && !f.keyed && !f.routed && f.closes == 1 && !f.emitted);

    begin(chip);
    queued();
    f.hang = true;
    assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_ERR_TIMEOUT);
    assert(f.keys == 1 && f.timeout && !f.keyed && !f.routed && f.closes == 1);

    begin(chip);
    queued();
    f.bad_status = true;
    assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_FAIL);
    assert(f.keys == 1 && !f.keyed && !f.routed && f.closes == 1);

    begin(chip);
    f.bad_load = true;
    assert(ls_dmr_radio_prepare(pattern, sizeof(pattern)) == ESP_FAIL);
    assert(!f.keys && f.closes == 1);

    begin(chip);
    queued();
    f.lost_spitx = true;
    f.standby_fails = true;
    assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_FAIL);
    assert(f.keys == 1 && f.resets == 1 && !f.keyed && !f.routed && f.closes == 1);

    reset(chip);
    assert(ls_dmr_radio_begin_power(433920000u, 0) == ESP_OK);
    queued();
    f.deny = true;
    assert(ls_dmr_radio_send_at(5000, 35000, cancel, &f) == ESP_ERR_INVALID_STATE);
    assert(!f.keys && !f.routed && f.closes == 1);
}

static bool permit(void *context, uint32_t hz)
{
    assert(hz == 433920000u);
    return !cancel(context);
}

static void test_prepared_speech(int chip)
{
    enum { speech_frames = 500, padding_frames = 4, call_packets = 170 };
    static star_dmr_voice_t voice;
    const star_dmr_voice_cfg_t cfg = {
        .channel = { STAR_DMR_MOBILE, 1, 11 },
        .call = { 0x123456, 0x813579, false },
        .pcm_rate = 8000,
        .launch_delay_us = 160,
    };
    int16_t pcm[STAR_DMR_PCM_FRAME_SAMPLES];
    for (unsigned i = 0; i < STAR_DMR_PCM_FRAME_SAMPLES; ++i) {
        pcm[i] = (int16_t)(((int)(i % 32u) - 16) * 400);
    }
    assert(star_dmr_voice_init(&voice, &cfg));
    for (unsigned i = 0; i < speech_frames; ++i) {
        assert(star_dmr_voice_write(&voice, pcm, STAR_DMR_PCM_FRAME_SAMPLES) == STAR_DMR_PCM_FRAME_SAMPLES);
    }
    assert(voice.encoded == speech_frames && !voice.armed);
    assert(star_dmr_voice_finish(&voice));

    reset(chip);
    f.locked = false;
    assert(ls_dmr_voice_run_power(&voice, 433920000u, 0, permit, &f) == ESP_OK);
    assert(voice.complete && voice.terminated && star_dmr_voice_fault(&voice) == STAR_DMR_OK);
    assert(voice.tail == speech_frames && voice.padded == padding_frames);
    assert(f.power_dbm == 0 && f.keys == call_packets && f.grants == call_packets);
    assert(f.launched - f.first_launch == (call_packets - 1) * STAR_DMR_PERIOD_US);
    assert(!f.locked && !f.keyed && !f.routed && f.closes == 1);
}

/* A LONG transmission: every slot on its own channel at its own time, one
   late slot left out without losing the call, the antenna held throughout. */
static void test_hops(int chip)
{
    const int64_t slot = 58776;
    uint8_t bits[LS_HOP_BYTES];
    const typeof(want) dmr = want;
    memset(&want, 0, sizeof(want));
    want.hz = 915000000u; want.rate = LS_HOP_BIT_RATE; want.dev = LS_HOP_DEVIATION_HZ; want.bytes = LS_HOP_BYTES;
    want.air = LS_HOP_AIR_US; want.budget = LS_HOP_AIR_US + 4000;
    reset(chip);
    f.locked = false;
    assert(ls_hop_tx_begin(want.hz, 10) == ESP_ERR_INVALID_STATE);
    f.locked = true;
    assert(ls_hop_tx_begin(want.hz, LS_DMR_RADIO_MAX_POWER_DBM + 1) == ESP_ERR_INVALID_ARG);
    assert(ls_hop_tx_begin(want.hz, 10) == ESP_OK && f.routed && f.power_dbm == 10);
    for (unsigned k = 0; k < 60; ++k) {
        const uint32_t hz = 903500000u + (k * 17u % 49u) * 500000u;
        const int64_t at = 10000 + k * slot;
        int late = -1;
        memset(bits, (int)k + 1, sizeof(bits));
        if (k == 30) {
            advance((uint32_t)(at + 1500 - f.now));
            assert(ls_hop_tx_send(hz, bits, at, &late) == ESP_ERR_TIMEOUT);
            continue;
        }
        assert(ls_hop_tx_send(hz, bits, at, &late) == ESP_OK);
        assert(tuned == hz && f.launched == at && late == 0 && f.emitted == sizeof(bits));
        assert(!memcmp(f.fifo, bits, sizeof(bits)) && f.routed && !f.keyed);
    }
    assert(f.keys == 59 && f.grants == 59 && !f.closes);
    assert(ls_hop_tx_end() == ESP_OK && f.closes == 1 && !f.routed);
    assert(ls_hop_tx_send(want.hz, bits, f.now + 5000, NULL) == ESP_ERR_INVALID_STATE);

    reset(chip);
    assert(ls_hop_tx_begin(want.hz, 0) == ESP_OK);
    f.deny = true;
    assert(ls_hop_tx_send(want.hz, bits, 5000, NULL) == ESP_ERR_INVALID_STATE);
    assert(!f.keys && !f.routed && f.closes == 1);

    reset(chip);
    assert(ls_hop_tx_begin(want.hz, 0) == ESP_OK);
    f.hang = true;
    assert(ls_hop_tx_send(want.hz, bits, 5000, NULL) != ESP_OK);
    assert(!f.keyed && !f.routed && f.closes == 1);
    want = dmr;
}

int main(void)
{
    for (size_t i = 0; i < sizeof(pattern); ++i) pattern[i] = (uint8_t)(i * 73u);
    test_backend(LS_LORA_CHIP_SX126X);
    test_backend(LS_LORA_CHIP_LR20XX);
    test_power(LS_LORA_CHIP_SX126X);
    test_power(LS_LORA_CHIP_LR20XX);
    test_prepared_speech(LS_LORA_CHIP_SX126X);
    test_prepared_speech(LS_LORA_CHIP_LR20XX);
    test_hops(LS_LORA_CHIP_SX126X);
    test_hops(LS_LORA_CHIP_LR20XX);
    return 0;
}
