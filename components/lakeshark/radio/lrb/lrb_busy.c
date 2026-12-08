/* Radio B's BUSY line, watched as an interrupt (`lrb busy`).

   Radio B has no IRQ wire to the P4, only SPI, BUSY and reset. The LR2021's
   ROM main loop drops BUSY right before it sleeps, "only after it has done
   work" (Beal, lr2021-cpu.md). If a radio event (preamble, header, RxDone,
   TxDone, a timeout) wakes that loop the same way an SPI command does, BUSY
   pulses on every event, and BUSY is radio B's interrupt line.

   Result (bench 12-03): it does not. BUSY pulses 9-15 us for SPI frames
   only (two per read); preamble, header and RxDone give no edge at all.
   `miso` routes RxDone to the MISO pad instead; that does not work either
   (lrb_irqpad.c has why).

     lrb busy rx [MHz] [n] [miso]  B in continuous LoRa RX (SF7 62.5 kHz), A sends n
                             packets; every BUSY edge timed against A's
                             transmissions. Nothing talks to B over SPI
                             while the edges are recorded.
     lrb busy watch [secs]   record BUSY edges with B left as it is (a chip
                             program running, say) and list them */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/gpio_ll.h"
#include "sdkconfig.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"

bool ls_mesh_radio_hold(bool hold);

typedef struct { int64_t us; uint32_t cyc; uint32_t lvl; } edge_t;
#define CAP 8192u
static edge_t *s_e;
static volatile unsigned s_n;
static int s_pin = CONFIG_LS_LRB_BUSY;
int lrb_reg_read(uint32_t addr, uint32_t *v, unsigned n);
int lrb_reg_write(uint32_t addr, uint32_t v);

static void IRAM_ATTR busy_isr(void *arg)
{
    (void)arg;
    const uint32_t c = esp_cpu_get_cycle_count();
    const unsigned i = s_n;
    if (i < CAP) {
        s_e[i].cyc = c;
        s_e[i].us = esp_timer_get_time();
        s_e[i].lvl = gpio_ll_get_level(&GPIO, s_pin);
        s_n = i + 1;
    }
}

static int arm(void)
{
    if (!s_e) s_e = heap_caps_malloc(CAP * sizeof(edge_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_e) return -1;
    s_n = 0;
    const esp_err_t e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return -2;
    gpio_set_intr_type(s_pin, GPIO_INTR_ANYEDGE);
    if (gpio_isr_handler_add(s_pin, busy_isr, NULL) != ESP_OK) return -3;
    gpio_intr_enable(s_pin);
    return 0;
}

static void disarm(void)
{
    gpio_intr_disable(s_pin);
    gpio_isr_handler_remove(s_pin);
    gpio_set_intr_type(s_pin, GPIO_INTR_DISABLE);
    s_pin = CONFIG_LS_LRB_BUSY;
}

/* Rising edges with the time BUSY stayed high (to the next edge), from cycle counts. */
static double cyc_us(uint32_t a, uint32_t b) { return (double)(uint32_t)(b - a) / (CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ); }

static void list(int64_t t0, unsigned from, unsigned to, unsigned max)
{
    unsigned shown = 0;
    for (unsigned i = from; i < to && shown < max; i++) {
        if (!s_e[i].lvl && i + 1 < to && s_e[i + 1].lvl) continue;   /* a falling edge read late: skip */
        const double w = i + 1 < to ? cyc_us(s_e[i].cyc, s_e[i + 1].cyc) : -1;
        printf("    %10.3f ms  %s  %8.1f us\n", (s_e[i].us - t0) / 1000.0, s_e[i].lvl ? "high" : "low ", w);
        shown++;
    }
}

/* B as a LoRa receiver, raw frames (as lrb_chip_rpt.c). Lock held. */
static int b_lora_rx(uint32_t hz)
{
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF }, CONT[3] = { 0xFF, 0xFF, 0xFF };
    const uint8_t type = 0, mod[2] = { (7 << 4) | 3, 0x10 }, pkt[4] = { 0, 16, 255, 0x02 }, sync = 0x12;
    const uint8_t f[4] = { (uint8_t)(hz >> 24), (uint8_t)(hz >> 16), (uint8_t)(hz >> 8), (uint8_t)hz };
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = lrb_raw_cmd(0x0207, &type, 1);
    if (!e) e = lrb_raw_cmd(0x0200, f, 4);
    if (!e) e = lrb_raw_cmd(0x0220, mod, 2);
    if (!e) e = lrb_raw_cmd(0x0221, pkt, 4);
    if (!e) e = lrb_raw_cmd(0x0223, &sync, 1);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
    if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
    return e;
}

static bool hold_a(void)
{
    bool held = ls_mesh_radio_hold(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold(true); }
    if (!held) ls_mesh_radio_hold(false);
    return held;
}

static int cmd_rx(uint32_t hz, unsigned n, bool miso)
{
    if (!lrb_ready()) { printf("lrb busy: radio B not ready\n"); return 1; }
    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = hz; rx.gain_step = 0; rx.path = LR2021_IQ_PATH_AUTO;
    if (lrb_configure(&rx)) { printf("lrb busy: B configure failed\n"); return 1; }
    if (!hold_a()) { printf("lrb busy: mesh holds radio A\n"); (void)lrb_configure(&saved); return 1; }
    ls_lora_cfg_t sa, cfg;
    const ls_lora_cfg_t *cur = ls_lora_cfg();
    if (cur) sa = *cur; else ls_lora_cfg_default(&sa);
    cfg = sa;
    cfg.freq_hz = hz; cfg.sf = 7; cfg.bw_hz = 62500; cfg.cr = 5; cfg.power_dbm = -9; cfg.preamble = 16;
    cfg.sync_word = 0x12; cfg.crc_on = true; cfg.invert_iq = false; cfg.implicit_rx_bytes = 0;
    int rc = 1;
    int64_t *ta = calloc(2 * n + 2, sizeof(int64_t));
    if (!ta || ls_lora_configure(&cfg) != ESP_OK) { printf("lrb busy: radio A setup failed\n"); goto out_a; }
    lrb_lock();
    if (b_lora_rx(hz)) { lrb_unlock(); printf("lrb busy: B LoRa RX setup failed\n"); goto out_a; }
    vTaskDelay(pdMS_TO_TICKS(50));
    /* MISO as the interrupt: RxDone (bit 18) routed to pad 0, pad 0's mux to IRQ (0x10) */
    uint32_t route = 0, p18 = 0, mux0 = 2;
    if (miso) {
        int r = lrb_reg_read(0xF2A010, &route, 1);
        if (!r) r = lrb_reg_read(0xF2A05C, &p18, 1);
        if (!r) r = lrb_reg_read(0xF26004, &mux0, 1);
        if (!r) r = lrb_reg_write(0xF2A05C, 0);
        if (!r) r = lrb_reg_write(0xF2A010, route | 1u << 18);
        if (!r) r = lrb_reg_write(0xF26004, 0x10);
        if (r) { lrb_unlock(); printf("lrb busy: IRQ routing failed %d\n", r); goto out_b; }
        s_pin = CONFIG_LS_LRB_MISO;
    }
    if (arm()) { lrb_unlock(); printf("lrb busy: GPIO interrupt setup failed\n"); goto out_b; }
    const int64_t t0 = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(500));      /* quiet: B in RX, nothing on the air, no SPI */
    const unsigned quiet = s_n;
    static uint8_t p[64];
    for (unsigned k = 0; k < n; k++) {
        for (unsigned i = 0; i < sizeof p; i++) p[i] = (uint8_t)(k * 31 + i);
        ta[2 * k] = esp_timer_get_time();
        if (ls_lora_send(p, 20 + 4 * k % 40) != ESP_OK) { printf("  A send refused\n"); break; }
        const int64_t end = ta[2 * k] + 600000;
        while (!ls_lora_send_done() && esp_timer_get_time() < end) esp_rom_delay_us(50);
        ta[2 * k + 1] = esp_timer_get_time();
        vTaskDelay(pdMS_TO_TICKS(150));
        if (miso) { static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF }; (void)lrb_raw_cmd(0x0116, ALL, 4); }   /* line low again */
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    const unsigned total = s_n;
    disarm();
    if (miso) {   /* MISO back on SPI before anything is read */
        (void)lrb_reg_write(0xF26004, mux0);
        (void)lrb_reg_write(0xF2A010, route);
        (void)lrb_reg_write(0xF2A05C, p18);
        uint32_t chk = 0;
        if (lrb_reg_read(0xF26004, &chk, 1) || chk != mux0) {
            printf("lrb busy: MISO restore failed (mux reads %08lX): resetting radio B\n", (unsigned long)chk);
            (void)lrb_hal()->reset(lrb_hal()->context);
        }
    }
    uint32_t q = 0;
    uint8_t len[2] = { 0 };
    (void)lrb_raw_irq(&q);
    (void)lrb_raw_read(0x0212, len, 2);
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    printf("lrb busy rx: B in LoRa RX on %.4f MHz, A sent %u packets at -9 dBm; %u %s edges (%u in the first 500 ms with nothing on the air)\n",
           hz / 1e6, n, total, miso ? "MISO (RxDone routed to it)" : "BUSY", quiet);
    printf("  B afterwards: IRQ 0x%08lX, last packet %u bytes (read over SPI after the recording)\n", (unsigned long)q,
           (unsigned)(len[0] << 8 | len[1]));
    unsigned i = quiet;
    for (unsigned k = 0; k < n; k++) {
        const int64_t a0 = ta[2 * k], a1 = ta[2 * k + 1], next = k + 1 < n ? ta[2 * k + 2] : INT64_MAX;
        unsigned from = i;
        while (i < total && s_e[i].us < next) i++;
        printf("  packet %u: A on air %.3f..%.3f ms, %u edges until the next:\n", k, (a0 - t0) / 1000.0, (a1 - t0) / 1000.0, i - from);
        list(t0, from, i, 12);
    }
    rc = 0;
out_b:
    lrb_lock();
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
out_a:
    (void)ls_lora_configure(&sa);
    ls_mesh_radio_hold(false);
    (void)lrb_configure(&saved);
    free(ta);
    return rc;
}

static int cmd_watch(float secs)
{
    if (arm()) { printf("lrb busy: GPIO interrupt setup failed\n"); return 1; }
    const int64_t t0 = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS((uint32_t)(secs * 1000)));
    const unsigned total = s_n;
    disarm();
    printf("lrb busy watch: %u BUSY edges in %.1f s\n", total, secs);
    list(t0, 0, total, 60);
    return 0;
}

int lrb_busy_command(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "";
    if (!strcmp(sub, "rx")) {
        const uint32_t hz = argc > 3 ? (uint32_t)(atof(argv[3]) * 1e6 + 0.5) : 915000000u;
        const unsigned n = argc > 4 ? (unsigned)atoi(argv[4]) : 5;
        if (hz < 902000000u || hz > 928000000u) { printf("lrb busy rx: 902-928 MHz\n"); return 1; }
        const bool miso = argc > 5 && !strcmp(argv[5], "miso");
        return cmd_rx(hz, n < 1 ? 1 : n > 40 ? 40 : n, miso);
    }
    if (!strcmp(sub, "watch")) return cmd_watch(argc > 3 ? (float)atof(argv[3]) : 5.0f);
    if (!strcmp(sub, "poke")) {             /* the logger itself: 5 GetIrqStatus frames must show as pulses */
        if (!lrb_ready() || arm()) { printf("lrb busy poke: not ready\n"); return 1; }
        const int64_t t0 = esp_timer_get_time();
        for (int k = 0; k < 5; k++) {
            uint32_t q;
            lrb_lock(); (void)lrb_raw_irq(&q); lrb_unlock();
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        const unsigned total = s_n;
        disarm();
        printf("lrb busy poke: 5 SPI reads, %u BUSY edges\n", total);
        list(t0, 0, total, 20);
        return 0;
    }
    printf("usage: lrb busy rx [MHz] [n] | lrb busy watch [secs]\n");
    return 1;
}
