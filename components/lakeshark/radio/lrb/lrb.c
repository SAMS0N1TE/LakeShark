/* Radio B: the second LR2021 on SPI3 (lrb.h). The ESP32-P4 side of the
   vendored lr2021_iq_dev adapter, modelled on lr2021-sdr's radio.c: one SPI
   bus and device, a mutex, BUSY and a GPIO reset. Frames go out in pieces of
   up to 1 KB with chip select held, staged through an internal DMA buffer, so
   a frame from a PSRAM stack or buffer needs no bounce allocation. Inside a
   stream session the bus is owned and frames take lr2021-sdr's register path
   (bus_transfer): the driver's per-transaction cost could not carry 576 kS/s
   IQ8 for the LTE cell search (FIFO overflow at 16 MHz). */
#include "lrb.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_rom_gpio.h"
#include "esp_private/gpio.h"
#include "soc/io_mux_reg.h"
#include "soc/spi_periph.h"
#include "hal/spi_ll.h"
#include "hal/gpio_ll.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_cpu.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ls_pins.h"

#define LRB_PIECE 1024   /* one FIFO frame (2 + 1020 bytes) per DMA transaction */
#define LRB_LDO_CHAN 4

static const char *TAG = "lrb";

typedef struct {
    spi_device_handle_t spi;
    SemaphoreHandle_t mutex;
    lr2021_iq_dev dev;
    lr2021_iq_board board;
    uint8_t *piece, *piece_rx; /* LRB_PIECE bytes each, internal, DMA-capable */
    bool bus_owned;            /* inside a stream session: register path */
    volatile bool pins_free;   /* NSS/SCK/MOSI let go: a chip program drives its own pads */
    volatile bool ready;
    char status[48];
} lrb_t;

static lrb_t s_lrb = { .status = "not started" };
static esp_ldo_channel_handle_t s_ldo;
/* Raw FIFO frames: up to 1020 data bytes. Used only with the lock held. */
static EXT_RAM_BSS_ATTR uint8_t s_fifo_frame[1022];

static const struct { const char *name; int gpio; } PINS[] = {
    { "sclk", CONFIG_LS_LRB_SCLK }, { "mosi", CONFIG_LS_LRB_MOSI },
    { "miso", CONFIG_LS_LRB_MISO }, { "cs",   CONFIG_LS_LRB_CS },
    { "busy", CONFIG_LS_LRB_BUSY }, { "rst",  CONFIG_LS_LRB_RST },
};
#define NPINS (sizeof(PINS) / sizeof(PINS[0]))

/* ---- bus callbacks -------------------------------------------------------- */

/* Register-path bounce buffer: one 64-byte piece. */
static DRAM_ATTR uint32_t s_ll_buf[64 / 4 + 1];

static void IRAM_ATTR ll_piece(spi_dev_t *hw, uint8_t *b, size_t m, bool keep)
{
    memcpy(s_ll_buf, b, m);
    spi_ll_dma_rx_enable(hw, false);
    spi_ll_dma_tx_enable(hw, false);
    spi_ll_clear_int_stat(hw);
    spi_ll_enable_mosi(hw, true);
    spi_ll_enable_miso(hw, true);
    spi_ll_set_mosi_bitlen(hw, m * 8);
    spi_ll_set_miso_bitlen(hw, m * 8);
    spi_ll_master_keep_cs(hw, keep);
    spi_ll_write_buffer(hw, (const uint8_t *)s_ll_buf, m * 8);
    spi_ll_apply_config(hw);
    spi_ll_user_start(hw);
    while (!spi_ll_usr_is_done(hw)) { }
    spi_ll_read_buffer(hw, (uint8_t *)s_ll_buf, m * 8);
    memcpy(b, s_ll_buf, m);
}

static int IRAM_ATTR bus_transfer(void *ctx, uint8_t *b, size_t n)
{
    lrb_t *r = ctx;
    if (!n) return 0;
    if (r->pins_free) return LR2021_IQ_STATE;
    if (r->bus_owned) {
        /* Inside a stream session (lr2021-sdr radio.c): a long frame sends its
           cache-line multiple by DMA from aligned buffers, the rest and every
           short frame go straight through the SPI registers, all under one chip
           select. The driver's per-transaction cost held 576 kS/s IQ8 off. TX
           FIFO writes (0x0002) stay on the registers. */
        spi_dev_t *hw = SPI_LL_GET_HW(SPI3_HOST);
        size_t off = 0;
        if (n >= 256 && n <= LRB_PIECE && !(b[0] == 0 && b[1] == 2)) {
            off = n & ~(size_t)63;
            memcpy(r->piece, b, off);
            spi_transaction_t t = {
                .flags = SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL | (off < n ? SPI_TRANS_CS_KEEP_ACTIVE : 0),
                .length = off * 8, .tx_buffer = r->piece, .rx_buffer = r->piece_rx,
            };
            if (spi_device_polling_transmit(r->spi, &t) != ESP_OK) return LR2021_IQ_IO;
            memcpy(b, r->piece_rx, off);
        }
        for (; off < n; off += 64) {
            const size_t m = n - off > 64 ? 64 : n - off;
            ll_piece(hw, b + off, m, off + m < n);
        }
        return 0;
    }
    if (spi_device_acquire_bus(r->spi, portMAX_DELAY) != ESP_OK) return LR2021_IQ_IO;
    int e = 0;
    for (size_t off = 0; !e && off < n; off += LRB_PIECE) {
        const size_t m = n - off > LRB_PIECE ? LRB_PIECE : n - off;
        memcpy(r->piece, b + off, m);
        spi_transaction_t t = {
            .flags = off + m < n ? SPI_TRANS_CS_KEEP_ACTIVE : 0,
            .length = m * 8, .tx_buffer = r->piece, .rx_buffer = r->piece,
        };
        e = spi_device_polling_transmit(r->spi, &t) == ESP_OK ? 0 : LR2021_IQ_IO;
        if (!e) memcpy(b + off, r->piece, m);
    }
    spi_device_release_bus(r->spi);
    return e;
}

static int bus_fast(void *ctx, bool on)
{
    lrb_t *r = ctx;
    if (on) {
        if (r->bus_owned) return LR2021_IQ_STATE;
        int e = spi_device_acquire_bus(r->spi, portMAX_DELAY);
        /* One driver transaction loads this device's clock, mode and chip select
           into the peripheral before the register path takes over. */
        spi_transaction_t prime = { 0 };
        if (!e) e = spi_device_polling_transmit(r->spi, &prime);
        if (!e) r->bus_owned = true;
        else spi_device_release_bus(r->spi);
        return e ? LR2021_IQ_IO : 0;
    }
    if (r->bus_owned) { spi_device_release_bus(r->spi); r->bus_owned = false; }
    return 0;
}

/* One WriteRegMem32 frame from an interrupt (the FM transmitter's sample
   clock). Only while the bus is owned (hal->fast(true)) and the caller's
   session holds the radio lock, so nothing else drives SPI3. Returns 1 when
   BUSY was high and nothing was sent. */
static DRAM_ATTR uint32_t s_isr_buf[3];
static volatile bool s_isr_pending;

/* Starts the frame and returns: the interrupt never waits on the bus. A
   frame still running from the last tick (2) or BUSY high (1) skips this
   one. lrb_isr_flush() waits for the last frame before the bus is handed
   back. */
int IRAM_ATTR lrb_isr_reg_write(uint32_t addr, uint32_t v)
{
    if (!s_lrb.bus_owned) return -1;
    spi_dev_t *hw = SPI_LL_GET_HW(SPI3_HOST);
    if (s_isr_pending && !spi_ll_usr_is_done(hw)) return 2;
    s_isr_pending = false;
    if (gpio_ll_get_level(&GPIO, CONFIG_LS_LRB_BUSY)) return 1;
    uint8_t *b = (uint8_t *)s_isr_buf;
    b[0] = 0x01; b[1] = 0x04; b[2] = (uint8_t)(addr >> 16); b[3] = (uint8_t)(addr >> 8); b[4] = (uint8_t)addr;
    b[5] = (uint8_t)(v >> 24); b[6] = (uint8_t)(v >> 16); b[7] = (uint8_t)(v >> 8); b[8] = (uint8_t)v;
    spi_ll_dma_rx_enable(hw, false);
    spi_ll_dma_tx_enable(hw, false);
    spi_ll_clear_int_stat(hw);
    spi_ll_enable_mosi(hw, true);
    spi_ll_enable_miso(hw, true);
    spi_ll_set_mosi_bitlen(hw, 9 * 8);
    spi_ll_set_miso_bitlen(hw, 9 * 8);
    spi_ll_master_keep_cs(hw, false);
    spi_ll_write_buffer(hw, b, 9 * 8);
    spi_ll_apply_config(hw);
    spi_ll_user_start(hw);
    s_isr_pending = true;
    return 0;
}

void lrb_isr_flush(void)
{
    if (!s_lrb.bus_owned) return;
    spi_dev_t *hw = SPI_LL_GET_HW(SPI3_HOST);
    const int64_t end = esp_timer_get_time() + 1000;
    while (s_isr_pending && !spi_ll_usr_is_done(hw) && esp_timer_get_time() < end) { }
    s_isr_pending = false;
}

static int bus_busy(void *ctx) { (void)ctx; return gpio_get_level(CONFIG_LS_LRB_BUSY); }
static int bus_reset(void *ctx, bool asserted)
{
    (void)ctx;
    if (asserted) lrb_irq_note_reset();   /* the DIO routing is gone with it */
    return gpio_set_level(CONFIG_LS_LRB_RST, asserted ? 0 : 1) == ESP_OK ? 0 : LR2021_IQ_IO;
}
static void bus_lock(void *ctx) { lrb_t *r = ctx; xSemaphoreTakeRecursive(r->mutex, portMAX_DELAY); }
static void bus_unlock(void *ctx) { lrb_t *r = ctx; xSemaphoreGiveRecursive(r->mutex); }
static uint64_t bus_now(void *ctx) { (void)ctx; return (uint64_t)esp_timer_get_time(); }
static void bus_sleep(void *ctx, unsigned us)
{
    (void)ctx;
    if (us >= 2000) vTaskDelay(pdMS_TO_TICKS(us / 1000) ? pdMS_TO_TICKS(us / 1000) : 1);
    else esp_rom_delay_us(us);
}

/* ---- boot ----------------------------------------------------------------- */

static bool in_ldo4_range(int g) { return g >= 39 && g <= 48; }

/* GPIO 39..48 sit on the VDD_IO_5 rail that LDO channel 4 feeds: without it
   at 3.3 V an LR2021 there answers all zeros. ls_sdcard.c and ls_panel.c take
   the same channel at the same voltage; a fixed channel is shared. */
static void pads_power(void)
{
    bool need = false;
    for (size_t i = 0; i < NPINS; i++) need |= in_ldo4_range(PINS[i].gpio);
    for (int id = LS_PIN_SPI_SCLK; id <= LS_PIN_LORA_IRQ; id++) need |= in_ldo4_range(ls_pin((ls_pin_id_t)id));
    if (!need || s_ldo) return;
    esp_ldo_channel_config_t cfg = { .chan_id = LRB_LDO_CHAN, .voltage_mv = 3300 };
    esp_err_t e = esp_ldo_acquire_channel(&cfg, &s_ldo);
    if (e != ESP_OK) ESP_LOGW(TAG, "LDO %d (GPIO 39..48 pads) refused: %s", LRB_LDO_CHAN, esp_err_to_name(e));
}

/* Overlap with the main LoRa driver's pins or the board's own: refuse. */
static bool pins_ok(void)
{
    for (size_t i = 0; i < NPINS; i++) {
        const int g = PINS[i].gpio;
        for (size_t j = 0; j < i; j++)
            if (PINS[j].gpio == g) {
                snprintf(s_lrb.status, sizeof(s_lrb.status), "off: %s and %s both GPIO%d", PINS[j].name, PINS[i].name, g);
                return false;
            }
        if (ls_pin_board_own(g)) {
            snprintf(s_lrb.status, sizeof(s_lrb.status), "off: %s GPIO%d is the board's", PINS[i].name, g);
            return false;
        }
        for (int id = LS_PIN_SPI_SCLK; id <= LS_PIN_LORA_IRQ; id++) {
            if (ls_pin((ls_pin_id_t)id) != g) continue;
            const ls_pin_info_t *info = ls_pin_info((ls_pin_id_t)id);
            snprintf(s_lrb.status, sizeof(s_lrb.status), "off: %s GPIO%d is %s", PINS[i].name, g,
                     info ? info->key : "lora");
            return false;
        }
    }
    return true;
}

/* Other add-on pins (GPS, IMU, Flipper link) on a radio B pin: those parts
   may claim the GPIO later, so say so once. */
static void pins_warn(void)
{
    for (size_t i = 0; i < NPINS; i++)
        for (int id = 0; id < LS_PIN_COUNT; id++) {
            if (id >= LS_PIN_SPI_SCLK && id <= LS_PIN_LORA_IRQ) continue;
            if (ls_pin((ls_pin_id_t)id) != PINS[i].gpio) continue;
            const ls_pin_info_t *info = ls_pin_info((ls_pin_id_t)id);
            ESP_LOGW(TAG, "radio B %s GPIO%d is also %s; set that pin to none if the part is not wired",
                     PINS[i].name, PINS[i].gpio, info ? info->key : "?");
        }
}

int lrb_init(void)
{
    lrb_t *r = &s_lrb;
    if (r->ready) return 0;
    pads_power();
    if (!pins_ok()) {
        ESP_LOGW(TAG, "radio B %s", r->status);
        return LR2021_IQ_STATE;
    }
    pins_warn();
    if (!r->mutex) r->mutex = xSemaphoreCreateRecursiveMutex();
    if (!r->piece) r->piece = heap_caps_aligned_alloc(64, LRB_PIECE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!r->piece_rx) r->piece_rx = heap_caps_aligned_alloc(64, LRB_PIECE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!r->mutex || !r->piece || !r->piece_rx) {
        snprintf(r->status, sizeof(r->status), "off: no memory");
        ESP_LOGW(TAG, "radio B %s", r->status);
        return LR2021_IQ_IO;
    }
    int e = 0;
    if (!r->spi) {
        gpio_reset_pin(CONFIG_LS_LRB_RST);
        gpio_set_direction(CONFIG_LS_LRB_RST, GPIO_MODE_OUTPUT);
        gpio_set_level(CONFIG_LS_LRB_RST, 1);
        gpio_reset_pin(CONFIG_LS_LRB_BUSY);
        gpio_set_direction(CONFIG_LS_LRB_BUSY, GPIO_MODE_INPUT);
        spi_bus_config_t bus = {
            .mosi_io_num = CONFIG_LS_LRB_MOSI, .miso_io_num = CONFIG_LS_LRB_MISO,
            .sclk_io_num = CONFIG_LS_LRB_SCLK, .quadwp_io_num = -1, .quadhd_io_num = -1,
            .max_transfer_sz = LRB_PIECE,
        };
        esp_err_t err = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
        if (err == ESP_OK) {
            spi_device_interface_config_t dev = {
                .clock_speed_hz = CONFIG_LS_LRB_SPI_HZ, .mode = 0,
                .spics_io_num = CONFIG_LS_LRB_CS, .queue_size = 1,
            };
            err = spi_bus_add_device(SPI3_HOST, &dev, &r->spi);
            if (err != ESP_OK) spi_bus_free(SPI3_HOST);
        }
        if (err != ESP_OK) {
            snprintf(r->status, sizeof(r->status), "off: SPI3 %s", esp_err_to_name(err));
            ESP_LOGW(TAG, "radio B %s", r->status);
            r->spi = NULL;
            return LR2021_IQ_IO;
        }
    }
    /* Ebyte E80 LR2021: TCXO at 2.2 V (code 3), 2 ms start, no RF switch. */
    r->board = (lr2021_iq_board){ .tcxo = 1, .tcxo_voltage = 3, .tcxo_ticks = 64000, .rfsw_count = 0, .freq_ppb = 0 };
    const lr2021_iq_bus b = {
        .context = r, .transfer = bus_transfer, .busy = bus_busy, .reset = bus_reset,
        .fast = bus_fast, .lock = bus_lock, .unlock = bus_unlock, .now_us = bus_now, .sleep_us = bus_sleep,
    };
    const lr2021_iq_rx rx = { .frequency_hz = LRB_UAT_HZ, .bandwidth_hz = 31250,
                              .gain_step = 0, .boost = 0, .path = LR2021_IQ_PATH_AUTO };
    e = lr2021_iq_dev_open(&r->dev, &b, &r->board, &rx);
    if (e) {
        snprintf(r->status, sizeof(r->status), "open failed: %s (%d)", lr2021_iq_strerror(e), e);
        ESP_LOGW(TAG, "radio B %s", r->status);
        return e;
    }
    r->ready = true;
    snprintf(r->status, sizeof(r->status), "ready");
    ESP_LOGI(TAG, "radio B: LR2021 ROM %u.%u on SPI3 (sclk %d mosi %d miso %d cs %d busy %d rst %d)%s",
             r->dev.profile.fw_major, r->dev.profile.fw_minor, CONFIG_LS_LRB_SCLK, CONFIG_LS_LRB_MOSI,
             CONFIG_LS_LRB_MISO, CONFIG_LS_LRB_CS, CONFIG_LS_LRB_BUSY, CONFIG_LS_LRB_RST,
             r->dev.xtal_fallback ? ", TCXO did not start: crystal" : "");
    if (CONFIG_LS_LRB_IRQ >= 0) {
        const int ie = lrb_irq_init();
        if (ie) ESP_LOGW(TAG, "radio B interrupt line GPIO%d not set up (%d)", CONFIG_LS_LRB_IRQ, ie);
        else ESP_LOGI(TAG, "radio B interrupt: DIO%d -> GPIO%d", CONFIG_LS_LRB_IRQ_DIO, CONFIG_LS_LRB_IRQ);
    }
    return 0;
}

bool lrb_ready(void) { return s_lrb.ready; }
const char *lrb_status(void) { return s_lrb.status; }
void lrb_lock(void) { if (s_lrb.mutex) xSemaphoreTakeRecursive(s_lrb.mutex, portMAX_DELAY); }
bool lrb_try_lock(void) { return s_lrb.mutex && xSemaphoreTakeRecursive(s_lrb.mutex, 0) == pdTRUE; }
void lrb_unlock(void) { if (s_lrb.mutex) xSemaphoreGiveRecursive(s_lrb.mutex); }
const lr2021_iq_hal *lrb_hal(void) { return &s_lrb.dev.hal; }
lr2021_iq_dev *lrb_dev(void) { return &s_lrb.dev; }
int lrb_configure(const lr2021_iq_rx *rx)
{
    if (!s_lrb.ready) return LR2021_IQ_STATE;
    return lr2021_iq_dev_configure(&s_lrb.dev, rx);
}

/* ---- raw frames ----------------------------------------------------------- */

static int raw_ready(void)
{
    const int64_t end = esp_timer_get_time() + 20000;
    for (;;) {
        const int b = bus_busy(&s_lrb);
        if (b < 0) return LR2021_IQ_IO;
        if (!b) return 0;
        if (esp_timer_get_time() >= end) return LR2021_IQ_TIMEOUT;
    }
}

int lrb_raw_cmd(uint16_t op, const uint8_t *a, size_t n)
{
    uint8_t b[18] = { (uint8_t)(op >> 8), (uint8_t)op };
    if (!s_lrb.ready) return LR2021_IQ_STATE;
    if (n > 16) return LR2021_IQ_ARGUMENT;
    if (n) memcpy(b + 2, a, n);
    int e = raw_ready();
    return e ? e : bus_transfer(&s_lrb, b, n + 2);
}

/* No BUSY wait: for frames sent while BUSY's pad carries something else.
   The caller leaves the chip time to finish the previous command. */
int lrb_raw_cmd_blind(uint16_t op, const uint8_t *a, size_t n)
{
    uint8_t b[18] = { (uint8_t)(op >> 8), (uint8_t)op };
    if (!s_lrb.ready) return LR2021_IQ_STATE;
    if (n > 16) return LR2021_IQ_ARGUMENT;
    if (n) memcpy(b + 2, a, n);
    return bus_transfer(&s_lrb, b, n + 2);
}

/* A whole frame of any length (opcode included), no BUSY wait: for frames a
   running chip program reads from the ROM's receive buffer (lrb_fmc.c). The
   bytes clocked back replace b. */
int lrb_raw_frame_blind(uint8_t *b, size_t n)
{
    if (!s_lrb.ready) return LR2021_IQ_STATE;
    return bus_transfer(&s_lrb, b, n);
}

int lrb_raw_read(uint16_t op, uint8_t *out, size_t m)
{
    uint8_t b[18] = { (uint8_t)(op >> 8), (uint8_t)op };
    if (!s_lrb.ready) return LR2021_IQ_STATE;
    if (m > 16) return LR2021_IQ_ARGUMENT;
    int e = raw_ready();
    if (!e) e = bus_transfer(&s_lrb, b, 2);
    if (!e) e = raw_ready();
    if (e) return e;
    memset(b, 0, m + 2);
    if (bus_transfer(&s_lrb, b, m + 2)) return LR2021_IQ_IO;
    memcpy(out, b + 2, m);
    return 0;
}

int lrb_raw_read_args(uint16_t op, const uint8_t *a, size_t n, uint8_t *out, size_t m, uint32_t *cyc)
{
    uint8_t b[82] = { (uint8_t)(op >> 8), (uint8_t)op };
    if (!s_lrb.ready) return LR2021_IQ_STATE;
    if (m > 80 || n > 16) return LR2021_IQ_ARGUMENT;
    if (n) memcpy(b + 2, a, n);
    int e = raw_ready();
    if (!e) {
        if (cyc) *cyc = esp_cpu_get_cycle_count();
        e = bus_transfer(&s_lrb, b, n + 2);
    }
    esp_rom_delay_us(1);                  /* BUSY rises a moment after the request */
    if (!e) e = raw_ready();
    if (e) return e;
    memset(b, 0, m + 2);
    if (bus_transfer(&s_lrb, b, m + 2)) return LR2021_IQ_IO;
    /* Status bits 11:9 must say "data" (3). A reply clocked before the answer
       is ready says OK (2) and carries the IRQ word instead. */
    if (((b[0] >> 1) & 7u) != 3u) return LR2021_IQ_IO;
    memcpy(out, b + 2, m);
    return 0;
}

static int raw_fifo(bool write, uint8_t *data, size_t n)
{
    uint8_t *f = s_fifo_frame;
    if (!s_lrb.ready) return LR2021_IQ_STATE;
    if (!n || n > 1020) return LR2021_IQ_ARGUMENT;
    f[0] = 0;
    f[1] = write ? 2 : 1;
    if (write) memcpy(f + 2, data, n);
    else memset(f + 2, 0, n);
    int e = raw_ready();
    if (!e) e = bus_transfer(&s_lrb, f, n + 2);
    if (!e && !write) memcpy(data, f + 2, n);
    return e;
}
int lrb_raw_fifo_read(uint8_t *data, size_t n) { return raw_fifo(false, data, n); }
int lrb_raw_fifo_write(const uint8_t *data, size_t n) { return raw_fifo(true, (uint8_t *)data, n); }

int lrb_raw_irq(uint32_t *irq)
{
    uint8_t q[4] = { 0 };
    int e = lrb_raw_read(0x0117, q, 4);
    if (!e && irq) *irq = ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) | q[3];
    return e;
}

/* ---- the chip drives its own SPI pads -------------------------------------- */

/* NSS first: the chip sees its select high before clock and data come back. */
static const int FREE_PINS[3] = { CONFIG_LS_LRB_CS, CONFIG_LS_LRB_SCLK, CONFIG_LS_LRB_MOSI };

int lrb_pins_release(void)
{
    if (!s_lrb.ready || s_lrb.bus_owned) return LR2021_IQ_STATE;
    if (s_lrb.pins_free) return 0;
    if (spi_device_acquire_bus(s_lrb.spi, portMAX_DELAY) != ESP_OK) return LR2021_IQ_IO;
    s_lrb.pins_free = true;
    for (int i = 0; i < 3; i++) {
        gpio_set_pull_mode(FREE_PINS[i], GPIO_FLOATING);
        gpio_set_direction(FREE_PINS[i], GPIO_MODE_INPUT);   /* output off, SPI3 unrouted */
    }
    spi_device_release_bus(s_lrb.spi);
    return 0;
}

/* SPI3's signals back on the pins, as spicommon_bus_initialize_io and
   spicommon_cs_initialize route them (SPI3 has no IO MUX pins on the P4). */
int lrb_pins_take(void)
{
    if (!s_lrb.pins_free) return 0;
    const int sig[3] = { spi_periph_signal[SPI3_HOST].spics_out[0], spi_periph_signal[SPI3_HOST].spiclk_out,
                         spi_periph_signal[SPI3_HOST].spid_out };
    for (int i = 0; i < 3; i++) {
        gpio_set_direction(FREE_PINS[i], GPIO_MODE_INPUT_OUTPUT);
        esp_rom_gpio_connect_out_signal(FREE_PINS[i], sig[i], false, false);
        gpio_func_sel(FREE_PINS[i], PIN_FUNC_GPIO);
    }
    s_lrb.pins_free = false;
    return 0;
}

bool lrb_pins_released(void) { return s_lrb.pins_free; }
