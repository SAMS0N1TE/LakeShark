/* `lrb sweep <lo MHz> <hi MHz> [bins N] [secs S] [avg K] [gain G]`: a receive-only
   spectrum sweep on radio B for the bench controller's waterfall.

   Radio B is set up once as the noise-floor receiver (`lrb rssi`: GFSK, AGC, or
   fixed gain step G 1..13). The filter is code 8 (1538 kHz) for wide spans and
   narrows to about 1.25 bin steps when zoomed in (sweep_filter). Each bin then goes standby, SetRfFrequency (0x0200), continuous
   RX (without the standby by default, see s_fast), a short settle, and K instant RSSI reads, keeping the highest. One line
   per sweep:
       LRBSW <lo kHz> <hi kHz> <bins> <ms> <hex>
   two hex digits per bin, value = (dBm + 160) * 2, clamped to 0..255.
   Nothing here transmits or writes flash. The command returns after S seconds
   (default 3, at most 30), or as soon as anything arrives on the console, so a
   controller can run long sweeps and still change band at once.
   Lines are handed to a small writer task: the console UART is unbuffered at
   115200 and a 128-bin line takes ~25 ms to send, which used to stall the radio. */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_rom_sys.h"
#include "ls_lora_lr20xx.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static float rssi_inst(void)
{
    uint8_t rs[2] = { 0 };
    if (lrb_raw_read(0x020B, rs, 2)) return 0.0f;
    return -(float)((((unsigned)rs[0]) << 1) | (rs[1] & 1u)) / 2.0f;
}

/* PLL lock plus the RSSI filter after SetRx. 250 us was the first guess; set per run with `settle`. */
static unsigned s_settle_us = 120;
/* Retune straight from RX (SetRfFrequency then SetRx). Going through standby first cost
   2.3 ms a bin (the TCXO restarts) for the same spectrum: 177 ms vs 33 ms for 64 bins at
   2.4 GHz, 8-bin means within 1.6 dB. `fast 0` puts the standby back. */
static unsigned s_fast = 1;

/* Two line buffers and a writer task, made on first use and kept. */
#define SW_LINE_MAX (256 * 2 + 64)
static char s_lines[2][SW_LINE_MAX];
static SemaphoreHandle_t s_free[2];
static QueueHandle_t s_q;

static void writer_task(void *arg)
{
    (void)arg;
    for (;;) {
        int i;
        if (xQueueReceive(s_q, &i, portMAX_DELAY) != pdTRUE) continue;
        puts(s_lines[i]);
        fflush(stdout);
        xSemaphoreGive(s_free[i]);
    }
}

static bool writer_ready(void)
{
    if (s_q) return true;
    if (!s_free[0]) s_free[0] = xSemaphoreCreateBinary();
    if (!s_free[1]) s_free[1] = xSemaphoreCreateBinary();
    if (!s_free[0] || !s_free[1]) return false;
    xSemaphoreGive(s_free[0]);
    xSemaphoreGive(s_free[1]);
    QueueHandle_t q = xQueueCreate(2, sizeof(int));
    if (!q) return false;
    s_q = q;
    if (xTaskCreate(writer_task, "lrb_sw_out", 3072, NULL, 4, NULL) != pdPASS) { vQueueDelete(q); s_q = NULL; return false; }
    return true;
}

/* Anything typed (or sent by the bridge) waiting on the console ends the sweep. */
static bool console_waiting(void)
{
    size_t n = 0;
    return uart_get_buffered_data_len(CONFIG_ESP_CONSOLE_UART_NUM, &n) == ESP_OK && n > 0;
}

static bool band_ok(double f) { return (f >= 150.0 && f <= 1100.0) || (f >= 1900.0 && f <= 2550.0); }

/* The receive filter follows the bin step, so a zoomed-in sweep resolves narrow signals
   instead of drawing every carrier 1.5 MHz wide. Wide spans keep the UAT filter (code 8,
   1538 kHz). Returns the filter width in Hz; the caller holds the radio lock. */
#define SW_WIDE_HZ 1538462u
static int sweep_filter(double step_mhz, uint32_t *bw_hz)
{
    const uint32_t want = (uint32_t)(step_mhz * 1e6 * 1.25);
    *bw_hz = SW_WIDE_HZ;
    if (want >= SW_WIDE_HZ) return 0;
    const lr20xx_rx_bw_t b = lr20xx_fsk_rx_bw(want);
    const uint32_t br = b.hz / 2 < 600u ? 600u : b.hz / 2, dev = b.hz / 4;
    const uint8_t mod[9] = { (uint8_t)(br >> 24), (uint8_t)(br >> 16), (uint8_t)(br >> 8), (uint8_t)br, 0, b.index,
                             (uint8_t)(dev >> 16), (uint8_t)(dev >> 8), (uint8_t)dev };
    static const uint8_t RX_CONT[3] = { 0xFF, 0xFF, 0xFF };
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = lrb_raw_cmd(0x0240, mod, 9);
    if (!e) e = lrb_raw_cmd(0x020C, RX_CONT, 3);
    if (!e) *bw_hz = b.hz;
    return e;
}

int lrb_sweep_command(int argc, char **argv)
{
    if (!lrb_ready()) { printf("lrb sweep: radio B %s\n", lrb_status()); return 1; }
    if (lrb_uat_running()) { printf("lrb sweep: radio B is busy with AIR's UAT receiver\n"); return 1; }
    if (argc < 4) { printf("usage: lrb sweep <lo MHz> <hi MHz> [bins 16..256] [secs 1..30] [avg 1..8] [gain 0..13]\n"); return 1; }
    const double lo = atof(argv[2]), hi = atof(argv[3]);
    unsigned bins = 128, secs = 3, avg = 2, gain = 0;
    s_settle_us = 120;
    s_fast = 1;
    for (int i = 4; i + 1 < argc; i += 2) {
        const unsigned v = (unsigned)atoi(argv[i + 1]);
        if (!strcmp(argv[i], "bins")) bins = v;
        else if (!strcmp(argv[i], "secs")) secs = v;
        else if (!strcmp(argv[i], "avg")) avg = v;
        else if (!strcmp(argv[i], "gain")) gain = v;
        else if (!strcmp(argv[i], "fast")) s_fast = v ? 1 : 0;
        else if (!strcmp(argv[i], "settle")) s_settle_us = v < 40 ? 40 : v > 1000 ? 1000 : v;
    }
    if (!(hi > lo) || !band_ok(lo) || !band_ok(hi) || (lo < 1500.0) != (hi < 1500.0) || hi - lo > 200.0) {
        printf("lrb sweep: span must sit inside 150-1100 or 1900-2550 MHz and be at most 200 MHz\n");
        return 1;
    }
    if (bins < 16) bins = 16;
    if (bins > 256) bins = 256;
    if (secs < 1) secs = 1;
    if (secs > 30) secs = 30;
    if (avg < 1) avg = 1;
    if (avg > 8) avg = 8;
    if (gain > 13) gain = 13;

    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = (uint32_t)(lo * 1e6 + 0.5);
    rx.gain_step = (uint8_t)gain;
    int e = lrb_configure(&rx);
    if (e) { printf("lrb sweep: tune failed %d\n", e); return 1; }
    uint32_t rbw = SW_WIDE_HZ;
    lrb_lock();
    e = lrb_uat_rx_begin(false);
    if (!e) e = sweep_filter((hi - lo) / (double)(bins > 1 ? bins - 1 : 1), &rbw);
    lrb_unlock();
    if (e) { (void)lrb_configure(&saved); printf("lrb sweep: receiver failed %d\n", e); return 1; }
    if (rbw < SW_WIDE_HZ) {
        /* A narrow filter takes longer to settle: about four of its time constants. */
        unsigned need = (unsigned)(4000000.0 / (double)rbw);
        if (need > 1000) need = 1000;
        if (need > s_settle_us) s_settle_us = need;
    }
    printf("lrb sweep: rbw %lu Hz, settle %u us\n", (unsigned long)rbw, s_settle_us);

    static const uint8_t CONT[3] = { 0xFF, 0xFF, 0xFF };
    if (!writer_ready()) { (void)lrb_configure(&saved); printf("lrb sweep: no memory\n"); return 1; }
    int cur = 0;
    bool stop = false;
    const double step = (hi - lo) / (double)(bins - 1);
    const int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
    unsigned sweeps = 0;
    while (!e && !stop && esp_timer_get_time() < end) {
        xSemaphoreTake(s_free[cur], portMAX_DELAY);
        char *line = s_lines[cur];
        const int64_t t0 = esp_timer_get_time();
        int n = snprintf(line, 64, "LRBSW %lu %lu %u ", (unsigned long)(lo * 1000 + 0.5), (unsigned long)(hi * 1000 + 0.5), bins);
        char *p = line + n + 6; /* room for the sweep time, written after the bins */
        for (unsigned b = 0; b < bins && !e; b++) {
            const uint32_t hz = (uint32_t)((lo + step * b) * 1e6 + 0.5);
            const uint8_t f[4] = { (uint8_t)(hz >> 24), (uint8_t)(hz >> 16), (uint8_t)(hz >> 8), (uint8_t)hz };
            lrb_lock();
            if (!s_fast) (void)lrb_hal()->standby(lrb_hal()->context);
            e = lrb_raw_cmd(0x0200, f, 4);
            if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
            float best = -200.0f;
            if (!e) {
                esp_rom_delay_us(s_settle_us);
                for (unsigned k = 0; k < avg; k++) {
                    const float r = rssi_inst();
                    if (r != 0.0f && r > best) best = r;
                    if (k + 1 < avg) esp_rom_delay_us(40);
                }
            }
            lrb_unlock();
            int v = (int)((best + 160.0f) * 2.0f + 0.5f);
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            static const char HEX[] = "0123456789abcdef";
            *p++ = HEX[v >> 4];
            *p++ = HEX[v & 15];
            if ((b & 15) == 15) taskYIELD();
            if ((b & 31) == 31 && console_waiting()) { stop = true; break; }
        }
        *p = 0;
        const unsigned ms = (unsigned)((esp_timer_get_time() - t0) / 1000);
        /* Put the time in the 6-byte gap: "%5u " right-aligned, then shift the hex down. */
        char ts[8];
        snprintf(ts, sizeof ts, "%u ", ms > 99999 ? 99999 : ms);
        const size_t tl = strlen(ts);
        memmove(line + n + tl, line + n + 6, (size_t)(p - (line + n + 6)) + 1);
        memcpy(line + n, ts, tl);
        if (!e && !stop) {
            xQueueSend(s_q, &cur, portMAX_DELAY); /* the writer gives the buffer back */
            sweeps++;
            cur ^= 1;
        } else {
            xSemaphoreGive(s_free[cur]);
        }
        if (console_waiting()) stop = true;
        vTaskDelay(1);
    }
    /* Let the writer finish both lines before the done line. */
    xSemaphoreTake(s_free[0], portMAX_DELAY); xSemaphoreGive(s_free[0]);
    xSemaphoreTake(s_free[1], portMAX_DELAY); xSemaphoreGive(s_free[1]);
    lrb_lock();
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    (void)lrb_configure(&saved);
    printf("lrb sweep: done, %u sweeps%s\n", sweeps, e ? " (radio error)" : stop ? " (stopped)" : "");
    return e ? 1 : 0;
}
