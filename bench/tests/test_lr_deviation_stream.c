#include <assert.h>
#include <stdbool.h>
#include <string.h>

#include "ls_deviation_timing.h"

enum {
    LR20XX_PKT_TYPE_GFSK = 0, LR20XX_OP_SET_GFSK_SYNC = 0x0244,
    LR20XX_OP_SET_FALLBACK = 0x0206, LR20XX_OP_SET_TX = 0x020d,
    LR20XX_IRQ_ALL = 0xffffffffu, LR20XX_IRQ_TX_DONE = 1 << 19, LR20XX_IRQ_TIMEOUT = 1 << 21,
};
#define LR20XX_STAT_RESET_SRC(stat) ((stat) & 1)
typedef struct { uint8_t index; } lr20xx_rx_bw_t;
typedef struct { uint16_t stat; uint32_t irq; } lr20xx_status_t;

static struct { bool fsk_active, tx_busy; } lr;
static struct { bool lr2021; } s_info = {true};
static bool s_bound = true, s_pa_lf = true, s_pa_hf;
static uint8_t fifo[256], aired[66000];
static unsigned fifo_count, aired_count, packet_size, packet_sent, keys, empty_fetches;
static unsigned removed_routes, restored_lora;
static int64_t now, next_byte, watchdog, last_done, max_gap;
static uint32_t irq;
static uint8_t tx_fifo_flags;
static bool keyed, fallback_xosc, stall_refill;

static void advance(uint32_t us)
{
    now += us;
    while (keyed && now >= next_byte) {
        if (next_byte >= watchdog) {
            irq |= LR20XX_IRQ_TIMEOUT;
            keyed = false;
        } else if (fifo_count == 0) {
            empty_fetches++;
            tx_fifo_flags |= 0x20;
            next_byte = now + ls_deviation_airtime(1);
        } else {
            assert(aired_count < sizeof(aired));
            aired[aired_count++] = fifo[0];
            memmove(fifo, fifo + 1, --fifo_count);
            if (++packet_sent == packet_size) {
                last_done = next_byte;
                irq |= LR20XX_IRQ_TX_DONE;
                keyed = false;
            } else {
                next_byte += ls_deviation_airtime(1);
            }
        }
    }
}

static int64_t esp_timer_get_time(void) { return now; }
static void esp_rom_delay_us(uint32_t us) { advance(us); }
static void vTaskDelay(unsigned ticks) { advance(ticks * 1000u); }

static esp_err_t step_lr(esp_err_t err, const char *cmd) { (void)cmd; return err; }
static esp_err_t setup_radio(unsigned mode, uint32_t hz)
{ assert(mode == LR20XX_PKT_TYPE_GFSK && hz == 433920000); return ESP_OK; }
static lr20xx_rx_bw_t lr20xx_fsk_rx_bw(uint32_t hz)
{ assert(hz == 125000); return (lr20xx_rx_bw_t){3}; }
static esp_err_t lr20xx_gfsk_set_modulation(uint32_t rate, unsigned shape, uint8_t bw, uint32_t dev)
{
    assert(rate == 100000 && shape == 0 && bw == 3 && dev == 2500);
    return ESP_OK;
}
static esp_err_t lr20xx_dcdc_workaround_set(void) { return ESP_OK; }
static int pa_request;
static esp_err_t lr20xx_set_pa_lf(int dbm) { pa_request=dbm; return ESP_OK; }
static bool tx_hz_ok(uint32_t hz) { return hz == 433920000; }
static bool lr20xx_tx_allowed(void) { return true; }
static esp_err_t tx_grid_tune_locked(void *arg) { assert(!arg && !keyed); return ESP_OK; }
static bool lr20xx_stat_plausible(uint16_t st) { return st == 0x44; }
static esp_err_t ls_lora_hw_reset(void) { assert(false); return ESP_FAIL; }
static void ls_board_hw_antenna_tx_end(void) { removed_routes++; }
static esp_err_t lr_fsk_end(void) { lr.fsk_active = false; restored_lora++; return ESP_OK; }
static esp_err_t session_begin(esp_err_t (*start)(const void *), const void *arg) { return start(arg); }

static esp_err_t lr20xx_set_standby(bool xosc)
{
    if (!xosc) keyed = false;
    return ESP_OK;
}

static esp_err_t lr20xx_set_fallback_standby_rc(void)
{
    assert(!keyed);
    fallback_xosc = false;
    return ESP_OK;
}

static esp_err_t lr20xx_gfsk_set_packet_fixed(unsigned preamble, unsigned detect, uint16_t length)
{
    assert(!keyed && !preamble && !detect && length);
    packet_size = length;
    return ESP_OK;
}

static esp_err_t lr20xx_clear_tx_fifo(void)
{
    assert(!keyed);
    fifo_count = 0;
    return ESP_OK;
}

static esp_err_t lr20xx_clear_irq(uint32_t clear)
{
    irq &= ~clear;
    return ESP_OK;
}

static esp_err_t lr20xx_write_tx_fifo(const uint8_t *data, size_t len)
{
    assert(len && len <= 255 && fifo_count + len <= sizeof(fifo));
    memcpy(fifo + fifo_count, data, len);
    fifo_count += (unsigned)len;
    advance(4u * (unsigned)(len + 2));       /* 2 MHz SPI */
    return ESP_OK;
}

static esp_err_t lr20xx_get_status(lr20xx_status_t *st)
{
    advance(40);
    *st = (lr20xx_status_t){.stat = 0x44, .irq = irq};
    return ESP_OK;
}

static esp_err_t lr20xx_read(uint16_t op, const void *args, size_t len, uint8_t *out, size_t n)
{
    assert(!args && !len && n == 2);
    advance(40);
    if (op == 0x011b) {
        out[0] = 0x20;  /* RX underrun is unrelated to TX. */
        out[1] = tx_fifo_flags | (fifo_count == 0 ? 1 : 0);
        return ESP_OK;
    }
    assert(op == 0x011d);
    out[0] = (uint8_t)(fifo_count >> 8);
    out[1] = (uint8_t)fifo_count;
    if (stall_refill && keyed && fifo_count && fifo_count <= sizeof(fifo) / 2) {
        stall_refill = false;
        advance(12000);
    }
    return ESP_OK;
}

static esp_err_t lr20xx_write(unsigned op, const uint8_t *args, size_t n)
{
    switch (op) {
    case LR20XX_OP_SET_GFSK_SYNC:
        assert(n == 9 && args[8] == 0x80);
        break;
    case LR20XX_OP_SET_FALLBACK:
        assert(n == 1 && args[0] == 2);
        fallback_xosc = true;
        break;
    case 0x0114:
        assert(!keyed && n == 2 && args[0] == 0 && args[1] == 0x20);
        tx_fifo_flags &= ~args[1];
        break;
    case LR20XX_OP_SET_TX: {
        assert(n == 3 && !keyed && fifo_count && fallback_xosc);
        const uint32_t ticks = ((uint32_t)args[0] << 16) | ((uint32_t)args[1] << 8) | args[2];
        const uint32_t airtime = ls_deviation_airtime(packet_size);
        const uint32_t timeout = (uint32_t)((uint64_t)ticks * 1000000 / 32768u);
        assert(timeout > airtime && timeout < airtime + LS_DEVIATION_PACKET_MARGIN_US + 40);
        advance(48);
        if (last_done && now - last_done > max_gap) max_gap = now - last_done;
        keyed = true;
        keys++;
        packet_sent = 0;
        next_byte = now + ls_deviation_airtime(1);
        watchdog = now + timeout;
        break;
    }
    default:
        assert(false);
    }
    return ESP_OK;
}

#include "lr2021_deviation_packet.inc"

static void prepare(void)
{
    aired_count = keys = empty_fetches = 0;
    now = last_done = max_gap = 0;
    assert(lr_deviation_begin(433920000, -9) == ESP_OK && fallback_xosc && pa_request == -9);
}

int main(void)
{
    static uint8_t data[66000];
    for (unsigned n = 0; n < sizeof(data); n++) data[n] = (uint8_t)(n ^ (n >> 3));
    const int64_t end = 30000000;

    prepare();
    assert(lr_deviation_feed(data, 200, end) == ESP_OK && keys == 0 && fifo_count == 200);
    /* A short voice clip must not break carrier every few syllables. */
    for (unsigned at = 200; at < 58000; at += 200)
        assert(lr_deviation_feed(data + at, 200, end) == ESP_OK);
    assert(keys == 1 && empty_fetches == 0);
    assert(lr_deviation_finish(end) == ESP_OK);
    assert(aired_count == 58000 && memcmp(data, aired, 58000) == 0);
    assert(lr_deviation_end() == ESP_OK && !keyed && !fallback_xosc);

    /* Cross the 16-bit packet boundary in the middle of a FIFO write. */
    prepare();
    for (unsigned at = 0; at < sizeof(data); at += 200)
        assert(lr_deviation_feed(data + at, 200, end) == ESP_OK);
    assert(keys == 2 && empty_fetches == 0 && max_gap < 2500);
    assert(lr_deviation_finish(end) == ESP_OK);
    assert(aired_count == sizeof(data) && memcmp(data, aired, sizeof(data)) == 0);
    assert(lr_deviation_end() == ESP_OK && !keyed && !fallback_xosc && fifo_count == 0);

    prepare();
    assert(lr_deviation_feed(data, 80, end) == ESP_OK && keys == 0);
    assert(lr_deviation_finish(end) == ESP_OK && keys == 1 && packet_size == 80);
    assert(aired_count == 80 && memcmp(data, aired, 80) == 0);
    assert(lr_deviation_end() == ESP_OK && !keyed && !fallback_xosc);

    prepare();
    assert(lr_deviation_feed(data, 400, end) == ESP_OK && keys == 1);
    advance(30000);
    assert(lr_deviation_feed(data + 400, 200, end) == ESP_ERR_TIMEOUT && empty_fetches);
    assert(lr_deviation_end() == ESP_OK && !keyed && !fallback_xosc && fifo_count == 0);

    prepare();
    assert(lr_deviation_feed(data, 400, end) == ESP_OK && keys == 1 && !tx_fifo_flags);
    stall_refill = true;
    assert(lr_deviation_feed(data + 400, 200, end) == ESP_ERR_TIMEOUT);
    assert(!stall_refill && empty_fetches && fifo_count);
    assert(lr_deviation_end() == ESP_OK && !keyed && !fallback_xosc && fifo_count == 0);

    prepare();
    assert(lr_deviation_feed(data, 400, end) == ESP_OK && keys == 1 && !tx_fifo_flags);
    assert(lr_deviation_finish(end) == ESP_OK && aired_count == 400 && empty_fetches);
    assert(lr_deviation_end() == ESP_OK && !keyed && !fallback_xosc);

    prepare();
    assert(lr_deviation_feed(data, 400, end) == ESP_OK && keys == 1 && !tx_fifo_flags);
    const unsigned before_abort = aired_count;
    assert(lr_deviation_end() == ESP_OK);
    advance(400000);
    assert(aired_count == before_abort && !keyed && !fallback_xosc);
    prepare();
    now = end - 500000;
    assert(lr_deviation_feed(data, 400, end) == ESP_OK && keys == 1);
    assert(watchdog < end && packet_size < 6250);
    assert(lr_deviation_end() == ESP_OK && !keyed && !fallback_xosc);
    assert(lr_deviation_begin(433920000, 1) == ESP_ERR_INVALID_ARG && !lr.fsk_active);
    assert(lr_deviation_begin(433920000, 0) == ESP_OK && pa_request == 0);
    assert(lr_deviation_end() == ESP_OK && !keyed && !fallback_xosc);
    assert(removed_routes == 9 && restored_lora == 9);
    return 0;
}
