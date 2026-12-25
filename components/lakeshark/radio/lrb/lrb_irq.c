/* Radio B's interrupt line (`lrb irq`).

   The dual-LR Nano has a wire from radio B's DIO (CONFIG_LS_LRB_IRQ_DIO, J2
   DIO8 on the Ebyte carrier) to a P4 GPIO (CONFIG_LS_LRB_IRQ). The documented
   path: SetDioFunction(dio, IRQ) and SetDioIrqConfig(dio, mask). The line is
   high while any routed IRQ bit is pending and falls when it is cleared.

   An ISR counts rising edges, stamps the last one and, when a task asked,
   gives it a notification, so a loop can sleep until radio B finishes a frame
   instead of reading its status over SPI.

     lrb irq                  line level, routed mask, edges, last edge
     lrb irq on [mask]        route the mask (default: done/error bits)
     lrb irq off              DIO back to no function
     lrb irq test             CmdError on demand: rise and fall timed */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_pins.h"
#include "sdkconfig.h"

#define OP_SET_DIO_FUNCTION 0x0112
#define OP_SET_DIO_IRQ      0x0115
#define OP_CLEAR_IRQ        0x0116
#define IRQ_FORCE           0xF2A008u   /* the host may not write it: CmdError */
#define IRQ_CMD_ERROR       (1u << 17)
#define IRQ_ERROR           (1u << 16)
#define IRQ_TIMEOUT         (1u << 21)
#define LRB_IRQ_DEFAULT     (LRB_IRQ_RX_DONE | LRB_IRQ_TX_DONE | IRQ_TIMEOUT | IRQ_CMD_ERROR | IRQ_ERROR)

static volatile uint32_t s_edges;
static volatile int64_t s_last_us = -1;
static TaskHandle_t volatile s_waiter;
static uint32_t s_mask;
static bool s_isr, s_routed;

static void IRAM_ATTR on_edge(void *arg)
{
    (void)arg;
    s_edges++;
    s_last_us = esp_timer_get_time();
    TaskHandle_t t = s_waiter;
    if (t) {
        BaseType_t woke = pdFALSE;
        vTaskNotifyGiveFromISR(t, &woke);
        if (woke) portYIELD_FROM_ISR();
    }
}

int lrb_irq_gpio(void) { return CONFIG_LS_LRB_IRQ; }
uint32_t lrb_irq_edges(void) { return s_edges; }
int64_t lrb_irq_last_us(void) { return s_last_us; }
int lrb_irq_level(void) { return CONFIG_LS_LRB_IRQ >= 0 && s_isr ? gpio_get_level(CONFIG_LS_LRB_IRQ) : -1; }
bool lrb_irq_routed(void) { return s_routed; }
void lrb_irq_note_reset(void) { s_routed = false; }
void lrb_irq_notify(struct tskTaskControlBlock *t) { s_waiter = t; }

/* The P4 side: input with a pull-down (the DIO floats until it is routed),
   rising-edge interrupt. */
static int pin_setup(void)
{
    if (s_isr) return 0;
    const int g = CONFIG_LS_LRB_IRQ;
    if (g < 0) return -1;
    if (ls_pin_board_own(g)) { printf("lrb irq: GPIO%d is the board's\n", g); return -1; }
    for (int id = LS_PIN_SPI_SCLK; id <= LS_PIN_LORA_IRQ; id++)
        if (ls_pin((ls_pin_id_t)id) == g) { printf("lrb irq: GPIO%d is a lora.* pin\n", g); return -1; }
    /* g >= 0 here; the & keeps a polled build (CONFIG_LS_LRB_IRQ -1) free of a shift warning. */
    gpio_config_t c = { .pin_bit_mask = 1ULL << (g & 63), .mode = GPIO_MODE_INPUT,
                        .pull_down_en = GPIO_PULLDOWN_ENABLE, .intr_type = GPIO_INTR_POSEDGE };
    esp_err_t e = gpio_config(&c);
    if (e == ESP_OK) {
        e = gpio_install_isr_service(0);
        if (e == ESP_ERR_INVALID_STATE) e = ESP_OK;   /* someone installed it already */
    }
    if (e == ESP_OK) e = gpio_isr_handler_add(g, on_edge, NULL);
    if (e != ESP_OK) { printf("lrb irq: GPIO%d: %s\n", g, esp_err_to_name(e)); return -1; }
    s_isr = true;
    return 0;
}

/* Route `mask` to the DIO (0: function none). Lock held. */
int lrb_irq_route(uint32_t mask)
{
    if (CONFIG_LS_LRB_IRQ < 0) return -1;
    const uint8_t dio = CONFIG_LS_LRB_IRQ_DIO;
    const uint8_t fn[2] = { dio, mask ? 0x10 : 0x00 };
    const uint8_t cfg[5] = { dio, (uint8_t)(mask >> 24), (uint8_t)(mask >> 16), (uint8_t)(mask >> 8), (uint8_t)mask };
    int e = lrb_raw_cmd(OP_SET_DIO_FUNCTION, fn, 2);
    if (!e) e = lrb_raw_cmd(OP_SET_DIO_IRQ, cfg, 5);
    if (!e) { s_mask = mask; s_routed = mask != 0; }
    return e;
}

int lrb_irq_route_default(void) { return s_isr ? lrb_irq_route(LRB_IRQ_DEFAULT) : -1; }

/* At boot, after radio B opened: the pin and the default routing. */
int lrb_irq_init(void)
{
    if (CONFIG_LS_LRB_IRQ < 0 || pin_setup()) return -1;
    lrb_lock();
    const int e = lrb_irq_route(LRB_IRQ_DEFAULT);
    lrb_unlock();
    return e;
}

static int wait_level(int want, int64_t from, int64_t limit_us, int64_t *at)
{
    for (;;) {
        const int64_t now = esp_timer_get_time();
        if (gpio_get_level(CONFIG_LS_LRB_IRQ) == want) { *at = now - from; return 1; }
        if (now - from > limit_us) { *at = -1; return 0; }
    }
}

/* Clear, check low; CmdError on demand (a write to 0xF2A008 is refused), time
   the rise; clear, time the fall. Twice, to show the line follows each time. */
static int cmd_test(void)
{
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    const int g = CONFIG_LS_LRB_IRQ;
    int lv0[2], ok = 1;
    int64_t rise[2], fall[2], isr[2], frame[2];
    uint32_t irq[2] = { 0 }, ed[2];
    lrb_lock();
    int e = lrb_irq_route(s_mask ? s_mask : LRB_IRQ_DEFAULT);
    for (int k = 0; k < 2 && !e; k++) {
        e = lrb_raw_cmd(OP_CLEAR_IRQ, ALL, 4);
        esp_rom_delay_us(50);
        lv0[k] = gpio_get_level(g);
        ed[k] = s_edges;
        const int64_t t0 = esp_timer_get_time();
        if (!e) e = lrb_reg_write(IRQ_FORCE, 0);
        const int64_t t1 = esp_timer_get_time();
        frame[k] = t1 - t0;
        wait_level(1, t0, 5000, &rise[k]);
        if (!e) e = lrb_raw_irq(&irq[k]);
        const int64_t t2 = esp_timer_get_time();
        if (!e) e = lrb_raw_cmd(OP_CLEAR_IRQ, ALL, 4);
        wait_level(0, t2, 5000, &fall[k]);
        /* the ISR's stamp, read once it has surely run */
        isr[k] = s_edges != ed[k] ? s_last_us - t0 : -1;
        ed[k] = s_edges - ed[k];
        ok &= !lv0[k] && rise[k] >= 0 && fall[k] >= 0 && (irq[k] & IRQ_CMD_ERROR);
    }
    lrb_unlock();
    if (e) { printf("lrb irq test: radio B command failed %d\n", e); return 1; }
    printf("lrb irq test: DIO%d -> GPIO%d, mask %08lX\n", CONFIG_LS_LRB_IRQ_DIO, g, (unsigned long)s_mask);
    for (int k = 0; k < 2; k++)
        printf("  %d: before %d; refused write (%lld us frame) -> line high at %lld us, ISR at %lld us (%lu edge%s); "
               "IRQ %08lX; cleared -> low after %lld us\n", k + 1, lv0[k], (long long)frame[k], (long long)rise[k],
               (long long)isr[k], (unsigned long)ed[k], ed[k] == 1 ? "" : "s", (unsigned long)irq[k], (long long)fall[k]);
    printf("  %s\n", ok ? "THE LINE FOLLOWS RADIO B's IRQ" : "the line does not follow (wire on another DIO or GPIO?)");
    return ok ? 0 : 1;
}

int lrb_irq_command(int argc, char **argv)
{
    if (CONFIG_LS_LRB_IRQ < 0) { printf("lrb irq: no interrupt line in this build (CONFIG_LS_LRB_IRQ)\n"); return 1; }
    if (!lrb_ready()) { printf("lrb irq: radio B not ready\n"); return 1; }
    if (pin_setup()) return 1;
    const char *sub = argc > 2 ? argv[2] : "";
    if (!strcmp(sub, "test")) return cmd_test();
    if (!strcmp(sub, "on") || !strcmp(sub, "off")) {
        const uint32_t m = !strcmp(sub, "off") ? 0 : argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : LRB_IRQ_DEFAULT;
        lrb_lock();
        const int e = lrb_irq_route(m);
        lrb_unlock();
        if (e) { printf("lrb irq: route failed %d\n", e); return 1; }
    } else if (*sub) {
        printf("usage: lrb irq [on [mask] | off | test]\n");
        return 1;
    }
    const int64_t last = s_last_us;
    printf("lrb irq: DIO%d -> GPIO%d, line %d, mask %08lX%s; %lu rising edges, last %s",
           CONFIG_LS_LRB_IRQ_DIO, CONFIG_LS_LRB_IRQ, gpio_get_level(CONFIG_LS_LRB_IRQ), (unsigned long)s_mask,
           s_routed ? "" : " (not routed: radio B reset since)", (unsigned long)s_edges, last < 0 ? "never" : "");
    if (last >= 0) printf("%.3f s ago", (double)(esp_timer_get_time() - last) / 1e6);
    printf("\n");
    return 0;
}
