/* Radio B's internal test bus on the two pads the P4 can see (`lrb tbus`).

   Undocumented 0x012F (Beal, lr2021-re docs/test-bus.md) puts a 13-bit
   internal bus on the pads: selector in 0xF2F020[15:8], pad i shows bus
   bit i through pad mux 0xA. Unlike the IRQ mux (lrb_irqpad.c) it takes
   over the SPI pads too. Beal's boards could only watch bits 7, 8 and 11
   and found packet-in-progress and latched-flag lines there. This board
   wires bit 0 (MISO -> P4 GPIO4) and bit 4 (BUSY -> GPIO5), so the sweep
   sees bus bits nobody has looked at.

   For each selector: route bit `pad` alone (mask A = B = 1 << pad), B in
   continuous LoRa RX, sample the pin every ~1 us while idle, while A sends
   one packet, after it, and after ClearIrq. Commands go blind (no BUSY
   wait) while a pad is on the bus.

     lrb tbus sweep [pad 0|4] [MHz] [from] [to]   selectors from..to (hex)
     lrb tbus off                                 selector 0xFF: pads back */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/gpio_ll.h"
#include "sdkconfig.h"
#include "ls_lora.h"

bool ls_mesh_radio_hold(bool hold);

static int tbus_set(unsigned sel, unsigned pad)
{
    const unsigned m = 1u << pad;
    const uint8_t a[7] = { (uint8_t)sel, (uint8_t)(m >> 8), (uint8_t)m, (uint8_t)(m >> 8), (uint8_t)m, 0, 0 };
    const int e = lrb_raw_cmd_blind(0x012F, a, sel == 0xFF ? 1 : 7);
    esp_rom_delay_us(400);
    return e;
}

static int blind(uint16_t op, const uint8_t *a, size_t n)
{
    const int e = lrb_raw_cmd_blind(op, a, n);
    esp_rom_delay_us(400);
    return e;
}

typedef struct { uint32_t n, hi, tog; int32_t rise, fall; } win_t;   /* rise/fall: us from the window start, -1 none */

/* Poll the pin until `until` (or until A's send is done when `a_send`). */
static void sample(int pin, int64_t until, bool a_send, win_t *w)
{
    memset(w, 0, sizeof *w);
    w->rise = w->fall = -1;
    const int64_t t0 = esp_timer_get_time();
    int last = gpio_ll_get_level(&GPIO, pin);
    int64_t next_check = t0 + 1000;
    for (;;) {
        const int64_t now = esp_timer_get_time();
        if (now >= until) break;
        if (a_send && now >= next_check) { if (ls_lora_send_done()) break; next_check = now + 1000; }
        const int v = gpio_ll_get_level(&GPIO, pin);
        w->n++; w->hi += (uint32_t)v;
        if (v != last) {
            w->tog++;
            if (v && w->rise < 0) w->rise = (int32_t)(now - t0);
            if (!v) w->fall = (int32_t)(now - t0);
            last = v;
        }
    }
}

static int pct(const win_t *w) { return w->n ? (int)(100.0 * w->hi / w->n + 0.5) : -1; }

/* B as a LoRa receiver (SF7, 62.5 kHz, CR 4/5, sync 0x12), continuous. Lock held, pads on SPI. */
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

typedef struct { win_t idle, pkt, post, clr; int64_t a_us; } row_t;

static int cmd_sweep(unsigned pad, uint32_t hz, unsigned from, unsigned to)
{
    const int pin = pad == 0 ? CONFIG_LS_LRB_MISO : CONFIG_LS_LRB_BUSY;
    if (!lrb_ready()) { printf("lrb tbus: radio B not ready\n"); return 1; }
    row_t *rows = heap_caps_calloc(256, sizeof(row_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rows) { printf("lrb tbus: out of memory\n"); return 1; }
    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = hz; rx.gain_step = 0; rx.path = LR2021_IQ_PATH_AUTO;
    int rc = 1;
    if (lrb_configure(&rx)) { printf("lrb tbus: B configure failed\n"); free(rows); return 1; }
    bool held = ls_mesh_radio_hold(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold(true); }
    if (!held) { ls_mesh_radio_hold(false); printf("lrb tbus: mesh holds radio A\n"); (void)lrb_configure(&saved); free(rows); return 1; }
    ls_lora_cfg_t sa, cfg;
    const ls_lora_cfg_t *cur = ls_lora_cfg();
    if (cur) sa = *cur; else ls_lora_cfg_default(&sa);
    cfg = sa;
    cfg.freq_hz = hz; cfg.sf = 7; cfg.bw_hz = 62500; cfg.cr = 5; cfg.power_dbm = -9; cfg.preamble = 16;
    cfg.sync_word = 0x12; cfg.crc_on = true; cfg.invert_iq = false; cfg.implicit_rx_bytes = 0;
    if (ls_lora_configure(&cfg) != ESP_OK) { printf("lrb tbus: radio A setup failed\n"); goto out_a; }
    lrb_lock();
    if (b_lora_rx(hz)) { lrb_unlock(); printf("lrb tbus: B LoRa RX failed\n"); goto out_a; }
    vTaskDelay(pdMS_TO_TICKS(20));
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    uint8_t p[24];
    const UBaseType_t prio = uxTaskPriorityGet(NULL);
    unsigned done = 0;
    for (unsigned s = from; s <= to && s < 0xFF; s++, done++) {
        row_t *r = &rows[s];
        int e = tbus_set(s, pad);
        if (!e) e = blind(0x0116, ALL, 4);
        if (e) { printf("lrb tbus: selector %02X: write failed %d\n", s, e); break; }
        vTaskPrioritySet(NULL, 18);
        sample(pin, esp_timer_get_time() + 15000, false, &r->idle);
        for (unsigned i = 0; i < sizeof p; i++) p[i] = (uint8_t)(s + i);
        const int64_t ta = esp_timer_get_time();
        if (ls_lora_send(p, sizeof p) == ESP_OK) sample(pin, ta + 400000, true, &r->pkt);
        r->a_us = esp_timer_get_time() - ta;
        sample(pin, esp_timer_get_time() + 30000, false, &r->post);
        (void)blind(0x0116, ALL, 4);
        sample(pin, esp_timer_get_time() + 8000, false, &r->clr);
        vTaskPrioritySet(NULL, prio);
        vTaskDelay(pdMS_TO_TICKS(3));
    }
    (void)tbus_set(0xFF, pad);
    vTaskDelay(pdMS_TO_TICKS(2));
    uint32_t q = 0;
    const int chk = lrb_raw_irq(&q);
    if (chk) {
        printf("lrb tbus: B does not answer after selector FF (%d): reset\n", chk);
        (void)lrb_hal()->reset(lrb_hal()->context);
    }
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    printf("lrb tbus sweep: bus bit %u on pad %u (P4 GPIO%d), B LoRa RX %.3f MHz, A one 24-byte packet per selector\n",
           pad, pad, pin, hz / 1e6);
    printf("  sel  idle%%/tog  pkt%%/tog first-rise  post%%/tog  cleared%%  (static selectors folded)\n");
    unsigned folded = 0;
    for (unsigned s = from; s < from + done; s++) {
        const row_t *r = &rows[s];
        const int i = pct(&r->idle), k = pct(&r->pkt), o = pct(&r->post), c = pct(&r->clr);
        const bool stat = !r->idle.tog && !r->pkt.tog && !r->post.tog && !r->clr.tog && i == k && k == o && o == c;
        if (stat) { folded++; continue; }
        const char *tag = "";
        if (i == 0 && o == 100 && c == 0) tag = "  <- latched, ClearIrq drops it";
        else if (i == 0 && o == 100) tag = "  <- latched";
        else if (i == 0 && k > 0 && o == 0) tag = "  <- high while the packet is on air";
        else if (i == 100 && o == 0 && c == 100) tag = "  <- latched low, ClearIrq raises it";
        printf("  %02X  %3d/%-5lu  %3d/%-5lu %7ld us  %3d/%-5lu  %3d%s\n", s, i, (unsigned long)r->idle.tog, k,
               (unsigned long)r->pkt.tog, (long)r->pkt.rise, o, (unsigned long)r->post.tog, c, tag);
    }
    printf("  %u selectors static (same level throughout), A on air ~%lld ms each\n", folded,
           done ? (long long)(rows[from].a_us / 1000) : 0LL);
    rc = 0;
out_a:
    (void)ls_lora_configure(&sa);
    ls_mesh_radio_hold(false);
    (void)lrb_configure(&saved);
    free(rows);
    return rc;
}

int lrb_tbus_command(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "";
    if (!strcmp(sub, "off")) {
        if (!lrb_ready()) return 1;
        lrb_lock();
        (void)tbus_set(0xFF, 0);
        lrb_unlock();
        printf("lrb tbus: selector FF sent\n");
        return 0;
    }
    if (!strcmp(sub, "sweep")) {
        const unsigned pad = argc > 3 ? (unsigned)atoi(argv[3]) : 0;
        const uint32_t hz = argc > 4 ? (uint32_t)(atof(argv[4]) * 1e6 + 0.5) : 915000000u;
        const unsigned from = argc > 5 ? (unsigned)strtoul(argv[5], NULL, 16) : 0;
        const unsigned to = argc > 6 ? (unsigned)strtoul(argv[6], NULL, 16) : 0xFE;
        if (pad != 0 && pad != 4) { printf("lrb tbus: pad 0 (MISO) or 4 (BUSY)\n"); return 1; }
        if (hz < 902000000u || hz > 928000000u) { printf("lrb tbus: 902-928 MHz\n"); return 1; }
        return cmd_sweep(pad, hz, from > 0xFE ? 0xFE : from, to > 0xFE ? 0xFE : to);
    }
    printf("usage: lrb tbus sweep [pad 0|4] [MHz] [from] [to] | lrb tbus off\n");
    return 1;
}
