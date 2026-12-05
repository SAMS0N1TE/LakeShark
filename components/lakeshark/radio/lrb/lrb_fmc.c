/* A two-way link to a program running on radio B's CPU (`lrb fmc`).

   Beal's chip programs run inside one host command: BUSY stays high, the ROM
   dispatches nothing else, and a program only gets what its call carried
   (his FM player runs under a second with interrupts off). Measured here
   (FMC1, 12-03): with interrupts on, the ROM's SPI interrupt keeps taking
   whole frames into its command receive buffer at 0x806950 while a program
   runs, and acts only on the last one after the program returns. So the
   program can read host frames itself: host -> chip while it runs.

   The FMC3 image (lr2021_fmc_image.h, fmc.c, stock ARC GCC 16.2) plays
   samples into B's synthesizer word from a 4 KB ring it fills from those
   frames, and pulses B's interrupt line for chip -> host. Frames carry a
   multiple of 8 bytes; B copies two words every sample whether a frame is
   pending or not, and can pace samples by a hardware count (tick_addr)
   instead of counted cycles.

     lrb fmc load | done           image in (B reset first) | B reset, receive setup back
     lrb fmc peek ADDR [N]         N words (1..16) read by B's CPU (hex)
     lrb fmc poke ADDR VAL         one word written by B's CPU (hex)
     lrb fmc tick [ADDR] [N] [CYC] N words read twice by B's CPU, CYC counted cycles apart
     lrb fmc find [FROM] [TO]      RAM scan for the command receive buffer
     lrb fmc chan [k N] [ms N]     frames of N int8 samples (N a multiple of 8) into a running program
     lrb fmc pulse [every N] [gap N] [clr ADDR VAL] [ms N]
                                   chip pulses on the interrupt line, edges counted */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lr2021_fmc_image.h"
#include "sdkconfig.h"

int lrb_chip_load(const uint32_t *w, unsigned n, const uint8_t *hello, size_t hn, const char *magic);
void lrb_poke_forget(void);

#define FMC_CTL   0x807F00u
#define FMC_RING  0x804000u
enum { C_WR, C_RD, C_STOP, C_UND, C_SEEN, C_RINGS, C_MAGIC, C_PLAYED, C_FRAMES, C_BAD, C_SUM, C_MAXK,
       C_BELL, C_PE, C_CA, C_CV, C_PG, C_PULSES, C_TA, C_TP, C_LATE, C_LMAX, C_GUARD, C_N };
#define FMC_CPU_HZ   32000000u
#define FMC_LOOP_CYC 57u        /* the loop's own cycles a sample, no frames (1240 counted = 40.54 us) */
#define FMC_BELL     0x80000000u

static bool s_loaded;

/* Lock held. A reset first: the Patch RAM window refuses writes while an
   image is active (a reload over an active image got -4, then B sat with
   BUSY high). */
static int fmc_load(void)
{
    static const uint8_t HELLO[1] = { 2 };
    (void)lrb_hal()->reset(lrb_hal()->context);
    const int e = lrb_chip_load(lr2021_fmc_image, LR2021_FMC_IMAGE_WORDS, HELLO, 1, "FMC3");
    s_loaded = !e;
    lrb_poke_forget();      /* the poke image is gone */
    return e;
}

/* Lock held, released here: reset (clears Patch RAM, ends a stuck program),
   B's receive setup and interrupt routing back. */
static void fmc_done(const lr2021_iq_rx *saved)
{
    (void)lrb_hal()->reset(lrb_hal()->context);
    s_loaded = false;
    lrb_unlock();
    (void)lrb_configure(saved);
    lrb_lock();
    (void)lrb_irq_route_default();
    lrb_unlock();
}

static void be32(uint8_t *b, uint32_t v) { b[0] = v >> 24; b[1] = v >> 16; b[2] = v >> 8; b[3] = v; }

/* Lock held. */
static int peek(uint32_t addr, uint32_t *out, unsigned n)
{
    uint8_t a[6] = { 3 }, r[64];
    be32(a + 1, addr);
    a[5] = (uint8_t)n;
    const int e = lrb_raw_read_args(0x012D, a, sizeof a, r, 4 * n, NULL);
    for (unsigned i = 0; !e && i < n; i++)
        out[i] = r[4 * i] | (uint32_t)r[4 * i + 1] << 8 | (uint32_t)r[4 * i + 2] << 16 | (uint32_t)r[4 * i + 3] << 24;
    return e;
}

/* Lock held: image loaded, control block zeroed, then `set` words. */
static int fmc_setup(const uint32_t *set, unsigned n)
{
    int e = fmc_load();
    for (unsigned i = 0; !e && i < C_N; i++) e = lrb_reg_write(FMC_CTL + 4 * i, i < n ? set[i] : 0);
    return e;
}

/* Lock held. Entry 4 starts; the caller then talks to it blind. */
static int fmc_play(uint32_t n, uint32_t cyc, int32_t step, uint8_t flags)
{
    uint8_t a[14] = { 4 };
    be32(a + 1, n); be32(a + 5, cyc); be32(a + 9, (uint32_t)step);
    a[13] = flags;
    return lrb_raw_cmd(0x012D, a, sizeof a);
}

/* Lock held: BUSY low again (the program returned), up to `limit_us` from t0. */
static int64_t fmc_wait(int64_t t0, int64_t limit_us)
{
    while (esp_timer_get_time() - t0 < limit_us) {
        if (!gpio_get_level(CONFIG_LS_LRB_BUSY)) return esp_timer_get_time() - t0;
        vTaskDelay(1);
    }
    return -1;
}

/* frames 0F EE seq n samples.. seq, paced at the sample rate; afterwards the
   chip's frame count and byte sum against the host's */
static int cmd_chan(unsigned k, unsigned ms)
{
    const unsigned rate = 25000;
    const uint32_t n = (uint32_t)ms * rate / 1000, cyc = FMC_CPU_HZ / rate - FMC_LOOP_CYC;
    const int64_t period = (int64_t)k * 1000000 / rate;
    uint32_t ctl[C_N] = { 0 }, sum = 0, x = 0x12345678u;
    unsigned sent = 0, errs = 0;
    static uint8_t f[260];
    const lr2021_iq_rx saved = lrb_dev()->rx;
    lrb_lock();
    int e = fmc_setup(NULL, 0);
    if (e) { fmc_done(&saved); printf("lrb fmc chan: setup failed %d\n", e); return 1; }
    const int64_t t0 = esp_timer_get_time();
    e = fmc_play(n, cyc, 0, 1 | 2);
    int64_t due = t0 + 2000, last = 0;
    const int64_t stop = t0 + (int64_t)(ms - 100) * 1000;
    while (!e && due < stop) {
        int64_t now;
        while ((now = esp_timer_get_time()) < due)
            if (due - now > 1500) vTaskDelay(1);
        f[0] = 0x0F; f[1] = 0xEE; f[2] = (uint8_t)sent; f[3] = (uint8_t)k;
        for (unsigned j = 0; j < k; j++) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            f[4 + j] = (uint8_t)x;
            sum += (uint32_t)(uint8_t)x << (8 * (j & 3));   /* B sums little-endian words */
        }
        f[4 + k] = (uint8_t)sent;
        if (lrb_raw_frame_blind(f, k + 5)) errs++;
        sent++;
        last = now - t0;
        due += period;
    }
    const int64_t done = fmc_wait(t0, (int64_t)ms * 1000 + 3000000);
    int re = -1;
    if (done >= 0) re = lrb_reg_read(FMC_CTL, ctl, C_N);
    fmc_done(&saved);
    printf("lrb fmc chan: %u samples a frame every %lld us, %u frames sent (%u send errors), last at %lld ms\n",
           k, (long long)period, sent, errs, (long long)(last / 1000));
    if (done < 0) { printf("  BUSY still high 3 s after the run's end (reset since)\n"); return 1; }
    if (re) { printf("  control block read failed %d\n", re); return 1; }
    printf("  chip: %lu frames taken, %lu bad, largest %lu, %lu samples in, %lu played of %lu, underruns %lu, "
           "%.2f us a sample\n", (unsigned long)ctl[C_FRAMES], (unsigned long)ctl[C_BAD], (unsigned long)ctl[C_MAXK],
           (unsigned long)ctl[C_WR], (unsigned long)ctl[C_RD], (unsigned long)ctl[C_PLAYED], (unsigned long)ctl[C_UND],
           (double)done / n);
    const bool all = ctl[C_FRAMES] == sent && ctl[C_SUM] == sum;
    printf("  byte sum: chip %08lX, host %08lX -> %s\n", (unsigned long)ctl[C_SUM], (unsigned long)sum,
           all ? "EVERY FRAME ARRIVED INTACT WHILE THE PROGRAM RAN"
               : ctl[C_FRAMES] ? "some frames arrived (sums differ: lost or cut frames)" : "no frame reached the program");
    return 0;
}

/* The chip writes the bell bits to 0xF2A008 every `every` samples and, `gap`
   samples later, clr_val to clr_addr. One edge per pulse means that write
   lets the line fall: the chip can signal the host while it runs. */
static int cmd_pulse(unsigned every, unsigned gap, uint32_t ca, uint32_t cv, unsigned ms)
{
    const unsigned rate = 25000;
    const uint32_t n = (uint32_t)ms * rate / 1000, cyc = FMC_CPU_HZ / rate - FMC_LOOP_CYC;
    uint32_t set[C_N] = { 0 }, ctl[C_N] = { 0 };
    set[C_BELL] = FMC_BELL; set[C_PE] = every; set[C_PG] = gap; set[C_CA] = ca; set[C_CV] = cv;
    const lr2021_iq_rx saved = lrb_dev()->rx;
    lrb_lock();
    int e = fmc_setup(set, C_N);
    if (!e) e = lrb_irq_route(FMC_BELL);
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (e) { fmc_done(&saved); printf("lrb fmc pulse: setup failed %d\n", e); return 1; }
    vTaskDelay(1);
    const int lv0 = lrb_irq_level();
    const uint32_t e0 = lrb_irq_edges();
    const int64_t t0 = esp_timer_get_time();
    e = fmc_play(n, cyc, 0, 1);
    const int64_t done = e ? -1 : fmc_wait(t0, (int64_t)ms * 1000 + 3000000);
    const uint32_t edges = lrb_irq_edges() - e0;
    const int lv1 = lrb_irq_level();
    int re = -1;
    if (done >= 0) re = lrb_reg_read(FMC_CTL, ctl, C_N);
    fmc_done(&saved);
    printf("lrb fmc pulse: every %u samples, clear %06lX <- %08lX after %u; line before %d, after %d\n",
           every, (unsigned long)ca, (unsigned long)cv, gap, lv0, lv1);
    if (done < 0 || re) { printf("  run failed (%d, %d)\n", e, re); return 1; }
    printf("  chip pulsed %lu times in %lu samples (%lld ms); host saw %lu rising edges -> %s\n",
           (unsigned long)ctl[C_PULSES], (unsigned long)ctl[C_PLAYED], (long long)(done / 1000), (unsigned long)edges,
           ctl[C_PULSES] && edges >= ctl[C_PULSES] * 9 / 10 ? "ONE EDGE PER PULSE: the chip can signal while it runs"
           : edges <= 1 ? "latched (that write does not clear it)" : "some edges");
    return 0;
}

/* Where does the ROM put an incoming command? Each ReadRegMem32 frame
   (01 06 a2 a1 a0 n) is in the chip's receive buffer while it runs, so a block
   whose data contains its own read frame holds that buffer. */
static int cmd_find(uint32_t from, uint32_t to)
{
    unsigned hits = 0, reads = 0;
    int e = 0;
    lrb_lock();
    for (uint32_t a = from; a < to && hits < 8; a += 64) {
        uint32_t w[16];
        e = lrb_reg_read(a, w, 16);
        if (e) { printf("lrb fmc find: read at %06lX failed %d, stopping\n", (unsigned long)a, e); break; }
        reads++;
        uint8_t be[64], le[64];
        for (unsigned i = 0; i < 16; i++)
            for (unsigned b = 0; b < 4; b++) { be[4 * i + b] = (uint8_t)(w[i] >> (24 - 8 * b)); le[4 * i + b] = (uint8_t)(w[i] >> (8 * b)); }
        const uint8_t fr[6] = { 0x01, 0x06, (uint8_t)(a >> 16), (uint8_t)(a >> 8), (uint8_t)a, 16 };
        for (unsigned k = 0; k + 6 <= 64; k++) {
            const bool hb = !memcmp(be + k, fr, 6), hl = !memcmp(le + k, fr, 6);
            if (hb || hl) {
                printf("lrb fmc find: the read frame for %06lX sits at %06lX (%s byte order)\n", (unsigned long)a,
                       (unsigned long)(a + k), hl ? "memory" : "word-swapped");
                hits++;
            }
        }
    }
    lrb_unlock();
    printf("lrb fmc find: %u blocks read from %06lX, %u hit(s)\n", reads, (unsigned long)from, hits);
    return e ? 1 : 0;
}

/* ---- the chip-clocked stream (lrb_fmtx.c `cpu`) -------------------------- */

#define FMC_IRQ_CLEAR 0xF2A00Cu   /* write-1-to-clear, from B's CPU */

int lrb_fmc_stream_load(unsigned every, uint32_t tick_addr, uint32_t tick_per, uint32_t guard)
{
    uint32_t set[C_N] = { 0 };
    set[C_BELL] = FMC_BELL; set[C_PE] = every; set[C_PG] = every > 50 ? 25 : every / 2;
    set[C_CA] = FMC_IRQ_CLEAR; set[C_CV] = FMC_BELL;
    set[C_TA] = tick_addr; set[C_TP] = tick_per; set[C_GUARD] = guard;
    int e = fmc_setup(set, C_N);
    /* B's 32 MHz count (0xF22024) runs only while the timestamp block is on:
       SetTimestampSource slot 0, source 3 turns it on (it stood at 0 after a
       reset until then, 12-03) */
    static const uint8_t TS_ON = 0x03;
    if (!e && tick_addr) e = lrb_raw_cmd(0x0216, &TS_ON, 1);
    return e;
}

int lrb_fmc_stream_play(uint32_t cyc)
{
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    int e = lrb_irq_route(FMC_BELL);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = fmc_play(0, cyc, 0, 1 | 2 | 4);
    return e;
}

int lrb_fmc_stream_frame(const int16_t *v, unsigned k, uint8_t seq)
{
    static uint8_t f[5 + 2 * 124];
    if (k > 124 || (k & 3)) return -1;
    f[0] = 0x0F; f[1] = 0xEE; f[2] = seq; f[3] = (uint8_t)(2 * k);
    for (unsigned i = 0; i < k; i++) { f[4 + 2 * i] = (uint8_t)v[i]; f[5 + 2 * i] = (uint8_t)((uint16_t)v[i] >> 8); }
    f[4 + 2 * k] = seq;
    return lrb_raw_frame_blind(f, 5 + 2 * k);
}

int lrb_fmc_stream_end(uint8_t seq, lrb_fmc_stats_t *st)
{
    uint8_t f[5] = { 0x0F, 0xEE, seq, 0, seq };
    int e = lrb_raw_frame_blind(f, sizeof f);
    if (fmc_wait(esp_timer_get_time(), 500000) < 0) return e ? e : -10;
    uint32_t c[C_N];
    if (!e) e = lrb_reg_read(FMC_CTL, c, C_N);
    if (!e && st) {
        st->played = c[C_PLAYED]; st->frames = c[C_FRAMES]; st->bad = c[C_BAD]; st->maxk = c[C_MAXK];
        st->underruns = c[C_UND]; st->pulses = c[C_PULSES]; st->bytes = c[C_WR];
        st->late = c[C_LATE]; st->late_max = c[C_LMAX];
        st->no_tick = c[C_STOP] == 0x5449434Bu;   /* B found the count stopped and counted cycles */
    }
    return e;
}

/* Entry 5: n words at addr read twice by B's CPU, `cyc` counted cycles
   apart. A register that moved by about cyc (plus the loop's own cycles)
   counts B's 32 MHz clock: a sample clock for a program that has no timer. */
static int cmd_tick(uint32_t addr, unsigned n, uint32_t cyc, int ts)
{
    uint8_t a[10] = { 5 }, r[2][32];
    be32(a + 1, addr);
    a[5] = (uint8_t)n;
    be32(a + 6, cyc);
    lrb_lock();
    int e = s_loaded ? 0 : fmc_load();
    if (!e && ts >= 0) {   /* SetTimestampSource first (slot << 4 | source) */
        const uint8_t b = (uint8_t)ts;
        e = lrb_raw_cmd(0x0216, &b, 1);
    }
    uint32_t c[2] = { 0 };
    const int64_t t0 = esp_timer_get_time();
    if (!e) e = lrb_raw_read_args(0x012D, a, sizeof a, r[0], 8 * n, &c[0]);
    if (!e) vTaskDelay(pdMS_TO_TICKS(20));
    const int64_t t1 = esp_timer_get_time();
    if (!e) e = lrb_raw_read_args(0x012D, a, sizeof a, r[1], 8 * n, &c[1]);
    lrb_unlock();
    if (e) { printf("lrb fmc tick: failed %d\n", e); return 1; }
#define W(b, o) ((uint32_t)(b)[o] | (uint32_t)(b)[(o) + 1] << 8 | (uint32_t)(b)[(o) + 2] << 16 | (uint32_t)(b)[(o) + 3] << 24)
    for (unsigned i = 0; i < n; i++) {
        const uint32_t v0 = W(r[0], 4 * i), v1 = W(r[0], 4 * (n + i)), w0 = W(r[1], 4 * i);
        printf("lrb fmc tick %06lX: %08lX -> %08lX, moved %ld over %lu counted cycles (x%.4f); "
               "next call %08lX, %ld later (%.1f per us of host time)\n",
               (unsigned long)(addr + 4 * i), (unsigned long)v0, (unsigned long)v1, (long)(v1 - v0),
               (unsigned long)cyc, cyc ? (double)(int32_t)(v1 - v0) / cyc : 0.0, (unsigned long)w0,
               (long)(w0 - v0), (double)(int32_t)(w0 - v0) / (double)(t1 - t0));
    }
#undef W
    printf("lrb fmc tick: GetTimestamp cycles before the two calls %lu, %lu\n", (unsigned long)c[0], (unsigned long)c[1]);
    return 0;
}

void lrb_fmc_stream_done(const lr2021_iq_rx *saved) { fmc_done(saved); }

static unsigned opt(int argc, char **argv, const char *name, unsigned def)
{
    for (int i = 3; i + 1 < argc; i++)
        if (!strcmp(argv[i], name)) return (unsigned)strtoul(argv[i + 1], NULL, 0);
    return def;
}

int lrb_fmc_command(int argc, char **argv)
{
    if (!lrb_ready()) { printf("lrb fmc: radio B not ready\n"); return 1; }
    const char *sub = argc > 2 ? argv[2] : "";
    if (!strcmp(sub, "load")) {
        lrb_lock();
        const int e = fmc_load();
        lrb_unlock();
        printf("lrb fmc: %s (%d)\n", e ? "load FAILED" : "image in, hello FMC3", e);
        return e ? 1 : 0;
    }
    if (!strcmp(sub, "done")) {
        const lr2021_iq_rx saved = lrb_dev()->rx;
        lrb_lock();
        fmc_done(&saved);
        printf("lrb fmc: B reset, receive setup back\n");
        return 0;
    }
    if ((!strcmp(sub, "peek") || !strcmp(sub, "poke")) && argc > 3) {
        const uint32_t addr = (uint32_t)strtoul(argv[3], NULL, 16);
        const bool w = sub[1] == 'o';
        const unsigned n = !w && argc > 4 ? (unsigned)atoi(argv[4]) : 1;
        if (!n || n > 16 || (w && argc < 5)) { printf("lrb fmc peek ADDR [1..16] | poke ADDR VAL\n"); return 1; }
        uint32_t v[16];
        lrb_lock();
        int e = s_loaded ? 0 : fmc_load();
        if (!e && w) {
            uint8_t a[9] = { 1 };
            be32(a + 1, addr); be32(a + 5, (uint32_t)strtoul(argv[4], NULL, 16));
            e = lrb_raw_cmd(0x012D, a, sizeof a);
            uint32_t q = 0;
            if (!e) e = lrb_raw_irq(&q);
            if (!e) printf("lrb fmc poke %06lX: done; IRQ word %08lX, line %d\n", (unsigned long)addr, (unsigned long)q,
                           lrb_irq_level());
        } else if (!e) e = peek(addr, v, n);
        lrb_unlock();
        if (e) { printf("lrb fmc %s: failed %d\n", sub, e); return 1; }
        if (!w) {
            printf("lrb fmc peek %06lX:", (unsigned long)addr);
            for (unsigned i = 0; i < n; i++) printf(" %08lX", (unsigned long)v[i]);
            printf("\n");
        }
        return 0;
    }
    if (!strcmp(sub, "chan")) {
        const unsigned k = opt(argc, argv, "k", 64), ms = opt(argc, argv, "ms", 800);
        if (!k || k > 248 || (k & 7) || ms < 200 || ms > 900) {
            printf("lrb fmc chan: k 8..248 in steps of 8, ms 200..900\n");
            return 1;
        }
        return cmd_chan(k, ms);
    }
    if (!strcmp(sub, "pulse")) {
        uint32_t ca = 0, cv = 0;
        for (int i = 3; i + 2 < argc; i++)
            if (!strcmp(argv[i], "clr")) { ca = (uint32_t)strtoul(argv[i + 1], NULL, 16); cv = (uint32_t)strtoul(argv[i + 2], NULL, 16); }
        const unsigned every = opt(argc, argv, "every", 250), gap = opt(argc, argv, "gap", 25), ms = opt(argc, argv, "ms", 500);
        if (!every || gap >= every || ms < 100 || ms > 900) { printf("lrb fmc pulse: gap < every, ms 100..900\n"); return 1; }
        return cmd_pulse(every, gap, ca, cv, ms);
    }
    if (!strcmp(sub, "tick")) {
        const uint32_t addr = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 16) : 0xF22078u;
        const unsigned n = argc > 4 ? (unsigned)atoi(argv[4]) : 1;
        const uint32_t cyc = argc > 5 ? (uint32_t)strtoul(argv[5], NULL, 0) : 32000u;
        const int ts = argc > 6 ? (int)strtol(argv[6], NULL, 16) : -1;
        if (!n || n > 4) { printf("lrb fmc tick [ADDR] [1..4] [CYC] [timestamp source byte, hex]\n"); return 1; }
        return cmd_tick(addr & ~3u, n, cyc, ts);
    }
    if (!strcmp(sub, "find")) {
        const uint32_t from = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 16) : 0x800000u;
        const uint32_t to = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 16) : 0x808000u;
        return cmd_find(from & ~63u, to);
    }
    printf("usage: lrb fmc load | done | peek ADDR [N] | poke ADDR VAL | find [FROM TO] | chan [k N] [ms N]\n"
           "       lrb fmc pulse [every N] [gap N] [clr ADDR VAL] [ms N] | tick [ADDR] [N] [CYC]\n");
    return 1;
}
