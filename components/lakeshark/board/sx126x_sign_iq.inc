/* SX1262 receive as complex samples.

   Register 0x0587 puts the FSK demodulator's sign bits on MISO, I while
   BUSY is high and Q while it is low (jeffersonpimenta/sx1262-re). At the
   117 kHz filter they change 250000 times a second. The parallel port
   photographs both pins 5000000 times a second into a ring in PSRAM, so
   nothing here depends on interrupt timing. Twenty photographs vote for
   each I and Q, a mixer takes the tuning offset out and a third-order CIC
   leaves 31250 complex samples a second.

   A wide session (sx_sign_wide.h) takes the 467 kHz filter, twice the
   photographs and gives 125000 a second through the same ring. */
#include "ls_pins.h"
#include "sx_sign_wide.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_private/gdma.h"
#include "esp_private/periph_ctrl.h"
#include "esp_rom_gpio.h"
#include "hal/cache_ll.h"
#include "hal/dma_types.h"
#include "hal/parlio_ll.h"
#include "soc/gdma_channel.h"
#include "soc/gpio_sig_map.h"

/* The offset is a sixteenth of the sign rate: the mixer is exact, and the
   limiter's harmonics fall outside the channel. */
enum { SXQ_BW = 117300, SXQ_OFFSET = -15625 };
enum { SXQ_BLOCK = 1280, SXQ_BLOCKS = 64, SXQ_PAIRS = 32, SXQ_RING = 4096 };
enum { SXQ_WIDE_BLOCKS = 128, SXQ_WIDE_PAIRS = SXQ_BLOCK / (SX_WIDE_BYTES * SX_WIDE_DEC), SXQ_WIDE_RING = 16384 };
enum { SXQ_SHARE_US = 250000, SXQ_SETTLE_US = 6000, SXQ_DEAD_BLOCKS = 100, SXQ_RETRIES = 4 };

static struct {
    ls_lora_cfg_t saved;
    uint32_t hz;
    bool saved_valid, saved_rx, gap, wide;
    unsigned blocks, pairs, ring_len;
    sx_wide_t dsp;
    uint8_t mux;
    gdma_channel_handle_t dma;
    dma_descriptor_align8_t *desc;
    uint8_t *raw;
    int16_t *ring;
    unsigned next, dead, phase;
    int32_t sum[2][3], comb[2][3];
    int16_t votes[256];
} s_sxq;
static unsigned s_sxq_read, s_sxq_write;
static bool s_slope_active, s_sxq_running, s_sxq_closing;

static esp_err_t sxq_program(void)
{
    const int64_t tune = (int64_t)s_sxq.hz + (s_sxq.wide ? SX_WIDE_OFFSET : SXQ_OFFSET);
    if (tune < 149900000 || tune > 960000000) return ESP_ERR_INVALID_ARG;
    const uint8_t standby = STANDBY_RC, gfsk = 0;
    const uint8_t modulation[] = { OP_SET_MOD_PARAMS, 0x03, 0x41, 0x55, 0,
                                   fsk_bw_code(s_sxq.wide ? SX_WIDE_BW : SXQ_BW), 0, 0x09, 0xD5 };
    const uint8_t packet[] = { OP_SET_PKT_PARAMS, 0, 32, 0, 32, 0, 0, 16, 1, 0 };
    const uint8_t rx[] = { 0xff, 0xff, 0xff };
    esp_err_t err = cmd(OP_SET_STANDBY, &standby, 1, NULL, 0);
    if (err == ESP_OK) err = cmd(OP_SET_PKT_TYPE, &gfsk, 1, NULL, 0);
    if (err == ESP_OK) err = scan_tune((uint32_t)tune);
    if (err == ESP_OK) err = xfer(modulation, NULL, sizeof(modulation));
    if (err == ESP_OK) err = xfer(packet, NULL, sizeof(packet));
    if (err == ESP_OK) err = clear_irq(0xffff);
    if (err == ESP_OK) err = cmd(OP_SET_RX, rx, sizeof(rx), NULL, 0);
    return err;
}

/* BUSY is a clock and SPI cannot read until the restoring write. The bus
   stays leased until readback succeeds or the radio has been reset. DIO2
   remains the antenna switch. */
static esp_err_t sxq_mux(uint8_t value)
{
    spi_transaction_t t = { .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA, .length = 32,
        .tx_data = { OP_WRITE_REGISTER, 0x05, 0x87, value }, .override_freq_hz = 2000000 };
    return spi_device_polling_transmit(ls_lora_hw_dev(), &t);
}

static esp_err_t sxq_release(void)
{
    esp_err_t err = sxq_mux(s_sxq.mux);
    esp_rom_delay_us(60);
    uint8_t data[8] __attribute__((aligned(4))) = { OP_READ_REGISTER, 0x05, 0x87, 0, 0 };
    spi_transaction_t check = { .length = 40, .tx_buffer = data, .rx_buffer = data };
    if (err != ESP_OK || !ls_lora_hw_wait_not_busy(20) ||
        spi_device_polling_transmit(ls_lora_hw_dev(), &check) != ESP_OK || data[4] != s_sxq.mux) {
        (void)ls_lora_hw_reset();
        err = ESP_FAIL;
        ESP_LOGE(TAG, "SX I/Q pin restore failed");
    }
    spi_device_release_bus(ls_lora_hw_dev());
    return err;
}

static esp_err_t sxq_acquire(void)
{
    if (sx_read_reg(0x0587, &s_sxq.mux, 1) != ESP_OK || !ls_lora_hw_wait_not_busy(20) ||
        spi_device_acquire_bus(ls_lora_hw_dev(), portMAX_DELAY) != ESP_OK) return ESP_FAIL;
    if (sxq_mux(0xe4) != ESP_OK) { (void)sxq_release(); return ESP_FAIL; }
    esp_rom_delay_us(60);
    return ESP_OK;
}

/* Descriptors are read and rewritten through the uncached alias. */
static inline volatile dma_descriptor_align8_t *sxq_desc(unsigned n)
{
    return (volatile dma_descriptor_align8_t *)CACHE_LL_L2MEM_NON_CACHE_ADDR(&s_sxq.desc[n]);
}

static void sxq_arm(unsigned n)
{
    volatile dma_descriptor_align8_t *d = sxq_desc(n);
    *(volatile uint32_t *)d = SXQ_BLOCK | (1u << 31);
}

static void sxq_capture_stop(void)
{
    parlio_ll_rx_start_soft_recv(&PARL_IO, false);
    parlio_ll_rx_start(&PARL_IO, false);
    parlio_ll_rx_update_config(&PARL_IO);
    (void)gdma_stop(s_sxq.dma);
    PERIPH_RCC_ATOMIC() { parlio_ll_rx_enable_clock(&PARL_IO, false); }
}

static void sxq_capture_start(void)
{
    parl_io_dev_t *hw = &PARL_IO;
    const hal_utils_clk_div_t div = { .integer = s_sxq.wide ? 16 : 32, .denominator = 1 };
    PERIPH_RCC_ATOMIC() {
        parlio_ll_enable_bus_clock(0, true);
        parlio_ll_reset_register(0);
        parlio_ll_rx_reset_clock(hw);
        parlio_ll_rx_set_clock_source(hw, PARLIO_CLK_SRC_PLL_F160M);
        parlio_ll_rx_set_clock_div(hw, &div);
        parlio_ll_rx_enable_clock(hw, true);
    }
    esp_rom_gpio_connect_in_signal(ls_pin(LS_PIN_SPI_MISO), PARLIO_RX_DATA0_PAD_IN_IDX, false);
    esp_rom_gpio_connect_in_signal(ls_lora_port()->busy, PARLIO_RX_DATA1_PAD_IN_IDX, false);
    parlio_ll_rx_set_bus_width(hw, 2);
    parlio_ll_rx_enable_clock_gating(hw, false);
    parlio_ll_rx_set_sample_clock_edge(hw, PARLIO_SAMPLE_EDGE_POS);
    parlio_ll_rx_set_bit_pack_order(hw, PARLIO_BIT_PACK_ORDER_LSB);
    parlio_ll_rx_set_soft_recv_mode(hw);
    parlio_ll_rx_set_recv_bit_len(hw, SXQ_BLOCK * 8);
    parlio_ll_rx_set_eof_condition(hw, PARLIO_LL_RX_EOF_COND_RX_FULL);
    parlio_ll_rx_enable_timeout(hw, false);
    parlio_ll_rx_update_config(hw);

    for (unsigned n = 0; n < s_sxq.blocks; n++) {
        volatile dma_descriptor_align8_t *d = sxq_desc(n);
        d->buffer = s_sxq.raw + n * SXQ_BLOCK;
        d->next = &s_sxq.desc[(n + 1) % s_sxq.blocks];
        sxq_arm(n);
    }
    s_sxq.next = s_sxq.dead = s_sxq.phase = 0;
    memset(s_sxq.sum, 0, sizeof s_sxq.sum);
    memset(s_sxq.comb, 0, sizeof s_sxq.comb);
    sx_wide_reset(&s_sxq.dsp);
    s_sxq.gap = true;
    (void)gdma_reset(s_sxq.dma);
    parlio_ll_rx_reset_fifo(hw);
    (void)gdma_start(s_sxq.dma, (intptr_t)s_sxq.desc);
    parlio_ll_rx_start(hw, true);
    parlio_ll_rx_start_soft_recv(hw, true);
    parlio_ll_rx_update_config(hw);
}

/* One block: 5120 photographs, 256 votes, 32 samples out. */
static void sxq_block(const uint8_t *p, int16_t *out)
{
    static const int16_t cosine[16] = { 256, 237, 181, 98, 0, -98, -181, -237,
                                        -256, -237, -181, -98, 0, 98, 181, 237 };
    unsigned phase = s_sxq.phase;
    for (unsigned n = 0; n < SXQ_PAIRS; n++, out += 2) {
        for (unsigned k = 0; k < 8; k++, p += 5) {
            const int packed = s_sxq.votes[p[0]] + s_sxq.votes[p[1]] + s_sxq.votes[p[2]] +
                               s_sxq.votes[p[3]] + s_sxq.votes[p[4]];
            const int i = (int8_t)packed, q = (packed - i) >> 8;
            const int c = cosine[phase], s = cosine[(phase + 12) & 15];
            phase = (phase + 1) & 15;
            const int mixed[2] = { i * c + q * s, q * c - i * s };
            for (unsigned a = 0; a < 2; a++) {
                int32_t *sum = s_sxq.sum[a];
                sum[0] += mixed[a];
                sum[1] += sum[0];
                sum[2] += sum[1];
            }
        }
        for (unsigned a = 0; a < 2; a++) {
            int32_t v = s_sxq.sum[a][2];
            for (unsigned j = 0; j < 3; j++) {
                const int32_t old = s_sxq.comb[a][j];
                s_sxq.comb[a][j] = v;
                v = (int32_t)((uint32_t)v - (uint32_t)old);
            }
            out[a] = (int16_t)(v >> 7);
        }
    }
    s_sxq.phase = phase;
}

/* False when the stream has to be started again. */
static bool sxq_drain(void)
{
    unsigned ready = 0;
    while (ready < s_sxq.blocks && !(*(volatile uint32_t *)sxq_desc((s_sxq.next + ready) % s_sxq.blocks) >> 31)) ready++;
    if (ready >= s_sxq.blocks - 1) return false;                 /* overrun: order is lost */
    s_sxq.dead = ready ? s_sxq.dead : s_sxq.dead + 2;
    while (ready--) {
        uint8_t *raw = s_sxq.raw + s_sxq.next * SXQ_BLOCK;
        (void)esp_cache_msync(raw, SXQ_BLOCK, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
        uint32_t any = 0, all = UINT32_MAX;
        for (unsigned k = 0; k < 8; k++) { any |= ((uint32_t *)raw)[k]; all &= ((uint32_t *)raw)[k]; }
        const bool clocked = (any & 0xaaaaaaaau) && ~all & 0xaaaaaaaau;
        s_sxq.dead = clocked ? 0 : s_sxq.dead + 1;
        const unsigned write = __atomic_load_n(&s_sxq_write, __ATOMIC_RELAXED);
        if (write - __atomic_load_n(&s_sxq_read, __ATOMIC_ACQUIRE) > s_sxq.ring_len - s_sxq.pairs) {
            s_sxq.gap = true;
        } else {
            int16_t *out = s_sxq.ring + 2 * (write % s_sxq.ring_len);
            if (s_sxq.wide) sx_wide_block(&s_sxq.dsp, raw, out, SXQ_WIDE_PAIRS);
            else sxq_block(raw, out);
            /* -32768 never leaves either filter, so it marks a break in the stream. */
            if (s_sxq.gap) { out[0] = INT16_MIN; s_sxq.gap = false; }
            __atomic_store_n(&s_sxq_write, write + s_sxq.pairs, __ATOMIC_RELEASE);
        }
        sxq_arm(s_sxq.next);
        s_sxq.next = (s_sxq.next + 1) % s_sxq.blocks;
    }
    return s_sxq.dead < SXQ_DEAD_BLOCKS;
}

static void sxq_free(void)
{
    if (s_sxq.dma) {
        (void)gdma_disconnect(s_sxq.dma);
        (void)gdma_del_channel(s_sxq.dma);
    }
    heap_caps_free(s_sxq.desc);
    heap_caps_free(s_sxq.raw);
    s_sxq.dma = NULL;
    s_sxq.desc = NULL;
    s_sxq.raw = NULL;
    s_sxq.ring = NULL;
}

static bool sxq_alloc(void)
{
    s_sxq.blocks = s_sxq.wide ? SXQ_WIDE_BLOCKS : SXQ_BLOCKS;
    s_sxq.pairs = s_sxq.wide ? SXQ_WIDE_PAIRS : SXQ_PAIRS;
    s_sxq.ring_len = s_sxq.wide ? SXQ_WIDE_RING : SXQ_RING;
    const size_t raw = s_sxq.blocks * SXQ_BLOCK, bytes = raw + s_sxq.ring_len * 4;
    s_sxq.raw = heap_caps_aligned_calloc(128, 1, bytes, MALLOC_CAP_SPIRAM);
    s_sxq.desc = heap_caps_aligned_calloc(128, s_sxq.blocks, sizeof(*s_sxq.desc), MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!s_sxq.raw || !s_sxq.desc) return false;
    s_sxq.ring = (int16_t *)(s_sxq.raw + raw);
    /* The zeros of calloc leave the cache now, not later over the first samples. */
    (void)esp_cache_msync(s_sxq.raw, bytes,
                          ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    (void)esp_cache_msync(s_sxq.desc, s_sxq.blocks * sizeof(*s_sxq.desc),
                          ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    if (s_sxq.wide) sx_wide_init(&s_sxq.dsp);
    else sx_sign_votes(s_sxq.votes);
    const gdma_channel_alloc_config_t alloc = { .direction = GDMA_CHANNEL_DIRECTION_RX };
    const gdma_strategy_config_t strategy = { .owner_check = false, .auto_update_desc = true };
    const gdma_transfer_config_t transfer = { .max_data_burst_size = 64, .access_ext_mem = true };
    return gdma_new_axi_channel(&alloc, &s_sxq.dma) == ESP_OK &&
           gdma_connect(s_sxq.dma, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_PARLIO, 0)) == ESP_OK &&
           gdma_apply_strategy(s_sxq.dma, &strategy) == ESP_OK &&
           gdma_config_transfer(s_sxq.dma, &transfer) == ESP_OK;
}

static void sx_slope_close_locked(void)
{
    if (!ls_sx_voice_active()) return;
    __atomic_store_n(&s_slope_active, false, __ATOMIC_RELEASE);
    const uint8_t standby = STANDBY_RC;
    if (cmd(OP_SET_STANDBY, &standby, 1, NULL, 0) != ESP_OK)
        (void)ls_lora_hw_reset();
    s_probe_active = false;
    if (s_sxq.saved_valid && configure_lora(&s_sxq.saved) == ESP_OK && s_sxq.saved_rx)
        (void)sx_receive();
}

/* A hopping receiver (ls_hop_radio.h). The photographs go on while the part
   moves, so the samples keep their count and only their content is lost. */
#include "ls_hop_radio.h"
static ls_hop_want_fn s_sxq_want;
static void *s_sxq_want_context;
void ls_sx_voice_hop(ls_hop_want_fn want, void *context)
{
    s_sxq_want = want;
    s_sxq_want_context = context;
}
static bool sxq_move(uint32_t hz)
{
    const uint8_t standby = STANDBY_XOSC, rx[] = { 0xff, 0xff, 0xff };
    const uint32_t steps = ls_lora_freq_steps(hz + SXQ_OFFSET);
    const uint8_t a[4] = { (uint8_t)(steps >> 24), (uint8_t)(steps >> 16), (uint8_t)(steps >> 8), (uint8_t)steps };
    esp_err_t err = sxq_release();
    if (err != ESP_OK) return false;
    err = cmd(OP_SET_STANDBY, &standby, 1, NULL, 0);
    if (err == ESP_OK) err = cmd(OP_SET_RF_FREQ, a, sizeof(a), NULL, 0);
    if (err == ESP_OK) err = cmd(OP_SET_RX, rx, sizeof(rx), NULL, 0);
    if (err == ESP_OK) s_sxq.hz = hz;
    return err == ESP_OK && sxq_acquire() == ESP_OK;
}

static void sxq_worker(void *unused)
{
    (void)unused;
    unsigned faults = 0;
    int64_t settled = esp_timer_get_time() + SXQ_SETTLE_US;
    while (ls_sx_voice_active()) {
        vTaskDelay(1);
        if (__atomic_load_n(&s_sxq_closing, __ATOMIC_ACQUIRE) || esp_timer_get_time() < settled ||
            !ls_lora_hw_try_lock()) continue;
        if (ls_sx_voice_active()) {
            bool good = !ls_lora_hw_capture_active() && sxq_acquire() == ESP_OK;
            if (good) {
                ls_lora_hw_session(true);
                sxq_capture_start();
                const int64_t share_at = esp_timer_get_time() + SXQ_SHARE_US;
                bool yield = false, moved = true;     /* moved false: the bus is no longer ours */
                int64_t away = 0;
                const uint32_t home = s_sxq_want ? s_sxq_want(s_sxq_want_context, 0) : 0;
                while (good && !yield && !__atomic_load_n(&s_sxq_closing, __ATOMIC_ACQUIRE)) {
                    vTaskDelay(s_sxq_want ? 1 : 2);
                    good = sxq_drain();
                    yield = ls_lora_hw_slope_shared() && esp_timer_get_time() >= share_at;
                    if (good && s_sxq_want) {
                        const uint32_t hz = s_sxq_want(s_sxq_want_context, __atomic_load_n(&s_sxq_write, __ATOMIC_RELAXED));
                        const int64_t now = esp_timer_get_time();
                        if (hz != home) away = now;
                        if (now - away < 100000) yield = false;      /* in a call: the bus waits for its end */
                        if (hz != s_sxq.hz) { good = moved = sxq_move(hz); yield = false; }
                    }
                }
                sxq_capture_stop();
                if (moved && sxq_release() != ESP_OK) good = false;
                ls_lora_hw_session(false);
            }
            if (good) faults = 0;
            else if (++faults > SXQ_RETRIES || sxq_program() != ESP_OK) {
                ESP_LOGW(TAG, "SX I/Q stopped after %u faults", faults);
                sx_slope_close_locked();
            } else settled = esp_timer_get_time() + SXQ_SETTLE_US;
        }
        ls_lora_hw_unlock();
    }
    sxq_free();
    __atomic_store_n(&s_sxq_running, false, __ATOMIC_RELEASE);
    vTaskDelete(NULL);
}

static esp_err_t sxq_open(uint32_t hz, bool wide)
{
    if (hz < 150000000u || hz > 960000000u) return ESP_ERR_INVALID_ARG;
    if (!ls_lora_hw_try_lock()) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if (!ls_lora_present()) err = ls_lora_start();
    if (err == ESP_OK && ls_lora_chip() != LS_LORA_CHIP_SX126X)
        err = ESP_ERR_NOT_SUPPORTED;
    if (err == ESP_OK && (s_fsk_active || s_scanning || s_tx_busy || s_probe_active || s_cw_active ||
                          __atomic_load_n(&s_sxq_running, __ATOMIC_ACQUIRE)))
        err = ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        s_sxq.hz = hz;
        s_sxq.wide = wide;
        s_sxq.saved = s_cfg;
        s_sxq.saved_valid = s_cfg_valid;
        s_sxq.saved_rx = s_rx_mode || s_rearm;
        ls_lora_cfg_t setup;
        ls_lora_cfg_default(&setup);
        setup.freq_hz = hz;
        const uint16_t mhz = (uint16_t)(hz / 4000000u * 4u);
        setup.cal_min_mhz = mhz - 4;
        setup.cal_max_mhz = mhz + 8;
        err = configure_lora(&setup);
        s_cfg_valid = s_rx_mode = s_rearm = false;
        s_probe_active = true;
        __atomic_store_n(&s_slope_active, true, __ATOMIC_RELEASE);
        if (err == ESP_OK) err = sxq_program();
        if (err == ESP_OK) err = sxq_alloc() ? ESP_OK : ESP_ERR_NO_MEM;
        if (err == ESP_OK) {
            __atomic_store_n(&s_sxq_read, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&s_sxq_write, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&s_sxq_closing, false, __ATOMIC_RELAXED);
            __atomic_store_n(&s_sxq_running, true, __ATOMIC_RELEASE);
            if (xTaskCreatePinnedToCore(sxq_worker, "sx_iq", 3584, NULL, tskIDLE_PRIORITY + 9, NULL, 1) != pdPASS) {
                __atomic_store_n(&s_sxq_running, false, __ATOMIC_RELEASE);
                err = ESP_ERR_NO_MEM;
            }
        }
        if (err != ESP_OK) {
            sx_slope_close_locked();
            sxq_free();
        }
    }
    ls_lora_hw_unlock();
    return err;
}

esp_err_t ls_sx_voice_open(uint32_t hz) { return sxq_open(hz, false); }
esp_err_t ls_sx_wide_open(uint32_t hz) { return sxq_open(hz, true); }

void ls_sx_voice_close(void)
{
    if (!ls_sx_voice_active()) return;
    __atomic_store_n(&s_sxq_closing, true, __ATOMIC_RELEASE);
    if (!ls_lora_hw_lock_wait()) return;
    sx_slope_close_locked();
    ls_lora_hw_unlock();
    for (unsigned wait = 0; wait < 60 && __atomic_load_n(&s_sxq_running, __ATOMIC_ACQUIRE); wait++)
        vTaskDelay(1);
}

bool ls_sx_voice_active(void)
{
    return __atomic_load_n(&s_slope_active, __ATOMIC_ACQUIRE);
}

int ls_sx_voice_read(int16_t *pairs, int cap, bool *gap)
{
    if (gap) *gap = false;
    if (!pairs || cap <= 0 || !ls_sx_voice_active()) return -1;
    unsigned read = __atomic_load_n(&s_sxq_read, __ATOMIC_RELAXED);
    const unsigned write = __atomic_load_n(&s_sxq_write, __ATOMIC_ACQUIRE);
    int n = 0;
    for (; read != write && n < cap; read++, n++) {
        const int16_t *pair = s_sxq.ring + 2 * (read % s_sxq.ring_len);
        const bool mark = pair[0] == INT16_MIN;
        if (mark && n) break;
        if (mark && gap) *gap = true;
        pairs[2 * n] = mark ? 0 : pair[0];
        pairs[2 * n + 1] = pair[1];
    }
    __atomic_store_n(&s_sxq_read, read, __ATOMIC_RELEASE);
    return n;
}
