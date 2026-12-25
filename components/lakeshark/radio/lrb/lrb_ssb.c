/* Single sideband voice from radio B (`lrb ssb test`).

   An LR2021 has no SSB modulator, but ROM 1.24 command 0x0293 (selector 0,
   after an OOK setup) sends signed I8,Q8 pairs from the TX FIFO at a set
   rate, amplitude and phase (the lr2021-sdr tx-discovery notes). A run ends
   after its 16-bit count (32767 pairs), latched at SetTx. lrb_iqtx.c found
   that bytes beyond the count stay in the FIFO and a new SetTx straight
   after TX_DONE (fallback FS, PLL kept locked) carries on with them: about
   0.3-0.6 ms off the air every 32767 pairs, then the stream continues.
   So radio B can send any I/Q signal for as long as it is fed.

   Here the stream is SSB: 16 kHz audio through a complex band-pass
   (300-2800 Hz, one sideband) and a 2x interpolator to 32000 pairs/s,
   where the transmit path passes +-3 kHz cleanly (16000 does not).

   Test: B sends a 1 kHz pilot, a two-tone (700 + 1900 Hz) and then speech
   or a glide; A captures B's I/Q 10 kHz under it, measures the pilot's
   opposite sideband and carrier, demodulates the whole thing back to audio
   (REC8K block at 12.5 kHz for rec2wav.py) and lists the re-key gaps.

     lrb ssb test [MHz] [usb|lsb] [dbm N] [say <text...>] */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"
#include "lr_wf_session.h"
#include "ls_lora_lr20xx.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "../../audio/speech.h"

int lr20xx_iq_gain_mode_swap(int mode);   /* ls_lora_lr20xx.c: radio A's I/Q gain mode, the old one back */

bool ls_mesh_radio_hold_bg(bool hold);

#define IQ_RATE     s_iq_rate
#define AU_RATE     16000u
#define RUN_N       32767u
#define RING_PAIRS  32768u          /* 1.02 s at 32000 */
#define TX_FIFO     1024u
#define PREFILL     896u
#define REFILL_AT   768u
#define A_RATE      125000
#define OFF_HZ      10000
#define Z_RATE      25000           /* A's I/Q after the /5 */
#define BPF_N       127
#define HB_N        31
#define PEAK        50.0f           /* I/Q radius for full drive (56 is the linear limit) */

static uint8_t s_ramp = 4;          /* SetTxParams ramp code for the stream */
static uint8_t s_pa_ds = 0x12;      /* SetPaConfig LF duty (high nibble) and slices (low) */
/* Each run ends with a 0.25-0.5 ms hole while the chip re-keys; the stream then carries on
   where it left off (the phase step across the hole is just the signal's own rotation in it).
   The boundaries fall at fixed pair counts, so the stream is faded to nothing over this long
   on both sides: the hole lands in silence and the broadband click goes away. 0 = off. */
static int s_fade_us = 500;          /* measured: clicks +27 dB over the floor at 0, +2.5 at 500 us, +5 at 1 ms */
#define FADE_MAX 512
static float s_fade_w[FADE_MAX];
/* ---- B's crystal warms while it sends ---------------------------------------
   Measured with A (which isn't sending, so its LO stays put): B's carrier climbs
   from each key-up, about +11 Hz by 0.25 s, +25 Hz by 1 s, +38 Hz by 4 s at 0 dBm,
   and starts higher when it sent recently. Two heat states with their own time
   constants, heated while keyed and cooling while not. The model is B's
   shared one (lrb_heat.c, `lrb heat`), which FM and FT8 key too; this
   stream reports its key-ups to it and is turned the other way.
   `lrb ssb drift cal` fits it from a 5 s key-up (it was 22.7 Hz / 0.30 s +
   30.3 Hz / 3.2 s here on 12-03, 0 dBm; the 12-04 FT8 fit is the default). */
#define DRIFT_CAL_HZ 915010000u
static bool s_dr_on = true;            /* this stream takes the heat model's drift off (`drift on|off`) */
static float *s_cal_f;                 /* drift calibration: the tone's Hz every 50 ms of the key-up */
static unsigned s_cal_n, s_cal_cap;
static int s_rt_ms = -1, s_rt_hz;     /* test: this far into the key-up, move 0xF40144 by this many Hz */
static int s_early_us;              /* > 0: SetTx this long before the run's end, while still in TX */
static bool s_irq_poll;             /* `poll`: watch TX_DONE over SPI even with an interrupt line */
static bool s_repa;                 /* `repa`: SetPaConfig + SetTxParams again before every re-key */
static uint8_t s_fb = 3;            /* `fb N`: SetRxTxFallbackMode after each run (1 STBY RC, 2 STBY XOSC, 3 FS) */
static bool s_nospin;               /* `nospin`: no GPIO spin before the run's end, the ISR's notify only */
#define IRQ_SPIN_US 1000            /* the line watched by register reads from this long before the run should end */
int lrb_iqs_awake_pct(void);
#define CNT_LOG 16
static int s_cnt_rem = -1;          /* `cnt N`: SetTx when 0xF30014 shows N bytes or fewer left (-1 = off) */
EXT_RAM_BSS_ATTR static int16_t s_cnt_at[CNT_LOG];   /* bytes left when SetTx was taken, per re-key */
EXT_RAM_BSS_ATTR static uint8_t s_cnt_tries[CNT_LOG];
EXT_RAM_BSS_ATTR static uint16_t s_cnt_polls[CNT_LOG];
static int64_t s_cnt_clear_at;
#define CNT_SAMPLES 48
EXT_RAM_BSS_ATTR static int32_t s_cnt_s[CNT_SAMPLES][3];   /* first re-key: us from the poll start, 0xF30014, FIFO level | 0x10000 TX_DONE */
static unsigned s_cnt_ns;
/* `snap`: after each counted re-key, read B's synth/PA block (F40000-F403FC) and F20000-F200FC,
   to find a bit that tells which way the carrier came back (0 or 180 deg) */
#define SNAP_SEAMS 24
#define SNAP_WORDS 320
static uint32_t *s_snap;             /* SNAP_SEAMS x SNAP_WORDS, PSRAM; NULL = off */
static bool s_snap_on;
static uint32_t snap_addr(unsigned w) { return w < 256 ? 0xF40000u + 4 * w : 0xF20000u + 4 * (w - 256); }
static int s_pwr = 1000;            /* SetTxParams power byte override (1000: 2 x dBm); RadioLib: duty 1 slices 1 byte 18 = 0 dBm */
static uint32_t s_iq_rate = 64000;  /* 32000, 48000 or 64000: audio x2, x3, x4 */
static float s_rel = 0.99896f;      /* level follower release per audio sample (60 ms: a speech compressor) */
static bool s_nowav;

/* ---- streaming I/Q on radio B --------------------------------------------- */

typedef struct {
    int8_t *ring;
    atomic_uint wr, rd;              /* pairs */
    atomic_bool quit, done;
    uint32_t hz, rate;
    int8_t power;                    /* SetTxParams power byte */
    uint8_t pa_ds;                   /* SetPaConfig LF duty << 4 | slices */
    int err;
    unsigned restarts, refills, min_level;
    unsigned early_done;             /* early re-keys after which the old run still raised TX_DONE */
    uint64_t fed;                    /* pairs written to the FIFO since the key: run boundaries sit at multiples of RUN_N */
    unsigned fade;                   /* pairs faded out before and in after each boundary */
    uint32_t pll_read, pll_calc;     /* 0xF40144 as read in TX, and round(hz x 2^20 / 1e6) */
    uint32_t prog_hz;                /* the tune that puts the carrier on the grid line nearest hz */
    float grid_hz;                   /* hz less that line: the stream is turned up by it */
    float rot_r, rot_i;              /* the counter-rotation's phasor (grid and drift) */
    float drift_last;                /* the correction last applied, Hz */
    bool retuned;
    uint64_t zero_pairs;             /* fed as silence because the ring was dry */
    int64_t slept_us;                /* time the streaming task spent in vTaskDelay */
    int64_t cmd_max, t_keyed, t_end;
    bool irq_mode;                   /* re-keys on radio B's interrupt line (TX_DONE), not an SPI watch */
    int64_t edge_seen_max, edge_go_max;   /* from the line's edge (ISR stamp): TX_DONE noticed, SetTx done */
    int64_t t_woke, wake_max;        /* last return from the notify wait with a notification; its worst lag behind the ISR */
    unsigned woke_notify, woke_tick, spun;   /* how the re-key waits ended: the ISR's notify, the tick, the end-of-run spin */
    unsigned irq_other, irq_missed;  /* line up without TX_DONE; runs whose edge never came (fell back to polling) */
    lr2021_iq_rx saved;
} iqs_t;

static iqs_t s_q;

/* TX_DONE noticed at `seen`, SetTx done at `go`: both from the line's last edge, when it is this run's */
static void edge_times(iqs_t *q, int64_t seen, int64_t go)
{
    const int64_t t = lrb_irq_last_us();
    if (t < 0 || seen < t || seen - t > 20000) return;
    if (seen - t > q->edge_seen_max) q->edge_seen_max = seen - t;
    if (go - t > q->edge_go_max) q->edge_go_max = go - t;
}

/* `coh`: phase-continuous chained runs. Each re-key brings B's carrier back at
   0 or 180 deg (12-03), and B cannot see which. Radio A can: B holds a constant
   phasor for 1 ms before each run boundary and after it until A has compared
   the two sides of the seam (coh_feed), then negates every pair it has not yet
   written if A saw 180. Only the hold after the seam goes out with the old sign. */
#define COH_PRE_US  1000
#define COH_LEAD_US 3000
static unsigned s_coh_lead_us;           /* `lead US`: cap the hold queued behind a seam (0: no cap) */
#define COH_R       40
#define COH_LOG     128
static bool s_coh;
static bool s_coh_keep;                  /* `keep`: a hold pair stands in for a data pair, so the timeline never stretches */
typedef struct {
    int sign;
    uint8_t st;                      /* 0 data, 1 hold before the boundary, 2 hold after it (waiting for A) */
    int8_t hi, hq, last_i, last_q;
    uint64_t boundary;               /* next run boundary, pairs fed */
    atomic_int armed;                /* seam A should settle (-1 none) */
    atomic_int verdict;              /* (seam << 1) | flip, -1 none */
    unsigned seam, flips, timeouts;
    int64_t wait_t0, wait_max, wait_cap;
    int16_t step[COH_LOG];           /* A's measured step per seam, deg (999 = no verdict) */
    int16_t wait_ms[COH_LOG];
} coh_t;
EXT_RAM_BSS_ATTR static coh_t s_coh_st;
EXT_RAM_BSS_ATTR static int16_t s_late[24];          /* gap meter: step 15 ms after each dip (coh) */

static void coh_det_reset(void);
static void coh_reset(uint32_t rate)
{
    coh_t *s = &s_coh_st;
    coh_det_reset();
    s->sign = 1; s->st = 0; s->hi = COH_R; s->hq = 0; s->last_i = COH_R; s->last_q = 0;
    s->boundary = RUN_N; s->seam = s->flips = s->timeouts = 0; s->wait_max = 0;
    s->wait_cap = (int64_t)(PREFILL / 2) * 1000000 / rate + 40000;   /* the FIFO's depth on air, then 40 ms */
    for (unsigned i = 0; i < COH_LOG; i++) { s->step[i] = 999; s->wait_ms[i] = -1; }
    atomic_store(&s->armed, -1);
    atomic_store(&s->verdict, -1);
}
static int put(const lr2021_iq_hal *h, uint16_t op, const uint8_t *a, size_t n) { return h->write(h->context, op, a, n); }

/* Up to `bytes` (even) from the ring into the FIFO, zeros when it is dry
   (unless draining). Returns the SPI error. */
static int iqs_fill(iqs_t *q, const lr2021_iq_hal *h, size_t bytes, bool draining)
{
    static int8_t buf[PREFILL];
    size_t n = bytes / 2;
    unsigned r = atomic_load_explicit(&q->rd, memory_order_relaxed);
    const unsigned w = atomic_load_explicit(&q->wr, memory_order_acquire);
    size_t have = w - r, k = 0;
    bool held = false;   /* stopped early on purpose: no zero padding */
    if (s_coh) {
        coh_t *s = &s_coh_st;
        const uint64_t pre = (uint64_t)q->rate * COH_PRE_US / 1000000u + 1;
        const size_t lead = s_coh_lead_us ? (size_t)q->rate * s_coh_lead_us / 1000000u + 2 : (size_t)-1;
        const size_t queued = bytes < PREFILL ? (PREFILL - bytes) / 2 : 0;   /* the caller asks for PREFILL - level */
        for (; k < n; k++) {
            const uint64_t p = q->fed + k;
            if (s->st == 0 && p + pre >= s->boundary) {
                const float a = s->last_i, b = s->last_q, m = sqrtf(a * a + b * b);
                s->hi = m > 4 ? s->last_i : COH_R;   /* the last pair itself: a shaped signal keeps its level */
                s->hq = m > 4 ? s->last_q : 0;
                s->st = 1;
            }
            if (s->st == 1 && p >= s->boundary) {
                s->st = 2; s->wait_t0 = esp_timer_get_time();
                atomic_store(&s->armed, (int)s->seam);
            }
            if (s->st == 2) {
                const int v = atomic_load(&s->verdict);
                const int64_t waited = esp_timer_get_time() - s->wait_t0;
                bool done = false;
                if (v >= 0 && (v >> 1) == (int)s->seam) { if (v & 1) { s->sign = -s->sign; s->flips++; } done = true; }
                else if (waited > s->wait_cap) { s->timeouts++; done = true; }
                if (done) {
                    if (waited > s->wait_max) s->wait_max = waited;
                    if (s->seam < COH_LOG) s->wait_ms[s->seam] = (int16_t)(waited / 1000);
                    atomic_store(&s->armed, -1);
                    s->seam++; s->boundary += RUN_N; s->st = 0;
                } else if (queued + k >= lead) { held = true; break; }   /* keep the hold queued behind the seam short */
            }
            if (s->st) { buf[2 * k] = s->hi; buf[2 * k + 1] = s->hq; if (s_coh_keep && r != w) r++; continue; }
            if (r == w) break;
            int a = q->ring[2 * (r % RING_PAIRS)], b = q->ring[2 * (r % RING_PAIRS) + 1];
            r++;
            if (s->sign < 0) { a = a == -128 ? 127 : -a; b = b == -128 ? 127 : -b; }
            buf[2 * k] = (int8_t)a; buf[2 * k + 1] = (int8_t)b;
            s->last_i = (int8_t)a; s->last_q = (int8_t)b;
        }
    } else {
        for (; k < n && k < have; k++, r++) {
            buf[2 * k] = q->ring[2 * (r % RING_PAIRS)];
            buf[2 * k + 1] = q->ring[2 * (r % RING_PAIRS) + 1];
        }
    }
    atomic_store_explicit(&q->rd, r, memory_order_release);
    if (k < n && !draining && !held) { memset(buf + 2 * k, 0, 2 * (n - k)); q->zero_pairs += n - k; k = n; }
    if (!k) return 0;
    if (s_dr_on || q->grid_hz != 0.0f) {
        /* B transmits on the 122 Hz grid line nearest hz: turn the stream up by
           what is left, and against the warming. One phasor step a pair,
           renormalised a block; the phase carries on across blocks and re-keys. */
        const float f = q->drift_last = s_dr_on ? lrb_heat_hz(1, q->hz) : 0.0f;
        const float w = 2 * (float)M_PI * (q->grid_hz - f) / q->rate, sr = cosf(w), si = sinf(w);
        float pr = q->rot_r, pi = q->rot_i;
        for (size_t i = 0; i < k; i++) {
            const float a = buf[2 * i], b = buf[2 * i + 1];
            float x = a * pr - b * pi, y = a * pi + b * pr;
            if (x > 127) x = 127; else if (x < -128) x = -128;
            if (y > 127) y = 127; else if (y < -128) y = -128;
            buf[2 * i] = (int8_t)lrintf(x); buf[2 * i + 1] = (int8_t)lrintf(y);
            const float nr = pr * sr - pi * si; pi = pr * si + pi * sr; pr = nr;
        }
        const float m = 1.0f / sqrtf(pr * pr + pi * pi);
        q->rot_r = pr * m; q->rot_i = pi * m;
    }
    if (q->fade) {
        const unsigned F = q->fade;
        for (size_t i = 0; i < k; i++) {
            const unsigned pos = (unsigned)((q->fed + i) % RUN_N);
            float g;
            if (pos < F) g = s_fade_w[pos];
            else if (pos >= RUN_N - F) g = s_fade_w[RUN_N - 1 - pos];
            else continue;
            buf[2 * i] = (int8_t)lrintf(buf[2 * i] * g);
            buf[2 * i + 1] = (int8_t)lrintf(buf[2 * i + 1] * g);
        }
    }
    q->fed += k;
    return h->write_fifo(h->context, (const uint8_t *)buf, 2 * k);
}

static void iqs_task(void *arg)
{
    iqs_t *q = arg;
    const lr2021_iq_hal *h = lrb_hal();
    void *c = h->context;
    const uint32_t hz = q->prog_hz ? q->prog_hz : q->hz, rate = q->rate;
    const uint8_t type = 0x0A, freq[4] = { (uint8_t)(hz >> 24), (uint8_t)(hz >> 16), (uint8_t)(hz >> 8), (uint8_t)hz };
    const uint8_t mod[7] = { (uint8_t)(rate >> 24), (uint8_t)(rate >> 16), (uint8_t)(rate >> 8), (uint8_t)rate, 0, 226, 0 };
    const uint8_t pkt[6] = { 0, 32, 0, (uint8_t)((2 * RUN_N) >> 8), (uint8_t)(2 * RUN_N), 0 };
    const uint8_t sync[5] = { 0 };
    const uint8_t pa[3] = { 0x00, q->pa_ds, 16 }, power[2] = { (uint8_t)q->power, s_ramp }, fallback = s_fb;   /* 3 FS: PLL stays locked */
    const uint8_t cmd[7] = { (uint8_t)(RUN_N >> 8), (uint8_t)RUN_N, (uint8_t)(rate >> 24), (uint8_t)(rate >> 16),
                             (uint8_t)(rate >> 8), (uint8_t)rate, 0 };
    const uint8_t clear[2] = { 0x3F, 0x3F }, all[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    /* the run plus 2 s (a run is ~1.02 s at 32000 pairs/s, 8.2 s at 4000) */
    const uint32_t ticks = (uint32_t)(((uint64_t)RUN_N * 32000u + rate - 1) / rate) + 2u * 32000u;
    const uint8_t to[3] = { (uint8_t)(ticks >> 16), (uint8_t)(ticks >> 8), (uint8_t)ticks };
    const int64_t run_us = (int64_t)RUN_N * 1000000 / rate;
    lrb_lock();
    int e = h->standby(c);
    /* B's interrupt line, when wired: TX_DONE wakes this task at the run's end
       (no SPI watch from 2 ms before it, and the FIFO stays fed meanwhile) */
    q->irq_mode = false;
    if (!e && !s_irq_poll && s_early_us <= 0 && s_cnt_rem < 0 && lrb_irq_level() >= 0 &&
        lrb_irq_route(LRB_IRQ_TX_DONE | LRB_IRQ_TIMEOUT) == 0) {
        q->irq_mode = true;
        lrb_irq_notify(xTaskGetCurrentTaskHandle());
        (void)ulTaskNotifyTake(pdTRUE, 0);
    }
    int64_t irq_quiet_until = 0;      /* after a re-key, until the cleared line has surely fallen */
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
    const bool fast = !e && h->fast(c, true) == 0;
    if (!e) e = put(h, 0x011F, NULL, 0);
    if (!e) e = put(h, 0x0116, all, 4);
    if (!e) e = put(h, 0x0114, clear, 2);
    /* the sender's first pairs, not zeros: a stream opened before anything is queued would start with PREFILL of silence */
    for (int i = 0; i < 100 && atomic_load(&q->wr) - atomic_load(&q->rd) < PREFILL / 2 && !atomic_load(&q->quit); i++) vTaskDelay(1);
    if (!e) e = iqs_fill(q, h, PREFILL, false);
    if (!e) e = put(h, 0x020D, to, 3);
    int64_t run_start = esp_timer_get_time();
    s_cnt_clear_at = 0; s_cnt_ns = 0;
    q->t_keyed = run_start;
    lrb_heat_key(1, true);
    q->slept_us = 0;
    q->min_level = TX_FIFO;
    while (!e) {
        const int64_t now = esp_timer_get_time();
        const bool draining = atomic_load(&q->quit);
        if (q->irq_mode && now >= irq_quiet_until && lrb_irq_level() == 1) {
            /* the run is out (TX_DONE, or the timeout): key again at once */
            if (draining && atomic_load(&q->rd) == atomic_load(&q->wr)) break;
            if (s_repa) { e = put(h, 0x0202, pa, 3); if (!e) e = put(h, 0x0203, power, 2); }
            if (!e) e = put(h, 0x020D, to, 3);
            const int64_t go = esp_timer_get_time();
            uint8_t iq4[4] = { 0 };
            if (!e) e = h->read(c, 0x0117, iq4, 4);
            const uint32_t irq = ((uint32_t)iq4[0] << 24) | ((uint32_t)iq4[1] << 16) | ((uint32_t)iq4[2] << 8) | iq4[3];
            if (!e && !(irq & LRB_IRQ_TX_DONE)) q->irq_other++;
            if (!e) e = put(h, 0x0116, all, 4);
            edge_times(q, now, go);
            {
                const int64_t t = lrb_irq_last_us();
                if (q->t_woke >= t && q->t_woke - t < 20000 && q->t_woke - t > q->wake_max) q->wake_max = q->t_woke - t;
            }
            const int64_t lat = go - now;   /* noticed to SetTx taken, as the poll path counts it */
            if (lat > q->cmd_max) q->cmd_max = lat;
            q->restarts++;
            run_start = go;
            irq_quiet_until = esp_timer_get_time() + 300;
            continue;
        }
        if (q->irq_mode && now > run_start + run_us + 5000) {
            /* no edge 5 ms past the run's end: watch it over SPI from here on */
            q->irq_mode = false;
            q->irq_missed++;
            lrb_irq_notify(NULL);
        }
        if (s_rt_ms >= 0 && !q->retuned && now - q->t_keyed >= (int64_t)s_rt_ms * 1000) {
            /* the PLL word live, mid-run (shown to work on a CW carrier) */
            q->retuned = true;
            q->pll_calc = (uint32_t)llround((double)hz * 1048576.0 / 1e6);
            e = h->read32(c, 0xF40144, &q->pll_read);
            if (!e) e = h->write32(c, 0xF40144, q->pll_read + (uint32_t)(int32_t)llround(s_rt_hz * 1.048576));
            continue;
        }
        if (s_early_us > 0 && now >= run_start + run_us - s_early_us) {
            /* key again while the run is still going: does the chip carry on without a gap? */
            if (draining && atomic_load(&q->rd) == atomic_load(&q->wr)) break;
            e = put(h, 0x020D, to, 3);
            const int64_t go = esp_timer_get_time();
            /* watch for the old run's TX_DONE for a while (it may never come) */
            uint8_t iq4[4] = { 0 };
            uint32_t irq = 0;
            const int64_t until = go + s_early_us + 3000;
            while (!e && !(irq & LRB_IRQ_TX_DONE) && esp_timer_get_time() < until) {
                e = h->read(c, 0x0117, iq4, 4);
                irq = ((uint32_t)iq4[0] << 24) | ((uint32_t)iq4[1] << 16) | ((uint32_t)iq4[2] << 8) | iq4[3];
                uint8_t lv[2] = { 0 };
                if (!e) e = h->read(c, 0x011D, lv, 2);
                const unsigned fill = ((unsigned)lv[0] << 8) | lv[1];
                if (!e && fill <= REFILL_AT) e = iqs_fill(q, h, (PREFILL - fill) & ~1u, draining);
            }
            if (irq & LRB_IRQ_TX_DONE) q->early_done++;
            if (!e) e = put(h, 0x0116, all, 4);
            q->restarts++;
            run_start = go;
            continue;
        }
        if (s_cnt_rem >= 0 && now >= run_start + run_us - 2500) {
            /* B has no IRQ wire, but 0xF30014 counts the run's bytes down live:
               SetTx once N or fewer are left, so the chip queues it in the run
               (a 45-60 us window, which an IRQ pin can hit).
               Refused (too early): try again; after the end it is a plain re-key. */
            uint8_t lv[2] = { 0 };
            e = h->read(c, 0x011D, lv, 2);
            const unsigned fill = ((unsigned)lv[0] << 8) | lv[1];
            if (!e && fill <= REFILL_AT) e = iqs_fill(q, h, (PREFILL - fill) & ~1u, draining);
            if (draining && atomic_load(&q->rd) == atomic_load(&q->wr)) break;
            const int64_t give_up = esp_timer_get_time() + 8000, t_in = esp_timer_get_time();
            const uint64_t end_pairs = (uint64_t)(q->restarts + 1) * RUN_N;   /* runs take exactly RUN_N pairs each, back to back */
            unsigned tries = 0, polls = 0;
            int at = -1;
            while (!e && esp_timer_get_time() < give_up) {
                uint8_t lv2[2] = { 0 };
                e = h->read(c, 0x011D, lv2, 2);
                if (e) break;
                polls++;
                const unsigned fl = ((unsigned)lv2[0] << 8) | lv2[1];
                /* bytes of this run still to go out: what we wrote up to its end, less what left the FIFO */
                const int rem = (int)(2 * ((int64_t)end_pairs - (int64_t)q->fed)) + (int)fl;
                if (q->restarts == 0 && s_cnt_ns < CNT_SAMPLES) {
                    s_cnt_s[s_cnt_ns][0] = (int32_t)(esp_timer_get_time() - t_in);
                    s_cnt_s[s_cnt_ns][1] = rem;
                    s_cnt_s[s_cnt_ns][2] = (int32_t)fl;
                    s_cnt_ns++;
                }
                if (fl <= REFILL_AT) { e = iqs_fill(q, h, (PREFILL - fl) & ~1u, draining); if (e) break; continue; }
                if (rem > s_cnt_rem) continue;
                const int r = put(h, 0x020D, to, 3);
                tries++;
                if (!r) { at = rem < 0 ? 0 : rem; break; }
                if (r != LR2021_IQ_DATA) e = r;
            }            if (e) break;
            if (at < 0) { e = -101; break; }
            const int64_t go = esp_timer_get_time();
            const unsigned k = q->restarts;
            if (s_snap_on && s_snap && k < SNAP_SEAMS) {
                esp_rom_delay_us(300 + (uint32_t)at * 500000u / rate);   /* into the new run */
                for (unsigned w = 0; w < SNAP_WORDS; w++) {
                    uint32_t v = 0;
                    if (h->read32(c, snap_addr(w), &v)) v = 0xDEAD0000u | w;
                    s_snap[(size_t)k * SNAP_WORDS + w] = v;
                    if ((w & 31) == 31) {   /* keep the FIFO fed through the reads */
                        uint8_t lv3[2] = { 0 };
                        if (!h->read(c, 0x011D, lv3, 2)) {
                            const unsigned f3 = ((unsigned)lv3[0] << 8) | lv3[1];
                            if (f3 <= REFILL_AT) (void)iqs_fill(q, h, (PREFILL - f3) & ~1u, draining);
                        }
                    }
                }
            }
            if (k < CNT_LOG) { s_cnt_at[k] = (int16_t)at; s_cnt_tries[k] = (uint8_t)(tries > 255 ? 255 : tries); s_cnt_polls[k] = (uint16_t)polls; }
            q->restarts++;
            /* the new run starts when the old one's `at` bytes are out */
            run_start = go + (int64_t)at * 500000 / rate;
            s_cnt_clear_at = run_start + 3000;
            continue;
        }
        if (s_cnt_clear_at && now >= s_cnt_clear_at) {   /* the old run's TX_DONE, raised after a queued SetTx */
            s_cnt_clear_at = 0;
            e = put(h, 0x0116, all, 4);
            if (e) break;
            continue;
        }
        if (!q->irq_mode && s_cnt_rem < 0 && now >= run_start + run_us - 2000) {
            /* the run's end: watch only TX_DONE, then key again at once */
            const int64_t give_up = now + 6000;
            uint8_t iq4[4] = { 0 };
            uint32_t irq = 0;
            while (!e && !(irq & LRB_IRQ_TX_DONE) && esp_timer_get_time() < give_up) {
                e = h->read(c, 0x0117, iq4, 4);
                irq = ((uint32_t)iq4[0] << 24) | ((uint32_t)iq4[1] << 16) | ((uint32_t)iq4[2] << 8) | iq4[3];
            }
            if (e) break;
            if (!(irq & LRB_IRQ_TX_DONE)) { e = -100; break; }
            const int64_t seen = esp_timer_get_time();
            if (draining && atomic_load(&q->rd) == atomic_load(&q->wr)) break;
            if (s_repa) { e = put(h, 0x0202, pa, 3); if (!e) e = put(h, 0x0203, power, 2); }
            if (!e) e = put(h, 0x020D, to, 3);
            const int64_t go = esp_timer_get_time();
            if (!e) e = put(h, 0x0116, all, 4);
            if (go - seen > q->cmd_max) q->cmd_max = go - seen;
            edge_times(q, seen, go);
            q->restarts++;
            run_start = go;
            continue;
        }
        uint8_t lv[2] = { 0 };
        e = h->read(c, 0x011D, lv, 2);
        const unsigned fill = ((unsigned)lv[0] << 8) | lv[1];
        if (!e && fill < q->min_level) q->min_level = fill;
        if (!e && fill <= REFILL_AT) { e = iqs_fill(q, h, (PREFILL - fill) & ~1u, draining); q->refills++; }
        if (!e && draining && atomic_load(&q->rd) == atomic_load(&q->wr) && fill < 16) break;
        const int64_t d0 = esp_timer_get_time();
        if (q->irq_mode && !s_nospin && d0 >= run_start + run_us - IRQ_SPIN_US) {
            /* the run's last moments: the line by register reads (no SPI), the FIFO checked every 100 us */
            const int64_t until = d0 + 100;
            while (esp_timer_get_time() < until && lrb_irq_level() != 1) { }
            if (lrb_irq_level() == 1) q->spun++;
            continue;
        }
        if (q->irq_mode) {
            if (ulTaskNotifyTake(pdTRUE, 1)) { q->t_woke = esp_timer_get_time(); q->woke_notify++; }   /* a tick, or the line's edge */
            else q->woke_tick++;
        } else vTaskDelay(1);
        q->slept_us += esp_timer_get_time() - d0;
    }
    lrb_irq_notify(NULL);
    q->t_end = esp_timer_get_time();
    lrb_heat_key(1, false);
    q->err = e;
    (void)h->standby(c);
    if (fast) (void)h->fast(c, false);
    (void)h->reset(c);
    lrb_unlock();
    (void)lrb_configure(&q->saved);
    lrb_lock();
    (void)lrb_irq_route_default();   /* the reset above took the routing with it */
    lrb_unlock();
    atomic_store(&q->done, true);
    vTaskDelete(NULL);
}

static int iqs_open(uint32_t hz, uint32_t rate, int dbm)
{
    iqs_t *q = &s_q;
    if (!lrb_ready()) return -1;
    if (!q->ring) q->ring = heap_caps_malloc(2 * RING_PAIRS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!q->ring) return -2;
    int8_t *ring = q->ring;
    memset(q, 0, sizeof(*q));
    q->ring = ring;
    q->hz = hz; q->rate = rate;
    /* RadioLib's LF table: real dBm, and the highest power byte on the fewest slices, which is
       what gives the I/Q amplitude its resolution (byte -18 on 2 slices: 5 levels; byte 18 on
       1 slice: ~26, IMD3 -35 dBc). pwr N overrides it with s_pa_ds. */
    if (s_pwr != 1000) { q->power = (int8_t)s_pwr; q->pa_ds = s_pa_ds; }
    else { const lr20xx_pa_lf_t p = lr20xx_pa_lf_for_dbm(dbm); q->power = p.power; q->pa_ds = (uint8_t)(p.duty << 4 | p.slices); }
    q->saved = lrb_dev()->rx;
    unsigned F = (unsigned)((uint64_t)(s_fade_us > 0 ? s_fade_us : 0) * rate / 1000000u);
    if (F > FADE_MAX) F = FADE_MAX;
    for (unsigned i = 0; i < F; i++) s_fade_w[i] = 0.5f - 0.5f * cosf((float)M_PI * (i + 0.5f) / F);
    q->fade = s_coh ? 0 : F;
    q->rot_r = 1; q->rot_i = 0;
    {
        double line = 0;
        q->prog_hz = lrb_tx_grid(hz, &line);
        q->grid_hz = (float)((double)hz - line);
    }
    coh_reset(rate);
    if (xTaskCreatePinnedToCore(iqs_task, "iqtx", 4096, q, 19, NULL, 1) != pdPASS) return -3;
    return 0;
}

static unsigned iqs_queued(void) { return atomic_load(&s_q.wr) - atomic_load(&s_q.rd); }

static size_t iqs_push(const int8_t *p, size_t pairs)
{
    iqs_t *q = &s_q;
    unsigned w = atomic_load_explicit(&q->wr, memory_order_relaxed);
    const unsigned r = atomic_load_explicit(&q->rd, memory_order_acquire);
    size_t k = 0;
    for (; k < pairs && w - r < RING_PAIRS; k++, w++) {
        q->ring[2 * (w % RING_PAIRS)] = p[2 * k];
        q->ring[2 * (w % RING_PAIRS) + 1] = p[2 * k + 1];
    }
    atomic_store_explicit(&q->wr, w, memory_order_release);
    return k;
}

/* Drains what is queued, then B goes back to its receive setup. */
static void iqs_close(void)
{
    atomic_store(&s_q.quit, true);
    while (!atomic_load(&s_q.done)) vTaskDelay(pdMS_TO_TICKS(5));
}

/* ---- SSB modulator: 16 kHz audio -> 32000 I/Q pairs ------------------------ */

typedef struct {
    float hr[BPF_N], hi[BPF_N], hb[HB_N];
    float x[2 * BPF_N];            /* audio history, written twice for a straight dot product */
    unsigned xi;
    float zr[2 * HB_N], zi[2 * HB_N];
    unsigned zk;
    float env;
} ssb_t;

static void ssb_init(ssb_t *s, bool usb)
{
    memset(s, 0, sizeof(*s));
    const float fs = AU_RATE, half = 1250.0f, f0 = usb ? 1550.0f : -1550.0f;
    const int M = (BPF_N - 1) / 2;
    for (int n = 0; n < BPF_N; n++) {
        const float t = (float)(n - M);
        const float w = 0.42f - 0.5f * cosf(2 * (float)M_PI * n / (BPF_N - 1)) + 0.08f * cosf(4 * (float)M_PI * n / (BPF_N - 1));
        const float lp = t == 0 ? 2 * half / fs : sinf(2 * (float)M_PI * half / fs * t) / ((float)M_PI * t);
        /* x2: a real tone splits into two halves; this keeps the wanted half at full size */
        s->hr[n] = 2 * w * lp * cosf(2 * (float)M_PI * f0 / fs * t);
        s->hi[n] = 2 * w * lp * sinf(2 * (float)M_PI * f0 / fs * t);
    }
    /* interpolator low-pass at 32 kHz: pass 3 kHz, the 16 kHz images 13 kHz away go */
    const int H = (HB_N - 1) / 2;
    float sum = 0;
    for (int n = 0; n < HB_N; n++) {
        const float t = (float)(n - H), fc = 6000.0f / IQ_RATE;
        const float w = 0.54f - 0.46f * cosf(2 * (float)M_PI * n / (HB_N - 1));
        s->hb[n] = w * (t == 0 ? 2 * fc : sinf(2 * (float)M_PI * fc * t) / ((float)M_PI * t));
        sum += s->hb[n];
    }
    for (int n = 0; n < HB_N; n++) s->hb[n] *= (float)(IQ_RATE / AU_RATE) / sum;   /* xL for the zero stuffing */
    s->env = 2000.0f;
}

/* n audio samples in, 2n complex samples out (float, I/Q radius units). */
static void ssb_run(ssb_t *s, const int16_t *pcm, size_t n, float *out)
{
    for (size_t k = 0; k < n; k++) {
        s->x[s->xi] = s->x[s->xi + BPF_N] = pcm[k];
        s->xi = (s->xi + 1) % BPF_N;
        const float *xv = s->x + s->xi;              /* oldest first */
        float ar = 0, ai = 0;
        for (int i = 0; i < BPF_N; i++) { ar += s->hr[BPF_N - 1 - i] * xv[i]; ai += s->hi[BPF_N - 1 - i] * xv[i]; }
        /* level: fast attack, ~1 s release; full drive at the speech peaks */
        const float m = sqrtf(ar * ar + ai * ai);
        s->env = m > s->env ? s->env + 0.3f * (m - s->env) : s->env * s_rel;
        if (s->env < 800.0f) s->env = 800.0f;
        const float g = PEAK / s->env;
        /* xL: the new sample and L-1 zeros into the interpolator, L outputs */
        const int L = (int)(IQ_RATE / AU_RATE);
        for (int ph = 0; ph < L; ph++) {
            s->zr[s->zk] = s->zr[s->zk + HB_N] = ph ? 0 : ar;
            s->zi[s->zk] = s->zi[s->zk + HB_N] = ph ? 0 : ai;
            s->zk = (s->zk + 1) % HB_N;
            const float *zr = s->zr + s->zk, *zi = s->zi + s->zk;
            float yr = 0, yi = 0;
            for (int i = 0; i < HB_N; i++) { yr += s->hb[HB_N - 1 - i] * zr[i]; yi += s->hb[HB_N - 1 - i] * zi[i]; }
            out[2 * (L * k + ph)] = yr * g;
            out[2 * (L * k + ph) + 1] = yi * g;
        }
    }
}

/* ---- the LR2021's I/Q path is polar ---------------------------------------------
   Its phase moves at most ~45-60 degrees a sample (tones past that, 3 kHz at
   16000/s or +3 kHz at 19200/s, do not come out), and a step bigger than
   that is only partly made, so a signal whose envelope passes through zero
   (SSB, every null of a two-tone) loses phase at each null: measured, a
   700+1900 Hz two-tone came out 185 Hz high. Predistortion: an amplitude
   floor, and every phase step over LIM shared out over the samples around
   it (they are at the null, so small), so the chip can follow exactly. */
static float s_lim_deg = 35.0f, s_amin = 3.0f;
static int s_adel;              /* amplitude taken this many samples later than the phase */
#define POL_LIM  (s_lim_deg * (float)M_PI / 180.0f)
#define POL_AMIN s_amin

typedef struct { unsigned spread, widest, left, floored; } polar_stats_t;

static void polar_fix(const float *z, size_t n, int8_t *out, float *A, float *d, polar_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    float prev = 0, ph0 = 0;
    for (size_t k = 0; k < n; k++) {
        const float re = z[2 * k], im = z[2 * k + 1], m = sqrtf(re * re + im * im);
        float ph = m > 1e-6f ? atan2f(im, re) : prev;
        if (k == 0) ph0 = ph;
        float dd = ph - prev;
        while (dd > (float)M_PI) dd -= 2 * (float)M_PI;
        while (dd <= -(float)M_PI) dd += 2 * (float)M_PI;
        d[k] = k ? dd : 0;
        if (m < POL_AMIN) st->floored++;
        A[k] = m < POL_AMIN ? POL_AMIN : (m > 56.0f ? 56.0f : m);
        prev = ph;
    }
    for (size_t k = 1; k < n; k++) {
        if (fabsf(d[k]) <= POL_LIM) continue;
        st->spread++;
        for (int w = 3; w <= 31; w += 2) {
            const long a = (long)k - w / 2 < 1 ? 1 : (long)k - w / 2;
            const long b = (long)k + w / 2 >= (long)n ? (long)n - 1 : (long)k + w / 2;
            float sum = 0;
            for (long j = a; j <= b; j++) sum += d[j];
            const float per = sum / (float)(b - a + 1);
            if (fabsf(per) <= POL_LIM || w == 31) {
                for (long j = a; j <= b; j++) d[j] = per;
                if ((unsigned)w > st->widest) st->widest = (unsigned)w;
                break;
            }
        }
    }
    float ph = ph0, qprev = 0;
    for (size_t k = 0; k < n; k++) {
        ph += d[k];
        long ka = (long)k + s_adel;
        if (ka < 0) ka = 0;
        if (ka >= (long)n) ka = (long)n - 1;
        const int8_t i = (int8_t)lrintf(A[ka] * cosf(ph)), q = (int8_t)lrintf(A[ka] * sinf(ph));
        out[2 * k] = i; out[2 * k + 1] = q;
        const float qa = atan2f((float)q, (float)i);
        float dq = qa - qprev;
        while (dq > (float)M_PI) dq -= 2 * (float)M_PI;
        while (dq <= -(float)M_PI) dq += 2 * (float)M_PI;
        if (k && fabsf(dq) > 50.0f * (float)M_PI / 180.0f) st->left++;
        qprev = qa;
        if (ph > (float)M_PI) ph -= 2 * (float)M_PI;
        if (ph < -(float)M_PI) ph += 2 * (float)M_PI;
    }
}


/* ---- the LR2021's I/Q amplitude has five levels ------------------------------------
   Measured with lrb ssb amam (ROM 1.24, LF PA, 32000 and 64000 pairs/s, A's gain
   pinned): the radius of an I/Q pair is cut into bins 15 wide (edges near 7, 22,
   37 and 52) and each bin keys one PA level. On a radius-40 = 40 scale, LF duty 1
   slices 2: 11.9, 19.7, 29.6, 40.0, 50.6, each with its own phase: -45, -17, -6,
   0, +3 degrees. Anything past 52 is the top level; radius 0 is the bottom level,
   not off, so silence goes out as a carrier 12.6 dB under full. Other duty/slice
   settings move the levels a little, never the bins.
   sd: a complex sigma-delta whose quantiser is those five levels (the wanted
   phase kept, each level's own phase taken out first). Its error goes back
   through (1 - a z^-1)^2 with a on the middle of the voice band, so the
   quantising noise, and a quiet signal's carrier, leave the voice band for the
   band edges. */
static const float SD_L[5] = { 11.9f, 19.7f, 29.6f, 40.0f, 50.6f };
static const float SD_P[5] = { -44.7f, -17.1f, -5.8f, 0.0f, 2.7f };    /* degrees */
static const float SD_R[5] = { 6.0f, 15.0f, 30.0f, 44.0f, 60.0f };     /* a radius inside each bin (6, not 3: int8 rounding of a radius-3 circle leaves ~20 deg phase steps) */
static int s_sd = 0;                 /* 0: the chip's own rounding (raw, best on speech), 1 or 2: sigma-delta order, 3: envelope only */
static float s_sd_pk = 42.0f;        /* the modulator's peak, on the level scale */
static float s_sd_slew = 40.0f;     /* most the commanded phase may move a sample, degrees */
static float s_sd_acc = 360.0f;      /* most that move may change from one sample to the next, degrees */
static float s_sd_spin = 45.0f;      /* below half the bottom level: turn this many degrees a sample instead, away
                                        from the sideband (USB turns down, LSB up), parking the carrier 8 kHz off */
static bool s_zdump;
static int s_pm_del;                 /* env: take the level's phase from this many samples later (negative: earlier) */
static float s_pm_scale = 1.0f;      /* env: how much of each level's phase to take out (1 all, -1 doubles it) */                 /* after the test, dump what A saw (25 kHz complex) as ZIQ lines */
static float s_sd_eclamp = 40.0f;    /* error fed back at most this big */

typedef struct { unsigned lv[5], slewed; float emax; } sd_stats_t;

static void sd_mod(const float *z, size_t n, int8_t *out, float f0_hz, sd_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    const float k = s_sd_pk / PEAK, lim = s_sd_slew * (float)M_PI / 180.0f;
    const float w0 = 2 * (float)M_PI * f0_hz / IQ_RATE, ar = cosf(w0), ai = sinf(w0);
    const float a2r = ar * ar - ai * ai, a2i = 2 * ar * ai;           /* a^2 */
    float P[5];
    for (int j = 0; j < 5; j++) P[j] = SD_P[j] * (float)M_PI / 180.0f;
    float e1r = 0, e1i = 0, e2r = 0, e2i = 0, th = 0, dprev = 0;
    const float acc = s_sd_acc * (float)M_PI / 180.0f, spin = (f0_hz > 0 ? -1.0f : 1.0f) * s_sd_spin * (float)M_PI / 180.0f;
    if (s_sd == 3) {
        /* envelope only: the signal's own phase (as raw) less the level's phase,
           and a first-order loop on the magnitude alone, so the five-level
           rounding of the envelope is shaped and the phase path never jumps */
        /* pass 1: the levels (the loop needs only the magnitude); pass 2: the phase,
           corrected by the level s_pm_del samples away */
        uint8_t *lv = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!lv) return;
        float em1 = 0;
        for (size_t i = 0; i < n; i++) {
            const float xr = k * z[2 * i], xi = k * z[2 * i + 1];
            const float v = sqrtf(xr * xr + xi * xi) - em1;
            int L = 0;
            for (int j = 1; j < 5; j++) if (fabsf(SD_L[j] - v) < fabsf(SD_L[L] - v)) L = j;
            float e = SD_L[L] - v;
            if (e > s_sd_eclamp) e = s_sd_eclamp;
            if (e < -s_sd_eclamp) e = -s_sd_eclamp;
            if (fabsf(e) > st->emax) st->emax = fabsf(e);
            em1 = e;
            lv[i] = (uint8_t)L;
            st->lv[L]++;
        }
        for (size_t i = 0; i < n; i++) {
            const float xr = z[2 * i], xi = z[2 * i + 1];
            const long jd = (long)i + s_pm_del;
            const int Lp = lv[jd < 0 ? 0 : jd >= (long)n ? (long)n - 1 : jd];
            const float ph = (xr * xr + xi * xi > 1e-12f ? atan2f(xi, xr) : th) - s_pm_scale * P[Lp];
            th = ph + s_pm_scale * P[Lp];
            out[2 * i] = (int8_t)lrintf(SD_R[lv[i]] * cosf(ph));
            out[2 * i + 1] = (int8_t)lrintf(SD_R[lv[i]] * sinf(ph));
        }
        free(lv);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        float vr = k * z[2 * i], vi = k * z[2 * i + 1];
        if (s_sd == 2) {      /* v = x - 2a e1 + a^2 e2 */
            vr += -2 * (ar * e1r - ai * e1i) + (a2r * e2r - a2i * e2i);
            vi += -2 * (ar * e1i + ai * e1r) + (a2r * e2i + a2i * e2r);
        } else {              /* v = x - a e1 */
            vr -= ar * e1r - ai * e1i;
            vi -= ar * e1i + ai * e1r;
        }
        const float m = sqrtf(vr * vr + vi * vi);
        int L = 0;
        for (int j = 1; j < 5; j++) if (fabsf(SD_L[j] - m) < fabsf(SD_L[L] - m)) L = j;
        const float want = (m > 1e-6f ? atan2f(vi, vr) : th + P[L]) - P[L];
        float d = want - th;
        while (d > (float)M_PI) d -= 2 * (float)M_PI;
        while (d < -(float)M_PI) d += 2 * (float)M_PI;
        if (spin != 0 && L == 0 && m < 0.5f * SD_L[0]) d = spin;     /* too little to send: park the carrier off to the side */
        if (d > lim) { d = lim; st->slewed++; }
        else if (d < -lim) { d = -lim; st->slewed++; }
        if (d - dprev > acc) { d = dprev + acc; st->slewed++; }
        else if (d - dprev < -acc) { d = dprev - acc; st->slewed++; }
        dprev = d;
        th += d;
        if (th > (float)M_PI) th -= 2 * (float)M_PI;
        if (th < -(float)M_PI) th += 2 * (float)M_PI;
        const float tr = th + P[L];                    /* the phase that goes out */
        float er = SD_L[L] * cosf(tr) - vr, ei = SD_L[L] * sinf(tr) - vi;
        const float em = sqrtf(er * er + ei * ei);
        if (em > st->emax) st->emax = em;
        if (em > s_sd_eclamp) { er *= s_sd_eclamp / em; ei *= s_sd_eclamp / em; }   /* keep the loop bounded */
        e2r = e1r; e2i = e1i; e1r = er; e1i = ei;
        out[2 * i] = (int8_t)lrintf(SD_R[L] * cosf(th));
        out[2 * i + 1] = (int8_t)lrintf(SD_R[L] * sinf(th));
        st->lv[L]++;
    }
}

/* ---- radio A: raw I/Q ------------------------------------------------------ */

typedef struct {
    int16_t *iq;
    unsigned cap;
    atomic_uint n;
    atomic_bool armed;
} cap_t;

/* A's half of `coh`: B's band mixed down (-OFF_HZ) and summed 5 to 25 kHz.
   While B has a seam armed: a sample under a tenth of the 12 before it, those
   12 steady and in phase, is the seam; the 12 after it (2 guard each side)
   give the step, less the rotation the before-window's two halves predict. */
#define CD_W 12
typedef struct {
    unsigned acc_n;
    float ar, ai, nr, ni, wr, wi, hz_set;
    float zr[64], zi[64];
    unsigned zn;
    uint8_t st;                      /* 0 look, 1 in the dip, 2 after it */
    int seam;
    float br, bi, rot;               /* before-window sum, predicted rad per z sample */
    unsigned dip_at, skip, post;
    float sr, si;
} cohdet_t;
EXT_RAM_BSS_ATTR static cohdet_t s_cd;
static float s_cd_hz = OFF_HZ;   /* B's carrier above A's centre */
static void coh_det_reset(void) { memset(&s_cd, 0, sizeof s_cd); s_cd.seam = -1; }

static void coh_feed(const int16_t *iq, size_t pairs)
{
    cohdet_t *d = &s_cd;
    if (d->hz_set != s_cd_hz) {
        const float w = -2 * (float)M_PI * s_cd_hz / A_RATE;
        d->wr = cosf(w); d->wi = sinf(w); d->nr = 1; d->ni = 0; d->hz_set = s_cd_hz;
    }
    coh_t *s = &s_coh_st;
    for (size_t i = 0; i < pairs; i++) {
        const float x = iq[2 * i], y = iq[2 * i + 1], c = d->nr, sn = d->ni;
        d->ar += x * c - y * sn; d->ai += x * sn + y * c;
        d->nr = c * d->wr - sn * d->wi; d->ni = c * d->wi + sn * d->wr;
        if (++d->acc_n < 5) continue;
        { const float g = 1.0f / sqrtf(d->nr * d->nr + d->ni * d->ni); d->nr *= g; d->ni *= g; }
        const float zr = d->ar, zi = d->ai;
        d->ar = d->ai = 0; d->acc_n = 0;
        const unsigned at = d->zn++;
        d->zr[at & 63] = zr; d->zi[at & 63] = zi;
        const int armed = atomic_load(&s->armed);
        if (armed < 0) { d->st = 0; continue; }
        if (d->seam != armed) { d->seam = armed; d->st = 0; }
        const float p = zr * zr + zi * zi;
        if (d->st == 0) {
            if (at < CD_W + 3) continue;
            float pw = 0, sr = 0, si = 0, h1r = 0, h1i = 0, h2r = 0, h2i = 0;
            for (unsigned k = 0; k < CD_W; k++) {
                const unsigned j = (at - 2 - CD_W + k) & 63;
                pw += d->zr[j] * d->zr[j] + d->zi[j] * d->zi[j];
                sr += d->zr[j]; si += d->zi[j];
                if (k < CD_W / 2) { h1r += d->zr[j]; h1i += d->zi[j]; } else { h2r += d->zr[j]; h2i += d->zi[j]; }
            }
            if (pw <= 0 || p > 0.1f * pw / CD_W) continue;
            if (sr * sr + si * si < 0.8f * CD_W * pw) continue;   /* not a steady phasor: data, not the hold */
            d->br = sr; d->bi = si;
            d->rot = atan2f(h2i * h1r - h2r * h1i, h2r * h1r + h2i * h1i) / (CD_W / 2);
            d->dip_at = at; d->st = 1;
        } else if (d->st == 1) {
            if (p > 0.5f * (d->br * d->br + d->bi * d->bi) / (CD_W * CD_W)) { d->st = 2; d->skip = 2; d->post = 0; d->sr = d->si = 0; }
            else if (at - d->dip_at > 50) d->st = 0;           /* 2 ms dark: not a seam */
        } else if (d->st == 2) {
            if (d->skip) { d->skip--; continue; }
            d->sr += zr; d->si += zi;
            if (++d->post < CD_W) continue;
            /* centres: before at dip_at - 2 - CD_W/2, after at now - CD_W/2 */
            const float span = (float)(at - CD_W / 2) - (float)(d->dip_at - 2 - CD_W / 2);
            float st = atan2f(d->si * d->br - d->sr * d->bi, d->sr * d->br + d->si * d->bi) - d->rot * span;
            while (st > (float)M_PI) st -= 2 * (float)M_PI;
            while (st < -(float)M_PI) st += 2 * (float)M_PI;
            const int flip = fabsf(st) > (float)M_PI / 2;
            if (armed < COH_LOG) s->step[armed] = (int16_t)lrintf(st * 180.0f / (float)M_PI);
            atomic_store(&s->verdict, (armed << 1) | flip);
            d->st = 3;
        }
    }
}

static void cap_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    cap_t *c = ctx;
    if (data && s_coh) coh_feed((const int16_t *)data, bytes / 4);
    if (!data || !atomic_load(&c->armed)) return;
    unsigned n = atomic_load(&c->n);
    size_t pairs = bytes / 4;
    if (pairs > c->cap - n) pairs = c->cap - n;
    memcpy(c->iq + 2 * n, data, pairs * 4);
    atomic_store(&c->n, n + (unsigned)pairs);
}

/* B's band to baseband at Z_RATE: mix by -OFF_HZ, 81-tap Blackman low-pass
   (flat to ~8 kHz, -74 dB past ~16.5 kHz), every 5th. A plain average of 5
   let a sigma-delta's noise near 25 kHz fold back over the voice band. */
#define TZ_N 81
static size_t to_z(const int16_t *iq, size_t pairs, float *z)
{
    static float tc[25], ts[25], h[TZ_N];
    if (h[TZ_N / 2] == 0) {
        for (int i = 0; i < 25; i++) { tc[i] = cosf(2 * (float)M_PI * 2 * i / 25); ts[i] = -sinf(2 * (float)M_PI * 2 * i / 25); }
        float sum = 0;
        const float fc = 9000.0f / A_RATE;
        for (int n = 0; n < TZ_N; n++) {
            const float t = (float)(n - TZ_N / 2);
            const float w = 0.42f - 0.5f * cosf(2 * (float)M_PI * n / (TZ_N - 1)) + 0.08f * cosf(4 * (float)M_PI * n / (TZ_N - 1));
            h[n] = w * (t == 0 ? 2 * fc : sinf(2 * (float)M_PI * fc * t) / ((float)M_PI * t));
            sum += h[n];
        }
        for (int n = 0; n < TZ_N; n++) h[n] /= sum;
    }
    size_t m = 0;
    for (size_t i = 0; i + TZ_N <= pairs; i += 5) {
        float r = 0, q = 0;
        int t = (int)(i % 25);
        for (int k = 0; k < TZ_N; k++) {
            const float a = iq[2 * (i + k)], b = iq[2 * (i + k) + 1];
            r += h[k] * (a * tc[t] - b * ts[t]);
            q += h[k] * (a * ts[t] + b * tc[t]);
            if (++t == 25) t = 0;
        }
        z[2 * m] = r; z[2 * m + 1] = q; m++;
    }
    return m;
}

/* Hann-windowed power at f (Hz) over z[0..n). */
static float zpow(const float *z, size_t n, float f)
{
    const float w = -2 * (float)M_PI * f / Z_RATE, v = 2 * (float)M_PI / (float)(n - 1);
    float cr = 1, ci = 0, sr = 0, si = 0, hr = 1, hi = 0;
    const float dr = cosf(w), di = sinf(w), er = cosf(v), ei = sinf(v);
    for (size_t i = 0; i < n; i++) {
        const float h = 0.5f - 0.5f * hr;                    /* Hann, cos by rotation */
        const float a = z[2 * i] * h, b = z[2 * i + 1] * h;
        sr += a * cr - b * ci; si += a * ci + b * cr;
        float t = cr * dr - ci * di; ci = cr * di + ci * dr; cr = t;
        t = hr * er - hi * ei; hi = hr * ei + hi * er; hr = t;
        if ((i & 1023) == 1023) {
            float k = 1.0f / sqrtf(cr * cr + ci * ci); cr *= k; ci *= k;
            k = 1.0f / sqrtf(hr * hr + hi * hi); hr *= k; hi *= k;
        }
    }
    return sr * sr + si * si;
}

static void b64_line(unsigned idx, const uint8_t *p, size_t n)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char out[80];
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out[o++] = T[v >> 18 & 63]; out[o++] = T[v >> 12 & 63];
        out[o++] = i + 1 < n ? T[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? T[v & 63] : '=';
    }
    out[o] = 0;
    printf("B64 %u %s\n", idx, out);
}

/* ---- the test --------------------------------------------------------------- */

static bool s_polar = false;      /* predistortion: needed at 32000, not at 64000 */
static int16_t *s_sp;
static unsigned s_sp_cap;
static atomic_uint s_sp_n;
static void sp_tap(const int16_t *pcm, int n)
{
    unsigned k = atomic_load(&s_sp_n);
    for (int i = 0; i < n && k < s_sp_cap; i++) s_sp[k++] = pcm[i];
    atomic_store(&s_sp_n, k);
}

/* Hole punching (measured on QPSK): where the envelope
   dips under rmin the chip loses track of the phase (each two-tone null cost ~5 degrees here,
   a lasting +15 Hz). Samples under rmin go out at rmin, their phase carried across the dip
   in a straight line from the sample before to the one after. Returns the samples moved. */
static int s_hole = 0;               /* rmin as a percent of PEAK; 0 = off */
static unsigned hole_punch(float *z, size_t n, float rmin)
{
    unsigned moved = 0;
    const float r2 = rmin * rmin;
    for (size_t a = 0; a < n; a++) {
        if (z[2 * a] * z[2 * a] + z[2 * a + 1] * z[2 * a + 1] >= r2) continue;
        size_t b = a;
        while (b < n && z[2 * b] * z[2 * b] + z[2 * b + 1] * z[2 * b + 1] < r2) b++;
        /* phase from the last good sample before to the first good one after */
        const float p0 = a ? atan2f(z[2 * (a - 1) + 1], z[2 * (a - 1)]) : (b < n ? atan2f(z[2 * b + 1], z[2 * b]) : 0);
        const float p1 = b < n ? atan2f(z[2 * b + 1], z[2 * b]) : p0;
        float d = p1 - p0;
        while (d > (float)M_PI) d -= 2 * (float)M_PI;
        while (d < -(float)M_PI) d += 2 * (float)M_PI;
        const float span = (float)(b - a + 1);
        for (size_t j = a; j < b; j++) {
            const float p = p0 + d * (float)(j - a + 1) / span;
            z[2 * j] = rmin * cosf(p); z[2 * j + 1] = rmin * sinf(p);
            moved++;
        }
        a = b;
    }
    return moved;
}

static int cmd_test(uint32_t hz, bool usb, int dbm, const char *say)
{
    const unsigned pilot = AU_RATE / 2, gap1 = AU_RATE / 10, two = AU_RATE, gap2 = AU_RATE / 10, voice_max = 7 * AU_RATE;
    const unsigned n_au_max = pilot + gap1 + two + gap2 + voice_max;
    int16_t *au = ls_mem_plain(heap_caps_calloc(n_au_max, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ssb_t *s = heap_caps_malloc(sizeof(ssb_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    cap_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int8_t *iq = NULL;
    float *z = NULL;
    int rc = 1;
    if (!au || !s || !c) { printf("lrb ssb: out of memory\n"); goto done; }
    unsigned n_au = 0;
    for (unsigned i = 0; i < pilot; i++) au[n_au++] = (int16_t)(12000 * sinf(2 * (float)M_PI * 1000 * i / AU_RATE));
    n_au += gap1;
    for (unsigned i = 0; i < two; i++)
        au[n_au++] = (int16_t)(6000 * (sinf(2 * (float)M_PI * 700 * i / AU_RATE) + sinf(2 * (float)M_PI * 1900 * i / AU_RATE)));
    n_au += gap2;
    const unsigned voice_at = n_au;
    if (say && *say && speech_available()) {
        s_sp = au + n_au; s_sp_cap = voice_max; atomic_store(&s_sp_n, 0);
        speech_set_tap(sp_tap);
        (void)speech_say(say);
        unsigned last = 0;
        int64_t still = esp_timer_get_time();
        while (esp_timer_get_time() - still < 600000 && atomic_load(&s_sp_n) < voice_max) {
            vTaskDelay(pdMS_TO_TICKS(50));
            const unsigned now = atomic_load(&s_sp_n);
            if (now != last) { last = now; still = esp_timer_get_time(); }
        }
        speech_set_tap(NULL);
        speech_cancel();
        n_au += atomic_load(&s_sp_n);
    } else {
        float ph = 0;
        for (unsigned i = 0; i < 3 * AU_RATE; i++) {
            ph += 2 * (float)M_PI * (300.0f + 2400.0f * i / (3 * AU_RATE)) / AU_RATE;
            if (ph > 2 * (float)M_PI) ph -= 2 * (float)M_PI;
            au[n_au++] = (int16_t)(12000 * sinf(ph));
        }
    }
    /* modulate it all up front */
    const size_t n_pairs = (size_t)n_au * (IQ_RATE / AU_RATE);
    iq = heap_caps_malloc(n_pairs * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    float *zf = ls_mem_plain(heap_caps_malloc(n_pairs * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    float *pa = ls_mem_plain(heap_caps_malloc(n_pairs * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    float *pd = ls_mem_plain(heap_caps_malloc(n_pairs * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!iq || !zf || !pa || !pd) { free(zf); free(pa); free(pd); printf("lrb ssb: out of memory\n"); goto done; }
    ssb_init(s, usb);
    int64_t t0 = esp_timer_get_time();
    ssb_run(s, au, n_au, zf);
    polar_stats_t ps = { 0 };
    sd_stats_t sds = { 0 };
    if (s_polar) polar_fix(zf, n_pairs, iq, pa, pd, &ps);
    else if (s_sd) sd_mod(zf, n_pairs, iq, usb ? 1550.0f : -1550.0f, &sds);
    else {
        if (s_hole > 0) printf("lrb ssb: hole %d%%: %u samples lifted to radius %.1f\n", s_hole,
                               hole_punch(zf, n_pairs, s_hole * PEAK / 100.0f), (double)(s_hole * PEAK / 100.0f));
    }
    if (!s_polar && !s_sd) for (size_t k = 0; k < n_pairs; k++) {
        float a = zf[2 * k], b = zf[2 * k + 1];
        const float m = sqrtf(a * a + b * b);
        if (m > 56.0f) { a *= 56.0f / m; b *= 56.0f / m; }
        iq[2 * k] = (int8_t)lrintf(a); iq[2 * k + 1] = (int8_t)lrintf(b);
    }
    const double mod_ms = (esp_timer_get_time() - t0) / 1000.0;
    free(zf); free(pa); free(pd);
    if (!s_polar && s_sd)
        printf("lrb ssb: sigma-delta order %d, peak %.0f: levels %u/%u/%u/%u/%u, %u phase steps limited (slew %.0f, acc %.0f, "
               "spin %.0f deg), error peak %.1f\n", s_sd, (double)s_sd_pk, sds.lv[0], sds.lv[1], sds.lv[2], sds.lv[3], sds.lv[4],
               sds.slewed, (double)s_sd_slew, (double)s_sd_acc, (double)s_sd_spin, (double)sds.emax);
    if (s_polar) printf("lrb ssb: polar fix: %u phase steps over 35 deg spread (widest %u samples), %u samples on the "
                        "amplitude floor, %u steps over 50 deg left after rounding\n", ps.spread, ps.widest, ps.floored, ps.left);
    printf("lrb ssb: %s, %.2f s of audio (pilot 1 kHz, two-tone 700+1900, %s), %u I/Q pairs at %u/s, "
           "modulator %.1f ms (%.0f%% of real time), B %.4f MHz %d dBm\n",
           usb ? "USB" : "LSB", n_au / (double)AU_RATE, (say && *say) ? "speech" : "glide", (unsigned)n_pairs, IQ_RATE,
           mod_ms, mod_ms / (n_au * 1000.0 / AU_RATE) * 100, hz / 1e6, dbm);
    /* A: raw I/Q, 10 kHz under B */
    const double secs = n_pairs / (double)IQ_RATE;
    c->cap = (unsigned)((secs + 0.8) * A_RATE);
    c->iq = heap_caps_malloc((size_t)c->cap * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c->iq) { printf("lrb ssb: no room for %.1f MB of capture\n", c->cap * 4 / 1e6); goto done; }
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb ssb: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    if (lr_wf_start_consumer(hz - OFF_HZ, cap_consume, c) != ESP_OK) printf("lrb ssb: radio A capture did not start\n");
    else {
        vTaskDelay(pdMS_TO_TICKS(300));
        atomic_store(&c->armed, true);
        vTaskDelay(pdMS_TO_TICKS(150));
        size_t sent = 0;
        if (iqs_open(hz, IQ_RATE, dbm) != 0) printf("lrb ssb: B did not start\n");
        else {
            sent = iqs_push(iq, n_pairs);
            while (sent < n_pairs && !atomic_load(&s_q.done)) {
                vTaskDelay(pdMS_TO_TICKS(20));
                sent += iqs_push(iq + 2 * sent, n_pairs - sent);
            }
            iqs_close();
        }
        vTaskDelay(pdMS_TO_TICKS(200));
        atomic_store(&c->armed, false);
        lr_wf_stats st;
        lr_wf_stop_if_stats(cap_consume, c, &st);
        printf("lrb ssb: B %s (%d) after %.3f s keyed, %u re-keys (SetTx at most %lld us after TX_DONE), "
               "%llu silence pairs fed for a dry ring, FIFO low %u, %u refills\n",
               s_q.err ? "error" : "done", s_q.err, (s_q.t_end - s_q.t_keyed) / 1e6, s_q.restarts,
               (long long)s_q.cmd_max, (unsigned long long)s_q.zero_pairs, s_q.min_level, s_q.refills);
        /* analysis */
        const unsigned na = atomic_load(&c->n);
        z = ls_mem_plain(heap_caps_malloc((size_t)(na / 5 + 1) * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!z) { printf("lrb ssb: out of memory\n"); goto stop; }
        const size_t nz = to_z(c->iq, na, z);
        float pmax = 0;
        for (size_t i = 0; i < nz; i++) { const float p = z[2 * i] * z[2 * i] + z[2 * i + 1] * z[2 * i + 1]; if (p > pmax) pmax = p; }
        size_t on = 0;
        while (on < nz && z[2 * on] * z[2 * on] + z[2 * on + 1] * z[2 * on + 1] < pmax * 0.01f) on++;
        /* pilot: 50..450 ms after B came up */
        const size_t p0 = on + Z_RATE / 20, pn = Z_RATE * 2 / 5;
        const float sgn = usb ? 1.0f : -1.0f;
        float best = 0, fp = 0;
        if (p0 + pn < nz) {
            for (float f = -2500; f <= 2500; f += 10) { const float p = zpow(z + 2 * p0, pn, f); if (p > best) { best = p; fp = f; } }
            for (float f = fp - 10; f <= fp + 10; f += 1) { const float p = zpow(z + 2 * p0, pn, f); if (p > best) { best = p; fp = f; } }
            const float dc = fp - sgn * 1000.0f;
            float img = 0, car = 0;
            for (float f = -15; f <= 15; f += 1) {
                const float a = zpow(z + 2 * p0, pn, dc - sgn * 1000.0f + f), b = zpow(z + 2 * p0, pn, dc + f);
                if (a > img) img = a;
                if (b > car) car = b;
            }
            /* two-tone: third-order products at 700-1200=-500 and 1900+1200=3100 Hz */
            const size_t t0z = on + (size_t)((pilot + gap1) / (double)AU_RATE * Z_RATE) + Z_RATE / 10, tn = Z_RATE / 2;
            float w1 = 0, w2 = 0, i3a = 0, i3b = 0, sh1 = 0, sh2 = 0;
            if (t0z + tn < nz) {
                for (float f = -60; f <= 60; f += 2) {
                    const float a = zpow(z + 2 * t0z, tn, dc + sgn * 700 + f), b = zpow(z + 2 * t0z, tn, dc + sgn * 1900 + f);
                    if (a > w1) { w1 = a; sh1 = f; }
                    if (b > w2) { w2 = b; sh2 = f; }
                }
                const float sh = (sh1 + sh2) / 2;
                for (float f = -6; f <= 6; f += 2) {
                    const float a = zpow(z + 2 * t0z, tn, dc + sgn * -500 + sh + f), b = zpow(z + 2 * t0z, tn, dc + sgn * 3100 + sh + f);
                    if (a > i3a) i3a = a;
                    if (b > i3b) i3b = b;
                }
                printf("lrb ssb: two-tone came out %+.0f / %+.0f Hz off (700 / 1900 Hz)\n", (double)(sgn * sh1), (double)(sgn * sh2));
                /* the strongest lines over +-4 kHz in that window, against the pilot */
                {
                    float pf[6] = { 0 }, pv[6] = { 0 };
                    float prev2 = 0, prev1 = 0;
                    for (float f = -4000; f <= 4010; f += 10) {
                        const float p = f <= 4000 ? zpow(z + 2 * t0z, tn, dc + f) : 0;
                        if (prev1 > prev2 && prev1 >= p) {         /* a local peak at f - 10 */
                            int k = 5;
                            if (prev1 > pv[5]) {
                                while (k > 0 && prev1 > pv[k - 1]) { pv[k] = pv[k - 1]; pf[k] = pf[k - 1]; k--; }
                                pv[k] = prev1; pf[k] = f - 10;
                            }
                        }
                        prev2 = prev1; prev1 = p;
                    }
                    const float pq = zpow(z + 2 * p0, tn, fp);
                    printf("lrb ssb: two-tone lines (Hz from carrier, dB to the pilot):");
                    for (int k = 0; k < 6; k++) printf(" %+.0f/%.1f", (double)pf[k], 10 * log10((double)pv[k] / pq));
                    printf("\n");
                }
            }
            printf("lrb ssb: pilot at %+.0f Hz from B's nominal centre (carrier offset %+.0f Hz); opposite sideband %.1f dB "
                   "down, carrier %.1f dB down; two-tone %.1f/%.1f dB, third-order products %.1f / %.1f dBc\n",
                   (double)fp, (double)dc, 10 * log10f(best / (img + 1e-9f)), 10 * log10f(best / (car + 1e-9f)),
                   10 * log10f(w1 + 1e-9f) - 10 * log10f(best), 10 * log10f(w2 + 1e-9f) - 10 * log10f(best),
                   10 * log10f((i3a + 1e-9f) / (w1 + 1e-9f)), 10 * log10f((i3b + 1e-9f) / (w2 + 1e-9f)));
            /* silence after the pilot (gap1): what B sends with no audio */
            {
                const size_t g0 = on + (size_t)(pilot / (double)AU_RATE * Z_RATE) + Z_RATE / 50, gn = Z_RATE * 3 / 50;
                if (g0 + gn < nz) {
                    double pg = 0, pp = 0;
                    for (size_t i = 0; i < gn; i++) {
                        pg += z[2 * (g0 + i)] * z[2 * (g0 + i)] + z[2 * (g0 + i) + 1] * z[2 * (g0 + i) + 1];
                        pp += z[2 * (p0 + i)] * z[2 * (p0 + i)] + z[2 * (p0 + i) + 1] * z[2 * (p0 + i) + 1];
                    }
                    float cg = 0;
                    for (float f = -15; f <= 15; f += 1) { const float a = zpow(z + 2 * g0, gn, dc + f); if (a > cg) cg = a; }
                    const float pq = zpow(z + 2 * p0, gn, fp);
                    double gin = 0; int gn_ = 0;
                    for (float f = 300; f <= 2800; f += 50) { gin += zpow(z + 2 * g0, gn, dc + sgn * f); gn_++; }
                    printf("lrb ssb: silence: all of it %.1f dB under the pilot, carrier %.1f dB under, voice band %.1f dB under "
                           "(per %.0f Hz bin)\n", 10 * log10(pp / (pg + 1e-9)), 10 * log10f(pq / (cg + 1e-9f)),
                           10 * log10(pq / (gin / gn_ + 1e-12)), (double)Z_RATE / gn);
                }
            }
            /* in-band noise under the pilot: 300-2800 Hz in 50 Hz steps, the pilot +-100 Hz left out */
            {
                double ns = 0; int nn = 0;
                for (float f = 300; f <= 2800; f += 50) { if (fabsf(f - 1000) < 100) continue; ns += zpow(z + 2 * p0, pn, dc + sgn * f); nn++; }
                printf("lrb ssb: pilot over the in-band noise %.1f dB (per %.1f Hz bin)\n", 10 * log10(best / (ns / nn + 1e-12)),
                       (double)Z_RATE / pn);
            }
            /* splatter over the voice part: power per 100 Hz in the voice band, the other
               sideband and above it, as B sent it (dc removed) */
            {
                const size_t v0 = on + (size_t)(voice_at / (double)AU_RATE * Z_RATE), vn = Z_RATE * 2;
                if (v0 + vn < nz) {
                    double in = 0, opp = 0, up = 0; int ni = 0, no = 0, nu = 0;
                    for (float f = 100; f <= 6000; f += 100) {
                        const double a = zpow(z + 2 * v0, vn, dc + sgn * f), b = zpow(z + 2 * v0, vn, dc - sgn * f);
                        if (f >= 300 && f <= 2800) { in += a; ni++; }
                        if (f >= 3200) { up += a; nu++; }
                        if (f >= 300) { opp += b; no++; }
                    }
                    double far = 0; int nf = 0;
                    for (float f = 6000; f <= 11000; f += 250) { far += zpow(z + 2 * v0, vn, dc + f) + zpow(z + 2 * v0, vn, dc - f); nf += 2; }
                    printf("lrb ssb: voice 2 s: other sideband %.1f dB under the voice band, 3.2-6 kHz %.1f dB under, "
                           "6-11 kHz either side %.1f dB under (per Hz)\n",
                           10 * log10(in / ni / (opp / no + 1e-12)), 10 * log10(in / ni / (up / nu + 1e-12)),
                           10 * log10(in / ni / (far / nf + 1e-12)));
                }
            }
            /* re-key gaps: 0.5 ms bins under 5% of the running level */
            printf("lrb ssb: dropouts (s / ms):");
            int gaps = 0;
            const size_t bin = Z_RATE / 2000;
            size_t g_at = 0; int g_len = 0;
            for (size_t b = on; b + bin <= nz; b += bin) {
                float p = 0, ref = 0;
                for (size_t i = b; i < b + bin; i++) p += z[2 * i] * z[2 * i] + z[2 * i + 1] * z[2 * i + 1];
                const size_t r0 = b > (size_t)Z_RATE / 20 ? b - Z_RATE / 20 : on;
                for (size_t i = r0; i < b; i += 5) ref += z[2 * i] * z[2 * i] + z[2 * i + 1] * z[2 * i + 1];
                ref = ref / ((b - r0) / 5 + 1) * bin;
                const bool low = ref > pmax * 0.02f * bin && p < ref * 0.05f;
                if (low) { if (!g_len) g_at = b; g_len++; }
                else if (g_len) { if (gaps < 16) printf(" %.3f/%.1f", (g_at - on) / (double)Z_RATE, g_len * 0.5); gaps++; g_len = 0; }
            }
            printf("%s\n", gaps ? "" : " none");
            if (s_zdump) {
                /* A's view of B at 25 kHz complex, carrier offset removed later on the host: int16 I,Q, B64 lines */
                size_t zn = nz - on;
                if (zn > (size_t)Z_RATE * 9 / 2) zn = (size_t)Z_RATE * 9 / 2;
                printf("ZIQ begin %u %u %.1f\n", (unsigned)zn, (unsigned)Z_RATE, (double)dc);
                int16_t blk[28];
                for (size_t k = 0, idx = 0; k < zn; k += 14, idx++) {
                    const size_t m = zn - k < 14 ? zn - k : 14;
                    for (size_t j = 0; j < m; j++) {
                        const float a = z[2 * (on + k + j)], b = z[2 * (on + k + j) + 1];
                        blk[2 * j] = (int16_t)(a > 32767 ? 32767 : a < -32767 ? -32767 : lrintf(a));
                        blk[2 * j + 1] = (int16_t)(b > 32767 ? 32767 : b < -32767 ? -32767 : lrintf(b));
                    }
                    b64_line((unsigned)idx, (const uint8_t *)blk, m * 4);
                }
                printf("ZIQ end\n");
            }
            /* demodulate: shift by -dc, low-pass 3 kHz, /2 -> 12.5 kHz, the real part */
            const size_t n_out = (nz - on) / 2;
            int16_t *pcm = (int16_t *)c->iq;          /* reuse */
            static float lp[63];
            float sum = 0;
            for (int n = 0; n < 63; n++) {
                const float t = (float)(n - 31), fc = 3000.0f / Z_RATE;
                lp[n] = (0.54f - 0.46f * cosf(2 * (float)M_PI * n / 62)) * (t == 0 ? 2 * fc : sinf(2 * (float)M_PI * fc * t) / ((float)M_PI * t));
                sum += lp[n];
            }
            for (int n = 0; n < 63; n++) lp[n] /= sum;
            {   /* shift by -dc in place; only the real part is wanted after it */
                const float w = -2 * (float)M_PI * dc / Z_RATE;
                const float dr = cosf(w), di = sinf(w);
                float cr = 1, ci = 0;
                for (size_t i = on; i < nz; i++) {
                    z[2 * i] = z[2 * i] * cr - z[2 * i + 1] * ci;
                    const float t = cr * dr - ci * di; ci = cr * di + ci * dr; cr = t;
                    if ((i & 1023) == 1023) { const float k = 1.0f / sqrtf(cr * cr + ci * ci); cr *= k; ci *= k; }
                }
            }
            float pk = 1;
            for (size_t k = 0; k < n_out; k++) {
                const size_t ctr = on + 2 * k;
                float ar = 0;
                for (int n = 0; n < 63; n++) {
                    const long i = (long)ctr - 31 + n;
                    if (i >= (long)on && i < (long)nz) ar += lp[n] * z[2 * i];
                }
                ((float *)c->iq)[k] = ar;               /* USB and LSB alike: the real part; c->iq has room */
                if (fabsf(ar) > pk) pk = fabsf(ar);
            }
            const float g = 20000.0f / pk;
            for (size_t k = 0; k < n_out; k++) pcm[k] = (int16_t)lrintf(((float *)c->iq)[k] * g);
            printf("lrb ssb: demodulated %.2f s at 12.5 kHz (voice from %.2f s)\n", n_out / 12500.0, voice_at / (double)AU_RATE);
            if (s_nowav) { rc = 0; goto stop; }
            printf("REC8K begin %u 12500\n", (unsigned)n_out);
            const uint8_t *b = (const uint8_t *)pcm;
            for (size_t off = 0, idx = 0; off < n_out * 2; off += 57, idx++)
                b64_line((unsigned)idx, b + off, n_out * 2 - off < 57 ? n_out * 2 - off : 57);
            printf("REC8K end\n");
            rc = 0;
        } else printf("lrb ssb: A heard nothing usable (%u pairs, on at %u)\n", na, (unsigned)on);
    }
stop:
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
done:
    if (c) free(c->iq);
    free(c); free(z); free(iq); free(s); free(au);
    return rc;
}

/* AM/AM and AM/PM of the I/Q path: a +1 kHz tone, each 20 ms step 10 ms at the
   reference radius 40 and then 10 ms at the radius under test (2, 4 ... 56).
   Each test is read against the references on both sides of it, so A's LO
   drift and any gain step on A cancel. The result is kept for predistortion. */
#define AM_STEPS 28
static float s_am_gain[AM_STEPS + 1];   /* output/input at radius 2k, x of radius 40; [0] unused */
static float s_am_ph[AM_STEPS + 1];     /* phase at radius 2k against radius 40, radians */
static bool s_am_valid;
static float s_am_out[AM_STEPS + 1];    /* output at step s, radius-40 = 40 */
static unsigned s_am_step = 2;          /* radius step of the sweep: 2 (to 56) or 4 (to 112) */
static unsigned s_am_r0 = 0;
static bool s_am_fsweep;
static int s_am_dbm = 0;               /* amam TX power, -9..0 dBm (power byte 2 x dBm) */                /* fsweep: radius 44 throughout, the tone at 500 Hz x (s + 1) in step s */            /* radius of step s is s_am_r0 + s_am_step * (s + 1); fine: -1 + 1 * (s + 1) */

static int cmd_amam(uint32_t hz, int dbm)
{
    const unsigned steps = AM_STEPS, per = IQ_RATE / 50, half = per / 2, lead = IQ_RATE / 10;
    const size_t n_pairs = lead + (size_t)steps * per + half + IQ_RATE / 20;
    int8_t *iq = heap_caps_calloc(n_pairs, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    cap_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    float *z = NULL;
    int rc = 1;
    if (!iq || !c) { printf("lrb ssb: out of memory\n"); goto done; }
    float ph = 0;
    for (size_t k = 0; k < n_pairs; k++) {
        float r = 0;
        if (k < lead) r = 40;
        else {
            const size_t j = k - lead, s = j / per;
            if (s < steps) r = j % per < half ? 40.0f : (float)((int)s_am_r0 + (int)(s_am_step * (s + 1)));
            else if (j - (size_t)steps * per < half) r = 40;    /* the closing reference */
        }
        iq[2 * k] = (int8_t)lrintf(r * cosf(ph)); iq[2 * k + 1] = (int8_t)lrintf(r * sinf(ph));
        float fk = 1000.0f;
        if (s_am_fsweep) {
            r = k < lead + (size_t)steps * per ? 44.0f : 0;
            fk = k < lead ? 1000.0f : 500.0f * (float)((k - lead) / per + 1) * (s_am_r0 ? -1.0f : 1.0f);
        }
        ph += 2 * (float)M_PI * fk / IQ_RATE;
        if (ph > (float)M_PI) ph -= 2 * (float)M_PI;
        if (ph < -(float)M_PI) ph += 2 * (float)M_PI;
    }
    c->cap = (unsigned)((n_pairs / (double)IQ_RATE + 0.8) * A_RATE);
    c->iq = heap_caps_malloc((size_t)c->cap * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c->iq) { printf("lrb ssb: out of memory\n"); goto done; }
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb ssb: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    if (lr_wf_start_consumer(hz - OFF_HZ, cap_consume, c) != ESP_OK) printf("lrb ssb: radio A capture did not start\n");
    else {
        vTaskDelay(pdMS_TO_TICKS(300));
        atomic_store(&c->armed, true);
        vTaskDelay(pdMS_TO_TICKS(150));
        const int qo = iqs_open(hz, IQ_RATE, dbm);
        if (qo) printf("lrb ssb gap: B stream did not open (%d)\n", qo);
        if (qo == 0) {
            size_t sent = iqs_push(iq, n_pairs);
            while (sent < n_pairs && !atomic_load(&s_q.done)) { vTaskDelay(pdMS_TO_TICKS(20)); sent += iqs_push(iq + 2 * sent, n_pairs - sent); }
            iqs_close();
        }
        vTaskDelay(pdMS_TO_TICKS(200));
        atomic_store(&c->armed, false);
        lr_wf_stats st;
        lr_wf_stop_if_stats(cap_consume, c, &st);
        const unsigned na = atomic_load(&c->n);
        if (na < A_RATE / 2) {
            printf("lrb ssb gap: A captured only %u pairs (session %s), nothing to measure\n", na, esp_err_to_name(st.error));
            goto stop;
        }
        z = ls_mem_plain(heap_caps_malloc((size_t)(na / 5 + 1) * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!z) goto stop;
        const size_t nz = to_z(c->iq, na, z);
        float pmax = 0;
        for (size_t i = 0; i < nz; i++) { const float p = z[2 * i] * z[2 * i] + z[2 * i + 1] * z[2 * i + 1]; if (p > pmax) pmax = p; }
        size_t on = 0;
        while (on < nz && z[2 * on] * z[2 * on] + z[2 * on + 1] * z[2 * on + 1] < pmax * 0.05f) on++;
        const size_t p0 = on + Z_RATE / 100, pn = Z_RATE * 3 / 50;
        float best = 0, fp = 0;
        for (float f = -2500; f <= 2500; f += 10) { const float p = zpow(z + 2 * p0, pn, f); if (p > best) { best = p; fp = f; } }
        for (float f = fp - 10; f <= fp + 10; f += 0.5f) { const float p = zpow(z + 2 * p0, pn, f); if (p > best) { best = p; fp = f; } }
        if (s_am_fsweep) {
            /* each step: where is the strongest line, and how strong against the 1 kHz lead-in */
            const size_t len10 = Z_RATE / 100;
            const float p_ref = zpow(z + 2 * p0, len10, fp);
            printf("lrb ssb fsweep: %u pairs/s, radius 44; asked -> strongest line (Hz from the 1 kHz lead-in's carrier), dB, "
                   "max phase step asked (deg)\n", IQ_RATE);
            const float dc0 = fp - 1000.0f;
            for (unsigned s = 0; s < steps; s++) {
                const size_t a = on + (size_t)((lead + (double)s * per) / IQ_RATE * Z_RATE) + Z_RATE / 200;
                if (a + len10 >= nz) break;
                const float fa = 500.0f * (s + 1) * (s_am_r0 ? -1.0f : 1.0f);
                float bp = 0, bf = 0;
                for (float f = -12000; f <= 12000; f += 50) { const float p = zpow(z + 2 * a, len10, dc0 + f); if (p > bp) { bp = p; bf = f; } }
                const float pa_ = zpow(z + 2 * a, len10, dc0 + fa);
                printf("  %+6.0f -> %+6.0f  %6.1f dB (at the asked %6.1f dB)  %.1f deg/sample\n", (double)fa, (double)bf,
                       10 * log10((double)bp / p_ref), 10 * log10((double)pa_ / p_ref), (double)(fabsf(fa) * 360.0f / IQ_RATE));
            }
            rc = 0;
            goto stop;
        }
        /* complex mean of each 10 ms segment, 2 ms guard each side, after removing the tone */
        const unsigned nseg = 2 * steps + 1;
        float sr[2 * AM_STEPS + 1], si[2 * AM_STEPS + 1];
        const float w = 2 * (float)M_PI * fp / Z_RATE;
        const size_t guard = Z_RATE / 500, len = Z_RATE * 6 / 1000;
        bool ok = true;
        for (unsigned g = 0; g < nseg; g++) {
            const size_t a = on + (size_t)((lead + (double)g * half) / IQ_RATE * Z_RATE) + guard;
            if (a + len >= nz) { ok = false; break; }
            float ar = 0, ai = 0;
            for (size_t i = a; i < a + len; i++) {
                const float t = -w * (float)(i - on);
                const float cr = cosf(t), ci = sinf(t);
                ar += z[2 * i] * cr - z[2 * i + 1] * ci; ai += z[2 * i] * ci + z[2 * i + 1] * cr;
            }
            sr[g] = ar / len; si[g] = ai / len;
        }
        if (!ok) { printf("lrb ssb amam: capture too short\n"); goto stop; }
        /* the references alone: how steady A saw radius 40, and the residual tone error */
        float rmin = 1e30f, rmax = 0, dsum = 0;
        for (unsigned s = 0; s <= steps; s++) {
            const float m = sqrtf(sr[2 * s] * sr[2 * s] + si[2 * s] * si[2 * s]);
            if (m < rmin) rmin = m;
            if (m > rmax) rmax = m;
            if (s) {
                float d = atan2f(si[2 * s], sr[2 * s]) - atan2f(si[2 * s - 2], sr[2 * s - 2]);
                while (d > (float)M_PI) d -= 2 * (float)M_PI;
                while (d < -(float)M_PI) d += 2 * (float)M_PI;
                dsum += d;
            }
        }
        printf("lrb ssb amam: %d dBm (byte %d), %u pairs/s, PA duty %u slices %u, tone %+.1f Hz (+%.2f Hz left over); radius-40 references "
               "%.1f..%.1f dB on A\n", dbm, s_q.power, IQ_RATE, s_q.pa_ds >> 4, s_q.pa_ds & 15, (double)fp,
               (double)(dsum / steps / (2 * (float)M_PI * per / IQ_RATE)), 20 * log10((double)rmin), 20 * log10((double)rmax));
        printf("  radius in -> gain (x of radius 40), out (radius-40 = 40), phase against radius 40 (deg)\n");
        for (unsigned s = 0; s < steps; s++) {
            const float m0 = sqrtf(sr[2 * s] * sr[2 * s] + si[2 * s] * si[2 * s]);
            const float m1 = sqrtf(sr[2 * s + 2] * sr[2 * s + 2] + si[2 * s + 2] * si[2 * s + 2]);
            const float p0r = atan2f(si[2 * s], sr[2 * s]);
            float dp = atan2f(si[2 * s + 2], sr[2 * s + 2]) - p0r;
            while (dp > (float)M_PI) dp -= 2 * (float)M_PI;
            while (dp < -(float)M_PI) dp += 2 * (float)M_PI;
            const float ref_ph = p0r + dp / 2, ref_m = (m0 + m1) / 2;
            const float mt = sqrtf(sr[2 * s + 1] * sr[2 * s + 1] + si[2 * s + 1] * si[2 * s + 1]);
            float pt = atan2f(si[2 * s + 1], sr[2 * s + 1]) - ref_ph;
            while (pt > (float)M_PI) pt -= 2 * (float)M_PI;
            while (pt < -(float)M_PI) pt += 2 * (float)M_PI;
            const float r = (float)((int)s_am_r0 + (int)(s_am_step * (s + 1))), out = 40.0f * mt / (ref_m + 1e-9f);
            /* whole-segment rms against the reference rms: shows a carrier the tone reading cannot */
            float rms_t = 0, rms_r = 0;
            {
                const size_t at = on + (size_t)((lead + (double)(2 * s + 1) * half) / IQ_RATE * Z_RATE) + guard;
                const size_t ar = on + (size_t)((lead + (double)(2 * s) * half) / IQ_RATE * Z_RATE) + guard;
                for (size_t i = 0; i < len; i++) {
                    rms_t += z[2 * (at + i)] * z[2 * (at + i)] + z[2 * (at + i) + 1] * z[2 * (at + i) + 1];
                    rms_r += z[2 * (ar + i)] * z[2 * (ar + i)] + z[2 * (ar + i) + 1] * z[2 * (ar + i) + 1];
                }
                rms_t = 40.0f * sqrtf(rms_t / (rms_r + 1e-9f));
            }
            s_am_gain[s + 1] = r > 0 ? out / r : 0;
            s_am_ph[s + 1] = pt;
            s_am_out[s + 1] = out;
            printf("  r %2u  gain %.3f  out %5.1f  rms %5.1f  phase %+6.1f\n", (unsigned)r, (double)(r > 0 ? out / r : 0), (double)out,
                   (double)rms_t, (double)(pt * 180.0f / (float)M_PI));
        }
        /* runs of steps that came out at the same level (within 4%) */
        printf("lrb ssb amam: levels (out @ radii, phase):");
        for (unsigned s = 0; s < steps;) {
            unsigned e = s + 1;
            const float o = s_am_out[s + 1];
            while (e < steps && fabsf(s_am_out[e + 1] - o) < 0.04f * o) e++;
            printf(" %.1f@%d-%d/%+.0f", (double)o, (int)s_am_r0 + (int)(s_am_step * (s + 1)), (int)s_am_r0 + (int)(s_am_step * e), (double)(s_am_ph[s + 1] * 180.0f / (float)M_PI));
            s = e;
        }
        printf("\n");
        s_am_valid = true;
        rc = 0;
    }
stop:
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
done:
    if (c) free(c->iq);
    free(c); free(z); free(iq);
    return rc;
}

static int s_gap_gain = 5;   /* `again N`: radio A's I/Q gain step during the gap meter (0: leave its mode alone) */

/* Re-key gaps: a steady radius-40 tone at +1 kHz through several chained runs;
   A times every dip in the envelope and the phase across it. */
static float s_gap_tone = 1000.0f, s_gap_ph = 0.0f;   /* `tone F` Hz, `ph D` deg: what B sends */

static int cmd_gap(uint32_t hz, int dbm, float secs)
{
    const size_t n_pairs = (size_t)(secs * IQ_RATE);
    int8_t *iq = heap_caps_calloc(n_pairs, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    cap_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    float *z = NULL;
    int rc = 1;
    if (!iq || !c) { printf("lrb ssb: out of memory\n"); goto done; }
    float ph = s_gap_ph * (float)M_PI / 180.0f;
    for (size_t k = 0; k < n_pairs; k++) {
        iq[2 * k] = (int8_t)lrintf(40 * cosf(ph)); iq[2 * k + 1] = (int8_t)lrintf(40 * sinf(ph));
        ph += 2 * (float)M_PI * s_gap_tone / IQ_RATE;
        if (ph > (float)M_PI) ph -= 2 * (float)M_PI;
    }
    c->cap = (unsigned)((secs + 0.8) * A_RATE);
    c->iq = heap_caps_malloc((size_t)c->cap * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c->iq) { printf("lrb ssb: out of memory\n"); goto done; }
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb ssb: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    /* A's gain held: its AGC steps down 9-10 times on B's strong carrier, which read
       as "B loses 5-9 dB after its first re-key" until 12-03 18:48 */
    const int gain_was = s_gap_gain > 0 ? lr20xx_iq_gain_mode_swap(s_gap_gain) : 0;
    if (lr_wf_start_consumer(hz - OFF_HZ, cap_consume, c) != ESP_OK) printf("lrb ssb: radio A capture did not start\n");
    else {
        vTaskDelay(pdMS_TO_TICKS(300));
        atomic_store(&c->armed, true);
        vTaskDelay(pdMS_TO_TICKS(150));
        const int qo = iqs_open(hz, IQ_RATE, dbm);
        if (qo) printf("lrb ssb gap: B stream did not open (%d)\n", qo);
        if (qo == 0) {
            size_t sent = iqs_push(iq, n_pairs);
            while (sent < n_pairs && !atomic_load(&s_q.done)) { vTaskDelay(pdMS_TO_TICKS(20)); sent += iqs_push(iq + 2 * sent, n_pairs - sent); }
            iqs_close();
        }
        vTaskDelay(pdMS_TO_TICKS(200));
        atomic_store(&c->armed, false);
        lr_wf_stats st;
        lr_wf_stop_if_stats(cap_consume, c, &st);
        printf("lrb ssb gap: %u pairs/s, early %d us, ramp %u, fallback %u: %u re-keys, %u old runs still ended, SetTx at most %lld us after TX_DONE\n",
               IQ_RATE, s_early_us, s_ramp, s_fb, s_q.restarts, s_q.early_done, (long long)s_q.cmd_max);
        printf("lrb ssb gap: re-keys by %s (%u line-up without TX_DONE, %u runs fell back to polling)%s; B awake %d%% of core 1; "
               "end code %d\n", s_q.irq_mode || s_q.irq_missed ? "the interrupt line" : "SPI polling", s_q.irq_other,
               s_q.irq_missed, s_repa ? ", PA set again each time" : "", lrb_iqs_awake_pct(), s_q.err);
        printf("lrb ssb gap: from TX_DONE's edge on the line (max): noticed after %lld us, SetTx done after %lld us\n",
               (long long)s_q.edge_seen_max, (long long)s_q.edge_go_max);
        printf("lrb ssb gap: waits ended by notify %u (worst lag behind the ISR %lld us), by tick %u; edges caught by the end spin %u%s\n",
               s_q.woke_notify, (long long)s_q.wake_max, s_q.woke_tick, s_q.spun, s_nospin ? " (spin off)" : "");
        if (s_cnt_rem >= 0) {
            printf("lrb ssb gap: stream end code %d; first re-key poll (us, bytes left in the run, FIFO):", s_q.err);
            for (unsigned k = 0; k < s_cnt_ns; k++) printf(" %ld/%ld/%ld%s", (long)s_cnt_s[k][0], (long)s_cnt_s[k][1], (long)(s_cnt_s[k][2] & 0xFFFF), (s_cnt_s[k][2] & 0x10000) ? "D" : "");
            printf("\n");
            printf("lrb ssb gap: cnt %d: bytes left when SetTx was taken / refused first / counter reads:", s_cnt_rem);
            for (unsigned k = 0; k < s_q.restarts && k < CNT_LOG; k++) printf(" %d/%u/%u", s_cnt_at[k], s_cnt_tries[k] ? s_cnt_tries[k] - 1u : 0u, s_cnt_polls[k]);
            printf("\n");
        }
        const unsigned na = atomic_load(&c->n);
        if (na < A_RATE / 2) {
            printf("lrb ssb gap: A captured only %u pairs (session %s), nothing to measure\n", na, esp_err_to_name(st.error));
            goto stop;
        }
        z = ls_mem_plain(heap_caps_malloc((size_t)(na / 5 + 1) * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!z) goto stop;
        const size_t nz = to_z(c->iq, na, z);
        float pmax = 0;
        for (size_t i = 0; i < nz; i++) { const float p = z[2 * i] * z[2 * i] + z[2 * i + 1] * z[2 * i + 1]; if (p > pmax) pmax = p; }
        size_t on = 0, off = nz;
        while (on < nz && z[2 * on] * z[2 * on] + z[2 * on + 1] * z[2 * on + 1] < pmax * 0.1f) on++;
        while (off > on && z[2 * (off - 1)] * z[2 * (off - 1)] + z[2 * (off - 1) + 1] * z[2 * (off - 1) + 1] < pmax * 0.1f) off--;
        {
            printf("lrb ssb gap: A %u pairs, on %u off %u of %u z; mean power by 0.25 s, dB re peak:", na, (unsigned)on, (unsigned)off, (unsigned)nz);
            for (size_t w0 = 0; w0 + Z_RATE / 4 <= nz; w0 += Z_RATE / 4) {
                double sp = 0;
                for (size_t i = w0; i < w0 + Z_RATE / 4; i++) sp += z[2 * i] * z[2 * i] + z[2 * i + 1] * z[2 * i + 1];
                printf(" %.0f", 10 * log10(sp / (Z_RATE / 4) / pmax + 1e-12));
            }
            printf("\n");
        }
        const size_t p0 = on + Z_RATE / 20, pn = Z_RATE / 5;
        float best = 0, fp = 0;
        for (float f = s_gap_tone - 1500; f <= s_gap_tone + 1500; f += 10) { const float p = zpow(z + 2 * p0, pn, f); if (p > best) { best = p; fp = f; } }
        for (float f = fp - 10; f <= fp + 10; f += 0.25f) { const float p = zpow(z + 2 * p0, pn, f); if (p > best) { best = p; fp = f; } }
        /* the tone's frequency through the key-up, 100 ms windows: drift (B's crystal warming?) */
        printf("lrb ssb gap: tone Hz by time (s):");
        for (size_t w0 = on + Z_RATE / 50; w0 + Z_RATE / 10 < off; w0 += Z_RATE / 4) {
            float bw = 0, fw = fp;
            for (float f = fp - 60; f <= fp + 60; f += 0.5f) { const float p = zpow(z + 2 * w0, Z_RATE / 10, f); if (p > bw) { bw = p; fw = f; } }
            printf(" %.2f:%+.1f", (w0 - on) / (double)Z_RATE, (double)fw);
        }
        printf("\n");
        if (s_cal_f) {   /* 100 ms windows every 50 ms, centred times */
            s_cal_n = 0;
            for (size_t w0 = on; w0 + Z_RATE / 10 < off && s_cal_n < s_cal_cap; w0 += Z_RATE / 20) {
                float bw = 0, fw = fp;
                for (float f = fp - 80; f <= fp + 80; f += 0.5f) { const float p = zpow(z + 2 * w0, Z_RATE / 10, f); if (p > bw) { bw = p; fw = f; } }
                s_cal_f[s_cal_n++] = fw;
            }
        }
        /* level: mean power over the middle; a dip: samples under a quarter of it (-6 dB amplitude) */
        double lvl = 0; size_t nl = 0;
        for (size_t i = on + Z_RATE / 10; i + Z_RATE / 10 < off; i += 7) { lvl += z[2 * i] * z[2 * i] + z[2 * i + 1] * z[2 * i + 1]; nl++; }
        lvl /= nl ? nl : 1;
        const float w = -2 * (float)M_PI * fp / Z_RATE;
        printf("lrb ssb gap: tone %+.1f Hz, %.2f s on; dips (s, us under -6 dB, deepest dB, phase step deg):", (double)fp,
               (off - on) / (double)Z_RATE);
        int dips = 0, clicks = 0;
        double click_db = 0;
        for (size_t i = on + Z_RATE / 100; i + Z_RATE / 100 < off; i++) {
            const float p = z[2 * i] * z[2 * i] + z[2 * i + 1] * z[2 * i + 1];
            if (p >= lvl * 0.25) continue;
            size_t j = i; float pm = p;
            while (j < off && z[2 * j] * z[2 * j] + z[2 * j + 1] * z[2 * j + 1] < lvl * 0.25) {
                const float q = z[2 * j] * z[2 * j] + z[2 * j + 1] * z[2 * j + 1];
                if (q < pm) pm = q;
                j++;
            }
            /* phase of the tone 1 ms before and 1 ms after (0.4 ms guard) */
            float br = 0, bi = 0, ar = 0, ai = 0;
            const size_t g = Z_RATE / 2500, m = Z_RATE / 1000;
            for (size_t k = 0; k < m && i > g + m; k++) {
                const size_t a = i - g - m + k;
                const float t = w * (float)(a - on), cr = cosf(t), ci = sinf(t);
                br += z[2 * a] * cr - z[2 * a + 1] * ci; bi += z[2 * a] * ci + z[2 * a + 1] * cr;
            }
            for (size_t k = 0; k < m && j + g + m < off; k++) {
                const size_t a = j + g + k;
                const float t = w * (float)(a - on), cr = cosf(t), ci = sinf(t);
                ar += z[2 * a] * cr - z[2 * a + 1] * ci; ai += z[2 * a] * ci + z[2 * a + 1] * cr;
            }
            float dp = (atan2f(ai, ar) - atan2f(bi, br)) * 180.0f / (float)M_PI;
            while (dp > 180) dp -= 360;
            while (dp < -180) dp += 360;
            /* `coh`: the same, 15 ms after the dip (past B's hold, A's verdict applied) */
            if (s_coh && dips < 24) {
                float lr = 0, li = 0;
                const size_t l0 = j + Z_RATE * 15 / 1000;
                for (size_t k = 0; k < m && l0 + k < off; k++) {
                    const size_t a = l0 + k;
                    const float t = w * (float)(a - on), cr = cosf(t), ci = sinf(t);
                    lr += z[2 * a] * cr - z[2 * a + 1] * ci; li += z[2 * a] * ci + z[2 * a + 1] * cr;
                }
                float dl = (atan2f(li, lr) - atan2f(bi, br)) * 180.0f / (float)M_PI;
                while (dl > 180) dl -= 360;
                while (dl < -180) dl += 360;
                s_late[dips] = (int16_t)lrintf(dl);
            }
            /* the click: 3-11 kHz off the tone in 8 ms round the dip vs 8 ms 100 ms later */
            if (i > Z_RATE / 250 && i + Z_RATE / 10 + Z_RATE / 125 < off) {
                const size_t L = Z_RATE / 125, a0 = i - L / 2, b0 = a0 + Z_RATE / 10;
                double pd = 0, pr = 0;
                for (float d = 3000; d <= 11000; d += 500) {
                    pd += zpow(z + 2 * a0, L, fp + d) + zpow(z + 2 * a0, L, fp - d);
                    pr += zpow(z + 2 * b0, L, fp + d) + zpow(z + 2 * b0, L, fp - d);
                }
                click_db += 10 * log10(pd / (pr + 1e-12) + 1e-12);
                clicks++;
            }
            if (dips < 24) printf(" %.3f/%u/%.0f/%+.0f", (i - on) / (double)Z_RATE, (unsigned)((j - i) * 1000000u / Z_RATE),
                                  10 * log10((double)pm / lvl + 1e-9), (double)dp);
            dips++;
            i = j + Z_RATE / 100;
        }
        printf("%s (%d)\n", dips ? "" : " none", dips);
        if (s_coh) {
            const coh_t *s = &s_coh_st;
            printf("lrb ssb gap: coh: %u seams, A said 180 at %u, %u without a verdict, longest wait %lld ms\n", s->seam, s->flips,
                   s->timeouts, (long long)(s->wait_max / 1000));
            printf("lrb ssb gap: coh: per seam (A's step deg / B waited ms / step 15 ms on, as measured here):");
            for (unsigned k = 0; k < s->seam && k < COH_LOG && k < 24; k++)
                printf(" %+d/%d/%+d", s->step[k], s->wait_ms[k], k < (unsigned)dips ? s_late[k] : 999);
            printf("\n");
        }        if (s_snap_on && s_snap) {
            const unsigned ns = s_q.restarts < SNAP_SEAMS ? s_q.restarts : SNAP_SEAMS;
            unsigned shown = 0;
            printf("lrb ssb gap: snap: words that differ across the %u re-keys (one value per re-key):\n", ns);
            for (unsigned w = 0; w < SNAP_WORDS && shown < 80; w++) {
                bool diff = false;
                for (unsigned k = 1; k < ns; k++) diff |= s_snap[(size_t)k * SNAP_WORDS + w] != s_snap[w];
                if (!diff) continue;
                printf("  %06lX:", (unsigned long)snap_addr(w));
                for (unsigned k = 0; k < ns; k++) printf(" %08lX", (unsigned long)s_snap[(size_t)k * SNAP_WORDS + w]);
                printf("\n");
                shown++;
            }
        }        printf("lrb ssb gap: B's own phase at each run boundary (last pair, deg):");
        for (unsigned m = 1; m <= 12 && (size_t)m * RUN_N < n_pairs; m++) {
            double q = s_gap_ph + 360.0 * s_gap_tone * ((double)m * RUN_N - 1) / IQ_RATE;
            q = fmod(q, 360.0); if (q > 180) q -= 360; if (q < -180) q += 360;
            printf(" %+.0f", q);
        }
        printf("\n");
        /* the clicks as splatter: mean power 3-11 kHz either side of the tone, vs the tone */
        double sp = 0; int ns = 0;
        const float tone = zpow(z + 2 * (on + Z_RATE / 20), off - on - Z_RATE / 10, fp);
        for (float d = 3000; d <= 11000; d += 500) {
            sp += zpow(z + 2 * (on + Z_RATE / 20), off - on - Z_RATE / 10, fp + d);
            sp += zpow(z + 2 * (on + Z_RATE / 20), off - on - Z_RATE / 10, fp - d);
            ns += 2;
        }
        printf("lrb ssb gap: fade %d us: splatter 3-11 kHz off the tone %.1f dBc (per bin, mean); each boundary %+.1f dB over the quiet floor (%d)\n",
               s_fade_us, 10 * log10(sp / ns / (tone + 1e-12) + 1e-12), clicks ? click_db / clicks : 0.0, clicks);
        rc = 0;
    }
stop:
    if (s_gap_gain > 0) (void)lr20xx_iq_gain_mode_swap(gain_was);
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
done:
    if (c) free(c->iq);
    free(c); free(z); free(iq);
    return rc;
}

float s_dr_settle;                    /* the fit's settling frequency as A sees it (cal only) */
/* y = c - b1 exp(-t/t1) - b2 exp(-t/t2), least squares over a grid of t1, t2 */
static void drift_fit(const float *y, unsigned n, float run_s)
{
    float best = 1e30f, bt1 = 0, bt2 = 0, bc = 0, bb1 = 0, bb2 = 0;
    unsigned used = 0;
    for (float t1 = 0.05f; t1 <= 1.5f; t1 += 0.05f)
        for (float t2 = 0.8f; t2 <= 15.0f; t2 += 0.2f) {
            if (t2 < 2 * t1) continue;
            double S[3][3] = { { 0 } }, B[3] = { 0 };
            unsigned m = 0;
            for (unsigned i = 0; i < n; i++) {
                const float t0 = 0.05f * i, t = t0 + 0.05f;
                const float k = floorf((t0 + 0.1f) / run_s);      /* a re-key inside the window: skip it */
                if (k >= 1 && k * run_s > t0 - 0.002f) continue;
                const double v[3] = { 1.0, -exp(-t / t1), -exp(-t / t2) };
                for (int a = 0; a < 3; a++) { B[a] += v[a] * y[i]; for (int b = 0; b < 3; b++) S[a][b] += v[a] * v[b]; }
                m++;
            }
            /* 3x3 solve (Cramer) */
            const double D = S[0][0] * (S[1][1] * S[2][2] - S[1][2] * S[2][1]) - S[0][1] * (S[1][0] * S[2][2] - S[1][2] * S[2][0]) +
                             S[0][2] * (S[1][0] * S[2][1] - S[1][1] * S[2][0]);
            if (fabs(D) < 1e-12) continue;
            double x[3];
            for (int col = 0; col < 3; col++) {
                double M[3][3];
                for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) M[a][b] = b == col ? B[a] : S[a][b];
                x[col] = (M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                          M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0])) / D;
            }
            double rss = 0;
            for (unsigned i = 0; i < n; i++) {
                const float t0 = 0.05f * i, t = t0 + 0.05f;
                const float k = floorf((t0 + 0.1f) / run_s);
                if (k >= 1 && k * run_s > t0 - 0.002f) continue;
                const double e = y[i] - (x[0] - x[1] * exp(-t / t1) - x[2] * exp(-t / t2));
                rss += e * e;
            }
            if (rss < best) { best = (float)rss; bt1 = t1; bt2 = t2; bc = (float)x[0]; bb1 = (float)x[1]; bb2 = (float)x[2]; used = m; }
        }
    if (!used) { printf("lrb ssb drift: no fit\n"); return; }
    printf("lrb ssb drift: %u windows: %.1f Hz with tau %.2f s + %.1f Hz with tau %.1f s, settling at %+.1f Hz; rms %.2f Hz\n", used,
           (double)bb1, (double)bt1, (double)bb2, (double)bt2, (double)bc, sqrt(best / used));
    if (bb1 > 0 && bb2 > 0) { const float a[2] = { bb1, bb2 }, tt[2] = { bt1, bt2 }; lrb_heat_fit(1, DRIFT_CAL_HZ, 2, a, tt); s_dr_settle = bc; }   /* B's shared model */
    else printf("lrb ssb drift: a cooling term (negative): kept the old model\n");
}

int lrb_ssb_command(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[2], "drift")) {
        const char *op = argc >= 4 ? argv[3] : "";
        if (!strcmp(op, "on")) s_dr_on = true;
        else if (!strcmp(op, "off")) s_dr_on = false;
        else if (!strcmp(op, "set") && argc >= 8)   /* Hz at the cal's 915.01 MHz, into B's shared model */
        {   const float a[2] = { strtof(argv[4], NULL), strtof(argv[6], NULL) }, tt[2] = { strtof(argv[5], NULL), strtof(argv[7], NULL) };
            lrb_heat_fit(1, DRIFT_CAL_HZ, 2, a, tt); }
        else if (!strcmp(op, "cal")) {
            /* from cold: wait until every heat state is under 5% (the slowest
               cools with tau ~27 s, 12-04), 4 min at most */
            lrb_heat_info_t hi;
            lrb_heat_get(1, DRIFT_CAL_HZ, &hi);
            if (hi.idle_s >= 0) {
                float need = 0;
                for (int k = 0; k < LRB_HEAT_N; k++)
                    if (hi.a_hz[k] != 0.0f && hi.x[k] > 0.05f) need = fmaxf(need, hi.c[k] * logf(hi.x[k] / 0.05f));
                need = fminf(need, 240.0f);
                if (need > 0.5f) {
                    printf("lrb ssb drift: B sent %.0f s ago (heat %.2f / %.2f / %.2f); cooling %.0f s more\n", (double)hi.idle_s,
                           (double)hi.x[0], (double)hi.x[1], (double)hi.x[2], (double)need);
                    vTaskDelay(pdMS_TO_TICKS((uint32_t)(need * 1000.0f)));
                }
            }
            const bool was = s_dr_on;
            s_dr_on = false;
            s_cal_cap = 160;
            s_cal_f = ls_mem_plain(heap_caps_malloc(s_cal_cap * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            s_fade_us = s_fade_us ? s_fade_us : 500;
            const int rc = s_cal_f ? cmd_gap(915010000u, 0, 6.0f) : 1;
            if (!rc) drift_fit(s_cal_f, s_cal_n, (float)RUN_N / IQ_RATE);
            lrb_heat_info_t p;   /* the model as the fit left it */
            lrb_heat_get(1, DRIFT_CAL_HZ, &p);
            /* the cooling: 5 s off, then key up again and see how much heat is left */
            const float on1 = (s_q.t_end - s_q.t_keyed) / 1e6f, x2_end = 1.0f - expf(-on1 / p.tau[1]);
            const float c0 = s_cal_n ? s_cal_f[0] : 0;   /* not used below; kept for the print */
            float cold = 0;
            {
                /* the carrier at no heat: the fit's settling less both terms (drift_fit stored them) */
                extern float s_dr_settle;
                cold = s_dr_settle - p.a_hz[0] - p.a_hz[1];
            }
            const int64_t end1 = s_q.t_end;
            vTaskDelay(pdMS_TO_TICKS(5000));
            if (!rc && cmd_gap(DRIFT_CAL_HZ, 0, 1.5f) == 0 && s_cal_n >= 8) {
                const float idle = (s_q.t_keyed - end1) / 1e6f;
                double sum = 0; int m = 0;
                for (unsigned i = 0; i < 8; i++) {
                    const float t = 0.05f * i + 0.05f;
                    const float fast = p.a_hz[0] * (1.0f - expf(-t / p.tau[0]));   /* the fast heat taken as gone */
                    /* y - cold - fast = a2 (1 - (1 - x2_0) e^(-t/t2))  ->  x2_0 */
                    const float r = (s_cal_f[i] - cold - fast) / p.a_hz[1];
                    const float x2_0 = 1.0f - (1.0f - r) / expf(-t / p.tau[1]);
                    sum += x2_0; m++;
                }
                const float x2_0 = (float)(sum / m);
                float c2 = -1.0f;
                if (x2_0 > 0.01f && x2_0 < x2_end) c2 = idle / logf(x2_end / x2_0);
                else if (x2_0 >= x2_end) c2 = 600.0f;
                if (c2 > 0) lrb_heat_set_cool(1, 1, c2);
                printf("lrb ssb drift: after %.1f s on and %.1f s off, %.2f of the slow heat was left (%.2f at the end): it cools with tau %.0f s (c0 %.1f)\n",
                       (double)on1, (double)idle, (double)x2_0, (double)x2_end, (double)c2, (double)c0);
            }
            free(s_cal_f);
            s_cal_f = NULL;
            s_dr_on = was;
        }
        lrb_heat_info_t hi;
        lrb_heat_get(1, DRIFT_CAL_HZ, &hi);
        printf("lrb ssb drift: %s here, B's heat model %s (lrb heat) at 915.01 MHz:", s_dr_on ? "on" : "off", hi.on ? "on" : "off");
        for (int k = 0; k < LRB_HEAT_N; k++)
            if (hi.a_hz[k] != 0.0f) printf(" %s%.1f Hz tau %.2f s (cools %.1f s)", k ? "+ " : "", (double)hi.a_hz[k], (double)hi.tau[k], (double)hi.c[k]);
        printf("\nlrb ssb drift: heat now %.2f / %.2f / %.2f (%.0f s since B sent)\n", (double)hi.x[0], (double)hi.x[1], (double)hi.x[2],
               (double)hi.idle_s);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[2], "gap")) {
        uint32_t hz = 915010000u;
        float secs = 2.2f;
        s_early_us = 0; s_gap_tone = 1000.0f; s_gap_ph = 0.0f; s_cnt_rem = -1; s_snap_on = false; s_coh = false; s_coh_lead_us = 0; s_coh_keep = false; s_cd_hz = OFF_HZ;
        s_irq_poll = false; s_repa = false; s_fb = 3; s_nospin = false; s_gap_gain = 5;
        atomic_store(&s_coh_st.armed, -1); atomic_store(&s_coh_st.verdict, -1);
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "early") && i + 1 < argc) s_early_us = atoi(argv[++i]);
            else if (!strcmp(argv[i], "fade") && i + 1 < argc) s_fade_us = atoi(argv[++i]);
            else if (!strcmp(argv[i], "retune") && i + 2 < argc) i += 2;
            else if (!strcmp(argv[i], "ramp") && i + 1 < argc) s_ramp = (uint8_t)atoi(argv[++i]);
            else if (!strcmp(argv[i], "secs") && i + 1 < argc) secs = strtof(argv[++i], NULL);
            else if (!strcmp(argv[i], "tone") && i + 1 < argc) s_gap_tone = strtof(argv[++i], NULL);
            else if (!strcmp(argv[i], "cnt") && i + 1 < argc) s_cnt_rem = atoi(argv[++i]);
            else if (!strcmp(argv[i], "coh")) s_coh = true;
            else if (!strcmp(argv[i], "poll")) s_irq_poll = true;
            else if (!strcmp(argv[i], "repa")) s_repa = true;
            else if (!strcmp(argv[i], "nospin")) s_nospin = true;
            else if (!strcmp(argv[i], "again") && i + 1 < argc) s_gap_gain = atoi(argv[++i]);
            else if (!strcmp(argv[i], "fb") && i + 1 < argc) s_fb = (uint8_t)atoi(argv[++i]);
            else if (!strcmp(argv[i], "keep")) s_coh_keep = true;
            else if (!strcmp(argv[i], "lead") && i + 1 < argc) s_coh_lead_us = (unsigned)atoi(argv[++i]);
            else if (!strcmp(argv[i], "snap")) {
                if (!s_snap) s_snap = ls_mem_plain(heap_caps_calloc((size_t)SNAP_SEAMS * SNAP_WORDS, 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                s_snap_on = s_snap != NULL;
            }
            else if (!strcmp(argv[i], "ph") && i + 1 < argc) s_gap_ph = strtof(argv[++i], NULL);
            else if (!strcmp(argv[i], "rate") && i + 1 < argc) {
                const uint32_t r = (uint32_t)strtoul(argv[++i], NULL, 0);
                if (r == 32000 || r == 48000 || r == 64000) s_iq_rate = r;
            } else hz = (uint32_t)lround(strtod(argv[i], NULL) * 1e6);
        }
        if (secs < 0.5f || secs > 20.0f) secs = 2.2f;
        s_rt_ms = -1;
        for (int i = 3; i + 2 < argc; i++) if (!strcmp(argv[i], "retune")) { s_rt_hz = atoi(argv[i + 1]); s_rt_ms = atoi(argv[i + 2]); }
        const int rc = cmd_gap(hz, 0, secs);
        s_cnt_rem = -1; s_coh = false; s_fb = 3;
        if (s_rt_ms >= 0) {
            /* the transmit moves only in whole 128-word grid steps: what that write can have done */
            const uint32_t w0 = s_q.pll_read, w1 = w0 + (uint32_t)(int32_t)llround(s_rt_hz * 1.048576);
            const double hop = ((double)(int32_t)((w1 >> 7) - (w0 >> 7))) * 15625.0 / 128.0;
            printf("lrb ssb gap: 0xF40144 read 0x%08lX (hz x 2^20 / 1e6 = 0x%08lX), moved %+d Hz at %d ms (on the TX grid: %+.1f Hz), err %d\n",
                   (unsigned long)w0, (unsigned long)s_q.pll_calc, s_rt_hz, s_rt_ms, hop, s_q.err);
        }
        s_rt_ms = -1;
        s_early_us = 0;
        return rc;
    }
    if (argc >= 3 && !strcmp(argv[2], "amam")) {
        uint32_t hz = 915010000u;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "rate") && i + 1 < argc) {
                const uint32_t r = (uint32_t)strtoul(argv[++i], NULL, 0);
                if (r == 32000 || r == 48000 || r == 64000) s_iq_rate = r;
            } else if (!strcmp(argv[i], "big")) { s_am_step = 4; s_am_r0 = 0; s_am_fsweep = false; }
            else if (!strcmp(argv[i], "small")) { s_am_step = 2; s_am_r0 = 0; s_am_fsweep = false; }
            else if (!strcmp(argv[i], "fine")) { s_am_step = 1; s_am_r0 = (unsigned)-1; s_am_fsweep = false; }
            else if (!strcmp(argv[i], "fsweep")) { s_am_fsweep = true; s_am_r0 = 0; }
            else if (!strcmp(argv[i], "dbm") && i + 1 < argc) {
                const int d = atoi(argv[++i]);
                if (d < -9 || d > 0) { printf("lrb ssb: dbm -9..0\n"); return 1; }
                s_am_dbm = d; s_pwr = 1000;
            } else if (!strcmp(argv[i], "pwr") && i + 1 < argc) {
                const int b = atoi(argv[++i]);
                if (b < -18 || b > 18) { printf("lrb ssb: pwr -18..18 (byte 18 with pa 11 is 0 dBm)\n"); return 1; }
                s_pwr = b;
            }
            else if (!strcmp(argv[i], "fsweepneg")) { s_am_fsweep = true; s_am_r0 = 1; }
            else if (!strcmp(argv[i], "pa") && i + 1 < argc) {
                const unsigned v = (unsigned)strtoul(argv[++i], NULL, 16);
                if ((v >> 4) < 1 || (v >> 4) > 4 || !(v & 15) || (v & 15) > 7) { printf("lrb ssb: pa DS, duty 1-4, slices 1-7 (hex)\n"); return 1; }
                s_pa_ds = (uint8_t)v;
            } else hz = (uint32_t)lround(strtod(argv[i], NULL) * 1e6);
        }
        if (hz < 902000000u || hz > 928000000u) { printf("lrb ssb: ISM 902-928 MHz only\n"); return 1; }
        return cmd_amam(hz, s_am_dbm);
    }
    if (argc < 3 || strcmp(argv[2], "test")) {
        printf("lrb ssb test [MHz] [usb|lsb] [dbm N] [say <text...>]\n");
        return 1;
    }
    uint32_t hz = 915010000u;
    bool usb = true;
    int dbm = 0;                     /* real dBm (RadioLib table): 0 dBm is byte 18 on one slice */
    static char say[200];
    say[0] = 0;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "usb")) usb = true;
        else if (!strcmp(argv[i], "lsb")) usb = false;
        else if (!strcmp(argv[i], "raw")) { s_polar = false; s_sd = 0; }
        else if (!strcmp(argv[i], "fix")) { s_polar = true; s_sd = 0; }
        else if (!strcmp(argv[i], "sd") && i + 1 < argc) { const int o = atoi(argv[++i]); s_sd = o >= 1 && o <= 3 ? o : 1; s_polar = false; }
        else if (!strcmp(argv[i], "env")) { s_sd = 3; s_polar = false; }
        else if (!strcmp(argv[i], "pmdel") && i + 1 < argc) s_pm_del = atoi(argv[++i]);
        else if (!strcmp(argv[i], "pmscale") && i + 1 < argc) s_pm_scale = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "sdpk") && i + 1 < argc) s_sd_pk = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "slew") && i + 1 < argc) s_sd_slew = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "acc") && i + 1 < argc) s_sd_acc = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "spin") && i + 1 < argc) s_sd_spin = fabsf(strtof(argv[++i], NULL));
        else if (!strcmp(argv[i], "zdump")) s_zdump = true;
        else if (!strcmp(argv[i], "nozdump")) s_zdump = false;
        else if (!strcmp(argv[i], "eclamp") && i + 1 < argc) s_sd_eclamp = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "lim") && i + 1 < argc) s_lim_deg = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "amin") && i + 1 < argc) s_amin = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "adel") && i + 1 < argc) s_adel = atoi(argv[++i]);
        else if (!strcmp(argv[i], "fade") && i + 1 < argc) s_fade_us = atoi(argv[++i]);
        else if (!strcmp(argv[i], "hole") && i + 1 < argc) s_hole = atoi(argv[++i]);
        else if (!strcmp(argv[i], "rel") && i + 1 < argc) s_rel = expf(-1.0f / (strtof(argv[++i], NULL) * 0.001f * AU_RATE));
        else if (!strcmp(argv[i], "nowav")) s_nowav = true;
        else if (!strcmp(argv[i], "rate") && i + 1 < argc) {
            const uint32_t r = (uint32_t)strtoul(argv[++i], NULL, 0);
            if (r == 32000 || r == 48000 || r == 64000 || r == 128000) s_iq_rate = r;
        }
        else if (!strcmp(argv[i], "wav")) s_nowav = false;
        else if (!strcmp(argv[i], "ramp") && i + 1 < argc) s_ramp = (uint8_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "dbm") && i + 1 < argc) { dbm = atoi(argv[++i]); s_pwr = 1000; }
        else if (!strcmp(argv[i], "pwr") && i + 1 < argc) {
            const int b = atoi(argv[++i]);
            if (b < -18 || b > 18) { printf("lrb ssb: pwr -18..18 (byte 18 with pa 11 is 0 dBm)\n"); return 1; }
            s_pwr = b;
        } else if (!strcmp(argv[i], "pa") && i + 1 < argc) {
            const unsigned v = (unsigned)strtoul(argv[++i], NULL, 16);
            if ((v >> 4) < 1 || (v >> 4) > 4 || !(v & 15) || (v & 15) > 7) { printf("lrb ssb: pa DS, duty 1-4, slices 1-7 (hex)\n"); return 1; }
            s_pa_ds = (uint8_t)v;
        }
        else if (!strcmp(argv[i], "say")) {
            for (int j = i + 1; j < argc; j++) {
                if (strlen(say) + strlen(argv[j]) + 2 >= sizeof(say)) break;
                if (say[0]) strcat(say, " ");
                strcat(say, argv[j]);
            }
            break;
        } else hz = (uint32_t)lround(strtod(argv[i], NULL) * 1e6);
    }
    if (hz < 902000000u || hz > 928000000u) { printf("lrb ssb: ISM 902-928 MHz only\n"); return 1; }
    if (dbm < -9 || dbm > 0) { printf("lrb ssb: dbm -9..0\n"); return 1; }
    return cmd_test(hz, usb, dbm, say);
}

/* for lrb_fref.c: radio A's I/Q at 125k -> 25 kS/s around +10 kHz */
size_t lrb_ssb_to_z(const int16_t *iq, size_t pairs, float *z) { return to_z(iq, pairs, z); }

/* B's I/Q stream for other modes (lrb_psk.c): the same seam fade and drift correction */
int lrb_iqs_open(uint32_t hz, uint32_t rate, int dbm) { return iqs_open(hz, rate, dbm); }
size_t lrb_iqs_push(const int8_t *p, size_t pairs) { return iqs_push(p, pairs); }
bool lrb_iqs_done(void) { return atomic_load(&s_q.done); }
unsigned lrb_iqs_queued(void) { return iqs_queued(); }
unsigned long long lrb_iqs_zero_pairs(void) { return s_q.zero_pairs; }
int lrb_iqs_close(void) { iqs_close(); return s_q.err; }
int lrb_iqs_awake_pct(void) { const int64_t r = s_q.t_end - s_q.t_keyed; return r > 0 ? (int)(100 - 100 * s_q.slept_us / r) : -1; }
/* `coh` for other senders (lrb_psk.c): set it before lrb_iqs_open, clear it
   after lrb_iqs_close, and hand A's I/Q to lrb_coh_feed meanwhile (hz: B's
   carrier above A's centre). */
void lrb_iqs_coh(bool on, bool keep)
{
    atomic_store(&s_coh_st.armed, -1); atomic_store(&s_coh_st.verdict, -1);
    s_coh_keep = keep; s_coh_lead_us = 0; s_coh = on;
}
void lrb_coh_feed(const int16_t *iq, size_t pairs, float hz) { if (!s_coh) return; s_cd_hz = hz; coh_feed(iq, pairs); }
void lrb_coh_print(const char *tag)
{
    const coh_t *s = &s_coh_st;
    printf("%s: coh: %u seams, A said 180 at %u, %u without a verdict, longest wait %lld ms; A's step at each (deg):", tag, s->seam,
           s->flips, s->timeouts, (long long)(s->wait_max / 1000));
    for (unsigned k = 0; k < s->seam && k < COH_LOG; k++) printf(" %+d", s->step[k]);
    printf("\n");
}

/* The SSB modulator for live audio (lrb_gw.c): 16 kHz audio in, lrb_ssb_rate()
   / 16000 I/Q pairs a sample out, radius capped at 56 like `lrb ssb test`. */
void *lrb_ssbmod_new(bool usb)
{
    ssb_t *s = heap_caps_malloc(sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s) ssb_init(s, usb);
    return s;
}
uint32_t lrb_ssb_rate(void) { return IQ_RATE; }
/* scratch: 2 x n x rate/16000 floats */
size_t lrb_ssbmod_run(void *m, const int16_t *pcm, size_t n, float *scratch, int8_t *out)
{
    ssb_run(m, pcm, n, scratch);
    const size_t pairs = n * (IQ_RATE / AU_RATE);
    for (size_t k = 0; k < pairs; k++) {
        float a = scratch[2 * k], b = scratch[2 * k + 1];
        const float r = sqrtf(a * a + b * b);
        if (r > 56.0f) { a *= 56.0f / r; b *= 56.0f / r; }
        out[2 * k] = (int8_t)lrintf(a); out[2 * k + 1] = (int8_t)lrintf(b);
    }
    return pairs;
}

/* one console line of base64 (host side: zplot.py, gwplot.py) */
void lrb_b64_line(unsigned idx, const uint8_t *p, size_t n) { b64_line(idx, p, n); }
