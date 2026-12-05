/* Radio B's interrupt on a wire it already has (`lrb irqpad`).

   Radio B reaches the P4 through SPI, BUSY and reset only: no IRQ wire.
   Beal's register map (memory-map.md) names the LR2021's pad mux,
   0xF26004 + 4i (code 0x10 = IRQ; pads 0-4 are MISO, NSS, SCK, MOSI and
   BUSY), the pad config 0xF02004 + 4i (bit 1 output enable) and the IRQ
   routing, 0xF2A010 (IRQ bits that go to a pad) and 0xF2A014 + 4n (the pad
   for IRQ bit n). The idea: route an IRQ onto pad 0 (MISO) or 4 (BUSY).

   Result (bench 12-03, ROM 1.24): it cannot be done from the host.
   SetDioFunction(IRQ) sets a DIO's mux to 0x10 and cfg bit 1, as the map
   says, and the routing field is 4 bits. But with CmdError (bit 17, raised
   at will by a write to 0xF2A008, which the host may not write) routed to
   pad 0 or 4 under every mux code 0x00-0x1F, MISO stays low outside SPI
   frames and BUSY keeps its own pulses: the SPI slave owns pads 0-4. One
   mux code on pad 0 hangs the chip until a reset. Beal's own chip code
   (selfspi.c) only sets those pads' levels with the pulls.

     lrb irqpad dump               the routing, mux and config registers
     lrb irqpad learn [dio]        what SetDioFunction + SetDioIrqConfig write
     lrb irqpad dio [dio]          the documented path on an unwired DIO
     lrb irqpad cmderr [pad] [v]   CmdError routed to pad 0/4 (value v), pin read
     lrb irqpad sweep [pad]        every mux code on pad 0/4 with CmdError routed
     lrb irqpad try [pad] [code]   RxDone route, forced through 0xF2A008 */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define IRQ_ROUTE  0xF2A010u
#define IRQ_PAD(n) (0xF2A014u + 4u * (n))
#define PAD_CFG(i) (0xF02004u + 4u * (i))
#define PAD_MUX(i) (0xF26004u + 4u * (i))
#define IRQ_FORCE  0xF2A008u   /* untested: earlier tries used a broken write */

/* ReadRegMem32, words big-endian on the wire. Lock held, MISO on SPI. */
int lrb_reg_read(uint32_t addr, uint32_t *v, unsigned n)
{
    while (n) {
        const unsigned k = n > 16 ? 16 : n;
        const uint8_t a[4] = { (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr, (uint8_t)k };
        uint8_t r[64];
        const int e = lrb_raw_read_args(0x0106, a, 4, r, 4 * k, NULL);
        if (e) return e;
        for (unsigned i = 0; i < k; i++)
            v[i] = (uint32_t)r[4 * i] << 24 | (uint32_t)r[4 * i + 1] << 16 | (uint32_t)r[4 * i + 2] << 8 | r[4 * i + 3];
        v += k; addr += 4 * k; n -= k;
    }
    return 0;
}

/* WriteRegMemMask32 (0x0105: address, mask, value; 11 bytes) as a raw frame:
   needs only NSS, SCK, MOSI and BUSY. A 7-byte 0x0105 frame is refused with
   CmdError (IRQ bit 17) and writes nothing. */
int lrb_reg_write(uint32_t addr, uint32_t v)
{
    const uint8_t a[11] = { (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr, 0xFF, 0xFF, 0xFF, 0xFF,
                            (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    return lrb_raw_cmd(0x0105, a, 11);
}

static uint32_t s_force = 1u << 18;

static int p4_pin(unsigned pad)
{
    switch (pad) {
    case 0: return CONFIG_LS_LRB_MISO;
    case 4: return CONFIG_LS_LRB_BUSY;
    default: return -1;
    }
}

static int cmd_dump(void)
{
    uint32_t route, pads[32], cfg[13], mux[13];
    lrb_lock();
    int e = lrb_reg_read(IRQ_ROUTE, &route, 1);
    if (!e) e = lrb_reg_read(IRQ_PAD(0), pads, 32);
    if (!e) e = lrb_reg_read(PAD_CFG(0), cfg, 13);
    if (!e) e = lrb_reg_read(PAD_MUX(0), mux, 13);
    lrb_unlock();
    if (e) { printf("lrb irqpad: read failed %d\n", e); return 1; }
    printf("IRQ route 0x%08lX\nIRQ bit -> pad:", (unsigned long)route);
    for (int n = 0; n < 32; n++) printf("%s%d:%lX", n % 8 ? " " : "\n  ", n, (unsigned long)pads[n]);
    printf("\npad  cfg       mux\n");
    for (int i = 0; i < 13; i++) printf("  %2d %08lX  %08lX\n", i, (unsigned long)cfg[i], (unsigned long)mux[i]);
    return 0;
}

static int cmd_try(unsigned pad, uint32_t code)
{
    const int pin = p4_pin(pad);
    if (pin < 0) { printf("lrb irqpad: pad 0 (MISO) or 4 (BUSY) only, the ones wired to the P4\n"); return 1; }
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    uint32_t route, p18, cfg, mux;
    lrb_lock();
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = lrb_reg_read(IRQ_ROUTE, &route, 1);
    if (!e) e = lrb_reg_read(IRQ_PAD(18), &p18, 1);
    if (!e) e = lrb_reg_read(PAD_CFG(pad), &cfg, 1);
    if (!e) e = lrb_reg_read(PAD_MUX(pad), &mux, 1);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (e) { lrb_unlock(); printf("lrb irqpad: read failed %d\n", e); return 1; }
    printf("lrb irqpad try: pad %u (P4 GPIO%d) cfg %08lX mux %08lX; route %08lX, bit 18 -> %lX\n", pad, pin,
           (unsigned long)cfg, (unsigned long)mux, (unsigned long)route, (unsigned long)p18);
    const int l0 = gpio_get_level(pin);
    e = lrb_reg_write(IRQ_PAD(18), code);
    if (!e) e = lrb_reg_write(IRQ_ROUTE, route | 1u << 18);
    if (!e) e = lrb_reg_write(PAD_CFG(pad), cfg | 2u);
    if (!e) e = lrb_reg_write(PAD_MUX(pad), 0x10);
    esp_rom_delay_us(20);
    const int l1 = gpio_get_level(pin);
    if (!e) e = lrb_reg_write(IRQ_FORCE, s_force);
    esp_rom_delay_us(20);
    const int l2 = gpio_get_level(pin);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    esp_rom_delay_us(20);
    const int l3 = gpio_get_level(pin);
    if (!e) e = lrb_reg_write(IRQ_FORCE, s_force);
    esp_rom_delay_us(20);
    const int l4 = gpio_get_level(pin);
    /* back: mux and config first, so MISO answers again */
    int r = lrb_reg_write(PAD_MUX(pad), mux);
    if (!r) r = lrb_reg_write(PAD_CFG(pad), cfg);
    if (!r) r = lrb_reg_write(IRQ_ROUTE, route);
    if (!r) r = lrb_reg_write(IRQ_PAD(18), p18);
    if (!r) r = lrb_raw_cmd(0x0116, ALL, 4);
    uint32_t chk = 0;
    if (!r) r = lrb_reg_read(PAD_MUX(pad), &chk, 1);
    if (r || chk != mux) {
        printf("lrb irqpad: restore failed (%d, mux reads %08lX): resetting radio B\n", r, (unsigned long)chk);
        (void)lrb_hal()->reset(lrb_hal()->context);
    }
    lrb_unlock();
    if (r || chk != mux) { const lr2021_iq_rx rx = lrb_dev()->rx; (void)lrb_configure(&rx); }
    printf("  writes %s; P4 pin: before %d, IRQ mux on %d, RxDone forced %d, cleared %d, forced again %d\n",
           e ? "FAILED" : "ok", l0, l1, l2, l3, l4);
    printf("  %s\n", (l2 == 1 && l3 == 0 && l4 == 1) ? "the pin follows radio B's IRQ" : "the pin does not follow the IRQ");
    return 0;
}

/* What the documented SetDioIrqConfig (0x0115) writes for `dio` and RxDone,
   whether forcing the bit through 0xF2A008 sets the status, and the pad's
   input level (0xF0203C bit i) while it is forced. */
static int cmd_learn(unsigned dio)
{
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    uint32_t a[2 + 32 + 13 + 13], b[2 + 32 + 13 + 13], q[4] = { 0 }, lv[5] = { 0 }, w = 0;
    const uint8_t fn[2] = { (uint8_t)dio, 0x10 };                      /* SetDioFunction IRQ, no pull */
    const uint8_t fn0[2] = { (uint8_t)dio, 0x00 };
    const uint8_t cfg[5] = { (uint8_t)dio, 0x00, 0x04, 0x00, 0x00 };   /* bit 18 */
    const uint8_t off[5] = { (uint8_t)dio, 0, 0, 0, 0 };
    lrb_lock();
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_reg_read(IRQ_ROUTE, a, 1);
    if (!e) e = lrb_reg_read(IRQ_PAD(0), a + 2, 32);
    if (!e) e = lrb_reg_read(PAD_CFG(0), a + 34, 13);
    if (!e) e = lrb_reg_read(PAD_MUX(0), a + 47, 13);
    /* the write itself: a scratch value into an unused DIO's mux, read back */
    if (!e) e = lrb_reg_write(PAD_MUX(12), 0x5A);
    if (!e) e = lrb_reg_read(PAD_MUX(12), &w, 1);
    if (!e) e = lrb_reg_write(PAD_MUX(12), a[47 + 12]);
    if (!e) e = lrb_raw_cmd(0x0112, fn, 2);
    if (!e) e = lrb_raw_cmd(0x0115, cfg, 5);
    if (!e) e = lrb_reg_read(IRQ_ROUTE, b, 1);
    if (!e) e = lrb_reg_read(IRQ_PAD(0), b + 2, 32);
    if (!e) e = lrb_reg_read(PAD_CFG(0), b + 34, 13);
    if (!e) e = lrb_reg_read(PAD_MUX(0), b + 47, 13);
    if (!e) e = lrb_reg_read(0xF0203C, &lv[0], 1);
    if (!e) e = lrb_reg_write(IRQ_FORCE, 1u << 18);
    if (!e) e = lrb_raw_irq(&q[0]);
    if (!e) e = lrb_reg_read(0xF0203C, &lv[1], 1);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_raw_irq(&q[1]);
    if (!e) e = lrb_reg_read(0xF0203C, &lv[2], 1);
    if (!e) e = lrb_reg_write(IRQ_FORCE, 1u << 19);
    if (!e) e = lrb_raw_irq(&q[2]);
    if (!e) e = lrb_reg_read(0xF0203C, &lv[3], 1);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_raw_irq(&q[3]);
    if (!e) e = lrb_reg_read(0xF0203C, &lv[4], 1);
    (void)lrb_reg_write(IRQ_FORCE, 0);
    (void)lrb_raw_cmd(0x0115, off, 5);
    (void)lrb_raw_cmd(0x0112, fn0, 2);
    (void)lrb_reg_write(PAD_MUX(dio), a[47 + dio]);
    (void)lrb_reg_write(PAD_CFG(dio), a[34 + dio]);
    (void)lrb_raw_cmd(0x0116, ALL, 4);
    lrb_unlock();
    if (e) { printf("lrb irqpad learn: failed %d\n", e); return 1; }
    printf("lrb irqpad learn: register write check: wrote 5A, read %lX\n", (unsigned long)w);
    printf("SetDioFunction(DIO%u, IRQ) + SetDioIrqConfig(DIO%u, RxDone) changed:\n", dio, dio);
    if (a[0] != b[0]) printf("  route 0xF2A010: %08lX -> %08lX\n", (unsigned long)a[0], (unsigned long)b[0]);
    for (int n = 0; n < 32; n++)
        if (a[2 + n] != b[2 + n]) printf("  bit %d pad 0x%06lX: %lX -> %lX\n", n, (unsigned long)IRQ_PAD(n), (unsigned long)a[2 + n], (unsigned long)b[2 + n]);
    for (int i = 0; i < 13; i++) {
        if (a[34 + i] != b[34 + i]) printf("  pad %d cfg: %08lX -> %08lX\n", i, (unsigned long)a[34 + i], (unsigned long)b[34 + i]);
        if (a[47 + i] != b[47 + i]) printf("  pad %d mux: %08lX -> %08lX\n", i, (unsigned long)a[47 + i], (unsigned long)b[47 + i]);
    }
    printf("  pad levels at start %04lX\n", (unsigned long)lv[0]);
    printf("  force 1<<18: IRQ %08lX, levels %04lX; cleared IRQ %08lX, levels %04lX\n",
           (unsigned long)q[0], (unsigned long)lv[1], (unsigned long)q[1], (unsigned long)lv[2]);
    printf("  force 1<<19: IRQ %08lX, levels %04lX; cleared IRQ %08lX, levels %04lX\n",
           (unsigned long)q[2], (unsigned long)lv[3], (unsigned long)q[3], (unsigned long)lv[4]);
    return 0;
}

/* Writes for the window in which MISO or BUSY carries the IRQ: no read, no
   BUSY wait, a pause for the chip to finish. */
static int blind_write(uint32_t addr, uint32_t v)
{
    const uint8_t a[11] = { (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr, 0xFF, 0xFF, 0xFF, 0xFF,
                            (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    const int e = lrb_raw_cmd_blind(0x0105, a, 11);
    esp_rom_delay_us(300);
    return e;
}

static int blind_clear(void)
{
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    const int e = lrb_raw_cmd_blind(0x0116, ALL, 4);
    esp_rom_delay_us(300);
    return e;
}

/* CmdError (IRQ bit 17) is an interrupt software can raise at will: a write to
   0xF2A008 is refused with it. Route bit 17 to `pad` with routing value
   `code`, put the pad's mux on IRQ, raise and clear it twice and read the
   P4's pin each time. */
static int cmd_cmderr(unsigned pad, uint32_t code)
{
    const int pin = p4_pin(pad);
    if (pin < 0) { printf("lrb irqpad: pad 0 (MISO) or 4 (BUSY) only\n"); return 1; }
    uint32_t route, p17, cfg, mux, wid = 0;
    lrb_lock();
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = lrb_reg_read(IRQ_ROUTE, &route, 1);
    if (!e) e = lrb_reg_read(IRQ_PAD(17), &p17, 1);
    if (!e) e = lrb_reg_read(PAD_CFG(pad), &cfg, 1);
    if (!e) e = lrb_reg_read(PAD_MUX(pad), &mux, 1);
    if (!e) e = lrb_reg_write(IRQ_PAD(17), 0xFF);
    if (!e) e = lrb_reg_read(IRQ_PAD(17), &wid, 1);
    if (!e) e = lrb_reg_write(IRQ_PAD(17), code);
    if (!e) e = lrb_reg_write(IRQ_ROUTE, route | 1u << 17);
    if (!e) e = lrb_reg_write(PAD_CFG(pad), cfg | 2u);
    if (!e) e = lrb_raw_cmd(0x0116, (const uint8_t[]){ 0xFF, 0xFF, 0xFF, 0xFF }, 4);
    if (e) { lrb_unlock(); printf("lrb irqpad cmderr: setup failed %d\n", e); return 1; }
    int l[6];
    esp_rom_delay_us(300);
    l[0] = gpio_get_level(pin);
    e = blind_write(PAD_MUX(pad), 0x10);
    l[1] = gpio_get_level(pin);
    if (!e) e = blind_write(IRQ_FORCE, 0);          /* refused: CmdError */
    l[2] = gpio_get_level(pin);
    if (!e) e = blind_clear();
    l[3] = gpio_get_level(pin);
    if (!e) e = blind_write(IRQ_FORCE, 0);
    l[4] = gpio_get_level(pin);
    if (!e) e = blind_clear();
    l[5] = gpio_get_level(pin);
    int r = blind_write(PAD_MUX(pad), mux);
    esp_rom_delay_us(500);
    if (!r) r = lrb_reg_write(PAD_CFG(pad), cfg);
    if (!r) r = lrb_reg_write(IRQ_ROUTE, route);
    if (!r) r = lrb_reg_write(IRQ_PAD(17), p17);
    if (!r) r = lrb_raw_cmd(0x0116, (const uint8_t[]){ 0xFF, 0xFF, 0xFF, 0xFF }, 4);
    uint32_t chk = 0;
    if (!r) r = lrb_reg_read(PAD_MUX(pad), &chk, 1);
    if (r || chk != mux) {
        printf("lrb irqpad: restore failed (%d, mux reads %08lX): resetting radio B\n", r, (unsigned long)chk);
        (void)lrb_hal()->reset(lrb_hal()->context);
    }
    lrb_unlock();
    if (r || chk != mux) { const lr2021_iq_rx rx = lrb_dev()->rx; (void)lrb_configure(&rx); }
    printf("lrb irqpad cmderr: pad %u (P4 GPIO%d) routing value %lu (register holds %lX of FF)\n", pad, pin,
           (unsigned long)code, (unsigned long)wid);
    printf("  P4 pin: SPI mux %d, IRQ mux %d, CmdError raised %d, cleared %d, raised %d, cleared %d (%s)\n",
           l[0], l[1], l[2], l[3], l[4], l[5], e ? "a write FAILED" : "writes ok");
    printf("  %s\n", (l[2] == 1 && l[3] == 0 && l[4] == 1 && l[5] == 0) ? "THE PIN FOLLOWS RADIO B's IRQ"
                                                                        : "the pin does not follow the IRQ");
    return 0;
}

/* The documented path on an unwired DIO: SetDioFunction(IRQ) and
   SetDioIrqConfig(CmdError), the pad's input buffer on, then CmdError raised
   and cleared with the pad level register 0xF0203C read each time. Also
   whether a blind write is processed (bit 17 pending after one). */
static int cmd_dio(unsigned dio)
{
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    const uint8_t fn[2] = { (uint8_t)dio, 0x10 }, fn0[2] = { (uint8_t)dio, 0x00 };
    const uint8_t on[5] = { (uint8_t)dio, 0x00, 0x02, 0x00, 0x00 }, off[5] = { (uint8_t)dio, 0, 0, 0, 0 };
    uint32_t cfg = 0, mux = 0, lv[3] = { 0 }, q[3] = { 0 }, cfg1 = 0, mux1 = 0, pad = 0;
    lrb_lock();
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = lrb_reg_read(PAD_CFG(dio), &cfg, 1);
    if (!e) e = lrb_reg_read(PAD_MUX(dio), &mux, 1);
    if (!e) e = lrb_raw_cmd(0x0112, fn, 2);
    if (!e) e = lrb_raw_cmd(0x0115, on, 5);
    if (!e) e = lrb_reg_read(PAD_CFG(dio), &cfg1, 1);
    if (!e) e = lrb_reg_write(PAD_CFG(dio), cfg1 | 4u);
    if (!e) e = lrb_reg_read(PAD_CFG(dio), &cfg1, 1);
    if (!e) e = lrb_reg_read(PAD_MUX(dio), &mux1, 1);
    if (!e) e = lrb_reg_read(IRQ_PAD(17), &pad, 1);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_reg_read(0xF0203C, &lv[0], 1);
    if (!e) e = lrb_raw_irq(&q[0]);
    (void)lrb_reg_write(IRQ_FORCE, 0);                 /* CmdError */
    if (!e) e = lrb_raw_irq(&q[1]);
    if (!e) e = lrb_reg_read(0xF0203C, &lv[1], 1);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_reg_read(0xF0203C, &lv[2], 1);
    /* a blind frame: is it processed? */
    esp_rom_delay_us(300);
    (void)blind_write(IRQ_FORCE, 0);
    if (!e) e = lrb_raw_irq(&q[2]);
    (void)lrb_raw_cmd(0x0115, off, 5);
    (void)lrb_raw_cmd(0x0112, fn0, 2);
    (void)lrb_reg_write(PAD_MUX(dio), mux);
    (void)lrb_reg_write(PAD_CFG(dio), cfg);
    (void)lrb_raw_cmd(0x0116, ALL, 4);
    lrb_unlock();
    if (e) { printf("lrb irqpad dio: failed %d\n", e); return 1; }
    printf("lrb irqpad dio %u: cfg %lX mux %lX -> IRQ function cfg %lX mux %lX; CmdError routed to %lX\n", dio,
           (unsigned long)cfg, (unsigned long)mux, (unsigned long)cfg1, (unsigned long)mux1, (unsigned long)pad);
    printf("  IRQ %08lX levels %04lX | CmdError: IRQ %08lX levels %04lX | cleared levels %04lX | blind frame: IRQ %08lX\n",
           (unsigned long)q[0], (unsigned long)lv[0], (unsigned long)q[1], (unsigned long)lv[1], (unsigned long)lv[2],
           (unsigned long)q[2]);
    printf("  pad %u level: %s\n", dio, ((lv[1] >> dio) & 1) && !((lv[2] >> dio) & 1) ? "FOLLOWS the IRQ" : "does not follow");
    return 0;
}

/* Every mux code on `pad` with CmdError routed to it: the P4's pin with the
   IRQ clear, raised, and cleared again. A code whose pin tracks the IRQ is
   the interrupt output. */
static int cmd_sweep(unsigned pad)
{
    const int pin = p4_pin(pad);
    if (pin < 0) { printf("lrb irqpad: pad 0 (MISO) or 4 (BUSY) only\n"); return 1; }
    uint32_t route, p17, cfg, mux;
    lrb_lock();
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = lrb_reg_read(IRQ_ROUTE, &route, 1);
    if (!e) e = lrb_reg_read(IRQ_PAD(17), &p17, 1);
    if (!e) e = lrb_reg_read(PAD_CFG(pad), &cfg, 1);
    if (!e) e = lrb_reg_read(PAD_MUX(pad), &mux, 1);
    if (!e) e = lrb_reg_write(IRQ_PAD(17), pad);
    if (!e) e = lrb_reg_write(IRQ_ROUTE, route | 1u << 17);
    if (!e) e = lrb_reg_write(PAD_CFG(pad), cfg | 2u);
    if (!e) e = lrb_raw_cmd(0x0116, (const uint8_t[]){ 0xFF, 0xFF, 0xFF, 0xFF }, 4);
    if (e) { lrb_unlock(); printf("lrb irqpad sweep: setup failed %d\n", e); return 1; }
    esp_rom_delay_us(300);
    uint8_t lv[32][4];
    for (unsigned c = 0; c < 32 && !e; c++) {
        e = blind_write(PAD_MUX(pad), c);
        lv[c][0] = (uint8_t)gpio_get_level(pin);
        if (!e) {   /* the raise, with the pin watched for 60 us after the frame (a BUSY pulse) */
            const uint8_t a[11] = { (uint8_t)(IRQ_FORCE >> 16), (uint8_t)(IRQ_FORCE >> 8), (uint8_t)IRQ_FORCE,
                                    0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0 };
            e = lrb_raw_cmd_blind(0x0105, a, 11);
            int seen = 0;
            const int64_t end = esp_timer_get_time() + 60;
            while (esp_timer_get_time() < end) seen |= gpio_get_level(pin);
            lv[c][3] = (uint8_t)seen;
            esp_rom_delay_us(300);
        }
        lv[c][1] = (uint8_t)gpio_get_level(pin);
        if (!e) e = blind_clear();
        lv[c][2] = (uint8_t)gpio_get_level(pin);
    }
    int r = blind_write(PAD_MUX(pad), mux);
    esp_rom_delay_us(500);
    if (!r) r = lrb_reg_write(PAD_CFG(pad), cfg);
    if (!r) r = lrb_reg_write(IRQ_ROUTE, route);
    if (!r) r = lrb_reg_write(IRQ_PAD(17), p17);
    if (!r) r = lrb_raw_cmd(0x0116, (const uint8_t[]){ 0xFF, 0xFF, 0xFF, 0xFF }, 4);
    uint32_t chk = 0;
    if (!r) r = lrb_reg_read(PAD_MUX(pad), &chk, 1);
    if (r || chk != mux) {
        printf("lrb irqpad: restore failed (%d, mux reads %08lX): resetting radio B\n", r, (unsigned long)chk);
        (void)lrb_hal()->reset(lrb_hal()->context);
    }
    lrb_unlock();
    if (r || chk != mux) { const lr2021_iq_rx rx = lrb_dev()->rx; (void)lrb_configure(&rx); }
    printf("lrb irqpad sweep: pad %u (P4 GPIO%d), CmdError routed to it%s; per mux code: clear/raised/cleared/pulse\n",
           pad, pin, e ? " (a write FAILED)" : "");
    for (unsigned c = 0; c < 32; c++)
        printf("%s%02X:%u%u%u%u%s", c % 8 ? " " : "\n  ", c, lv[c][0], lv[c][1], lv[c][2], lv[c][3],
               (!lv[c][0] && lv[c][1] && !lv[c][2]) ? "*" : (lv[c][0] && !lv[c][1] && lv[c][2]) ? "~" : " ");
    printf("\n  * follows the IRQ, ~ follows it inverted\n");
    return 0;
}

int lrb_irqpad_command(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[2], "sweep")) {
        if (!lrb_ready()) { printf("lrb irqpad: radio B not ready\n"); return 1; }
        return cmd_sweep(argc > 3 ? (unsigned)atoi(argv[3]) : 0);
    }
    if (argc > 2 && !strcmp(argv[2], "dio")) {
        if (!lrb_ready()) { printf("lrb irqpad: radio B not ready\n"); return 1; }
        return cmd_dio(argc > 3 ? (unsigned)atoi(argv[3]) : 7);
    }
    if (argc > 2 && !strcmp(argv[2], "cmderr")) {
        if (!lrb_ready()) { printf("lrb irqpad: radio B not ready\n"); return 1; }
        const unsigned pad = argc > 3 ? (unsigned)atoi(argv[3]) : 0;
        return cmd_cmderr(pad, argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 0) : pad);
    }
    if (argc > 2 && !strcmp(argv[2], "learn")) return cmd_learn(argc > 3 ? (unsigned)atoi(argv[3]) : 7);
    if (!lrb_ready()) { printf("lrb irqpad: radio B not ready\n"); return 1; }
    const char *sub = argc > 2 ? argv[2] : "";
    if (!strcmp(sub, "dump")) return cmd_dump();
    if (!strcmp(sub, "try")) {
        if (argc > 5) s_force = (uint32_t)strtoul(argv[5], NULL, 0);
        return cmd_try(argc > 3 ? (unsigned)atoi(argv[3]) : 0, argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 0) : 0);
    }
    printf("usage: lrb irqpad dump | learn [dio] | dio [dio] | cmderr [pad] [v] | sweep [pad] | try [pad] [code] [force]\n");
    return 1;
}
