/* I/Q transmit on radio B past the ROM's 32767-sample run (`lrb iqtx`).

   ROM 1.24 command 0x0293 (selector 0) after an OOK setup sends signed
   I8,Q8 pairs from the TX FIFO at a set rate (lr2021_iq_tx.c). As used so
   far a run is bounded twice: the OOK packet length (16 bits, 2 bytes a
   pair) and the 0x0293 count (16 bits). This probes what ends a run, with
   both as parameters, so A can see how long B really stays on the air.

   B sends a staircase of tones, -3/-1/+1/+3 kHz from its centre for 20 ms
   each (an 80 ms cycle, whole cycles per step, so the phase runs on), fed
   for as long as asked. A captures 10 kHz under B through the FM
   discriminator and prints the tone it heard in each 10 ms, so a stall,
   a repeat or a cut shows on the timeline.

   The run counter (bench 12-03): 0xF30014 = bytes the run will still take
   from the host. It drops on our FIFO writes made after SetTx, not with the
   air (bytes left on air = 0xF30014 + FIFO level - level at SetTx). No RAM
   word counts the run. It is read-only hardware: the host's write gets
   CmdError and the chip's own CPU (`kop p`, lrb_poke.c) changes nothing.
   Neither do 0xF3001C bits 0-7, a zero length with the enable bit, F30838
   bits 18+, or SetTxTestMode 1/2/3 in place of SetTx (the engine then takes
   one byte and stops). A run is capped at 65535 bytes.

     ... [pre ADDR VAL] [tm M]  a write after 0x0293; SetTxTestMode(M) for SetTx

     lrb iqtx probe [MHz] [secs] [len L] [n N] [fmt F] [rate R]
        [ram | scan BASE WORDS]   snapshots at 0.5/1.5/2.5 s, steady counters listed
        [kick ADDR VAL MS] [kop 4] rewrite a register (0xF30xxx or RAM) during the run */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"
#include "lr_wf_session.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

bool ls_mesh_radio_hold_bg(bool hold);
void *lrb_fmdemod_new(int off_hz);
size_t lrb_fmdemod_feed(void *d, const int16_t *iq, size_t pairs, float *hz, float *pwr);

#define OUT_RATE   25000
#define OFF_HZ     10000
#define BIN        250            /* 10 ms of A's 25 kHz output */
#define STEP_MS    20
#define TX_FIFO    1024u
#define PREFILL    896u
#define REFILL_AT  768u
#define RADIUS     48.0

typedef struct {
    void *dm;
    float *hz, *pw;
    unsigned cap;
    atomic_uint n;
    atomic_bool armed;
    float fr[400], fp[400];
} cap_t;

static void cap_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    cap_t *c = ctx;
    if (!data) return;
    const int16_t *iq = (const int16_t *)data;
    size_t pairs = bytes / 4;
    while (pairs) {
        const size_t take = pairs > 375 ? 375 : pairs;
        const size_t m = lrb_fmdemod_feed(c->dm, iq, take, c->fr, c->fp);
        iq += 2 * take; pairs -= take;
        if (!atomic_load(&c->armed)) continue;
        unsigned n = atomic_load(&c->n);
        for (size_t i = 0; i < m && n < c->cap; i++, n++) { c->hz[n] = c->fr[i]; c->pw[n] = c->fp[i]; }
        atomic_store(&c->n, n);
    }
}

/* One 80 ms cycle of the staircase at `rate` pairs/s. */
static int8_t *make_cycle(uint32_t rate, size_t *pairs)
{
    const size_t per = (size_t)rate * STEP_MS / 1000, n = 4 * per;
    int8_t *b = heap_caps_malloc(2 * n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) return NULL;
    static const int f[4] = { -3000, -1000, 1000, 3000 };
    double ph = 0;
    for (size_t i = 0; i < n; i++) {
        b[2 * i] = (int8_t)lrint(RADIUS * cos(ph));
        b[2 * i + 1] = (int8_t)lrint(RADIUS * sin(ph));
        ph += 2 * M_PI * f[i / per] / rate;
        if (ph > M_PI) ph -= 2 * M_PI;
        if (ph < -M_PI) ph += 2 * M_PI;
    }
    *pairs = n;
    return b;
}

/* Register windows the 0x0293 setup programs (the lr2021-sdr tx-discovery notes:
   F30800, F30838 = 2N bytes for selector 0, F30904), watched during the run
   for anything that counts. */
#define W_SNAPS 14
#define W_WORDS 32
static uint32_t s_wbase = 0xF30800u;
static uint32_t w_addr(unsigned i) { return i < 16 ? s_wbase + 4 * i : s_wbase + 0x100u + 4 * (i - 16); }
static uint32_t s_pre_addr, s_pre_val;   /* one write after 0x0293, before SetTx (0 = none) */

typedef struct {
    int setup_err, err;
    uint64_t queued, total;
    unsigned refills, min_level, writes;
    uint32_t irq;
    uint8_t flags;
    int64_t t_done, t_flag, t_fed, t_end;   /* us from SetTx; -1 = never */
    uint8_t flag_first;
    unsigned snaps, kicks;
    uint32_t kick_irq, kick_rb;             /* IRQ after the first kick, the register read back */
    unsigned restarts;                      /* chain: runs started after the first */
    int64_t rs_late[32], rs_cmd[32];        /* TX_DONE seen after the expected end; SetTx took */
    int64_t w_t[W_SNAPS];
    uint32_t w_v[W_SNAPS][W_WORDS];
} bres_t;

static unsigned s_watch;          /* ms between register snapshots, 0 = off */
static uint32_t s_kick_addr;      /* rewrite this register with s_kick_val ... */
static uint32_t s_kick_val;
static unsigned s_kick_ms;        /* ... every this many ms (0 = off) */
static uint16_t s_kick_op = 0x0105; /* `kop 4`: WriteRegMem32 0x0104 instead of the masked 0x0105 */
static uint8_t s_fallback = 1;     /* SetRxTxFallbackMode after a run: 1 STBY_RC, 2 STBY_XOSC, 3 FS */
static bool s_chain, s_reissue;    /* chain runs back to back; re-send 0x0293 before each */
static uint8_t s_testmode;         /* `tm M`: SetTxTestMode(M) instead of SetTx */

static int put(const lr2021_iq_hal *h, uint16_t op, const uint8_t *a, size_t n) { return h->write(h->context, op, a, n); }

/* `ram`: three snapshots of B's 32 KB RAM, 1 s apart from 0.5 s into the run,
   to find a word that counts the run's pairs (a counter the ROM keeps in RAM
   can be rewritten mid-run; F30800-F309FF holds none). */
int lrb_reg_read(uint32_t addr, uint32_t *v, unsigned n);
int lrb_poke_write(uint32_t addr, uint32_t v);
bool lrb_poke_loaded(void);
void lrb_poke_forget(void);
#define RS_N     3
#define RS_BASE  0x800000u
#define RS_WORDS 8192u
static uint32_t s_rs_base = RS_BASE;   /* `scan BASE WORDS` for other blocks */
static unsigned s_rs_words = RS_WORDS;
static bool s_ram;
static uint32_t *s_rs;              /* RS_N x RS_WORDS, PSRAM */
static int64_t s_rs_t[RS_N];
static unsigned s_rs_n;
static int64_t s_rs_us;             /* one snapshot's read time */

static void ram_report(uint32_t rate)
{
    if (s_rs_n < RS_N) { printf("lrb iqtx ram: only %u snapshots\n", s_rs_n); return; }
    const double dt1 = (s_rs_t[1] - s_rs_t[0]) / 1e6, dt2 = (s_rs_t[2] - s_rs_t[1]) / 1e6;
    printf("lrb iqtx ram: snapshots at %.3f / %.3f / %.3f s (%lld us each); words changing steadily (per s; run rate %lu pairs/s):\n",
           s_rs_t[0] / 1e6, s_rs_t[1] / 1e6, s_rs_t[2] / 1e6, (long long)s_rs_us, (unsigned long)rate);
    unsigned shown = 0, changed = 0;
    for (unsigned i = 0; i < s_rs_words; i++) {
        const uint32_t a = s_rs[i], b = s_rs[s_rs_words + i], c = s_rs[2 * s_rs_words + i];
        if (a == b && b == c) continue;
        changed++;
        if (s_rs_base != RS_BASE && changed <= 40)
            printf("  (moved) %06lX: %08lX %08lX %08lX\n", (unsigned long)(s_rs_base + 4 * i), (unsigned long)a,
                   (unsigned long)b, (unsigned long)c);
        /* whole word and each 16-bit half, as signed steps */
        const int64_t w1 = (int32_t)(b - a), w2 = (int32_t)(c - b);
        const int32_t l1 = (int16_t)((b & 0xFFFF) - (a & 0xFFFF)), l2 = (int16_t)((c & 0xFFFF) - (b & 0xFFFF));
        const double r1 = w1 / dt1, r2 = w2 / dt2, h1 = l1 / dt1, h2 = l2 / dt2;
        const bool steady = w1 && w2 && (w1 > 0) == (w2 > 0) && fabs(r1 - r2) < 0.1 * fabs(r1) + 2;
        const bool steady16 = l1 && l2 && (l1 > 0) == (l2 > 0) && fabs(h1 - h2) < 0.1 * fabs(h1) + 2;
        if ((steady || steady16) && shown < 60) {
            printf("  %06lX: %08lX %08lX %08lX  %+.0f/s%s\n", (unsigned long)(s_rs_base + 4 * i), (unsigned long)a,
                   (unsigned long)b, (unsigned long)c, steady ? (r1 + r2) / 2 : (h1 + h2) / 2, steady ? "" : " (low 16)");
            shown++;
        }
    }
    printf("  %u words changed between snapshots, %u steady\n", changed, shown);
}

/* B: OOK setup, 0x0293 with (n, rate), packet length len in format fmt, then
   SetTx and feed `secs` of the staircase. Returns with B in standby. */
static void b_run(uint32_t hz, uint32_t rate, float secs, unsigned len, unsigned nsamp, unsigned fmt,
                  const int8_t *cyc, size_t cyc_pairs, bres_t *r)
{
    const lr2021_iq_hal *h = lrb_hal();
    void *c = h->context;
    memset(r, 0, sizeof(*r));
    r->t_done = r->t_flag = r->t_fed = -1;
    r->min_level = TX_FIFO;
    r->total = (uint64_t)(secs * rate) * 2;
    const size_t cyc_bytes = 2 * cyc_pairs;
    const uint8_t type = 0x0A, freq[4] = { (uint8_t)(hz >> 24), (uint8_t)(hz >> 16), (uint8_t)(hz >> 8), (uint8_t)hz };
    const uint8_t mod[7] = { (uint8_t)(rate >> 24), (uint8_t)(rate >> 16), (uint8_t)(rate >> 8), (uint8_t)rate, 0, 226, 0 };
    const uint8_t pkt[6] = { 0, 32, (uint8_t)(fmt & 3), (uint8_t)(len >> 8), (uint8_t)len, 0 };
    const uint8_t sync[5] = { 0 };
    const uint8_t pa[3] = { 0x00, 0x12, 16 }, power[2] = { (uint8_t)(int8_t)-18, 4 }, fallback = s_fallback;
    const uint8_t cmd[7] = { (uint8_t)(nsamp >> 8), (uint8_t)nsamp, (uint8_t)(rate >> 24), (uint8_t)(rate >> 16),
                             (uint8_t)(rate >> 8), (uint8_t)rate, 0 };
    int e = h->standby(c);
    if (!e) e = put(h, 0x0111, NULL, 0);
    if (!e) e = put(h, 0x0207, &type, 1);
    if (!e) e = put(h, 0x0200, freq, 4);
    if (!e) e = put(h, 0x0281, mod, 7);
    if (!e) e = put(h, 0x0282, pkt, 6);
    if (!e) e = put(h, 0x0284, sync, 5);
    if (!e) e = put(h, 0x0202, pa, 3);
    if (!e) e = put(h, 0x0203, power, 2);
    if (!e) e = put(h, 0x0206, &fallback, 1);
    if (!e) e = h->write32(c, 0xF3002C, 0x804000);
    if (!e) e = h->write32(c, 0xF30034, 0x3FC);
    if (!e) e = put(h, 0x0293, cmd, 7);
    if (!e && s_pre_addr) e = h->write32(c, s_pre_addr, s_pre_val);
    r->setup_err = e;
    if (e) { (void)h->standby(c); return; }
    bool fast = h->fast(c, true) == 0;
    const uint8_t clear[2] = { 0x3F, 0x3F }, all[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    e = put(h, 0x011F, NULL, 0);
    if (!e) e = put(h, 0x0116, all, 4);
    if (!e) e = put(h, 0x0114, clear, 2);
    /* prefill */
    size_t pos = 0;
    while (!e && r->queued < PREFILL && r->queued < r->total) {
        size_t k = cyc_bytes - pos; if (k > PREFILL - r->queued) k = PREFILL - (size_t)r->queued;
        e = h->write_fifo(c, (const uint8_t *)cyc + pos, k);
        r->queued += k; pos = (pos + k) % cyc_bytes; r->writes++;
    }
    /* long timeout: the run should end on its own, or on our standby */
    const uint32_t ticks = (uint32_t)((uint64_t)(secs + 2.0f) * 32000u);
    const uint8_t to[3] = { (uint8_t)(ticks >> 16), (uint8_t)(ticks >> 8), (uint8_t)ticks };
    const int64_t t0 = esp_timer_get_time();
    if (!e) e = s_testmode ? put(h, 0x020E, &s_testmode, 1) : put(h, 0x020D, to, 3);
    const UBaseType_t prio = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, 18);
    const int64_t stop_at = t0 + (int64_t)(secs * 1e6f) + 400000;
    int64_t next_snap = 0, next_kick = (int64_t)s_kick_ms * 1000;
    const int64_t run_us = (int64_t)nsamp * 1000000 / rate;
    int64_t run_start = 0;
    while (!e && esp_timer_get_time() < stop_at) {
        const int64_t now = esp_timer_get_time() - t0;
        uint8_t lv[2] = { 0 }, fl[2] = { 0 }, iq4[4] = { 0 };
        /* chain: from 2 ms before the run should end, watch only TX_DONE, then key again at once */
        if (s_chain && nsamp && now >= run_start + run_us - 2000) {
            const int64_t give_up = esp_timer_get_time() + 6000;
            uint32_t irq = 0;
            while (!e && !(irq & LRB_IRQ_TX_DONE) && esp_timer_get_time() < give_up) {
                e = h->read(c, 0x0117, iq4, 4);
                irq = ((uint32_t)iq4[0] << 24) | ((uint32_t)iq4[1] << 16) | ((uint32_t)iq4[2] << 8) | iq4[3];
            }
            const int64_t seen = esp_timer_get_time() - t0;
            r->irq |= irq;
            if (e || !(irq & LRB_IRQ_TX_DONE)) break;
            if (r->queued >= r->total) { r->t_done = seen; break; }
            e = put(h, 0x0116, all, 4);
            if (!e && s_reissue) e = put(h, 0x0293, cmd, 7);
            if (!e) e = put(h, 0x020D, to, 3);
            const int64_t go = esp_timer_get_time() - t0;
            if (r->restarts < 32) { r->rs_late[r->restarts] = seen - (run_start + run_us); r->rs_cmd[r->restarts] = go - seen; }
            r->restarts++;
            run_start = go;
            continue;
        }
        if (s_ram && s_rs && s_rs_n < RS_N && now >= 500000 + (int64_t)s_rs_n * 1000000) {
            s_rs_t[s_rs_n] = now;
            e = lrb_reg_read(s_rs_base, s_rs + (size_t)s_rs_n * s_rs_words, s_rs_words);
            s_rs_us = esp_timer_get_time() - t0 - now;
            s_rs_n++;
        }
        if (s_watch && r->snaps < W_SNAPS && now >= next_snap) {
            r->w_t[r->snaps] = now;
            for (unsigned i = 0; i < W_WORDS && !e; i++) e = h->read32(c, w_addr(i), &r->w_v[r->snaps][i]);
            r->snaps++;
            next_snap = now + (int64_t)s_watch * 1000;
        }
        if (s_kick_ms && now >= next_kick && r->queued < r->total) {
            if (s_kick_op == 0x012D) e = lrb_poke_write(s_kick_addr, s_kick_val);   /* the chip's own CPU */
            else if (s_kick_op == 0x0104) {   /* WriteRegMem32: address, value (no mask) */
                const uint8_t a[7] = { (uint8_t)(s_kick_addr >> 16), (uint8_t)(s_kick_addr >> 8), (uint8_t)s_kick_addr,
                                       (uint8_t)(s_kick_val >> 24), (uint8_t)(s_kick_val >> 16), (uint8_t)(s_kick_val >> 8),
                                       (uint8_t)s_kick_val };
                e = put(h, 0x0104, a, 7);
            } else e = h->write32(c, s_kick_addr, s_kick_val);
            if (!e && r->kicks == 0) {   /* the first kick: did the chip take it? */
                uint8_t q4[4] = { 0 };
                e = h->read(c, 0x0117, q4, 4);
                r->kick_irq = ((uint32_t)q4[0] << 24) | ((uint32_t)q4[1] << 16) | ((uint32_t)q4[2] << 8) | q4[3];
                if (!e) (void)lrb_reg_read(s_kick_addr, &r->kick_rb, 1);
            }
            r->kicks++;
            next_kick = now + (int64_t)s_kick_ms * 1000;
        }
        if (r->queued < r->total) {
            e = h->read(c, 0x011D, lv, 2);
            const unsigned fill = ((unsigned)lv[0] << 8) | lv[1];
            if (!e && fill < r->min_level) r->min_level = fill;
            if (!e && fill <= REFILL_AT) {
                size_t want = (PREFILL - fill) & ~1u;
                if (want > r->total - r->queued) want = (size_t)(r->total - r->queued);
                while (!e && want) {
                    size_t k = cyc_bytes - pos; if (k > want) k = want; if (k > 1020) k = 1020;
                    e = h->write_fifo(c, (const uint8_t *)cyc + pos, k);
                    r->queued += k; want -= k; pos = (pos + k) % cyc_bytes; r->writes++;
                }
                r->refills++;
            }
            if (r->queued >= r->total && r->t_fed < 0) r->t_fed = now;
        }
        if (!e) e = h->read(c, 0x011B, fl, 2);
        if (!e && fl[1] && r->t_flag < 0) { r->t_flag = now; r->flag_first = fl[1]; }
        r->flags |= fl[1];
        if (!e) e = h->read(c, 0x0117, iq4, 4);
        if (!e) {
            const uint32_t irq = ((uint32_t)iq4[0] << 24) | ((uint32_t)iq4[1] << 16) | ((uint32_t)iq4[2] << 8) | iq4[3];
            r->irq |= irq;
            if ((irq & LRB_IRQ_TX_DONE) && r->t_done < 0) { r->t_done = now; break; }
        }
        vTaskDelay(1);
    }
    r->t_end = esp_timer_get_time() - t0;
    vTaskPrioritySet(NULL, prio);
    r->err = e;
    (void)h->standby(c);
    if (fast) (void)h->fast(c, false);
}

/* A's timeline: one character per 10 ms bin. '0'..'3' = the step heard,
   '-' = no signal, '~' = signal but not on a step, 'c' = B's bare centre. */
static void timeline(const float *hz, const float *pw, unsigned n, float *dc_out)
{
    const unsigned bins = n / BIN;
    if (!bins) return;
    float pmax = 0;
    for (unsigned i = 0; i < n; i++) if (pw[i] > pmax) pmax = pw[i];
    /* dc: the median offset of steady, strong bins from their nearest step */
    float best_dc = 0; int best_hits = -1;
    for (int dcx = -1500; dcx <= 1500; dcx += 25) {
        int hits = 0;
        for (unsigned b = 0; b < bins; b++) {
            float m = 0, p = 0;
            for (unsigned i = 0; i < BIN; i++) { m += hz[b * BIN + i]; p += pw[b * BIN + i]; }
            m /= BIN; p /= BIN;
            if (p < pmax * 0.05f) continue;
            const float x = m - (float)dcx;
            const float k = roundf((x + 3000.0f) / 2000.0f);
            if (k >= 0 && k <= 3 && fabsf(x - (-3000.0f + 2000.0f * k)) < 150.0f) hits++;
        }
        if (hits > best_hits) { best_hits = hits; best_dc = (float)dcx; }
    }
    *dc_out = best_dc;
    /* gaps: runs of samples under 5% of peak power between the first and last strong sample */
    {
        int fs = -1, ls = -1;
        for (unsigned i = 0; i < n; i++) if (pw[i] >= pmax * 0.05f) { if (fs < 0) fs = (int)i; ls = (int)i; }
        int gaps = 0, in = -1;
        printf("lrb iqtx: power gaps inside the transmission (start s / length us):");
        for (int i = fs; fs >= 0 && i <= ls; i++) {
            const bool low = pw[i] < pmax * 0.05f;
            if (low && in < 0) in = i;
            if (!low && in >= 0) {
                if (gaps < 24) printf(" %.4f/%d", (in - fs) / (double)OUT_RATE, (i - in) * 40);
                gaps++; in = -1;
            }
        }
        printf("%s (%d)\n", gaps ? "" : " none", gaps);
    }
    char line[101];
    unsigned li = 0;
    int first = -1, last = -1, on = 0, steps = 0, centre = 0, odd = 0;
    char prev = 0;
    int run = 0, longest = 0, runs_ok = 0, runs_bad = 0;
    for (unsigned b = 0; b < bins; b++) {
        float m = 0, p = 0, v = 0;
        for (unsigned i = 0; i < BIN; i++) { m += hz[b * BIN + i]; p += pw[b * BIN + i]; }
        m /= BIN; p /= BIN;
        for (unsigned i = 0; i < BIN; i++) { const float d = hz[b * BIN + i] - m; v += d * d; }
        v = sqrtf(v / BIN);
        char ch = '-';
        if (p >= pmax * 0.05f) {
            const float x = m - best_dc;
            const float k = roundf((x + 3000.0f) / 2000.0f);
            if (k >= 0 && k <= 3 && fabsf(x - (-3000.0f + 2000.0f * k)) < 250.0f && v < 400.0f) ch = (char)('0' + (int)k);
            else if (fabsf(x) < 250.0f && v < 400.0f) ch = 'c';
            else ch = '~';
        }
        if (ch >= '0' && ch <= '3') { if (first < 0) first = (int)b; last = (int)b; on++; }
        if (ch == 'c') centre++;
        if (ch == '~') odd++;
        if (ch == prev) run++;
        else {
            if (prev >= '0' && prev <= '3') {
                if (run > longest) longest = run;
                if (run == 2) runs_ok++; else if (run > 3) runs_bad++;
            }
            if (prev >= '0' && prev <= '3' && ch >= '0' && ch <= '3') {
                if (ch == prev + 1 || (prev == '3' && ch == '0')) steps++;
            }
            prev = ch; run = 1;
        }
        line[li++] = ch;
        if (li == 100 || b + 1 == bins) { line[li] = 0; printf("  %5.2f %s\n", (b + 1 - li) * 0.01, line); li = 0; }
    }
    printf("lrb iqtx: A heard the staircase from %.2f to %.2f s (%d bins of 10 ms on a step), %d in-order step changes, "
           "%d runs of 20 ms, %d runs over 30 ms (longest %d0 ms), %d bins at B's bare centre, %d other, B %+.0f Hz from nominal\n",
           first < 0 ? 0.0 : first * 0.01, last < 0 ? 0.0 : (last + 1) * 0.01, on, steps, runs_ok, runs_bad, longest,
           centre, odd, (double)best_dc);
}

static int cmd_probe(uint32_t hz, float secs, unsigned len, unsigned nsamp, unsigned fmt, uint32_t rate, bool len_set, bool n_set)
{
    if (secs < 0.2f) secs = 0.2f;
    if (secs > 20) secs = 20;
    const uint64_t pairs_total = (uint64_t)(secs * rate);
    if (!n_set) nsamp = pairs_total > 32767 ? 32767 : (unsigned)pairs_total;
    if (!len_set) len = 2 * nsamp > 65535 ? 65535 : 2 * nsamp;
    size_t cyc_pairs = 0;
    int8_t *cyc = make_cycle(rate, &cyc_pairs);
    cap_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* 2.4 KB in PSRAM, not static: +3 KB of internal RAM breaks A's capture DMA */
    bres_t *rp = heap_caps_calloc(1, sizeof(bres_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int rc = 1;
    if (!cyc || !c || !rp) { printf("lrb iqtx: out of memory\n"); goto done; }
    c->cap = (unsigned)((secs + 1.5f) * OUT_RATE);
    c->hz = heap_caps_malloc(c->cap * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c->pw = heap_caps_malloc(c->cap * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c->dm = lrb_fmdemod_new(OFF_HZ);
    if (!c->hz || !c->pw || !c->dm) { printf("lrb iqtx: out of memory\n"); goto done; }
    printf("lrb iqtx: B %.4f MHz, %lu pairs/s, %.2f s fed (%llu pairs), OOK length %u (format %u), 0x0293 count %u\n",
           hz / 1e6, (unsigned long)rate, (double)secs, (unsigned long long)pairs_total, len, fmt, nsamp);
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb iqtx: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    if (lr_wf_start_consumer(hz - OFF_HZ, cap_consume, c) != ESP_OK) printf("lrb iqtx: radio A capture did not start\n");
    else {
        vTaskDelay(pdMS_TO_TICKS(300));
        atomic_store(&c->armed, true);
        vTaskDelay(pdMS_TO_TICKS(200));
        const lr2021_iq_rx saved = lrb_dev()->rx;
        lrb_lock();
        b_run(hz, rate, secs, len, nsamp, fmt, cyc, cyc_pairs, rp);
        const lr2021_iq_hal *h = lrb_hal();
        (void)h->reset(h->context);
        lrb_poke_forget();   /* the reset clears Patch RAM */
        lrb_unlock();
        (void)lrb_configure(&saved);
        vTaskDelay(pdMS_TO_TICKS(300));
        atomic_store(&c->armed, false);
        lr_wf_stats st;
        lr_wf_stop_if_stats(cap_consume, c, &st);
        printf("lrb iqtx: B setup %d, run %d; queued %llu of %llu bytes in %u writes (%u refills, FIFO low %u); "
               "TX_DONE %s%.3f s; first FIFO flag 0x%02X at %.3f s (all 0x%02X); fed by %.3f s; stopped %.3f s; irq 0x%08lX\n",
               rp->setup_err, rp->err, (unsigned long long)rp->queued, (unsigned long long)rp->total, rp->writes, rp->refills,
               rp->min_level, rp->t_done < 0 ? "never, " : "at ", rp->t_done < 0 ? 0.0 : rp->t_done / 1e6,
               rp->flag_first, rp->t_flag < 0 ? 0.0 : rp->t_flag / 1e6, rp->flags, rp->t_fed < 0 ? 0.0 : rp->t_fed / 1e6,
               rp->t_end / 1e6, (unsigned long)rp->irq);
        if (s_chain) {
            printf("lrb iqtx: chain (fallback %u%s): %u restarts; TX_DONE seen +us after the expected end / SetTx took us:", s_fallback,
                   s_reissue ? ", 0x0293 re-sent" : "", rp->restarts);
            for (unsigned i = 0; i < rp->restarts && i < 32; i++) printf(" %lld/%lld", (long long)rp->rs_late[i], (long long)rp->rs_cmd[i]);
            printf("\n");
        }
        if (s_kick_ms) printf("lrb iqtx: wrote 0x%06lX = 0x%08lX %u times (op 0x%04X); after the first: IRQ 0x%08lX, reads 0x%08lX\n",
                              (unsigned long)s_kick_addr, (unsigned long)s_kick_val, rp->kicks, s_kick_op,
                              (unsigned long)rp->kick_irq, (unsigned long)rp->kick_rb);
        if (s_ram) ram_report(rate);
        for (unsigned i = 0; i < W_WORDS && rp->snaps; i++) {
            bool moved = false;
            for (unsigned s = 1; s < rp->snaps; s++) moved |= rp->w_v[s][i] != rp->w_v[0][i];
            printf("  %06lX%s", (unsigned long)w_addr(i), moved ? " *" : "  ");
            for (unsigned s = 0; s < rp->snaps; s++) printf(" %08lX", (unsigned long)rp->w_v[s][i]);
            printf("\n");
        }
        if (rp->snaps) {
            printf("  at ms   ");
            for (unsigned s = 0; s < rp->snaps; s++) printf(" %8lld", (long long)(rp->w_t[s] / 1000));
            printf("\n");
        }
        printf("lrb iqtx: A captured %.2f s (from 0.20 s before SetTx)\n", atomic_load(&c->n) / (double)OUT_RATE);
        float dc = 0;
        timeline(c->hz, c->pw, atomic_load(&c->n), &dc);
        rc = 0;
    }
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
done:
    if (c) { free(c->hz); free(c->pw); free(c->dm); free(c); }
    free(rp);
    free(cyc);
    return rc;
}

int lrb_iqtx_command(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[2], "probe")) {
        printf("lrb iqtx probe [MHz] [secs] [len L] [n N] [fmt F] [rate R]\n");
        return 1;
    }
    uint32_t hz = 915010000u, rate = 38400;
    float secs = 2.0f;
    unsigned len = 0, n = 0, fmt = 0;
    bool len_set = false, n_set = false;
    int pos = 0;
    s_watch = 0; s_kick_ms = 0; s_pre_addr = 0; s_wbase = 0xF30800u;
    s_chain = s_reissue = false; s_fallback = 1; s_testmode = 0;
    s_ram = false; s_rs_n = 0; s_rs_base = RS_BASE; s_rs_words = RS_WORDS; s_kick_op = 0x0105;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "watch") && i + 1 < argc) s_watch = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "chain")) s_chain = true;
        else if (!strcmp(argv[i], "reissue")) s_reissue = true;
        else if (!strcmp(argv[i], "fb") && i + 1 < argc) s_fallback = (uint8_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "tm") && i + 1 < argc) s_testmode = (uint8_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "win") && i + 1 < argc) s_wbase = (uint32_t)strtoul(argv[++i], NULL, 16) & ~3u;
        else if (!strcmp(argv[i], "pre") && i + 2 < argc) {
            s_pre_addr = (uint32_t)strtoul(argv[++i], NULL, 16);
            s_pre_val = (uint32_t)strtoul(argv[++i], NULL, 16);
            if ((s_pre_addr & 0xFFF000u) != 0xF30000u) { printf("lrb iqtx: pre only inside 0xF30xxx\n"); return 1; }
        }
        else if (!strcmp(argv[i], "kick") && i + 3 < argc) {
            s_kick_addr = (uint32_t)strtoul(argv[++i], NULL, 16);
            s_kick_val = (uint32_t)strtoul(argv[++i], NULL, 16);
            s_kick_ms = (unsigned)strtoul(argv[++i], NULL, 0);
            if ((s_kick_addr & 0xFFF000u) != 0xF30000u && (s_kick_addr & 0xFF8000u) != RS_BASE) {
                printf("lrb iqtx: kick only inside 0xF30xxx or RAM 0x800000-0x807FFF\n");
                return 1;
            }
        }
        else if (!strcmp(argv[i], "kop") && i + 1 < argc) {
            const char *o = argv[++i];
            s_kick_op = !strcmp(o, "p") ? 0x012D : strtoul(o, NULL, 0) == 4 ? 0x0104 : 0x0105;
            if (s_kick_op == 0x012D && !lrb_poke_loaded()) { printf("lrb iqtx: `lrb poke load` first\n"); return 1; }
        }
        else if (!strcmp(argv[i], "ram")) {
            if (!s_rs) s_rs = ls_mem_plain(heap_caps_malloc(RS_N * RS_WORDS * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!s_rs) { printf("lrb iqtx: out of memory\n"); return 1; }
            s_ram = true;
        }
        else if (!strcmp(argv[i], "scan") && i + 2 < argc) {   /* scan BASE(hex) WORDS: a block instead of RAM */
            if (!s_rs) s_rs = ls_mem_plain(heap_caps_malloc(RS_N * RS_WORDS * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!s_rs) { printf("lrb iqtx: out of memory\n"); return 1; }
            s_rs_base = (uint32_t)strtoul(argv[++i], NULL, 16) & ~3u;
            s_rs_words = (unsigned)strtoul(argv[++i], NULL, 0);
            if (s_rs_words < 1 || s_rs_words > RS_WORDS) s_rs_words = 1024;
            s_ram = true;
        }
        else if (!strcmp(argv[i], "len") && i + 1 < argc) { len = (unsigned)strtoul(argv[++i], NULL, 0) & 0xFFFF; len_set = true; }
        else if (!strcmp(argv[i], "n") && i + 1 < argc) { n = (unsigned)strtoul(argv[++i], NULL, 0) & 0xFFFF; n_set = true; }
        else if (!strcmp(argv[i], "fmt") && i + 1 < argc) fmt = (unsigned)strtoul(argv[++i], NULL, 0) & 3;
        else if (!strcmp(argv[i], "rate") && i + 1 < argc) rate = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (pos == 0) { hz = (uint32_t)lround(strtod(argv[i], NULL) * 1e6); pos++; }
        else if (pos == 1) { secs = strtof(argv[i], NULL); pos++; }
    }
    if (hz < 902000000u || hz > 928000000u) { printf("lrb iqtx: ISM 902-928 MHz only\n"); return 1; }
    if (rate < 4800 || rate > 125000) { printf("lrb iqtx: rate 4800..125000\n"); return 1; }
    return cmd_probe(hz, secs, len, n, fmt, rate, len_set, n_set);
}
