/* A write by radio B's own CPU (`lrb poke`).

   The host's WriteRegMem32 / WriteRegMemMask32 refuse some registers with
   CmdError (0xF30014, the live I/Q run byte counter, in TX and in standby;
   0xF2A008). The chip's CPU is not behind that check. This loads a 27-word
   Patch RAM image whose entry 1 does one store, *(u32 *)addr = value, from
   the chip itself.

   No ARC compiler was used: the image is hand-assembled from eight 16-bit
   instruction forms, every one of which also occurs in Beal's compiled
   pll.bin.
   Entry ABI as in Beal's programs: r0 = parameter length, r1 = parameters,
   r2 = response {len, buf}.

     lrb poke load            write the image, ActivatePram, hello "POK1"
     lrb poke w ADDR VAL      the chip writes VAL (hex) to ADDR (hex)
     lrb poke r ADDR          ReadRegMem32, for checking */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"

int lrb_chip_load(const uint32_t *w, unsigned n, const uint8_t *hello, size_t hn, const char *magic);
int lrb_reg_read(uint32_t addr, uint32_t *v, unsigned n);

/* entries: 0 install 0x101018, 1 poke 0x101038, 2 hello 0x10101C */
#define LRB_POKE_WORDS 27u
static const uint32_t lrb_poke_image[LRB_POKE_WORDS] = {
    0x600DB002, 0x00000003, 0x00101018, 0x00101038, 0x0010101C, 0x00000000,
    0x7EE0720C, 0xDC50434C, 0xDC4FAB80, 0xDC4BAB81, 0xDC31AB82, 0xDC04AB83,
    0x730CA280, 0x78E07EE0, 0xBB088960, 0x7B858981, 0x8982BB08, 0xBB087B85,
    0x7B858983, 0xB8088904, 0x78858985, 0x8986B808, 0xB8087885, 0x78858987,
    0xDC00A300, 0x720CA280, 0x78E07EE0,
};

static bool s_loaded;

/* Lock held. B in standby afterwards. */
int lrb_poke_load(void)
{
    static const uint8_t HELLO[1] = { 2 };
    const int e = lrb_chip_load(lrb_poke_image, LRB_POKE_WORDS, HELLO, 1, "POK1");
    s_loaded = !e;
    return e;
}

bool lrb_poke_loaded(void) { return s_loaded; }
void lrb_poke_forget(void) { s_loaded = false; }

/* Lock held. A raw frame, so it also goes in TX and RX. */
int lrb_poke_write(uint32_t addr, uint32_t v)
{
    const uint8_t a[9] = { 1, (uint8_t)(addr >> 24), (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr,
                           (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    return lrb_raw_cmd(0x012D, a, sizeof a);
}

int lrb_poke_command(int argc, char **argv)
{
    if (!lrb_ready()) { printf("lrb poke: radio B not ready\n"); return 1; }
    const char *sub = argc > 2 ? argv[2] : "";
    if (!strcmp(sub, "load")) {
        lrb_lock();
        const int e = lrb_poke_load();
        lrb_unlock();
        printf("lrb poke: %s (%d)\n", e ? "load FAILED" : "image in, hello POK1", e);
        return e ? 1 : 0;
    }
    if (!strcmp(sub, "w") && argc > 4) {
        const uint32_t addr = (uint32_t)strtoul(argv[3], NULL, 16), v = (uint32_t)strtoul(argv[4], NULL, 16);
        /* reads only after the write and the IRQ word: some registers (0xF2A008)
           refuse host reads, and a refused read raises CmdError by itself */
        static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
        uint32_t after = 0, q = 0;
        const uint32_t edges = lrb_irq_edges();
        lrb_lock();
        int e = lrb_raw_cmd(0x0116, ALL, 4);
        if (!e) e = lrb_poke_write(addr, v);
        if (!e) e = lrb_raw_irq(&q);
        const int line = lrb_irq_level();
        const int re = e ? e : lrb_reg_read(addr, &after, 1);
        lrb_unlock();
        printf("lrb poke w %06lX: chip wrote %08lX (%d); IRQ word after %08lX, line %d, %lu new edge(s); reads %08lX (%d)%s\n",
               (unsigned long)addr, (unsigned long)v, e, (unsigned long)q, line, (unsigned long)(lrb_irq_edges() - edges),
               (unsigned long)after, re, s_loaded ? "" : " [image not loaded]");
        return e ? 1 : 0;
    }
    if (!strcmp(sub, "ring") && argc > 3) {
        /* N doorbell writes with no clear between them: does each one give an
           edge (a pulse), or does the first latch the line high? */
        static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
        const uint32_t v = (uint32_t)strtoul(argv[3], NULL, 16);
        const int n = argc > 4 ? atoi(argv[4]) : 4;
        int lv[8] = { 0 };
        uint32_t q = 0;
        lrb_lock();
        int e = lrb_raw_cmd(0x0116, ALL, 4);
        const uint32_t edges = lrb_irq_edges();
        for (int i = 0; i < n && !e; i++) {
            e = lrb_poke_write(0xF2A008u, v);
            if (i < 8) lv[i] = lrb_irq_level();
        }
        /* hands off for up to 20 ms: does the line fall by itself? */
        const int64_t t0 = esp_timer_get_time();
        int64_t fell = -1;
        while (esp_timer_get_time() - t0 < 20000)
            if (!lrb_irq_level()) { fell = esp_timer_get_time() - t0; break; }
        const uint32_t got = lrb_irq_edges() - edges;
        const int64_t rose = lrb_irq_last_us() - t0;
        printf("lrb poke ring: line fell by itself %lld us after the last write (-1: not in 20 ms); last edge at %lld us\n",
               (long long)fell, (long long)rose);
        if (!e) e = lrb_raw_irq(&q);
        const int line = lrb_irq_level();
        if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
        const int after = lrb_irq_level();
        lrb_unlock();
        printf("lrb poke ring %08lX x%d: %lu edge(s) (%d)", (unsigned long)v, n, (unsigned long)got, e);
        printf("; line after each:");
        for (int i = 0; i < n && i < 8; i++) printf(" %d", lv[i]);
        printf("; IRQ word %08lX, line %d, after clear %d\n", (unsigned long)q, line, after);
        return e ? 1 : 0;
    }
    if (!strcmp(sub, "r") && argc > 3) {
        const uint32_t addr = (uint32_t)strtoul(argv[3], NULL, 16);
        uint32_t v = 0;
        lrb_lock();
        const int e = lrb_reg_read(addr, &v, 1);
        lrb_unlock();
        printf("lrb poke r %06lX: %08lX (%d)\n", (unsigned long)addr, (unsigned long)v, e);
        return e ? 1 : 0;
    }
    printf("usage: lrb poke load | w ADDR VAL | r ADDR   (hex)\n");
    return 1;
}
