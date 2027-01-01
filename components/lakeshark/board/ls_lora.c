/* The LoRa socket: a dispatcher over two backends.

   This file owns what is true of the socket whatever sits in it - the SPI
   device, BUSY, the reset pulse, the DMA packet buffer, and finding out which
   part answered - plus the arithmetic every board has. The commands live in
   ls_lora_sx126x.c (the SX1262, unchanged) and ls_lora_lr20xx.c. See
   ls_lora.h for why BUSY and DIO1 shape all of it. */
#include "ls_tx_unlock.h"
#include "ls_lora.h"
#include "tx_protection.h"
#include "ls_lora_priv.h"
#include "ls_board_hw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#ifdef ESP_PLATFORM
#include "esp_cpu.h"
#include "esp_idf_version.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "hal/spi_ll.h"
#include "hal/gpio_ll.h"
#endif
#endif

#include "ls_board.h"
#include "ls_spi.h"
#include "ls_xl9535.h"
#include "ls_lora_port.h"
#include "ls_pins.h"

/* The Nano (runtime pins: LoRa on a header) is short of internal RAM. There
   the LoRa hot paths run from flash and task-only tables live in PSRAM; the
   T-Display keeps them in IRAM / DRAM. ISRs stay IRAM_ATTR everywhere. */
#if defined(LS_BOARD_PINS_RUNTIME) && LS_BOARD_PINS_RUNTIME
#define LORA_HOT
#define LORA_TABLE EXT_RAM_BSS_ATTR
#else
#define LORA_HOT IRAM_ATTR
#define LORA_TABLE
#endif


#if LS_HAS_LORA_LR20XX_PROBE
#include "ls_lora_lr20xx.h"
#endif

/* ls_lora_lr20xx.c builds its backend under this condition and no other. */
#if LS_HAS_LORA_LR20XX_PROBE && LS_LORA_WIRED
#define LR20XX_BACKEND_BUILT 1
#else
#define LR20XX_BACKEND_BUILT 0
#endif

/* The bandwidth ladder and the sweep plan, shared with the T-Beam Supreme node. */
#include "ls_lora_plan.inc"

#if LS_LORA_WIRED

/* The lines this boot drives: the board's socket, or a module on the
   header (ls_lora_port.c), set at the first start. Reset is a GPIO for a
   header module and the board's expander line otherwise. */
static int s_cs_pin = LS_BOARD_LORA_CS_GPIO;
static int s_busy_pin = LS_BOARD_LORA_BUSY_GPIO;
static int s_rst_gpio = -1;
#define CS_PIN    ((gpio_num_t)s_cs_pin)
#define BUSY_PIN  ((gpio_num_t)s_busy_pin)

static const char *TAG = "ls_lora";

static spi_device_handle_t s_dev;
static bool s_present;

/* ---------------------------------------------------------- SPI lock -- */

/* One device handle, several tasks: the console (diagnostics, scans), the
   ADS-B pump (the Mode S session), the mesh. The IDF driver asserts when two
   tasks transmit on one handle at once, and an LR20xx read is two frames with
   a BUSY wait between them that no other frame may land in. This lock is held
   across a whole command sequence, from the dispatcher's public entry points,
   and again by each backend around the commands it issues. Static storage,
   made on first use under a spinlock, so there is no start-up order to get
   wrong and nothing to allocate. */
static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock;
static portMUX_TYPE      s_lock_init = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t      s_scan_owner;
static TaskHandle_t      s_lock_owner;     /* written by the holder only */
static unsigned          s_lock_depth;     /* ditto */
static unsigned          s_unguarded;

static SemaphoreHandle_t LORA_HOT lock_handle(void)
{
    SemaphoreHandle_t h = __atomic_load_n(&s_lock, __ATOMIC_ACQUIRE);
    if (!h) {
        portENTER_CRITICAL(&s_lock_init);
        h = s_lock;
        if (!h) {
            h = xSemaphoreCreateRecursiveMutexStatic(&s_lock_buf);
            __atomic_store_n(&s_lock, h, __ATOMIC_RELEASE);
        }
        portEXIT_CRITICAL(&s_lock_init);
    }
    return h;
}

bool LORA_HOT ls_lora_hw_locked_by_me(void)
{
    return __atomic_load_n(&s_lock_owner, __ATOMIC_ACQUIRE) == xTaskGetCurrentTaskHandle();
}

void LORA_HOT ls_lora_hw_lock(void)
{
    /* Capture owns the mutex for the whole session. Nested command/frame
       calls only change owner-local depth, avoiding kernel queue locks on
       every SPI transaction. */
    if (ls_lora_hw_locked_by_me()) { s_lock_depth++; return; }
    SemaphoreHandle_t h = lock_handle();
    if (xSemaphoreTakeRecursive(h, portMAX_DELAY) != pdTRUE) return;
    s_lock_depth++;
    __atomic_store_n(&s_lock_owner, xTaskGetCurrentTaskHandle(), __ATOMIC_RELEASE);
}

bool ls_lora_hw_lock_for(uint32_t ms)
{
    if (ls_lora_hw_locked_by_me()) { s_lock_depth++; return true; }
    SemaphoreHandle_t h = lock_handle();
    if (xSemaphoreTakeRecursive(h, pdMS_TO_TICKS(ms)) != pdTRUE) return false;
    s_lock_depth = 1;
    __atomic_store_n(&s_lock_owner, xTaskGetCurrentTaskHandle(), __ATOMIC_RELEASE);
    return true;
}
bool ls_lora_hw_try_lock(void) { return ls_lora_hw_lock_for(0); }

/* A receiver that keeps the lock from its first frame to its last (LAKE TV,
   live I/Q) lasts minutes, so its marker shortens everyone else's wait. */
static bool s_session;
void ls_lora_hw_session(bool on) { __atomic_store_n(&s_session, on, __ATOMIC_RELEASE); }
bool ls_lora_hw_session_active(void)
{
#if LR20XX_BACKEND_BUILT
    if (lr20xx_stream_source2_active()) return true;
#endif
    return __atomic_load_n(&s_session, __ATOMIC_ACQUIRE);
}

static bool lock_slices(bool (*session)(void))
{
    /* Once a session has refused somebody, the rest of it refuses at the next
       slice: a page or a poll that asks every frame costs 50 ms, not 1.5 s. */
    static bool refused;
    /* In slices: a session may begin while this waits. */
    for (uint32_t waited = 0; waited < (!session() ? LS_LORA_WAIT_MS :
                                        __atomic_load_n(&refused, __ATOMIC_RELAXED) ? LS_LORA_WAIT_SLICE_MS : LS_LORA_WAIT_SESSION_MS);
         waited += LS_LORA_WAIT_SLICE_MS)
        if (ls_lora_hw_lock_for(LS_LORA_WAIT_SLICE_MS)) {
            __atomic_store_n(&refused, false, __ATOMIC_RELAXED);
            return true;
        }
    if (!__atomic_exchange_n(&refused, true, __ATOMIC_RELAXED))
        ESP_LOGW(TAG, "radio busy: another receiver holds it");
    return false;
}
bool LORA_HOT ls_lora_hw_lock_wait(void)
{
    if (ls_lora_hw_locked_by_me()) { s_lock_depth++; return true; }
    return lock_slices(ls_lora_hw_session_active);
}
/* Live I/Q marks itself active before it has the lock: its own mark is not
   the holder it waits for. */
static bool session_marked(void) { return __atomic_load_n(&s_session, __ATOMIC_ACQUIRE); }
bool ls_lora_hw_lock_live(void)
{
    if (ls_lora_hw_locked_by_me()) { s_lock_depth++; return true; }
    return lock_slices(session_marked);
}

bool ls_lora_diagnostic_try_begin(void)
{
    if (!ls_lora_hw_try_lock()) return false;
#if LR20XX_BACKEND_BUILT
    /* The live owner publishes this before it waits for the same mutex. Once
       admitted here, a new stream cannot enter until the snapshot completes. */
    if (lr20xx_stream_source2_active()) {
        ls_lora_hw_unlock();
        return false;
    }
#endif
    return true;
}

void ls_lora_diagnostic_try_end(void) { ls_lora_hw_unlock(); }

void LORA_HOT ls_lora_hw_unlock(void)
{
    if (!ls_lora_hw_locked_by_me()) return;      /* not ours to give */
    if (--s_lock_depth != 0) return;
    __atomic_store_n(&s_lock_owner, (TaskHandle_t)NULL, __ATOMIC_RELEASE);
    xSemaphoreGiveRecursive(lock_handle());
}

unsigned ls_lora_hw_unguarded(void) { return __atomic_load_n(&s_unguarded, __ATOMIC_RELAXED); }

static bool s_capture_fast;
/* Diagnostic switches for issue 34 (keyboard on the T-Display header):
   fast-mode frames by CPU registers (default) or IDF polled transactions,
   and the weak pulls on the bus pins (on from the first start). RAM only. */
static bool s_fast_cpu = true;
void ls_lora_hw_set_fast_cpu(bool on) { s_fast_cpu = on; }
bool ls_lora_hw_fast_cpu(void) { return s_fast_cpu; }
static bool s_bus_pulls;
esp_err_t ls_lora_hw_set_bus_pulls(bool on)
{
    int sclk = -1, mosi = -1, miso = -1;
    if (!ls_spi_pins(LS_SPI_RADIO, &sclk, &mosi, &miso)) return ESP_ERR_NOT_SUPPORTED;
    /* Mode 0: the clock idles low; MOSI and MISO idle high. */
    gpio_pullup_dis((gpio_num_t)sclk);
    if (on) gpio_pulldown_en((gpio_num_t)sclk); else gpio_pulldown_dis((gpio_num_t)sclk);
    if (on) gpio_pullup_en((gpio_num_t)mosi); else gpio_pullup_dis((gpio_num_t)mosi);
    if (on) gpio_pullup_en((gpio_num_t)miso); else gpio_pullup_dis((gpio_num_t)miso);
    s_bus_pulls = on;
    return ESP_OK;
}
bool ls_lora_hw_bus_pulls(void) { return s_bus_pulls; }
/* Burst mode (ls_lora_set_burst_mode): spinning BUSY waits, and packet
   frames at the capture clock, polled. */
static volatile bool s_burst_spin;
static volatile uint32_t s_busy_ticks;
static uint32_t s_capture_clock_pending;
#if defined(CONFIG_LS_LRB) && CONFIG_LS_LRB
/* Dual-LR bench: both modules hang on jumper wires, which fail at 26.67 MHz
   (lr2021-sdr dual-Ebyte, 12-01: IQ reads came back as INVALID_RESPONSE). */
static uint32_t s_capture_hz = 16000000u;
#else
static uint32_t s_capture_hz = 26666666u;
#endif
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
static uint8_t *s_capture_tx, *s_capture_rx;
#endif
uint32_t ls_lora_hw_capture_hz(void) { return s_capture_hz; }
/* Register FIFO reads by default. The DMA path goes through esp_cache_msync,
   which the display's framebuffer write-back also takes, and a read that
   waits on it past the ~2 ms the FIFO holds overflows the stream: on the FM
   SPECTRUM view, where the picture changes ten times a second, narrow FM lost
   it 12 to 20 times in 120 s (each a 0.4 s hole in the waterfall and an audio
   drop). With register reads that view ran 120 s with no overflow, and again
   after P25 had run, at the same ~75% core 0 load as DMA. `lora lrdma on`
   goes back to DMA. */
static bool s_capture_dma = false;
void ls_lora_hw_capture_set_dma(bool dma) { s_capture_dma = dma; }
bool LORA_HOT ls_lora_hw_capture_dma(void) { return s_capture_dma; }

/* lr2021-sdr radio.c: aligned internal buffers avoid P4 DMA bounce copies.
   Taken once when the radio's SPI device is added, before any app has used
   up internal RAM, and kept for good: asked for at each capture start, 2 KiB
   of DMA-capable RAM failed every P25 retune with NO_MEM. Without them
   capture_fifo_transmit reads by CPU registers, so a capture never fails for
   want of them; ls_lora_hw_capture_dma_ready() says which is in effect. */
static void capture_dma_reserve(void)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    if (s_capture_tx && s_capture_rx) return;
    free(s_capture_tx); free(s_capture_rx);
    s_capture_tx = spi_bus_dma_memory_alloc(SPI2_HOST, 1024, 0);
    s_capture_rx = spi_bus_dma_memory_alloc(SPI2_HOST, 1024, 0);
    if (!s_capture_tx || !s_capture_rx) {
        free(s_capture_tx); free(s_capture_rx);
        s_capture_tx = s_capture_rx = NULL;
        ESP_LOGW(TAG, "no DMA buffers for I/Q capture: FIFO reads by CPU registers");
    }
#endif
}
bool ls_lora_hw_capture_dma_ready(void)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    return s_capture_dma && s_capture_tx && s_capture_rx;
#else
    return false;
#endif
}
esp_err_t ls_lora_hw_capture_set_hz(uint32_t hz)
{
    if (!ls_lora_hw_locked_by_me() || s_capture_fast) return ESP_ERR_INVALID_STATE;
    if (!ls_lora_hw_capture_hz_valid(hz)) return ESP_ERR_INVALID_ARG;
    s_capture_hz = hz;
    return ESP_OK;
}

/* The I/Q bus clocks, fastest first: 80 MHz over 3, 4, 5, 6, 8 and 10. A
   T-Display with the keyboard fitted runs the bus out through the keyboard's
   2x8 header, and there the fast ones fail (issue 34). */
static const uint32_t CAPTURE_LADDER[] = { 26666666u, 20000000u, 16000000u, 13333333u, 10000000u, 8000000u };
bool ls_lora_hw_capture_hz_valid(uint32_t hz)
{
    for (size_t i = 0; i < sizeof(CAPTURE_LADDER) / sizeof(CAPTURE_LADDER[0]); i++)
        if (CAPTURE_LADDER[i] == hz) return true;
    return false;
}
uint32_t ls_lora_hw_capture_hz_below(uint32_t hz)
{
    for (size_t i = 0; i + 1 < sizeof(CAPTURE_LADDER) / sizeof(CAPTURE_LADDER[0]); i++)
        if (CAPTURE_LADDER[i] == hz) return CAPTURE_LADDER[i + 1];
    return 0;
}

static void capture_cs_release(void);
static esp_err_t capture_bus_with_prime(bool enable, uint32_t hz, spi_transaction_t *prime)
{
    (void)prime;
    if (!ls_lora_hw_locked_by_me()) return ESP_ERR_INVALID_STATE;
#ifdef ESP_PLATFORM
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 5, 0)
    if (enable) return ESP_ERR_NOT_SUPPORTED;
#endif
#endif
    if (enable) {
        if (s_capture_fast) return ESP_ERR_INVALID_STATE;
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
        if (s_capture_dma) capture_dma_reserve();   /* a retry if boot had no room */
#endif
        const esp_err_t err = spi_device_acquire_bus(s_dev, portMAX_DELAY);
        if (err != ESP_OK) {
            return err;
        }
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
        /* Prime the IDF device selection and timing before register access.
           SX supplies a complete command. The LR capture uses a setup-only
           transaction so it can prime before the chip's FIFO is ready. */
        spi_transaction_t setup = {0};
        spi_transaction_t *first = prime ? prime : &setup;
        first->override_freq_hz = hz;
        esp_err_t prime_err = prime && gpio_get_level(BUSY_PIN) ? ESP_ERR_TIMEOUT :
                              spi_device_polling_transmit(s_dev, first);
        if (prime_err != ESP_OK) {
            spi_device_release_bus(s_dev);
            return prime_err;
        }
#endif
    } else if (s_capture_fast) {
        capture_cs_release();
        spi_device_release_bus(s_dev);
    }
    s_capture_fast = enable;
    s_capture_clock_pending = enable ? hz : 2000000u;
    return ESP_OK;
}

static esp_err_t capture_bus(bool enable, uint32_t hz)
{
    return capture_bus_with_prime(enable, hz, NULL);
}

esp_err_t ls_lora_hw_capture_fast(bool enable) { return capture_bus(enable, s_capture_hz); }

#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
static esp_err_t capture_cpu_transmit(spi_transaction_t *t);
#endif
/* A timer interrupt writes to the part by itself between these two. Nothing
   else may use the bus meanwhile. 8 MHz: a five-byte write takes 5 us. */
bool ls_lora_hw_stream_begin(void)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    spi_transaction_t status = { .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA, .length = 16,
                                 .tx_data = { 0xC0, 0 } };
    if (!s_fast_cpu || s_capture_fast || capture_bus_with_prime(true, 8000000u, &status) != ESP_OK) return false;
    if (capture_cpu_transmit(&status) == ESP_OK) return true;
    (void)capture_bus(false, 0);
    return false;
#else
    return false;
#endif
}
void ls_lora_hw_stream_end(void)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    while (SPI_LL_GET_HW(SPI2_HOST)->cmd.usr) { }
#endif
    (void)capture_bus(false, 0);
}

bool ls_lora_hw_pram_begin(void)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    /* Use the acquired CPU FIFO at the normal command rate. Leave the
       user's capture clock and any existing capture session alone. */
    return s_fast_cpu && !s_capture_fast && capture_bus(true, 2000000u) == ESP_OK;
#else
    return false;
#endif
}

static uint32_t s_spi_bytes;
uint32_t LORA_HOT ls_lora_hw_spi_bytes(void) { return s_spi_bytes; }
bool LORA_HOT ls_lora_hw_capture_active(void) { return s_capture_fast; }

#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
#include "ls_lora_spi_cpu.h"
#endif

/* Up to eight bytes, started and left to run: ls_lora_hw_stream_begin sent one
   ordinary transfer first, so everything but length and data is in place.
   Few register accesses on purpose. During a flash write the caches are off
   and the full transfer took longer than the 40 us it has. */
void IRAM_ATTR ls_lora_hw_stream_write(uint32_t first, uint32_t second, unsigned bytes)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    spi_dev_t *hw = SPI_LL_GET_HW(SPI2_HOST);
    while (hw->cmd.usr) { }
    hw->data_buf[0].val = first;
    hw->data_buf[1].val = second;
    hw->ms_dlen.val = bytes * 8 - 1;
    hw->cmd.update = 1;
    while (hw->cmd.update) { }
    hw->cmd.usr = 1;
#else
    (void)first; (void)second; (void)bytes;
#endif
}

bool IRAM_ATTR ls_lora_hw_stream_busy(void)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    return gpio_ll_get_level(&GPIO, BUSY_PIN) != 0;
#else
    return false;
#endif
}

/* A session cut short between the pieces of a frame leaves the host holding
   CS low; the part then reads the next 2 MHz command as the frame's tail. */
static void capture_cs_release(void)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    spi_ll_master_keep_cs(SPI_LL_GET_HW(SPI2_HOST), false);
#endif
}

#if LS_BOARD_DEVIATION
bool ls_lora_hw_slope_shared(void)
{
    return ls_spi_client_count(LS_SPI_RADIO) > 1u;
}
#endif

#include "ls_lora_spi_capture.h"
esp_err_t LORA_HOT ls_lora_hw_capture_frame(uint8_t *io, size_t n)
{ return capture_fifo_transmit(io, n); }

esp_err_t LORA_HOT ls_lora_hw_transmit(spi_transaction_t *t)
{
    if (!ls_lora_hw_locked_by_me()) {
        if (__atomic_fetch_add(&s_unguarded, 1, __ATOMIC_RELAXED) == 0)
            ESP_LOGW(TAG, "SPI transaction outside a locked sequence");
    }
    ls_lora_hw_lock();
    esp_err_t err;
    s_spi_bytes += (t->length + 7) / 8;
#ifdef ESP_PLATFORM
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
    t->override_freq_hz = s_capture_clock_pending;
#if CONFIG_IDF_TARGET_ESP32P4
    if (s_capture_fast && !s_fast_cpu) {
        /* Diagnostic (issue 34): the I/Q clock through IDF's own polled
           transaction instead of the CPU registers. */
        t->override_freq_hz = s_capture_hz;
        err = spi_device_polling_transmit(s_dev, t);
    } else if (s_capture_fast && t->length > 64 * 8 && !(t->length & 7) &&
        !(t->flags & (SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA))) {
        /* Longer than the CPU FIFO: 64-byte pieces with CS held throughout,
           as capture_fifo_transmit does for FIFO frames (a 256-byte
           ReadRegMem32 answer is one command instead of five). */
        const size_t n = t->length / 8;
        const uint8_t *tx = t->tx_buffer;
        uint8_t *rx = t->rx_buffer;
        err = (tx && rx) ? ESP_OK : ESP_ERR_INVALID_SIZE;
        for (size_t off = 0; err == ESP_OK && off < n; off += 64) {
            const size_t m = n - off > 64 ? 64 : n - off;
            spi_transaction_t p = {
                .flags = off + m < n ? SPI_TRANS_CS_KEEP_ACTIVE : 0,
                .length = m * 8, .tx_buffer = tx + off, .rx_buffer = rx + off,
            };
            err = capture_cpu_transmit(&p);
        }
    } else if (s_burst_spin && !s_capture_fast) {
        /* Burst mode: the capture clock (already proven on this board's
           wiring by I/Q captures) and a polled transaction, no interrupt and
           task wake per frame. A send is a dozen frames plus the FIFO. */
        t->override_freq_hz = s_capture_hz;
        err = spi_device_polling_transmit(s_dev, t);
    } else
        err = s_capture_fast ? capture_cpu_transmit(t) : spi_device_transmit(s_dev, t);
#else
    err = s_capture_fast ? spi_device_polling_transmit(s_dev, t) : spi_device_transmit(s_dev, t);
#endif
    if (err == ESP_OK) s_capture_clock_pending = 0;
#else
    err = spi_device_transmit(s_dev, t);
#endif
#else
    err = spi_device_transmit(s_dev, t);
    if (err == ESP_OK) s_capture_clock_pending = 0;
#endif
    ls_lora_hw_unlock();
    return err;
}

/* Run `expr` with the lock held and return its value. A transmit that was
   moved off a receive-only MMCX1 goes back first, so receive re-arms there. */
static void tx_route_settle(void);
#define LOCKED_RET(type, expr)                                                \
    do { if (!ls_lora_hw_lock_wait()) return LOCKED_BUSY_##type;            \
         tx_route_settle(); type r_ = (expr);                                 \
         ls_lora_hw_unlock(); return r_; } while (0)

/* A packet poll that finds the radio busy has heard nothing. -1 would count
   as a damaged packet in every page's numbers. */
#define LOCKED_POLL(expr)                                                     \
    do { if (!ls_lora_hw_lock_wait()) return 0;                              \
         tx_route_settle(); int r_ = (expr);                                  \
         ls_lora_hw_unlock(); return r_; } while (0)

/* A transmit: the route first, then the part. A refused start puts the
   route straight back. */
#define TX_ROUTED(expr, airtime, power)                                                       \
    do { if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;                 \
         tx_route_settle();                                                   \
         int protect_ = ls_tx_protect(LS_TX_SOCKET,(power),false,(airtime),esp_timer_get_time()); \
         esp_err_t r_ = protect_ ? ESP_ERR_INVALID_STATE : ls_board_hw_antenna_tx_begin();                       \
         if (r_ == ESP_OK) { r_ = (expr); if (r_ != ESP_OK) tx_route_settle(); } \
         ls_lora_hw_unlock(); return r_; } while (0)

/* Until a part has answered, calls go to the SX126x backend exactly as they
   did when that was the only code in this file; a part that identifies as
   something else rebinds, and ls_lora_stop() unbinds. */
#if LS_HAS_SX126X
#define LS_LORA_OPS_UNBOUND (&ls_lora_sx126x_ops)
#else
/* LakeShark LR has no SX126x backend; the LR20xx one refuses until bound. */
#define LS_LORA_OPS_UNBOUND (&ls_lora_lr20xx_ops)
#endif
static const ls_lora_ops_t *s_ops = LS_LORA_OPS_UNBOUND;
static ls_lora_chip_t s_chip = LS_LORA_CHIP_NONE;
/* The part that answered this boot, kept through ls_lora_stop() and a park.
   The mesh parks the radio when it stops or fails to start, and a parked
   LR2021 is still the board's radio: P25 and the RADIO picker read this, and
   the first session that wants the part starts it again. Forgotten only when
   a start finds nothing in the socket. */
static ls_lora_chip_t s_fitted = LS_LORA_CHIP_NONE;
static const char *s_fitted_name = "none";
static uint32_t s_fitted_caps;

bool ls_lora_hw_launch_begin(void)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    if (s_chip != LS_LORA_CHIP_SX126X) return ls_lora_hw_pram_begin();
    /* An SX126x stays busy after a chip select without a command in it. */
    spi_transaction_t status = { .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA, .length = 16,
                                 .tx_data = { 0xC0, 0 } };
    return s_fast_cpu && !s_capture_fast && capture_bus_with_prime(true, 2000000u, &status) == ESP_OK;
#else
    return false;
#endif
}

bool ls_lora_hw_load_begin(void)
{
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
    return s_chip != LS_LORA_CHIP_SX126X && s_fast_cpu && !s_capture_fast && capture_bus(true, 8000000u) == ESP_OK;
#else
    return false;
#endif
}

static void tx_route_settle(void)
{
    if (!s_ops->is_transmitting || !s_ops->is_transmitting()) ls_board_hw_antenna_tx_end();
}

/* Reserve one aligned internal DMA buffer before probing. 259 bytes
   carries opcode + offset + a full 255-byte payload in one transaction;
   splitting it would save RAM and put a BUSY wait in the middle of a buffer
   write, which is the more expensive mistake. One buffer, not one per
   direction: the driver is single-threaded by contract. */
static uint8_t *s_pkt;

spi_device_handle_t LORA_HOT ls_lora_hw_dev(void) { return s_dev; }
uint8_t * LORA_HOT ls_lora_hw_pkt(void) { return s_pkt; }
/* The command lock protects the descriptor, inline DMA storage and packet
   buffer, including copyback. Callers may have external-RAM stacks. */
static spi_transaction_t s_transfer __attribute__((aligned(4)));

esp_err_t LORA_HOT ls_lora_hw_transfer_bytes(const uint8_t *tx, uint8_t *rx, size_t n)
{
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    if (!n || n > 259) return ESP_ERR_INVALID_SIZE;
    ls_lora_hw_lock();
    spi_transaction_t *t = &s_transfer;
    memset(t, 0, sizeof(*t));
    t->length = n * 8;
    if (n <= sizeof(t->tx_data)) {
        t->flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        memcpy(t->tx_data, tx, n);
    } else {
        if (!s_pkt) {
            ls_lora_hw_unlock();
            return ESP_ERR_NO_MEM;
        }
        memcpy(s_pkt, tx, n);
        t->tx_buffer = s_pkt;
        t->rx_buffer = s_pkt;
    }
    const esp_err_t err = ls_lora_hw_transmit(t);
    if (err == ESP_OK && rx)
        memcpy(rx, n <= sizeof(t->rx_data) ? t->rx_data : s_pkt, n);
    ls_lora_hw_unlock();
    return err;
}

int LORA_HOT ls_lora_hw_busy_level(void) { return gpio_get_level(BUSY_PIN); }

/* The part holds BUSY high while it works and ignores anything clocked in
   meanwhile. 1 ms is generous for every command used here; the datasheet's
   worst case is the crystal start after a cold reset, which is handled
   separately below with a longer budget. */
/* Sleeping BUSY waits (ls_lora_hw_busy_sleep): the waiting task blocks on a
   falling-edge interrupt of BUSY instead of polling it, so a long answer from
   the radio (one that has to wait for its own CPU) costs the ESP32-P4 nothing.
   Task notification index 0 (the build has one): never on with the live
   capture, whose timer uses it; a stray notify only wakes the wait early. */
static volatile bool s_busy_sleep;
#ifdef ESP_PLATFORM

static TaskHandle_t volatile s_busy_waiter;
static bool s_busy_isr_added;
static void IRAM_ATTR busy_fall_isr(void *arg)
{
    (void)arg;
    gpio_intr_disable(BUSY_PIN);
    BaseType_t woke = pdFALSE;
    TaskHandle_t t = s_busy_waiter;
    if (t) vTaskNotifyGiveFromISR(t, &woke);
    portYIELD_FROM_ISR(woke);
}
esp_err_t ls_lora_hw_busy_sleep(bool on)
{
    if (on && !s_busy_isr_added) {
        esp_err_t err = gpio_install_isr_service(0);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
        err = gpio_set_intr_type(BUSY_PIN, GPIO_INTR_NEGEDGE);
        if (err == ESP_OK) err = gpio_isr_handler_add(BUSY_PIN, busy_fall_isr, NULL);
        if (err != ESP_OK) return err;
        gpio_intr_disable(BUSY_PIN);
        s_busy_isr_added = true;
    }
    s_busy_sleep = on;
    return ESP_OK;
}
static bool busy_sleep_wait(int timeout_ms)
{
    /* Short answers come back within a few microseconds: spin those. */
    for (int i = 0; i < 20; i++) {
        if (!gpio_get_level(BUSY_PIN)) return true;
        esp_rom_delay_us(1);
    }
    const int64_t deadline = esp_timer_get_time() + (int64_t)(timeout_ms > 0 ? timeout_ms : 1) * 1000;
    s_busy_waiter = xTaskGetCurrentTaskHandle();
    bool low = false;
    while (!low) {
        (void)ulTaskNotifyTake(pdTRUE, 0);
        gpio_intr_enable(BUSY_PIN);
        /* The edge may have come between the last read and the enable. */
        if ((low = !gpio_get_level(BUSY_PIN))) break;
        const int64_t left = deadline - esp_timer_get_time();
        if (left <= 0) break;
        const TickType_t ticks = pdMS_TO_TICKS((left + 999) / 1000);
        (void)ulTaskNotifyTake(pdTRUE, ticks ? ticks : 1);
        low = !gpio_get_level(BUSY_PIN);
        if (esp_timer_get_time() >= deadline) break;
    }
    gpio_intr_disable(BUSY_PIN);
    s_busy_waiter = NULL;
    return low || !gpio_get_level(BUSY_PIN);
}

static TaskHandle_t volatile s_irq_waiter;
static volatile uint32_t s_irq_edges;
static int s_irq_isr_gpio = -1;
static void IRAM_ATTR irq_rise_isr(void *arg)
{
    (void)arg;
    s_irq_edges++;
    BaseType_t woke = pdFALSE;
    TaskHandle_t t = s_irq_waiter;
    if (t) vTaskNotifyGiveFromISR(t, &woke);
    portYIELD_FROM_ISR(woke);
}
esp_err_t ls_lora_hw_irq_wake(bool on)
{
    const int g = ls_lora_port()->irq_gpio;
    if (g < 0) return ESP_ERR_NOT_SUPPORTED;
    if (on && s_irq_isr_gpio != g) {
        esp_err_t err = gpio_install_isr_service(0);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
        if (s_irq_isr_gpio >= 0) (void)gpio_isr_handler_remove((gpio_num_t)s_irq_isr_gpio);
        err = gpio_set_intr_type((gpio_num_t)g, GPIO_INTR_POSEDGE);
        if (err == ESP_OK) err = gpio_isr_handler_add((gpio_num_t)g, irq_rise_isr, NULL);
        if (err != ESP_OK) return err;
        s_irq_isr_gpio = g;
    }
    if (s_irq_isr_gpio < 0) return ESP_OK;
    if (on) {
        s_irq_waiter = xTaskGetCurrentTaskHandle();
        gpio_intr_enable((gpio_num_t)s_irq_isr_gpio);
    } else {
        gpio_intr_disable((gpio_num_t)s_irq_isr_gpio);
        s_irq_waiter = NULL;
    }
    return ESP_OK;
}
uint32_t ls_lora_hw_irq_edges(void) { return s_irq_edges; }

#else
/* Host builds: no GPIO interrupts; every wait polls. */
esp_err_t ls_lora_hw_busy_sleep(bool on) { (void)on; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_hw_irq_wake(bool on) { (void)on; return ESP_ERR_NOT_SUPPORTED; }
uint32_t ls_lora_hw_irq_edges(void) { return 0; }
static bool busy_sleep_wait(int timeout_ms) { (void)timeout_ms; return true; }
#endif

/* Spin briefly, then yield. */
bool LORA_HOT ls_lora_hw_wait_not_busy(int timeout_ms)
{
    if (s_busy_sleep && ls_lora_hw_locked_by_me()) return busy_sleep_wait(timeout_ms);
    if (ls_lora_hw_locked_by_me() && (s_capture_fast || s_burst_spin)) {
        /* The raw FIFO holds only 512 us at 125 ksample/s. A tick sleep after
         * the normal 256 us spin can overflow it. Keep interrupts enabled and
         * poll within the caller's timeout while the capture owns the bus.
         * This removes our own tick delay, not scheduler/cache/BUSY stalls. */
        int64_t deadline = esp_timer_get_time() + (int64_t)(timeout_ms > 0 ? timeout_ms : 0) * 1000;
        for (;;) {
            if (!gpio_get_level(BUSY_PIN)) return true;
            if (esp_timer_get_time() >= deadline) return false;
            esp_rom_delay_us(1);
        }
    }
    for (int i = 0; i < 256; i++) {
        if (!gpio_get_level(BUSY_PIN)) return true;
        esp_rom_delay_us(1);
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (gpio_get_level(BUSY_PIN)) {
        if (esp_timer_get_time() > deadline) return false;
        s_busy_ticks++;
        vTaskDelay(1);
    }
    return true;
}

/* Packet bursts (FLRC file transfer, the dual-LR link test): BUSY waits spin
   up to their timeout instead of sleeping a tick after 256 us. A send is six
   commands; each one that outlasts the spin cost a whole 1 ms tick, which
   held FLRC at 3.8 ms a packet whatever the rate. */
void ls_lora_set_burst_mode(bool on) { s_burst_spin = on; }
uint32_t ls_lora_busy_tick_waits(void) { return s_busy_ticks; }

/* The reset pin as the expander reads it back, not as we last wrote it:
   "high", "low", or why it could not be read. */
static esp_err_t rst_out(bool level)
{
    if (s_rst_gpio >= 0) return gpio_set_level((gpio_num_t)s_rst_gpio, level ? 1 : 0);
#ifdef LS_BOARD_XL_RADIO_RST
    return ls_xl9535_out(LS_BOARD_XL_RADIO_RST, level);
#else
    (void)level;
    return ESP_ERR_NOT_SUPPORTED;    /* no reset line set: `pin set lora.rst N` */
#endif
}

static const char *rst_readback(void)
{
    if (s_rst_gpio >= 0) return gpio_get_level((gpio_num_t)s_rst_gpio) ? "high" : "low";
#ifdef LS_BOARD_XL_RADIO_RST
    bool level = false;
    const esp_err_t err = ls_xl9535_get(LS_BOARD_XL_RADIO_RST, &level);
    if (err != ESP_OK) return esp_err_to_name(err);
    return level ? "high" : "low";
#else
    return "no reset pin";
#endif
}

static bool ensure_pkt(void)
{
    if (!s_pkt) {
        s_pkt = heap_caps_malloc(260, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!s_pkt) {
            ESP_LOGE(TAG, "no DMA memory for the packet buffer");
            return false;
        }
    }
    return true;
}

/* How many times the part is reset and looked at before it is called absent,
   and how long each waits after BUSY falls: the first is the datasheet's, the
   rest are for a part that has not finished starting. */
#define START_ATTEMPTS 4
static const unsigned START_SETTLE_MS[START_ATTEMPTS] = { 10, 30, 60, 120 };

/* Whether BUSY was seen to rise after the last reset: a part that starts
   raises it even when nothing it says can be read. */
static bool s_busy_rose;

/* One NRESET pulse (an expander pin) and the wait for the part to come up.
   BUSY rises as it starts and falls when it is ready; a level read the moment
   NRESET is released can be the low from before it started, so the rise is
   waited for first (a part that never raises it has already finished, as the
   SX126x does) and the fall after it, then `settle_ms` more. The lock is held. */
static esp_err_t reset_part_held_locked(unsigned low_ms, unsigned settle_ms)
{
    /* LS-1240: reset is an expander pin; when I2C0 fails (LS-1239) the
       part is never reset and the error below blamed MISO. Keep going, but
       report it. */
    const esp_err_t rst_lo = rst_out(false);
    vTaskDelay(pdMS_TO_TICKS(low_ms ? low_ms : 2));
    const esp_err_t rst_hi = rst_out(true);
    if (rst_lo != ESP_OK || rst_hi != ESP_OK) {
        ESP_LOGE(TAG, "reset not pulsed: expander %s, drive low %s, release %s"
                 " - the part is in whatever state the last boot left it",
                 ls_xl9535_ready() ? "up" : "DOWN", esp_err_to_name(rst_lo),
                 esp_err_to_name(rst_hi));
    }

    s_busy_rose = false;
    for (int i = 0; i < 50 && !s_busy_rose; i++) {
        s_busy_rose = gpio_get_level(BUSY_PIN) != 0;
        if (!s_busy_rose) esp_rom_delay_us(100);
    }

    /* Cold start runs the 32 MHz crystal up; the datasheet allows several
       milliseconds and BUSY stays high throughout. */
    if (!ls_lora_hw_wait_not_busy(100)) {
        ESP_LOGE(TAG, "busy never fell after reset - part unpowered or absent"
                 " (expander %s, reset release %s, RST reads %s)",
                 ls_xl9535_ready() ? "up" : "DOWN", esp_err_to_name(rst_hi),
                 rst_readback());
        return ESP_ERR_TIMEOUT;
    }
    if (settle_ms) vTaskDelay(pdMS_TO_TICKS(settle_ms));
    return ESP_OK;
}
static esp_err_t reset_part_locked(unsigned settle_ms) { return reset_part_held_locked(2, settle_ms); }

/* A reset and the wait for the part to come back, for a backend whose part
   has stopped taking commands. Lock held by the caller or taken here. */
esp_err_t ls_lora_hw_reset(void)
{
    ls_lora_hw_lock();
    const esp_err_t err = reset_part_locked(START_SETTLE_MS[1]);
    ls_lora_hw_unlock();
    return err;
}

/* Issue 34: a part that did not answer after the short reset, held in reset
   longer and given longer to start (the 12-05 bench: a second reset ~0.5 s
   later brought it back). */
esp_err_t ls_lora_hw_reset_long(unsigned low_ms, unsigned settle_ms)
{
    ls_lora_hw_lock();
    const esp_err_t err = reset_part_held_locked(low_ms, settle_ms);
    ls_lora_hw_unlock();
    return err;
}

/* The bus as the pads see it with nothing selected: what a log needs to tell
   a stuck line (MISO held low, BUSY high) from a part that will not talk. */
void ls_lora_hw_bus_snapshot(char *out, size_t n)
{
    int sclk = -1, mosi = -1, miso = -1;
    (void)ls_spi_pins(LS_SPI_RADIO, &sclk, &mosi, &miso);
    int lo = 0;
    if (miso >= 0) for (int i = 0; i < 32; i++) { lo += !gpio_get_level((gpio_num_t)miso); esp_rom_delay_us(10); }
    snprintf(out, n, "MISO low %d/32, SCLK %d, MOSI %d, BUSY %d, CS %d, pulls %s, %s clock",
             lo, sclk >= 0 ? gpio_get_level((gpio_num_t)sclk) : -1,
             mosi >= 0 ? gpio_get_level((gpio_num_t)mosi) : -1,
             gpio_get_level(BUSY_PIN), s_cs_pin >= 0 ? gpio_get_level((gpio_num_t)s_cs_pin) : -1,
             s_bus_pulls ? "on" : "off", s_capture_fast ? "I/Q" : "slow");
}

static void note_fitted(void)
{
    s_fitted = s_chip;
    s_fitted_name = ls_lora_chip_name();
    s_fitted_caps = s_ops->caps();
}

/* Which part answered, binding its backend. NOT_FOUND when none did; the
   caller resets and asks again before believing that. `last` says whether
   this is the final look, so that only it logs as an error. */
static esp_err_t identify_locked(bool last)
{
#define IDENT_LOG(...) do { if (last) ESP_LOGE(TAG, __VA_ARGS__); else ESP_LOGW(TAG, __VA_ARGS__); } while (0)

#if LS_HAS_LORA_LR20XX_PROBE
    /* An LR20xx first. On one, the SX126x probe below would read the 16-bit
       status word of a part that rejected its opcodes and call it an SX1262. */
    {
        lr20xx_info_t info;
        if (lr20xx_probe(&info) == ESP_OK) {
            if (!ensure_pkt()) return ESP_ERR_NO_MEM;
            lr20xx_bind(&info);
            const esp_err_t init_err = lr20xx_initialize();
            if (init_err != ESP_OK) {
                ls_lora_lr20xx_ops.stop();
                return init_err;
            }
            s_ops = &ls_lora_lr20xx_ops;
            s_chip = LS_LORA_CHIP_LR20XX;
            s_present = true;
            note_fitted();
            ESP_LOGI(TAG, "%s up: FW %u.%u, stat 0x%04X (chip mode %u)",
                     ls_lora_chip_name(), (unsigned)info.fw_major,
                     (unsigned)info.fw_minor, (unsigned)info.stat,
                     (unsigned)(info.stat & 7));
            return ESP_OK;
        }
    }
#endif

#if !LS_HAS_SX126X
    /* Not found until the last look, as in the standard build: a module
       still starting (a header module's TCXO, say) answers a later reset. */
    if (!last) {
        ESP_LOGW(TAG, "no LR2021 answered GetVersion (BUSY %d, RST reads %s)",
                 gpio_get_level(BUSY_PIN), rst_readback());
        return ESP_ERR_NOT_FOUND;
    }
    if (s_rst_gpio >= 0)
        ESP_LOGE(TAG, "no LR2021 answered on the header (cs=%d busy=%d rst=%d): check its power, the wiring"
                      " and 'lora port'", s_cs_pin, s_busy_pin, s_rst_gpio);
    else
        ESP_LOGE(TAG, "LakeShark LR runs on LR2021 boards only, and no LR2021 answered on cs=%d busy=%d."
                      " An SX1262 board needs the standard LakeShark build.", s_cs_pin, s_busy_pin);
    return ESP_ERR_NOT_SUPPORTED;
#else
    uint8_t st = 0;
    const esp_err_t err = ls_lora_sx126x_probe(&st);
    if (err != ESP_OK) return err;
    if (st == 0x00 || st == 0xFF) {
        /* A floating MISO reads as one of these depending on the pull, and
           both mean nothing is driving the bus. Reporting "not found" is more
           useful than reporting a status of zero as though it were real. */
        IDENT_LOG("status 0x%02X - nothing is driving MISO (BUSY %d,"
                 " expander %s, RST reads %s)", st,
                 gpio_get_level(BUSY_PIN), ls_xl9535_ready() ? "up" : "DOWN",
                 rst_readback());
        return ESP_ERR_NOT_FOUND;
    }
    if (st & 0x81) {
        /* Bits 7 and 0 of an SX126x status are reserved and read zero. Set,
           it is something else answering - quite possibly an LR20xx that did
           not identify - and it is not reported as an SX1262. */
        IDENT_LOG("status 0x%02X is not an SX126x status (reserved bits"
                 " set) and no LR20xx answered GetVersion - part not identified"
                 " (BUSY %d, expander %s, RST reads %s)", st,
                 gpio_get_level(BUSY_PIN), ls_xl9535_ready() ? "up" : "DOWN",
                 rst_readback());
        return ESP_ERR_NOT_FOUND;
    }

    if (!ensure_pkt()) return ESP_ERR_NO_MEM;

    s_ops = &ls_lora_sx126x_ops;
    s_chip = LS_LORA_CHIP_SX126X;
    s_present = true;
    note_fitted();
    ESP_LOGI(TAG, "SX1262 up: status 0x%02X (mode %u, cmd %u)",
             st, (unsigned)((st >> 4) & 7), (unsigned)((st >> 1) & 7));
    return ESP_OK;
#endif
}

#pragma weak ls_mixrf_park
extern void ls_mixrf_park(void);
#pragma weak ls_keypad_present
extern bool ls_keypad_present(void);
#pragma weak ls_keypad_start
extern esp_err_t ls_keypad_start(void);
#pragma weak ls_mixrf_rail
extern bool ls_mixrf_rail(bool on, int *readback);

/* How many of 32 looks at MISO, nothing selected, read low. */
static int miso_low_count(gpio_num_t miso)
{
    int lo = 0;
    esp_rom_delay_us(50);
    for (int i = 0; i < 32; i++) { lo += !gpio_get_level(miso); esp_rom_delay_us(10); }
    return lo;
}

/* One line on the bus with nothing selected. MISO is pulled up, then down:
   low both ways is a line something holds, following the pull is a free one. */
static void bus_report(const char *when, int rail)
{
    int sclk = -1, mosi = -1, miso = -1;
    if (!ls_spi_pins(LS_SPI_RADIO, &sclk, &mosi, &miso) || miso < 0) return;
    const gpio_num_t pin = (gpio_num_t)miso;
    gpio_pulldown_dis(pin);
    gpio_pullup_en(pin);
    const int up = miso_low_count(pin);
    gpio_pullup_dis(pin);
    gpio_pulldown_en(pin);
    const int down = miso_low_count(pin);
    gpio_pulldown_dis(pin);
    (void)ls_lora_hw_set_bus_pulls(s_bus_pulls);
    ESP_LOGW(TAG, "bus, %s: MISO low %d/32 pulled up, %d/32 pulled down (%s); BUSY %s after reset;"
                  " keyboard radio power reads %d", when, up, down,
             up == 32 ? "held low" : down == 0 ? "held high" : up == 0 && down == 32 ? "free" : "unsteady",
             s_busy_rose ? "rose" : "never rose", rail);
}

/* Issue 34: a radio still silent with the keyboard's radios parked. Parking
   only switches their power on, so a chip already stuck stays stuck. Their
   power goes off and on again, as their own probe does, and the part is looked
   for once more; failing that, once with the power left off, and it stays off
   if that is what frees the bus. */
static esp_err_t free_bus_from_keyboard_locked(void)
{
    int rail = -1;
    bus_report("keyboard radios parked", rail);
    if (!ls_mixrf_rail(false, &rail)) return ESP_ERR_NOT_FOUND;
    vTaskDelay(pdMS_TO_TICKS(50));
    bus_report("keyboard radios off", rail);
    (void)ls_mixrf_rail(true, &rail);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_err_t err = reset_part_locked(START_SETTLE_MS[1]);
    if (err == ESP_OK) err = identify_locked(false);
    bus_report("keyboard radios power cycled", rail);
    if (err != ESP_ERR_NOT_FOUND) return err;

    (void)ls_mixrf_rail(false, &rail);
    vTaskDelay(pdMS_TO_TICKS(50));
    err = reset_part_locked(START_SETTLE_MS[1]);
    if (err == ESP_OK) err = identify_locked(false);
    if (err == ESP_OK) {
        ESP_LOGW(TAG, "the radio answers only with the keyboard's radios off: they stay off");
        return err;
    }
    (void)ls_mixrf_rail(true, &rail);
    ESP_LOGE(TAG, "no radio with the keyboard's radios parked, power cycled or off");
    return err;
}

static esp_err_t start_locked(void)
{
    if (s_present) return ESP_OK;

    if (!ensure_pkt()) return ESP_ERR_NO_MEM;

    esp_err_t err = ls_spi_bus(LS_SPI_RADIO);
    if (err != ESP_OK) return err;

    /* Which lines: read once, the first time, and kept for the boot (the
       SPI device below is registered once, on this chip select). */
    if (!s_dev) {
        const ls_lora_port_t *port = ls_lora_port();
        s_cs_pin = port->cs;
        s_busy_pin = port->busy;
        /* A GPIO reset: a header module, or a board whose socket has no
           expander behind it (its reset is in the pin table). */
        s_rst_gpio = port->rst >= 0 ? port->rst : -1;
        if (s_rst_gpio >= 0) {
            gpio_config_t rst = {
                .pin_bit_mask = 1ULL << s_rst_gpio,
                .mode = GPIO_MODE_INPUT_OUTPUT,
                .pull_up_en = GPIO_PULLUP_DISABLE,
                .pull_down_en = GPIO_PULLDOWN_DISABLE,
                .intr_type = GPIO_INTR_DISABLE,
            };
            gpio_config(&rst);
            gpio_set_level((gpio_num_t)s_rst_gpio, 0);   /* held until the pulse below */
        }
        ls_lora_port_t socket;
        ls_lora_port_board(&socket);
        if (port->header && s_cs_pin != socket.cs && socket.cs >= 0) {
            /* The socket's part stays in the reset ls_board_hw put it in, and
               its select is held high so it never answers on the shared bus. */
            gpio_config_t socket_cs = {
                .pin_bit_mask = 1ULL << socket.cs,
                .mode = GPIO_MODE_OUTPUT,
                .pull_up_en = GPIO_PULLUP_DISABLE,
                .pull_down_en = GPIO_PULLDOWN_DISABLE,
                .intr_type = GPIO_INTR_DISABLE,
            };
            gpio_config(&socket_cs);
            gpio_set_level((gpio_num_t)socket.cs, 1);
        }
        if (port->irq_gpio >= 0) {
            /* The driver polls the interrupt word over SPI; the line is only
               kept an input so nothing here drives the module's DIO. */
            gpio_config_t irq = {
                .pin_bit_mask = 1ULL << port->irq_gpio,
                .mode = GPIO_MODE_INPUT,
                .pull_up_en = GPIO_PULLUP_DISABLE,
                .pull_down_en = GPIO_PULLDOWN_DISABLE,
                .intr_type = GPIO_INTR_DISABLE,
            };
            gpio_config(&irq);
        }
        if (port->header) {
            char line[160];
            ls_lora_port_describe(port, line, sizeof(line));
            ESP_LOGW(TAG, "radio on the header: %s", line);
            if (ls_lora_port_on_socket(port))
                ESP_LOGW(TAG, "header mode is on the onboard socket's own lines, so this is the onboard "
                              "radio: set a module's pins with 'lora port header cs=N busy=N rst=N'");
        }
    }

    gpio_config_t busy = {
        .pin_bit_mask = 1ULL << BUSY_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&busy);

    /* Hardware chip select is right for this part: unlike the CC1101 it has
       no handshake that needs CS held across a wait. 2 MHz is well inside
       the 16 MHz limit and leaves the wiring no excuse. */
    /* Register once. ls_lora_stop() clears s_present so the next start
       re-runs the reset and the liveness check, and without this guard it
       would also register a second device every time. The IDF allows three
       per host and four parts share this one, so a stop/start cycle would
       quietly consume the budget the other radios need. */
    if (!s_dev) {
        err = ls_spi_device(LS_SPI_RADIO, s_cs_pin, 0,
                            2 * 1000 * 1000, 1, &s_dev);
        if (err != ESP_OK) return err;
        capture_dma_reserve();
        /* Issue 34: the T-Display keyboard header carries this bus. Without
           weak pulls the I/Q sessions failed with it fitted at every clock;
           with them, 20 MHz and below pass. */
        (void)ls_lora_hw_set_bus_pulls(true);
    }
    /* and the keyboard's own radios on the same lines parked (ls_mixrf.c).
       Parking needs the keyboard found, and at boot this runs before anything
       else has looked for one: fitted at power-on, it held MISO low through
       all four looks below and the radio was called absent. */
    if (ls_keypad_present && ls_keypad_start && !ls_keypad_present()) (void)ls_keypad_start();
    if (ls_mixrf_park) ls_mixrf_park();

    /* ls_board_hw parks the radio in reset at boot, deliberately. Releasing
       it is this driver's job and nobody else's, so a board with no LoRa
       consumer leaves the part quiet. */
    /* DIO1 is only ever read, so make it an input once here rather
       than hoping it defaulted that way. The XL9535 powers up with every pin
       an input, but ls_board_hw touches this expander and a later change
       there should not silently turn the radio's interrupt line into an
       output. */
#ifdef LS_BOARD_XL_RADIO_DIO1
    if (s_rst_gpio < 0) ls_xl9535_set_dir(LS_BOARD_XL_RADIO_DIO1, false);
#endif

    /* A part that does not identify straight after a reset is reset again and
       given longer: the first frames of a part still starting come back as
       nonsense, which was read as "nothing in the socket" for the whole
       session. */
    err = ESP_ERR_NOT_FOUND;
    for (unsigned attempt = 0; attempt < START_ATTEMPTS; attempt++) {
        const bool last = attempt + 1 == START_ATTEMPTS;
        if (attempt) {
            ESP_LOGW(TAG, "part not identified (%s), reset and look again (%u/%u)",
                     esp_err_to_name(err), attempt + 1, (unsigned)START_ATTEMPTS);
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        err = reset_part_locked(START_SETTLE_MS[attempt]);
        if (err != ESP_OK) break;           /* BUSY never fell: nothing to look at */
        err = identify_locked(last);
        if (err != ESP_ERR_NOT_FOUND) break;
    }
    if (err == ESP_ERR_NOT_FOUND && ls_mixrf_rail && ls_keypad_present && ls_keypad_present())
        err = free_bus_from_keyboard_locked();
    if (err == ESP_ERR_TIMEOUT || err == ESP_ERR_NOT_FOUND || err == ESP_ERR_NOT_SUPPORTED) {
        /* Nothing answered: the socket is empty now, whatever it held. */
        s_fitted = LS_LORA_CHIP_NONE;
        s_fitted_name = "none";
        s_fitted_caps = 0;
        if (ls_pins_runtime()) {
            /* An empty header on a board short of internal RAM (the Nano)
               gives its DMA buffers back; the next start takes them again. */
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4
            free(s_capture_tx); free(s_capture_rx);
            s_capture_tx = s_capture_rx = NULL;
#endif
            free(s_pkt);
            s_pkt = NULL;
        }
    }
    return err;
}

/* A part parked since it answered is started again for whoever wants it
   now. Lock held. */
static bool bound_locked(void)
{
    return s_present || (s_fitted != LS_LORA_CHIP_NONE && start_locked() == ESP_OK);
}

/* The reset pulse, the identification and the bind are one sequence: held
   whole, so a second task's start waits and then finds the part present. */
esp_err_t ls_lora_start(void)
{
    LOCKED_RET(esp_err_t, start_locked());
}

/* A part that can be used as a LoRa radio, which is what every caller of this
   means by "present" (mesh, waterfall, field, diagnostics screens): one whose
   backend has the LoRa packet path, an SX126x or an LR20xx. ls_lora_chip()
   says which is bound. */
bool ls_lora_present(void) { return s_present && (s_ops->caps() & LS_LORA_CAP_LORA) != 0; }

esp_err_t ls_lora_park(void)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = !s_ops->send_done() ? ESP_ERR_INVALID_STATE : rst_out(false);
    if (err == ESP_OK) ls_lora_stop();
    ls_lora_hw_unlock();
    return err;
}

void ls_lora_stop(void)
{
    /* The SPI device is left registered on purpose: the bus is shared and
       tearing it down would disturb the other parts on it. Forgetting that
       the part answered is the whole job, so the next start re-runs the
       reset and the identification, and a module that was swapped meanwhile
       is not left bound to the wrong backend. */
    if (!ls_lora_hw_lock_wait()) return;      /* the part belongs to a running receiver */
    if (s_ops->stop) s_ops->stop();
    s_scan_owner = NULL;
    s_present = false;
    s_chip = LS_LORA_CHIP_NONE;
    s_ops = LS_LORA_OPS_UNBOUND;
    ls_lora_hw_unlock();
}

void ls_lora_tx_cancel_request(void)
{
#if LR20XX_BACKEND_BUILT
    ls_lora_lr20xx_tx_cancel_request();
#endif
}

ls_lora_chip_t ls_lora_chip(void) { return s_chip; }
ls_lora_chip_t ls_lora_fitted(void) { return s_fitted; }
const char *ls_lora_fitted_name(void) { return s_fitted_name; }
uint32_t ls_lora_fitted_caps(void) { return s_fitted_caps; }

const char *ls_lora_chip_name(void)
{
    if (s_chip == LS_LORA_CHIP_NONE) return "none";
    return s_ops->name_fn ? s_ops->name_fn() : s_ops->name;
}

uint32_t ls_lora_caps(void) { return s_present ? s_ops->caps() : 0; }

/* Everything below that reaches the chip runs with the SPI lock held, and
   reads s_ops after taking it so a start or stop cannot rebind it mid-call.
   What only reads state the dispatcher or a backend keeps in RAM (the
   configuration, the receive/scan/FSK flags, the airtime sum, the scan profile)
   does not touch the bus and does not take it. */
esp_err_t ls_lora_status(uint8_t *out) { LOCKED_RET(esp_err_t, s_ops->status(out)); }

esp_err_t ls_lora_read_reg(uint16_t addr, uint8_t *buf, size_t len)
{ LOCKED_RET(esp_err_t, s_ops->read_reg(addr, buf, len)); }

void ls_lora_cfg_default(ls_lora_cfg_t *out)
{
    if (!out) return;
    /* US915. The image calibration band is 902-928 because that is what the
       vendor driver calibrates for this board; calibrating for the wrong band
       costs several dB of sensitivity and nothing announces it. */
    out->freq_hz     = 910525000u;
    /* SF7, which is what the stock preset actually uses. */

    out->sf          = 7;
    out->bw_hz       = 62500;
    out->cr          = 5;
    out->power_dbm   = 22;
    /* 32 symbols at SF8, not 8. */

    out->preamble    = (out->sf <= 8) ? 32 : 16;
    out->sync_word   = 0x12;
    out->crc_on      = true;
    out->invert_iq   = false;
    out->implicit_rx_bytes = 0;
    out->cal_min_mhz = 902;
    out->cal_max_mhz = 928;
}

const ls_lora_cfg_t *ls_lora_cfg(void) { return s_ops->cfg(); }

esp_err_t ls_lora_configure(const ls_lora_cfg_t *cfg)
{
    /* Bring the part up first so the right backend is bound before it is
       asked to configure anything. */
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t e = s_present ? ESP_OK : start_locked();
    if (e == ESP_OK) e = s_ops->configure(cfg);
    ls_lora_hw_unlock();
    return e;
}

esp_err_t ls_lora_receive(void) { LOCKED_RET(esp_err_t, s_ops->receive()); }
bool ls_lora_is_receiving(void) { return s_ops->is_receiving(); }
bool ls_lora_is_transmitting(void)
{
    /* Both backends only read their RAM tx_busy flag here, just like RX and
       FSK activity. Capture owns the SPI mutex for its whole IQ session;
       a status reader (RADIOS) must never wait for that session to end. */
    return s_present && s_ops->is_transmitting && s_ops->is_transmitting();
}
static uint32_t tx_duration(uint64_t us) { return us>10000000u?10000001u:(uint32_t)us; }
esp_err_t ls_lora_send(const uint8_t *data, size_t len)
{
    if(!data||!len)return ESP_ERR_INVALID_ARG;
    if(len>255)return ESP_ERR_INVALID_SIZE;
    TX_ROUTED(s_ops->send(data,len),tx_duration((uint64_t)ls_lora_airtime_ms(len)*1000u),
              s_ops->cfg()?s_ops->cfg()->power_dbm:0);
}
/* Polls the part's IRQ word and clears it, so it is a bus sequence. */
bool ls_lora_send_done(void)
{
    if (!ls_lora_hw_try_lock()) return false;
    const bool done = s_ops->send_done();
    if (done) tx_route_settle();
    ls_lora_hw_unlock();
    return done;
}

int ls_lora_poll(uint8_t *buf, size_t max, float *rssi_dbm, float *snr_db)
{ LOCKED_POLL(s_ops->poll(buf, max, rssi_dbm, snr_db)); }
bool ls_lora_rx_no_crc(void) { return s_ops->rx_no_crc && s_ops->rx_no_crc(); }

int ls_lora_activity(float *dbm)
{ LOCKED_RET(int, s_present && s_ops->activity ? s_ops->activity(dbm) : -1); }
int ls_lora_rx_peek(void) { LOCKED_RET(int, s_present && s_ops->rx_peek ? s_ops->rx_peek() : -1); }
esp_err_t ls_lora_rx_hop(const ls_lora_cfg_t *cfg)
{ LOCKED_RET(esp_err_t, !cfg ? ESP_ERR_INVALID_ARG : s_present && s_ops->rx_hop ? s_ops->rx_hop(cfg) : ESP_ERR_NOT_SUPPORTED); }
esp_err_t ls_lora_rssi_inst(float *dbm) { LOCKED_RET(esp_err_t, s_ops->rssi_inst(dbm)); }
uint32_t ls_lora_airtime_ms(int len) { return s_ops->airtime_ms(len); }

static ls_fsk_cfg_t tx_fsk_cfg;
esp_err_t ls_lora_fsk_begin(const ls_fsk_cfg_t *cfg)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t e = !bound_locked() ? ESP_ERR_NOT_SUPPORTED
                  /* Only the LR2021 has the modem. An SX1262 does the 260 kbps
                     rate as FSK with the coding in software. */
                  : cfg && cfg->flrc && !(s_ops->caps() & LS_LORA_CAP_FLRC) &&
                    !(s_chip == LS_LORA_CHIP_SX126X && cfg->flrc == LS_LORA_FLRC_260) ? ESP_ERR_NOT_SUPPORTED
                  : s_ops->fsk_begin(cfg);
    if (e == ESP_OK) tx_fsk_cfg = *cfg;
    ls_lora_hw_unlock();
    return e;
}
/* What one frame of the running session costs the transmitter protection. */
static uint64_t fsk_tx_us(size_t len)
{
    if (tx_fsk_cfg.flrc)
        return (uint64_t)ls_lora_flrc_airtime_us(tx_fsk_cfg.flrc, tx_fsk_cfg.flrc_cr, tx_fsk_cfg.preamble_bits, len) + 1;
    unsigned framing = tx_fsk_cfg.raw_fsk_tx ? 0 :
        (tx_fsk_cfg.preamble_bits ? tx_fsk_cfg.preamble_bits : 32) +
        (tx_fsk_cfg.sync_bits ? tx_fsk_cfg.sync_bits : 32);
    return ((uint64_t)len * 8 + framing) * 1000000 /
           (tx_fsk_cfg.bitrate ? tx_fsk_cfg.bitrate : 1) + 1;
}
int ls_lora_fsk_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{ LOCKED_POLL(s_ops->fsk_poll(buf, size, rssi_dbm)); }
esp_err_t ls_lora_fsk_send(const uint8_t *data, size_t len)
{
    if(!data||!len)return ESP_ERR_INVALID_ARG;
    if(len>255)return ESP_ERR_INVALID_SIZE;
    TX_ROUTED(s_ops->fsk_send(data,len), tx_duration(fsk_tx_us(len)), tx_fsk_cfg.power_dbm);
}
esp_err_t ls_lora_ook_send(const uint8_t *chips, size_t len, uint32_t chip_bps)
{
    if(!chips||!len||!chip_bps)return ESP_ERR_INVALID_ARG;
    if(len>255)return ESP_ERR_INVALID_SIZE;
    if(!s_ops->ook_send)return ESP_ERR_NOT_SUPPORTED;
    TX_ROUTED(s_ops->ook_send(chips,len,chip_bps),
        tx_duration((uint64_t)len*8*1000000/chip_bps+1),tx_fsk_cfg.power_dbm);
}
esp_err_t ls_lora_ook_edges(uint32_t hz, int dbm, const int32_t *edges, size_t count)
{
    if (!edges || count < 2 || hz < 150000000u || hz > 960000000u)
        return ESP_ERR_INVALID_ARG;
    uint64_t span = 0, on = 0;
    for (size_t i = 0; i < count; i++) {
        const int64_t v = edges[i];
        if (!v || (i && (v > 0) == (edges[i-1] > 0))) return ESP_ERR_INVALID_ARG;
        span += v > 0 ? v : -v;
        if (v > 0) on += v;
    }
    /* This synchronous path holds the hardware lock for the whole envelope. */
    if (span > 10000000u) return ESP_ERR_INVALID_SIZE;
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    tx_route_settle();
    esp_err_t e = !s_ops->ook_edges ? ESP_ERR_NOT_SUPPORTED :
        ls_tx_protect(LS_TX_SOCKET,dbm,false,tx_duration(on),esp_timer_get_time()) ?
        ESP_ERR_INVALID_STATE : ls_board_hw_antenna_tx_begin();
    if (e == ESP_OK) {
        e = s_ops->ook_edges(hz,dbm,edges,count);
        tx_route_settle();
    }
    ls_lora_hw_unlock();
    return e;
}
bool ls_lora_cw_allowed(uint32_t hz, int dbm)
{
    if (LS_TX_UNLOCKED) return hz >= 150000000u && hz <= 960000000u && dbm >= -9 && dbm <= 22;
    const bool band = (hz >= 902000000u && hz <= 928000000u) ||
                      (hz >= 433050000u && hz <= 434790000u);
    return band && dbm >= LS_LORA_CW_MIN_DBM && dbm <= LS_LORA_CW_MAX_DBM;
}
bool ls_lora_cw_supported(void) { return s_present && s_ops->cw_begin; }
/* A limited tone is paid a second ahead; keep pays the next second, and for
   any time the caller was late. */
#define CW_PAY_US 1000000
static bool s_cw_limited;
static int s_cw_dbm;
static int64_t s_cw_paid_to;
esp_err_t ls_lora_cw_begin(uint32_t hz, int dbm, bool limited)
{
    if (!ls_lora_cw_allowed(hz, dbm)) return ESP_ERR_INVALID_ARG;
    if (!s_present || !s_ops->cw_begin) return ESP_ERR_NOT_SUPPORTED;
    s_cw_limited = limited;
    s_cw_dbm = dbm;
    s_cw_paid_to = esp_timer_get_time() + CW_PAY_US;
    if (limited) TX_ROUTED(s_ops->cw_begin(hz, dbm), CW_PAY_US, dbm);
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    tx_route_settle();
    esp_err_t r = ls_board_hw_antenna_tx_begin();
    if (r == ESP_OK) { r = s_ops->cw_begin(hz, dbm); if (r != ESP_OK) tx_route_settle(); }
    ls_lora_hw_unlock();
    return r;
}
esp_err_t ls_lora_cw_keep(void)
{
    if (!s_cw_limited) return ESP_OK;
    const int64_t now = esp_timer_get_time();
    if (s_cw_paid_to - now > CW_PAY_US / 2) return ESP_OK;
    const int64_t due = now + CW_PAY_US - s_cw_paid_to;
    if (!ls_tx_protect(LS_TX_SOCKET, s_cw_dbm, false, (uint32_t)(due > 0 ? due : 1), (uint64_t)now)) {
        s_cw_paid_to = now + CW_PAY_US;
        return ESP_OK;
    }
    (void)ls_lora_cw_end();
    return ESP_ERR_INVALID_STATE;
}
esp_err_t ls_lora_cw_end(void)
{
    s_cw_limited = false;
    if (!s_ops->cw_end) return ESP_OK;
    LOCKED_RET(esp_err_t, s_ops->cw_end());
}
#if LS_BOARD_DEVIATION
#include "lora_deviation_session.inc"
#include "lora_dmr_radio.inc"
#include "lora_hop_radio.inc"
#endif

esp_err_t ls_lora_fsk_receive(void) { LOCKED_RET(esp_err_t, s_ops->fsk_receive()); }
esp_err_t ls_lora_fsk_end(void) { LOCKED_RET(esp_err_t, s_ops->fsk_end()); }
bool ls_lora_fsk_active(void) { return s_ops->fsk_active(); }
esp_err_t ls_lora_rx_retune(uint32_t freq_hz)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->rx_retune) ? ESP_ERR_NOT_SUPPORTED : s_ops->rx_retune(freq_hz);
    ls_lora_hw_unlock();
    return e;
}

esp_err_t ls_lora_fsk_retune(uint32_t freq_hz)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->fsk_retune) ? ESP_ERR_NOT_SUPPORTED
                                                           : s_ops->fsk_retune(freq_hz);
    ls_lora_hw_unlock();
    return e;
}
int ls_lora_fsk_stream_read(uint8_t *buf, size_t size, bool *restarted)
{
    if (restarted) *restarted = false;
    if (!ls_lora_hw_lock_wait()) return -1;
    const int n = (!s_present || !s_ops->fsk_stream_read) ? -1
                                                          : s_ops->fsk_stream_read(buf, size, restarted);
    ls_lora_hw_unlock();
    return n;
}

/* A scan belongs to the task that successfully began it, including retunes.
   The device lock makes acquisition and backend state changes atomic. */
esp_err_t ls_lora_scan_begin(uint32_t min_hz, uint32_t max_hz)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (!s_scan_owner || s_scan_owner == me) {
        err = bound_locked() ? s_ops->scan_begin(min_hz, max_hz) : ESP_ERR_NOT_SUPPORTED;
        if (err == ESP_OK) s_scan_owner = me;
        else if (!s_ops->scanning()) s_scan_owner = NULL;
    }
    ls_lora_hw_unlock();
    return err;
}
int ls_lora_scan_sweep(float *dbm, int n)
{
    bool done = false;
    int got = 0;
    while (!done) {
        got = ls_lora_scan_pass(dbm, n, &done);
        if (got < n || n <= 0) break;
    }
    return got;
}
int ls_lora_scan_pass(float *dbm, int n, bool *row_done)
{
    if (row_done) *row_done = false;
    if (!ls_lora_hw_lock_wait()) return 0;
    int got = s_scan_owner == xTaskGetCurrentTaskHandle()
            ? s_ops->scan_pass(dbm, n, row_done) : 0;
    ls_lora_hw_unlock();
    return got;
}
esp_err_t ls_lora_scan_end(void)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = s_scan_owner ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (s_scan_owner && s_scan_owner == xTaskGetCurrentTaskHandle()) {
        err = s_ops->scan_end();
        if (err == ESP_OK || !s_ops->scanning()) s_scan_owner = NULL;
    }
    ls_lora_hw_unlock();
    return err;
}
bool ls_lora_scanning(void) { return s_ops->scanning(); }
void ls_lora_scan_profile(ls_lora_scan_prof_t *out) { s_ops->scan_profile(out); }

esp_err_t ls_lora_modes_begin(uint32_t freq_hz, int gain_step)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!bound_locked() || !s_ops->modes_begin) ? ESP_ERR_NOT_SUPPORTED
                                                            : s_ops->modes_begin(freq_hz, gain_step);
    ls_lora_hw_unlock();
    return e;
}

int ls_lora_modes_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{
    if (!ls_lora_hw_lock_wait()) return -1;
    const int n = (!s_present || !s_ops->modes_poll) ? -1
                                                     : s_ops->modes_poll(buf, size, rssi_dbm);
    ls_lora_hw_unlock();
    return n;
}

esp_err_t ls_lora_modes_set_gain(int gain_step)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->modes_set_gain) ? ESP_ERR_NOT_SUPPORTED
                                                               : s_ops->modes_set_gain(gain_step);
    ls_lora_hw_unlock();
    return e;
}

esp_err_t ls_lora_modes_end(void)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->modes_end) ? ESP_OK : s_ops->modes_end();
    ls_lora_hw_unlock();
    return e;
}

bool ls_lora_modes_active(void)
{
    return s_present && s_ops->modes_active && s_ops->modes_active();
}

esp_err_t ls_lora_modes_tuning(ls_lora_modes_tuning_t *out)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->modes_tuning) ? ESP_ERR_NOT_SUPPORTED
                                                             : s_ops->modes_tuning(out);
    ls_lora_hw_unlock();
    return e;
}

esp_err_t ls_lora_modes_set_boost(int boost)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->modes_set_boost) ? ESP_ERR_NOT_SUPPORTED
                                                                : s_ops->modes_set_boost(boost);
    ls_lora_hw_unlock();
    return e;
}

esp_err_t ls_lora_modes_set_bw(uint32_t hz, uint32_t *chosen_hz)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->modes_set_bw) ? ESP_ERR_NOT_SUPPORTED
                                                             : s_ops->modes_set_bw(hz, chosen_hz);
    ls_lora_hw_unlock();
    return e;
}

esp_err_t ls_lora_modes_set_threshold(int level_db, bool automatic)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->modes_set_thresh) ? ESP_ERR_NOT_SUPPORTED
                                                                 : s_ops->modes_set_thresh(level_db, automatic);
    ls_lora_hw_unlock();
    return e;
}

esp_err_t ls_lora_modes_read_threshold(int *raw)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->modes_read_thresh) ? ESP_ERR_NOT_SUPPORTED
                                                                  : s_ops->modes_read_thresh(raw);
    ls_lora_hw_unlock();
    return e;
}

esp_err_t ls_lora_ook_begin(const ls_ook_cfg_t *cfg)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!bound_locked() || !s_ops->ook_begin) ? ESP_ERR_NOT_SUPPORTED : s_ops->ook_begin(cfg);
    ls_lora_hw_unlock();
    return e;
}

int ls_lora_ook_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{
    if (!ls_lora_hw_lock_wait()) return 0;
    const int n = (!s_present || !s_ops->ook_poll) ? -1 : s_ops->ook_poll(buf, size, rssi_dbm);
    ls_lora_hw_unlock();
    return n;
}

esp_err_t ls_lora_ook_end(void)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const esp_err_t e = (!s_present || !s_ops->ook_end) ? ESP_OK : s_ops->ook_end();
    ls_lora_hw_unlock();
    return e;
}

bool ls_lora_ook_active(void)
{
    return s_present && s_ops->ook_active && s_ops->ook_active();
}

void ls_lora_diagnostics(void)
{
    if (!s_present) {
        esp_err_t err = ls_lora_start();
        printf("lora: start %s\n", esp_err_to_name(err));
        if (err != ESP_OK) {
            if (s_rst_gpio >= 0)
                printf("lora: header module cs=%d busy=%d rst=%d did not answer: check its "
                       "power, the wiring and 'lora port'\n", (int)CS_PIN, (int)BUSY_PIN, s_rst_gpio);
            else
                printf("lora: cs=%d busy=%d rst=expander reset held? check the "
                       "3V3 rail and that ls_board_hw ran\n",
                       (int)CS_PIN, (int)BUSY_PIN);
            return;
        }
    }
    printf("lora: chip %s, caps 0x%02X\n", ls_lora_chip_name(),
           (unsigned)ls_lora_caps());
    if (!ls_lora_hw_lock_wait()) { printf("lora: in use by a running receiver, status not read\n"); return; }
    s_ops->diagnostics();
    ls_lora_hw_unlock();
}

#else  /* board declares no LoRa */

esp_err_t ls_lora_start(void) { return ESP_ERR_NOT_SUPPORTED; }
void      ls_lora_stop(void) { }
void      ls_lora_tx_cancel_request(void) { }
esp_err_t ls_lora_park(void) { return ESP_ERR_NOT_SUPPORTED; }
bool      ls_lora_present(void) { return false; }
ls_lora_chip_t ls_lora_chip(void) { return LS_LORA_CHIP_NONE; }
const char *ls_lora_chip_name(void) { return "none"; }
uint32_t  ls_lora_caps(void) { return 0; }
ls_lora_chip_t ls_lora_fitted(void) { return LS_LORA_CHIP_NONE; }
const char *ls_lora_fitted_name(void) { return "none"; }
uint32_t  ls_lora_fitted_caps(void) { return 0; }
esp_err_t ls_lora_status(uint8_t *out) { (void)out; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_read_reg(uint16_t a, uint8_t *b, size_t l)
{ (void)a; (void)b; (void)l; return ESP_ERR_NOT_SUPPORTED; }
void ls_lora_diagnostics(void) { printf("lora: board declares none\n"); }
bool ls_lora_diagnostic_try_begin(void) { return true; }
void ls_lora_diagnostic_try_end(void) { }
void ls_lora_cfg_default(ls_lora_cfg_t *o) { if (o) memset(o, 0, sizeof(*o)); }
esp_err_t ls_lora_configure(const ls_lora_cfg_t *c) { (void)c; return ESP_ERR_NOT_SUPPORTED; }
const ls_lora_cfg_t *ls_lora_cfg(void) { return NULL; }
esp_err_t ls_lora_receive(void) { return ESP_ERR_NOT_SUPPORTED; }
bool ls_lora_is_receiving(void) { return false; }
esp_err_t ls_lora_send(const uint8_t *d, size_t l) { (void)d; (void)l; return ESP_ERR_NOT_SUPPORTED; }
bool ls_lora_send_done(void) { return true; }
void ls_lora_set_burst_mode(bool on) { (void)on; }
uint32_t ls_lora_busy_tick_waits(void) { return 0; }
bool ls_lora_is_transmitting(void) { return false; }
int ls_lora_poll(uint8_t *b, size_t m, float *r, float *n)
{ (void)b; (void)m; (void)r; (void)n; return 0; }
bool ls_lora_rx_no_crc(void) { return false; }
int ls_lora_activity(float *d) { (void)d; return -1; }
int ls_lora_rx_peek(void) { return -1; }
esp_err_t ls_lora_rx_hop(const ls_lora_cfg_t *c) { (void)c; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_rssi_inst(float *d) { (void)d; return ESP_ERR_NOT_SUPPORTED; }
uint32_t ls_lora_airtime_ms(int len) { (void)len; return 0; }

/* The sweep itself cannot exist without a radio. */
esp_err_t ls_lora_fsk_begin(const ls_fsk_cfg_t *c)
{ (void)c; return ESP_ERR_NOT_SUPPORTED; }
int ls_lora_fsk_poll(uint8_t *b, size_t n, float *r)
{ (void)b; (void)n; (void)r; return -1; }
esp_err_t ls_lora_fsk_send(const uint8_t *d, size_t l)
{ (void)d; (void)l; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_ook_edges(uint32_t hz,int dbm,const int32_t *e,size_t n)
{ (void)hz;(void)dbm;(void)e;(void)n;return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_ook_send(const uint8_t *c, size_t l, uint32_t r)
{ (void)c; (void)l; (void)r; return ESP_ERR_NOT_SUPPORTED; }
bool ls_lora_cw_allowed(uint32_t hz, int dbm) { (void)hz; (void)dbm; return false; }
esp_err_t ls_lora_cw_begin(uint32_t hz, int dbm, bool limited)
{ (void)hz; (void)dbm; (void)limited; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_cw_keep(void) { return ESP_OK; }
esp_err_t ls_lora_cw_end(void) { return ESP_OK; }
bool ls_lora_cw_supported(void) { return false; }
esp_err_t ls_lora_fsk_receive(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_fsk_end(void) { return ESP_ERR_NOT_SUPPORTED; }
bool ls_lora_fsk_active(void) { return false; }
esp_err_t ls_lora_fsk_retune(uint32_t f) { (void)f; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_rx_retune(uint32_t f) { (void)f; return ESP_ERR_NOT_SUPPORTED; }
int ls_lora_fsk_stream_read(uint8_t *b, size_t n, bool *r)
{ (void)b; (void)n; if (r) *r = false; return -1; }
esp_err_t ls_lora_scan_begin(uint32_t a, uint32_t b)
{ (void)a; (void)b; return ESP_ERR_NOT_SUPPORTED; }
int ls_lora_scan_sweep(float *d, int n) { (void)d; (void)n; return 0; }
void ls_lora_sx_hop(uint32_t us, uint32_t span_hz) { (void)us; (void)span_hz; }
int ls_lora_scan_pass(float *d, int n, bool *done)
{ (void)d; (void)n; if (done) *done = false; return 0; }
esp_err_t ls_lora_scan_end(void) { return ESP_ERR_NOT_SUPPORTED; }
bool ls_lora_scanning(void) { return false; }
esp_err_t ls_lora_modes_begin(uint32_t f, int g) { (void)f; (void)g; return ESP_ERR_NOT_SUPPORTED; }
int ls_lora_modes_poll(uint8_t *b, size_t n, float *r) { (void)b; (void)n; (void)r; return -1; }
esp_err_t ls_lora_modes_set_gain(int g) { (void)g; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_modes_end(void) { return ESP_OK; }
bool ls_lora_modes_active(void) { return false; }
esp_err_t ls_lora_modes_tuning(ls_lora_modes_tuning_t *o) { (void)o; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_modes_set_boost(int b) { (void)b; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_modes_set_bw(uint32_t h, uint32_t *c) { (void)h; (void)c; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_modes_set_threshold(int l, bool a) { (void)l; (void)a; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_modes_read_threshold(int *r) { (void)r; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_lora_ook_begin(const ls_ook_cfg_t *c) { (void)c; return ESP_ERR_NOT_SUPPORTED; }
int ls_lora_ook_poll(uint8_t *b, size_t n, float *r) { (void)b; (void)n; (void)r; return -1; }
esp_err_t ls_lora_ook_end(void) { return ESP_OK; }
bool ls_lora_ook_active(void) { return false; }
void ls_lora_scan_profile(ls_lora_scan_prof_t *o)
{ if (o) { const ls_lora_scan_prof_t z = { 0, 0, 0, 0, 0 }; *o = z; } }

#endif

esp_err_t ls_lora_iq_send(const uint8_t *data, size_t bytes, uint32_t hz, int dbm)
{
    return ls_lora_iq_send_reason(data,bytes,hz,dbm,NULL);
}

esp_err_t ls_lora_iq_send_reason(const uint8_t *data, size_t bytes, uint32_t hz, int dbm, const char **reason)
{
    return ls_lora_iq_send_rate_reason(data,bytes,hz,dbm,125000,reason);
}

esp_err_t ls_lora_iq_send_rate_reason(const uint8_t *data, size_t bytes, uint32_t hz, int dbm, uint32_t rate, const char **reason)
{
    if (reason) *reason="LR2021 required";
#if LR20XX_BACKEND_BUILT
    if (ls_lora_chip()==LS_LORA_CHIP_LR20XX) return lr20xx_iq_send_rate_reason(data,bytes,hz,dbm,rate,reason);
#endif
#if LS_BOARD_DEVIATION
    /* No I/Q input here, but a steady level is all in the frequency. */
    if (ls_lora_chip()==LS_LORA_CHIP_SX126X) {
        const uint64_t values=rate?(uint64_t)(bytes/2)*LS_FREQ_TX_RATE/rate:0;
        if (reason) *reason=NULL;
        if (!data || !values || values>LS_FREQ_TX_MAX_VALUES) return ESP_ERR_INVALID_ARG;
        int16_t *v=heap_caps_malloc((size_t)values*sizeof(*v),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if (!v) return ESP_ERR_NO_MEM;
        const size_t n=ls_freq_from_iq8((const int8_t *)data,bytes/2,rate,v,(size_t)values,reason);
        const esp_err_t err=n?ls_freq_tx_send(hz,dbm,v,n):ESP_ERR_NOT_SUPPORTED;
        free(v);
        return err;
    }
#endif
    (void)data; (void)bytes; (void)hz; (void)dbm; (void)rate;
    return ESP_ERR_NOT_SUPPORTED;
}
