/* Analog FM transmit on radio B (`lrb fmtx`).

   The LR2021 has no analog FM modulator, but its synthesizer word 0xF40144
   (frequency in MHz x 2^20, 0.954 Hz a step) can be rewritten while the
   radio sends a CW carrier (SetTxTestMode 0x020E 02), and the PLL follows
   within a few microseconds (Beal, lr2021-re docs/pram-pll.md). Writing it
   at an audio sample rate is frequency modulation: any FM handheld hears
   the result as ordinary NFM voice.

   Beal plays a table from the chip's own CPU with interrupts off, so a call
   lasts under a second. Here the host writes the word instead: a 25 kHz
   timer interrupt sends one 9-byte WriteRegMem32 frame per sample straight
   through the SPI3 registers (lrb_isr_reg_write, about 5 us at 16 MHz), so
   the carrier runs for as long as there is audio, with no gaps. Radio B
   is left in TX test mode for the whole session and given back to its
   receive setup afterwards.

   Audio: int16 at LRB_FMTX_RATE, full scale = the configured peak
   deviation, pushed into a PSRAM ring; an empty ring sends the bare
   carrier (plus the CTCSS tone, when one is set). A tone generator and a
   CTCSS encoder run in the interrupt from one sine table.

   `cpu`: radio B's own CPU writes the word instead (FMC3, lrb_fmc.c)
   for as long as the host keeps feeding it 124-sample frames, each sample
   on B's free-running 32 MHz count (0xF22024), so the samples keep B's
   crystal time and the host takes no interrupt a sample. Graded on A at
   1 kHz, 2.45 kHz deviation: SINAD 36-40 dB against 25-26 dB from the
   host interrupt on the same firmware (about 1250 lost ticks a run).

   Uses with two LR2021s: radio A receives while B transmits, on two
   frequencies at once. `relay` demodulates A and sends the audio out on
   B (a full-duplex cross-band or same-band repeater in one box); `test`
   has A receive and grade B's own signal.

   Commands (each takes `cpu`):
     lrb fmtx tone <MHz> [Hz] [dev Hz] [secs] [dbm N] [ctcss Hz]
     lrb fmtx test [MHz] [Hz] [dev Hz] [dbm N]
     lrb fmtx relay <in MHz> <out MHz> [secs] [dbm N] [ctcss Hz] [sq dB] */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gptimer.h"
#include "driver/uart.h"
#include "esp_private/esp_clk.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ls_lora_lr20xx.h"
#include "lr_wf_session.h"

bool ls_mesh_radio_hold_bg(bool hold);
int lrb_isr_reg_write(uint32_t addr, uint32_t v);
void lrb_isr_flush(void);

#define LRB_FMTX_RATE   25000u
#define PLL_REG         0xF40144u
#define RING_N          16384u            /* 655 ms at 25 kHz */
#define SIN_N           256u
#define LSB_PER_HZ      1.048576f         /* 2^20 / 1e6 */
#define MAX_DEV_HZ      6000u
#define MAX_SECS        1800u

typedef struct {
    gptimer_handle_t timer;
    int16_t *ring;
    atomic_uint wr, rd;
    uint32_t base;                 /* carrier word */
    uint32_t hz;                   /* carrier as asked (the heat model's scale) */
    int32_t sd;                    /* the interrupt's grid error feedback, Q15 word steps */
    int32_t dev_lsb;               /* peak deviation in words for full scale */
    uint32_t tone_step, tone_ph;   /* test tone (replaces the ring) */
    uint32_t ctcss_step, ctcss_ph;
    int32_t ctcss_lsb;
    volatile bool mute;
    /* stats */
    atomic_uint ticks, sent, busy, inflight, under, isr_max, lost;
    /* Time keeping: an alarm that fires while interrupts are masked for more
       than a period is lost (auto-reload), which used to stretch the
       waveform. The ISR counts CPU cycles and takes one sample per period
       that has passed, so a late tick catches up instead. */
    uint32_t last_cyc, period_cyc;
    uint64_t elapsed, next_due;
    bool on;
} fmtx_t;

static fmtx_t s_fm;
static int16_t s_sin[SIN_N];
/* `lrb fmtx qbits N` (RAM only): the word bits B's synthesizer ignores, 7
   measured on sub-GHz; 0 = plain 1-word error feedback. Both
   engines put each sample on that grid and carry the rest into the next. */
static unsigned s_qbits = 7;

static void sin_init(void)
{
    if (s_sin[64]) return;
    for (unsigned i = 0; i < SIN_N; i++) s_sin[i] = (int16_t)lrintf(32767.0f * sinf(6.2831853f * (float)i / SIN_N));
}

static bool IRAM_ATTR on_tick(gptimer_handle_t t, const gptimer_alarm_event_data_t *ev, void *ctx)
{
    (void)t; (void)ev; (void)ctx;
    fmtx_t *f = &s_fm;
    const uint32_t c0 = esp_cpu_get_cycle_count();
    unsigned steps = 1;
    if (f->last_cyc) {
        f->elapsed += c0 - f->last_cyc;
        steps = 0;
        while (f->elapsed >= f->next_due) { steps++; f->next_due += f->period_cyc; }
        if (steps > 1) atomic_fetch_add_explicit(&f->lost, steps - 1, memory_order_relaxed);
    } else f->next_due = f->period_cyc + f->period_cyc / 2;
    f->last_cyc = c0;
    static int32_t s_last;
    int32_t s = s_last;
    for (unsigned k = 0; k < steps; k++) {
        if (f->tone_step) {
            f->tone_ph += f->tone_step;
            s = s_sin[f->tone_ph >> 24];
        } else {
            const unsigned r = atomic_load_explicit(&f->rd, memory_order_relaxed);
            if (r != atomic_load_explicit(&f->wr, memory_order_acquire)) {
                s = f->ring[r % RING_N];
                atomic_store_explicit(&f->rd, r + 1, memory_order_release);
            } else { s = 0; atomic_fetch_add_explicit(&f->under, 1, memory_order_relaxed); }
        }
        if (f->ctcss_step) f->ctcss_ph += f->ctcss_step;
    }
    s_last = s;
    if (f->mute) s = 0;
    /* Q15 words, then on B's 128-word TX grid with the remainder carried
       (as cpu_next): a bare carrier or a held tone averages to the exact
       word instead of the grid line under it, up to 122 Hz low. 32-bit
       only (under 2^28 at 6 kHz peak), so nothing leaves IRAM. */
    int32_t q = s * f->dev_lsb + f->sd;
    if (f->ctcss_step) q += s_sin[f->ctcss_ph >> 24] * f->ctcss_lsb;
    int32_t v;
    if (s_qbits) {
        const unsigned sh = 15u + s_qbits;
        const int32_t b = (int32_t)(f->base & ((1u << s_qbits) - 1u));
        const int32_t k = (q + (b << 15) + (1 << (sh - 1u))) >> sh;
        v = (k << s_qbits) - b;
    } else v = q >> 15;
    f->sd = q - (v << 15);
    atomic_fetch_add_explicit(&f->ticks, 1, memory_order_relaxed);
    const int r = lrb_isr_reg_write(PLL_REG, f->base + (uint32_t)v);
    if (r == 0) atomic_fetch_add_explicit(&f->sent, 1, memory_order_relaxed);
    else if (r == 2) atomic_fetch_add_explicit(&f->inflight, 1, memory_order_relaxed);
    else atomic_fetch_add_explicit(&f->busy, 1, memory_order_relaxed);
    const uint32_t d = esp_cpu_get_cycle_count() - c0;
    if (d > atomic_load_explicit(&f->isr_max, memory_order_relaxed)) atomic_store_explicit(&f->isr_max, d, memory_order_relaxed);
    return false;
}

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }

/* Any byte on the console ends a run. */
static bool key_pressed(void)
{
    uint8_t b;
    return uart_read_bytes((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, &b, 1, 0) > 0;
}

static int b_put(uint16_t op, const uint8_t *a, size_t n)
{
    const lr2021_iq_hal *h = lrb_hal();
    return h->write(h->context, op, a, n);
}

typedef struct {
    uint32_t hz;
    int dbm;
    uint32_t dev_hz;
    uint32_t tone_hz;       /* 0: audio from the ring */
    uint32_t ctcss_tenths;  /* 0: none */
    bool no_writes;         /* carrier only, the timer never started (test reference) */
} fmtx_cfg_t;

static lr2021_iq_rx s_saved;
static volatile int s_timer_err;
static bool s_verbose;

static void timer_make_task(void *arg)
{
    const gptimer_config_t tc = { .clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP,
                                  .resolution_hz = 1000000, .intr_priority = 1 };
    int e = gptimer_new_timer(&tc, &s_fm.timer) == ESP_OK ? 0 : -5;
    const gptimer_event_callbacks_t cb = { .on_alarm = on_tick };
    if (!e) e = gptimer_register_event_callbacks(s_fm.timer, &cb, NULL) == ESP_OK ? 0 : -6;
    if (!e) e = gptimer_enable(s_fm.timer) == ESP_OK ? 0 : -7;
    if (e && s_fm.timer) { gptimer_del_timer(s_fm.timer); s_fm.timer = NULL; }
    s_timer_err = e;
    xTaskNotifyGive((TaskHandle_t)arg);
    vTaskDelete(NULL);
}

static int s_slices;         /* bench option `pa N`: PA slices override */
static int s_narrow = -1;    /* bench option `narrow`/`chip`: A's route, -1 = as set */

/* ---- clocked by B's crystal: B's own CPU writes the word (`cpu`) ----------
   FMC3 (lrb_fmc.c) runs on radio B and writes the synthesizer word itself,
   each sample on B's 32 MHz count, with no host interrupt per sample. The
   host sends 124 samples a frame (int16 word offsets, 248 bytes) and B
   pulses its interrupt line each time it has played 124, so a feeder task
   answers each pulse with the next frame and keeps CPU_PRE frames (40 ms)
   queued in B's 4 KB ring. The host measures B's sample rate from the pulse
   times and synthesizes (tone, CTCSS) or resamples (ring audio) at that rate.

   The engine setting (`lrb fmtx engine cpu|host`, RAM only) picks the path
   for every caller of lrb_fmtx_open: APRS, P25, the voice gateway. A
   `cpu` or `host` word on one `lrb fmtx` command overrides it there. */
#define CPU_K        124u        /* 248 bytes: FMC3 frames are a multiple of 8 */
#define CPU_PRE      8u
#define CPU_GAP_US   1800        /* B copies 8 bytes a sample: 250 bytes take ~1.3 ms */
#define CPU_HZ       32000000u
#define CPU_LOOP_EST 118u        /* B's loop cycles a sample beside the counted delay (FMC2) */

/* `lrb fmtx engine cpu|host`. cpu by default: with the P4's 25 kHz interrupt
   on core 1, radio A's demodulating consumer (wf_iq, core 1) falls behind
   and A's stream stops within 10 ms of B keying, so A's own P25 and APRS
   checks failed on it; B's CPU path passed both, every run. */
static bool s_engine_cpu = true;
static int s_cpu = -1;         /* one command's `cpu` (1) or `host` (0); -1 = the engine setting */
static uint32_t s_cpu_cyc;     /* bench option `cyc N`, 0 = default */
static uint32_t s_cpu_tick;    /* bench option `tick [ADDR]`: pace by that count, 1280 a sample */
static uint32_t s_cpu_guard;   /* bench option `guard N`: B's interrupts off N counts before each write */
static struct {
    TaskHandle_t caller;
    volatile bool stop;
    volatile int err;
    uint32_t cyc, tone_hz, ctcss_tenths;
    uint8_t seq;
    unsigned sent, send_err, dropped, fixes;
    float rate;                   /* B's sample rate, measured from the pulses */
    uint32_t rs_step, rs_frac;    /* ring resampler, Q16 */
    int32_t rs_a, rs_b;
    uint32_t tick;                /* the count B paces by, 0 = counted cycles */
    volatile bool draining;       /* cpu_end's tail of silence */
    int32_t sd;                   /* error feedback, Q15 word steps */
    int32_t heat_q;               /* the warm-up correction for this frame, Q15 word steps */
    float heat_first, heat_last;  /* that correction at the first and last frame, Hz (report) */
    bool on, last;
    int end_err;
    lrb_fmc_stats_t st;
} s_cpu_run;

static void cpu_steps(float rate)
{
    s_fm.tone_step = s_cpu_run.tone_hz ? (uint32_t)((double)s_cpu_run.tone_hz * 4294967296.0 / rate) : 0;
    s_fm.ctcss_step = s_cpu_run.ctcss_tenths ? (uint32_t)((double)s_cpu_run.ctcss_tenths * 429496729.6 / rate) : 0;
    s_cpu_run.rs_step = (uint32_t)(65536.0 * LRB_FMTX_RATE / rate);
    s_cpu_run.rate = rate;
}

/* The sine table, interpolated: the bare 256-entry lookup the interrupt uses
   costs about -40 dB of phase-step noise on a tone (the ceiling the host
   path measured); the feeder is a task and can afford two reads. */
static bool s_cpu_lerp = true;   /* bench option `nolerp` */
/* B's warm-up (lrb_heat.c) taken off the carrier, once a 124-sample frame
   (5 ms: the drift moves under 0.3 Hz in that). lrb_ft8 turns it off for
   a run with its own fix (`dfix`). */
static bool s_heatfix = true;
void lrb_fmtx_set_heatfix(bool on) { s_heatfix = on; }
/* A test hook (lrb ft8 test pat): ring values are word offsets as they are,
   no deviation scale and no grid, so a test can play exact word patterns. */
static bool s_raw;
void lrb_fmtx_set_raw(bool on) { s_raw = on; }
static inline int32_t sin_at(uint32_t ph)
{
    const unsigned i = ph >> 24;
    const int32_t a = s_sin[i];
    if (!s_cpu_lerp) return a;
    const int32_t b = s_sin[(i + 1) & (SIN_N - 1)];
    return a + (((b - a) * (int32_t)((ph >> 8) & 0xFFFF)) >> 16);
}

/* One word offset at B's rate. */
static int16_t cpu_next(void)
{
    fmtx_t *f = &s_fm;
    int32_t s;
    if (f->tone_step) {
        f->tone_ph += f->tone_step;
        s = sin_at(f->tone_ph);
    } else {
        s_cpu_run.rs_frac += s_cpu_run.rs_step;
        while (s_cpu_run.rs_frac >= 65536u) {
            s_cpu_run.rs_frac -= 65536u;
            s_cpu_run.rs_a = s_cpu_run.rs_b;
            const unsigned r = atomic_load_explicit(&f->rd, memory_order_relaxed);
            if (r != atomic_load_explicit(&f->wr, memory_order_acquire)) {
                s_cpu_run.rs_b = f->ring[r % RING_N];
                atomic_store_explicit(&f->rd, r + 1, memory_order_release);
            } else {
                s_cpu_run.rs_b = 0;
                if (!s_cpu_run.draining) atomic_fetch_add_explicit(&f->under, 1, memory_order_relaxed);
            }
        }
        s = s_cpu_run.rs_a + (int32_t)(((int64_t)(s_cpu_run.rs_b - s_cpu_run.rs_a) * s_cpu_run.rs_frac) >> 16);
    }
    if (f->mute) s = 0;
    /* Error feedback. B's synthesizer ignores the word's low 7 bits
       (a held offset of 1..64 Hz did not move the carrier at all, 96 and 120
       Hz both moved it one 122 Hz step), so the carrier only lands on
       multiples of 128 words. Each sample is put on that grid (base + v a
       multiple of 2^s_qbits) and what is left over is carried into the next
       one: a steady offset (an FT8 tone) then averages out exactly, the
       phase error stays under 2 pi x 122 Hz x 40 us = 0.03 rad, and the step
       noise lands at the top of the 25 kHz band. */
    int64_t q = (int64_t)s * f->dev_lsb + s_cpu_run.sd + s_cpu_run.heat_q;
    if (f->ctcss_step) {
        f->ctcss_ph += f->ctcss_step;
        q += (int64_t)sin_at(f->ctcss_ph) * f->ctcss_lsb;
    }
    int32_t v;
    if (s_raw) { v = s; q = (int64_t)v << 15; }
    else if (s_qbits) {
        const int32_t b = (int32_t)(f->base & ((1u << s_qbits) - 1));
        const unsigned sh = 15 + s_qbits;
        const int64_t k = ((q + ((int64_t)b << 15)) + (1LL << (sh - 1))) >> sh;
        v = (int32_t)(k << s_qbits) - b;
    } else v = (int32_t)(q >> 15);
    s_cpu_run.sd = (int32_t)(q - ((int64_t)v << 15));
    atomic_fetch_add_explicit(&f->ticks, 1, memory_order_relaxed);
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* The pulse count and the time of the last pulse, as one pair. */
static uint32_t cpu_pulses(uint32_t e0, int64_t *t)
{
    uint32_t p;
    int64_t a;
    do { a = lrb_irq_last_us(); p = lrb_irq_edges(); } while (a != lrb_irq_last_us());
    *t = a;
    return p - e0;
}

static void cpu_feed_task(void *arg)
{
    (void)arg;
    lrb_irq_notify(xTaskGetCurrentTaskHandle());
    const uint32_t e0 = lrb_irq_edges();
    int e = lrb_fmc_stream_play(s_cpu_run.cyc);
    s_cpu_run.err = e;
    xTaskNotifyGive(s_cpu_run.caller);
    static int16_t fr[CPU_K];
    unsigned sent = 0;
    int64_t last_tx = esp_timer_get_time() - CPU_GAP_US, t1 = -1;
    uint32_t p1 = 0, next_fix = 0;
    while (!e && !s_cpu_run.stop) {
        int64_t tp;
        const uint32_t pulses = cpu_pulses(e0, &tp);
        const unsigned target = CPU_PRE + pulses;
        if (target - sent > CPU_PRE) { s_cpu_run.dropped += target - sent - CPU_PRE; sent = target - CPU_PRE; }
        if (sent < target) {
            const int64_t wait = last_tx + CPU_GAP_US - esp_timer_get_time();
            if (wait > 1100) { vTaskDelay(1); continue; }
            if (wait > 0) esp_rom_delay_us((uint32_t)wait);
            if (s_heatfix && !s_raw) {
                const float d = lrb_heat_hz(1, s_fm.hz);
                if (!sent) s_cpu_run.heat_first = d;
                s_cpu_run.heat_last = d;
                s_cpu_run.heat_q = (int32_t)lrintf(-d * LSB_PER_HZ * 32768.0f);
            } else s_cpu_run.heat_q = 0;
            for (unsigned k = 0; k < CPU_K; k++) fr[k] = cpu_next();
            if (lrb_fmc_stream_frame(fr, CPU_K, s_cpu_run.seq++)) s_cpu_run.send_err++;
            last_tx = esp_timer_get_time();
            sent++;
            continue;
        }
        /* B's rate from the pulse times: the first pulse starts the baseline,
           then a fix every 10 pulses (50 ms) over the whole run so far. */
        /* (the baseline starts after the prefill: B takes the first frames
           faster than one a pulse, which slows its early samples) */
        /* Paced by B's 32 MHz count the rate is 25000 S/s on B's crystal,
           a few ppm off: the estimate is kept for the report only. Pulse
           times jitter with the P4's interrupt latency, and applying them
           put +120 ppm on a P25 symbol clock. Counted cycles drift
           by percent and need the fixes. */
        if (pulses >= CPU_PRE + 4 && t1 < 0) { t1 = tp; p1 = pulses; next_fix = p1 + 10; }
        else if (t1 >= 0 && pulses >= next_fix && tp > t1) {
            const float rate = (float)((double)(pulses - p1) * CPU_K * 1e6 / (double)(tp - t1));
            if (s_cpu_run.tick) s_cpu_run.rate = rate;
            else { cpu_steps(rate); s_cpu_run.fixes++; }
            next_fix = pulses + 10;
        }
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
    }
    lrb_irq_notify(NULL);
    s_cpu_run.sent = sent;
    xTaskNotifyGive(s_cpu_run.caller);
}

/* One feeder for the life of the firmware, its stack in PSRAM: internal RAM
   is short (a 4 KB task stack failed right after boot), and this task
   only touches SPI3 and RAM, never flash. */
static SemaphoreHandle_t s_cpu_go;
static void cpu_feed_loop(void *arg)
{
    for (;;) {
        xSemaphoreTake(s_cpu_go, portMAX_DELAY);
        cpu_feed_task(arg);
        (void)ulTaskNotifyTake(pdTRUE, 0);   /* a pulse that came in after the run */
    }
}

static bool cpu_feeder_ready(void)
{
    static StaticTask_t tcb;
    static StaticSemaphore_t sem;
    static StackType_t *stack;
    static TaskHandle_t task;
    if (task) return true;
    if (!s_cpu_go) s_cpu_go = xSemaphoreCreateBinaryStatic(&sem);
    if (!stack) stack = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!stack) return false;
    task = xTaskCreateStaticPinnedToCore(cpu_feed_loop, "fmtx_cpu", 4096, NULL, 20, stack, &tcb, 1);
    return task != NULL;
}

/* Lock held, carrier on, image in: the feeder starts B's program. */
static int cpu_begin(const fmtx_cfg_t *c)
{
    s_cpu_run.caller = xTaskGetCurrentTaskHandle();
    s_cpu_run.stop = false; s_cpu_run.err = 0; s_cpu_run.seq = 0;
    s_cpu_run.sent = s_cpu_run.send_err = s_cpu_run.dropped = s_cpu_run.fixes = 0;
    s_cpu_run.cyc = s_cpu_cyc ? s_cpu_cyc : CPU_HZ / LRB_FMTX_RATE - CPU_LOOP_EST;
    s_cpu_run.tone_hz = c->tone_hz; s_cpu_run.ctcss_tenths = c->ctcss_tenths;
    s_cpu_run.rs_frac = 0; s_cpu_run.rs_a = s_cpu_run.rs_b = 0;
    s_cpu_run.draining = false;
    s_cpu_run.sd = 0;
    s_cpu_run.heat_q = 0; s_cpu_run.heat_first = s_cpu_run.heat_last = 0;
    memset(&s_cpu_run.st, 0, sizeof s_cpu_run.st);
    s_cpu_run.end_err = 0;
    cpu_steps(s_cpu_run.tick ? (float)LRB_FMTX_RATE : (float)CPU_HZ / (float)(s_cpu_run.cyc + CPU_LOOP_EST));
    (void)ulTaskNotifyTake(pdTRUE, 0);
    if (!cpu_feeder_ready()) return -11;
    xSemaphoreGive(s_cpu_go);
    if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000))) return -12;   /* never started: nothing to wait for */
    if (s_cpu_run.err) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        return s_cpu_run.err;
    }
    s_cpu_run.on = true;
    return 0;
}

static void cpu_end(void)
{
    /* Drain: B still holds up to CPU_PRE frames (40 ms) when the caller's
       ring runs dry. Keep feeding (silence) until B has pulsed that many more
       times, so the end of a transmission (a P25 TDU, an APRS flag tail) is
       sent, not cut. */
    s_cpu_run.draining = true;   /* that silence is not an underrun */
    const uint32_t p0 = lrb_irq_edges();
    const int64_t until = esp_timer_get_time() + 150000;
    while (lrb_irq_edges() - p0 < CPU_PRE + 1 && esp_timer_get_time() < until) vTaskDelay(pdMS_TO_TICKS(2));
    s_cpu_run.stop = true;
    if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000))) printf("lrb fmtx cpu: feeder did not stop\n");
    vTaskDelay(pdMS_TO_TICKS(3));
    s_cpu_run.end_err = lrb_fmc_stream_end(s_cpu_run.seq, &s_cpu_run.st);
    lrb_fmc_stream_done(&s_saved);
    s_cpu_run.on = false;
}

/* Carrier on, interrupt running. Takes radio B's lock until fmtx_stop. */
static int fmtx_start(const fmtx_cfg_t *c)
{
    if (s_fm.on) return -1;
    if (!lrb_ready()) return -2;
    sin_init();
    if (!s_fm.ring) s_fm.ring = heap_caps_calloc(RING_N, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fm.ring) return -3;
    s_saved = lrb_dev()->rx;
    lrb_lock();
    const lr2021_iq_hal *h = lrb_hal();
    const lr20xx_pa_lf_t pa = lr20xx_pa_lf_for_dbm(c->dbm);
    const uint8_t type = 2;                                     /* FSK: CW is not offered for LR-FHSS */
    /* s_slices > 0 overrides the PA slice count: fewer slices, less power
       below the -9 dBm floor of the LF table (bench use, A a few cm away). */
    const uint8_t slices = s_slices ? (uint8_t)s_slices : pa.slices;
    const uint8_t sel = 0, pacfg[3] = { 0x00, (uint8_t)((pa.duty << 4) | slices), 0x10 };
    const uint8_t txp[2] = { (uint8_t)pa.power, LR20XX_TX_RAMP_48US };
    const uint8_t cw = 0x02;
    uint8_t f[4];
    be32(f, c->hz);
    /* `cpu`: B reset and FMC2 in first (the load needs a reset), then the carrier */
    const bool cpu = (s_cpu < 0 ? s_engine_cpu : s_cpu > 0) && !c->no_writes;
    s_cpu_run.tick = s_cpu_cyc ? 0 : s_cpu_tick ? s_cpu_tick : LRB_FMC_TICK;
    s_cpu_run.last = cpu;
    int e = cpu ? lrb_fmc_stream_load(CPU_K, s_cpu_run.tick, s_cpu_run.tick ? CPU_HZ / LRB_FMTX_RATE : 0, s_cpu_guard) : 0;
    if (!e) e = h->standby(h->context);
    if (!e) e = b_put(0x0207, &type, 1);
    if (!e) e = b_put(0x0200, f, 4);
    if (!e) e = b_put(0x020F, &sel, 1);
    if (!e) e = b_put(0x0202, pacfg, 3);
    if (!e) e = b_put(0x0203, txp, 2);
    if (!e) e = b_put(0x020E, &cw, 1);
    uint32_t base = 0;
    if (!e) { vTaskDelay(pdMS_TO_TICKS(2)); e = h->read32(h->context, PLL_REG, &base); }
    if (e || !base) {
        if (cpu) lrb_fmc_stream_done(&s_saved);
        else {
            (void)h->standby(h->context);
            lrb_unlock();
            (void)lrb_configure(&s_saved);
        }
        printf("lrb fmtx: carrier setup failed (%d, word 0x%08lx)\n", e, (unsigned long)base);
        return e ? e : -4;
    }
    s_fm.base = base;
    s_fm.hz = c->hz;
    s_fm.sd = 0;
    lrb_heat_key(1, true);   /* the carrier is on from here */
    s_fm.dev_lsb = (int32_t)lrintf((float)c->dev_hz * LSB_PER_HZ);
    s_fm.tone_step = c->tone_hz ? (uint32_t)((double)c->tone_hz * 4294967296.0 / LRB_FMTX_RATE) : 0;
    s_fm.ctcss_step = c->ctcss_tenths ? (uint32_t)((double)c->ctcss_tenths * 429496729.6 / LRB_FMTX_RATE) : 0;
    /* Sub-tone at ~15% of peak deviation, at most 500 Hz (the usual level). */
    s_fm.ctcss_lsb = (int32_t)lrintf(fminf(0.15f * (float)c->dev_hz, 500.0f) * LSB_PER_HZ);
    s_fm.tone_ph = s_fm.ctcss_ph = 0;
    s_fm.mute = false;
    atomic_store(&s_fm.wr, 0); atomic_store(&s_fm.rd, 0);
    atomic_store(&s_fm.ticks, 0); atomic_store(&s_fm.sent, 0); atomic_store(&s_fm.busy, 0);
    atomic_store(&s_fm.under, 0); atomic_store(&s_fm.isr_max, 0); atomic_store(&s_fm.inflight, 0);
    atomic_store(&s_fm.lost, 0);
    s_fm.last_cyc = 0; s_fm.elapsed = 0;
    s_fm.period_cyc = (uint32_t)(esp_clk_cpu_freq() / LRB_FMTX_RATE);
    if (cpu) {
        if (s_verbose)
            printf("    word 0x%08lx (%.4f MHz), set %.4f MHz; B's CPU plays it\n", (unsigned long)base, base / 1048576.0,
                   c->hz / 1e6);
        e = cpu_begin(c);
        if (e) {
            lrb_fmc_stream_done(&s_saved);
            lrb_heat_key(1, false);
            printf("lrb fmtx cpu: B's program did not start (%d)\n", e);
            return e;
        }
        s_fm.on = true;
        return 0;
    }
    e = h->fast(h->context, true);
    if (!e && !s_fm.timer) {
        /* The interrupt lives on the core that registers it: core 1, away from
           radio A's capture task (core 0, top priority), at the lowest level. */
        TaskHandle_t me = xTaskGetCurrentTaskHandle();
        s_timer_err = 1;
        if (xTaskCreatePinnedToCore(timer_make_task, "fmtx_tm", 3072, me, 5, NULL, 1) == pdPASS)
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        e = s_timer_err;
    }
    if (s_verbose)
        printf("    word 0x%08lx (%.4f MHz), set %.4f MHz\n", (unsigned long)base, base / 1048576.0, c->hz / 1e6);
    if (!e && !c->no_writes) {
        const gptimer_alarm_config_t al = { .alarm_count = 1000000u / LRB_FMTX_RATE, .reload_count = 0,
                                            .flags.auto_reload_on_alarm = true };
        e = gptimer_set_alarm_action(s_fm.timer, &al) == ESP_OK ? 0 : -8;
        if (!e) { gptimer_set_raw_count(s_fm.timer, 0); e = gptimer_start(s_fm.timer) == ESP_OK ? 0 : -9; }
    }
    if (e) {
        (void)h->fast(h->context, false);
        (void)h->standby(h->context);
        lrb_unlock();
        (void)lrb_configure(&s_saved);
        lrb_heat_key(1, false);
        printf("lrb fmtx: timer start failed (%d)\n", e);
        return e;
    }
    s_fm.on = true;
    return 0;
}

static void fmtx_stop(void)
{
    if (!s_fm.on) return;
    if (s_cpu_run.on) { cpu_end(); s_fm.on = false; lrb_heat_key(1, false); return; }
    gptimer_stop(s_fm.timer);
    vTaskDelay(1);
    lrb_isr_flush();
    const lr2021_iq_hal *h = lrb_hal();
    (void)h->fast(h->context, false);
    (void)h->write32(h->context, PLL_REG, s_fm.base);
    (void)h->standby(h->context);
    lrb_heat_key(1, false);
    lrb_unlock();
    s_fm.on = false;
    (void)lrb_configure(&s_saved);
}

/* Audio into the ring, at LRB_FMTX_RATE; returns how many fit. */
static size_t fmtx_push(const int16_t *pcm, size_t n)
{
    unsigned w = atomic_load_explicit(&s_fm.wr, memory_order_relaxed);
    const unsigned r = atomic_load_explicit(&s_fm.rd, memory_order_acquire);
    size_t k = 0;
    for (; k < n && w - r < RING_N; k++, w++) s_fm.ring[w % RING_N] = pcm[k];
    atomic_store_explicit(&s_fm.wr, w, memory_order_release);
    return k;
}

static unsigned fmtx_level(void)
{
    return atomic_load(&s_fm.wr) - atomic_load(&s_fm.rd);
}

/* ---- public: other modules feed audio (lrb_afsk.c, gateways) ------------ */

int lrb_fmtx_open(uint32_t hz, int dbm, uint32_t dev_hz, uint32_t ctcss_tenths)
{
    if (dev_hz < 100 || dev_hz > MAX_DEV_HZ || dbm < -9 || dbm > 22) return -1;
    const fmtx_cfg_t fc = { .hz = hz, .dbm = dbm, .dev_hz = dev_hz, .ctcss_tenths = ctcss_tenths };
    return fmtx_start(&fc);
}
size_t lrb_fmtx_write(const int16_t *pcm, size_t n) { return s_fm.on ? fmtx_push(pcm, n) : 0; }
unsigned lrb_fmtx_queued(void) { return fmtx_level(); }
unsigned lrb_fmtx_underruns(void) { return atomic_load(&s_fm.under); }
unsigned lrb_fmtx_lost_ticks(void) { return atomic_load(&s_fm.lost); }
unsigned lrb_fmtx_ticks(void) { return atomic_load(&s_fm.ticks); }
uint32_t lrb_fmtx_base(void) { return s_fm.base; }   /* B's word at the carrier, from the last open */
void lrb_fmtx_close(void) { fmtx_stop(); }
void lrb_fmtx_set_slices(int slices) { s_slices = slices & 7; }

static void fmtx_print_stats(const char *tag)
{
    const unsigned t = atomic_load(&s_fm.ticks), s = atomic_load(&s_fm.sent);
    printf("lrb fmtx %s: ticks %u sent %u busy-skips %u in-flight-skips %u underruns %u lost ticks %u isr max %.1f us\n", tag, t, s,
           atomic_load(&s_fm.busy), atomic_load(&s_fm.inflight), atomic_load(&s_fm.under), atomic_load(&s_fm.lost),
           (double)atomic_load(&s_fm.isr_max) / (double)(esp_clk_cpu_freq() / 1000000));
    if (!s_cpu_run.last) return;
    const lrb_fmc_stats_t *st = &s_cpu_run.st;
    printf("    B's CPU: %lu samples at %.1f S/s (%s %lu, %u rate fixes), frames %u sent / %lu taken (%lu bad, "
           "%u send errors, %u dropped), %lu bytes, B underruns %lu, pulses %lu, late %lu (max %lu counts), end %d\n",
           (unsigned long)st->played, (double)s_cpu_run.rate, s_cpu_run.tick ? "tick per" : "cyc",
           (unsigned long)(s_cpu_run.tick ? CPU_HZ / LRB_FMTX_RATE : s_cpu_run.cyc), s_cpu_run.fixes,
           s_cpu_run.sent, (unsigned long)st->frames, (unsigned long)st->bad, s_cpu_run.send_err, s_cpu_run.dropped,
           (unsigned long)st->bytes, (unsigned long)st->underruns, (unsigned long)st->pulses, (unsigned long)st->late,
           (unsigned long)st->late_max, s_cpu_run.end_err);
    if (st->no_tick) printf("    B found its count stopped and paced by counted cycles instead\n");
    if (s_heatfix && (s_cpu_run.heat_first != 0.0f || s_cpu_run.heat_last != 0.0f))
        printf("    warm-up taken off the carrier: %+.1f Hz at key-up, %+.1f Hz at the end (lrb heat)\n",
               (double)-s_cpu_run.heat_first, (double)-s_cpu_run.heat_last);
}

/* ---- radio A side: capture and demodulate ------------------------------- */

/* Channel at +off Hz in the 125 kS/s IQ16 stream. Radio A's narrow capture
   filter is the LoRa 31.25 kHz setting (about +-15 kHz), so the channel sits
   10 kHz off A's LO: a DC blocker takes out A's own LO leakage, a mixer
   (a 25-sample table: 10 kHz is 2 turns in 25 samples at 125k) brings the
   channel to 0, a 5-sample average (first null at 25 kHz) decimates to
   25 kS/s, then the FM discriminator in Hz. */
#define DM_OFF_HZ 10000
#define DM_TAB    25
typedef struct {
    float ph_c[DM_TAB], ph_s[DM_TAB];
    int t, k;                 /* mixer table position, position in the 5-sample frame */
    float dci, dcq, xi1, xq1; /* DC blocker state */
    float ai, aq, pi, pq;     /* accumulator, previous output */
} fmdemod_t;

static void fmdemod_init(fmdemod_t *d, int off_hz)
{
    memset(d, 0, sizeof(*d));
    for (int n = 0; n < DM_TAB; n++) {
        const float a = -6.2831853f * (float)off_hz * (float)n / 125000.0f;
        d->ph_c[n] = cosf(a); d->ph_s[n] = sinf(a);
    }
    d->pi = 1.0f;
}

/* Feeds IQ16 pairs; writes up to pairs/5 + 1 instantaneous frequencies (Hz). */
static size_t fmdemod_feed(fmdemod_t *d, const int16_t *iq, size_t pairs, float *out, float *pwr)
{
    size_t m = 0;
    for (size_t i = 0; i < pairs; i++) {
        /* y = x - x1 + 0.998 y1: corner ~40 Hz at 125k, 10 kHz away from the channel */
        const float xi = iq[2 * i], xq = iq[2 * i + 1];
        d->dci = xi - d->xi1 + 0.998f * d->dci; d->xi1 = xi;
        d->dcq = xq - d->xq1 + 0.998f * d->dcq; d->xq1 = xq;
        const float x = d->dci, y = d->dcq;
        const float c = d->ph_c[d->t], s = d->ph_s[d->t];
        if (++d->t == DM_TAB) d->t = 0;
        d->ai += x * c - y * s;
        d->aq += x * s + y * c;
        if (++d->k == 5) {
            d->k = 0;
            const float re = d->ai * d->pi + d->aq * d->pq, im = d->aq * d->pi - d->ai * d->pq;
            out[m] = atan2f(im, re) * (25000.0f / 6.2831853f);
            if (pwr) pwr[m] = d->ai * d->ai + d->aq * d->aq;
            m++;
            d->pi = d->ai; d->pq = d->aq;
            d->ai = d->aq = 0;
        }
    }
    return m;
}

void *lrb_fmdemod_new(int off_hz)
{
    fmdemod_t *d = heap_caps_malloc(sizeof(*d), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (d) fmdemod_init(d, off_hz);
    return d;
}
size_t lrb_fmdemod_feed(void *d, const int16_t *iq, size_t pairs, float *hz, float *pwr)
{
    return fmdemod_feed(d, iq, pairs, hz, pwr);
}

/* ---- test: B transmits, A grades ---------------------------------------- */

typedef struct {
    int16_t *buf;
    size_t cap, have;     /* pairs */
    atomic_bool armed;
    atomic_uint blocks, resets;
} cap_t;

static void cap_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    cap_t *c = ctx;
    if (!data) { atomic_fetch_add(&c->resets, 1); return; }
    atomic_fetch_add(&c->blocks, 1);
    if (!atomic_load(&c->armed) || c->have >= c->cap) return;
    size_t n = bytes / 4;
    if (n > c->cap - c->have) n = c->cap - c->have;
    memcpy(c->buf + 2 * c->have, data, n * 4);
    c->have += n;
}

static bool hold_a(void)
{
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) ls_mesh_radio_hold_bg(false);
    return held;
}

/* Biquad low-pass (RBJ), for grading only. */
typedef struct { float b0, b1, b2, a1, a2, z1, z2; } bq_t;
static void bq_lp(bq_t *q, float fc, float fs)
{
    const float w = 6.2831853f * fc / fs, al = sinf(w) / (2.0f * 0.7071f), cw = cosf(w), a0 = 1 + al;
    q->b0 = (1 - cw) / 2 / a0; q->b1 = (1 - cw) / a0; q->b2 = q->b0;
    q->a1 = -2 * cw / a0; q->a2 = (1 - al) / a0; q->z1 = q->z2 = 0;
}
static void bq_hp(bq_t *q, float fc, float fs)
{
    const float w = 6.2831853f * fc / fs, al = sinf(w) / (2.0f * 0.7071f), cw = cosf(w), a0 = 1 + al;
    q->b0 = (1 + cw) / 2 / a0; q->b1 = -(1 + cw) / a0; q->b2 = q->b0;
    q->a1 = -2 * cw / a0; q->a2 = (1 - al) / a0; q->z1 = q->z2 = 0;
}
static float bq(bq_t *q, float x)
{
    const float y = q->b0 * x + q->z1;
    q->z1 = q->b1 * x - q->a1 * y + q->z2;
    q->z2 = q->b2 * x - q->a2 * y;
    return y;
}

static float goertzel_amp(const float *x, size_t n, float f, float fs)
{
    const float w = 6.2831853f * f / fs, cw = 2.0f * cosf(w);
    float s1 = 0, s2 = 0;
    for (size_t i = 0; i < n; i++) { const float s0 = x[i] + cw * s1 - s2; s2 = s1; s1 = s0; }
    const float p = s1 * s1 + s2 * s2 - cw * s1 * s2;
    return 2.0f * sqrtf(fmaxf(p, 0)) / (float)n;
}

/* Grades a capture: residual offset, measured peak deviation at the tone,
   SINAD and the 2nd/3rd harmonics in a 3.4 kHz audio band. */
/* Where the energy is: a 128-bin DFT (977 Hz bins) averaged over 32 frames,
   strongest bins printed with their level relative to the median bin. */
static void spectrum(const int16_t *iq, size_t pairs)
{
    enum { N = 128, F = 32 };
    static float p[N];
    memset(p, 0, sizeof(p));
    const size_t step = pairs / F;
    float cw[N], sw[N];
    for (int k = 0; k < N; k++) { cw[k] = cosf(6.2831853f * k / N); sw[k] = sinf(6.2831853f * k / N); }
    float rms = 0;
    for (int f = 0; f < F && (size_t)(f * step + N) <= pairs; f++) {
        const int16_t *x = iq + 2 * f * step;
        for (int k = 0; k < N; k++) {
            float re = 0, im = 0;
            for (int n = 0; n < N; n++) {
                const int j = (k * n) % N;
                re += x[2 * n] * cw[j] + x[2 * n + 1] * sw[j];
                im += x[2 * n + 1] * cw[j] - x[2 * n] * sw[j];
            }
            p[k] += re * re + im * im;
        }
        for (int n = 0; n < N; n++) rms += (float)x[2 * n] * x[2 * n] + (float)x[2 * n + 1] * x[2 * n + 1];
    }
    float s[N];
    memcpy(s, p, sizeof(s));
    for (int i = 1; i < N; i++) for (int j = i; j > 0 && s[j] < s[j - 1]; j--) { float t = s[j]; s[j] = s[j - 1]; s[j - 1] = t; }
    const float med = fmaxf(s[N / 2], 1e-9f);
    printf("    spectrum (iq rms %.0f): ", (double)sqrtf(rms / (F * N)));
    for (int r = 0; r < 5; r++) {
        int best = 0;
        for (int k = 1; k < N; k++) if (p[k] > p[best]) best = k;
        const int kk = best >= N / 2 ? best - N : best;
        printf("%+.1fk %.0fdB  ", kk * 125.0 / N, (double)(10.0f * log10f(p[best] / med)));
        p[best] = 0;
    }
    printf("\n");
}

static void grade(const char *label, const int16_t *iq, size_t pairs, uint32_t tone)
{
    spectrum(iq, pairs);
    const size_t n = pairs / 5;
    float *fr = ls_mem_plain(heap_caps_malloc(n * sizeof(float), MALLOC_CAP_SPIRAM));
    if (!fr) { printf("  %s: no memory\n", label); return; }
    fmdemod_t d;
    fmdemod_init(&d, DM_OFF_HZ);
    const size_t m = fmdemod_feed(&d, iq, pairs, fr, NULL);
    const size_t skip = 250;                      /* 10 ms: filter and PLL settle */
    if (m <= skip + 2500) { printf("  %s: too short (%u)\n", label, (unsigned)m); heap_caps_free(fr); return; }
    float mean = 0;
    for (size_t i = skip; i < m; i++) mean += fr[i];
    mean /= (float)(m - skip);
    /* Voice band 300-3400 Hz, as a radio's audio path: the CTCSS tone and
       the carrier offset stay out of the SINAD. */
    bq_t q1, q2, q3, q4;
    bq_lp(&q1, 3400, 25000); bq_lp(&q2, 3400, 25000);
    bq_hp(&q3, 300, 25000); bq_hp(&q4, 300, 25000);
    float tot = 0;
    for (size_t i = 0; i < m; i++) fr[i] = bq(&q4, bq(&q3, bq(&q2, bq(&q1, fr[i] - mean))));
    const size_t s0 = skip * 2, len = m - s0;
    for (size_t i = s0; i < m; i++) tot += fr[i] * fr[i];
    tot /= (float)len;
    printf("  %s: %u samples, carrier offset %+.1f Hz, audio rms %.1f Hz", label, (unsigned)len, (double)mean, (double)sqrtf(tot));
    if (tone) {
        /* The tone lands a fraction of a 2 Hz bin off in A's timeline (B's
           timer and A's sample clock differ by ppm), and a Goertzel at the
           nominal frequency scallops: search +-3 Hz in 0.02 Hz steps, then
           take the residual of a least-squares sine fit at the peak (an
           IEEE 1057 style SINAD). */
        float best_f = (float)tone, best_a = 0;
        for (int k = -150; k <= 150; k++) {
            const float f = (float)tone + 0.02f * (float)k;
            const float a = goertzel_amp(fr + s0, len, f, 25000);
            if (a > best_a) { best_a = a; best_f = f; }
        }
        double sc = 0, ss = 0, cc = 0, sn = 0, cs = 0;
        const double w = 6.283185307179586 * best_f / 25000.0;
        for (size_t i = 0; i < len; i++) {
            const double c = cos(w * i), s = sin(w * i), x = fr[s0 + i];
            sc += x * c; ss += x * s; cc += c * c; sn += s * s; cs += c * s;
        }
        /* 2x2 normal equations for x ~ A cos + B sin */
        const double det = cc * sn - cs * cs;
        const double A = (sc * sn - ss * cs) / det, B = (ss * cc - sc * cs) / det;
        double res = 0;
        for (size_t i = 0; i < len; i++) {
            const double e = fr[s0 + i] - (A * cos(w * i) + B * sin(w * i));
            res += e * e;
        }
        res /= (double)len;
        const float a1 = (float)sqrt(A * A + B * B);
        const float a2 = goertzel_amp(fr + s0, len, 2.0f * best_f, 25000);
        const float a3 = goertzel_amp(fr + s0, len, 3.0f * best_f, 25000);
        printf(", tone at %.2f Hz (%+.0f ppm) peak dev %.0f Hz, SINAD %.1f dB, H2 %.1f dB, H3 %.1f dB",
               (double)best_f, (double)((best_f / (float)tone - 1.0f) * 1e6f), (double)a1,
               10.0 * log10(tot / fmax(res, 1e-6)),
               (double)(20.0f * log10f(fmaxf(a2, 1e-3f) / a1)), (double)(20.0f * log10f(fmaxf(a3, 1e-3f) / a1)));
    }
    printf("\n");
    heap_caps_free(fr);
}

static int s_dump;

static int cmd_test(uint32_t mhz_khz, uint32_t tone, uint32_t dev, int dbm)
{
    const uint32_t hz_a = mhz_khz * 1000u, hz_b = hz_a + DM_OFF_HZ;
    cap_t c = { .cap = 62500 };   /* 0.5 s */
    c.buf = heap_caps_malloc(c.cap * 4, MALLOC_CAP_SPIRAM);
    if (!c.buf) { printf("lrb fmtx test: no memory\n"); return 1; }
    if (!hold_a()) { heap_caps_free(c.buf); printf("lrb fmtx test: mesh holds radio A\n"); return 1; }
    int rc = 1;
    const bool chip_was = lr_wf_wide_chip_on();
    /* Narrow unless `chip`: chip wide clips on B a few cm away. */
    lr_wf_set_wide_chip(s_narrow == 0);
    if (lr_wf_start_consumer(hz_a, cap_consume, &c) != ESP_OK) { printf("lrb fmtx test: radio A capture did not start\n"); goto out; }
    vTaskDelay(pdMS_TO_TICKS(400));
    {
        lr_wf_wide_status w; lr_wf_wide_get(&w);
        printf("lrb fmtx test: A receives %.4f MHz (%s route, LO %.4f, %lu S/s), B sends FM at +10 kHz, %d dBm%s; A blocks so far %u\n",
               hz_a / 1e6, w.chip ? "chip wide" : w.wide ? "host wide" : "narrow", w.lo_hz / 1e6,
               (unsigned long)w.rate_hz, dbm,
               s_slices ? " (PA slices overridden)" : "", atomic_load(&c.blocks));
    }
    static const char *const NAME[4] = { "plain CW (no writes)", "carrier (word rewritten)", "tone", "tone + CTCSS 100.0" };
    s_verbose = true;
    for (int phase = 0; phase < 4; phase++) {
        /* 0: CW, nothing written (the reference); 1: the same word rewritten at
           25 kHz (residual FM of the method); 2: tone at dev; 3: tone + CTCSS */
        fmtx_cfg_t fc = { .hz = hz_b, .dbm = dbm, .dev_hz = dev, .tone_hz = phase >= 2 ? tone : 0,
                          .ctcss_tenths = phase == 3 ? 1000 : 0, .no_writes = phase == 0 };
        if (fmtx_start(&fc)) goto stop;
        vTaskDelay(pdMS_TO_TICKS(150));
        c.have = 0;
        const unsigned resets0 = atomic_load(&c.resets);
        const int64_t t_arm = esp_timer_get_time();
        atomic_store(&c.armed, true);
        const int64_t end = esp_timer_get_time() + 2000000;
        while (c.have < c.cap && esp_timer_get_time() < end) vTaskDelay(pdMS_TO_TICKS(10));
        const int64_t t_full = esp_timer_get_time();
        atomic_store(&c.armed, false);
        const unsigned cap_resets = atomic_load(&c.resets) - resets0;
        fmtx_stop();
        fmtx_print_stats(NAME[phase]);
        printf("    capture %u pairs in %lld ms (%.0f pairs/s), stream restarts inside %u\n", (unsigned)c.have,
               (long long)((t_full - t_arm) / 1000), c.have * 1e6 / (double)(t_full - t_arm), cap_resets);
        if (s_dump && phase == s_dump - 1) {
            /* 8192 pairs from 0.1 s in, as hex lines, for analysis on a PC */
            const uint8_t *b = (const uint8_t *)(c.buf + 2 * 12500);
            for (size_t i = 0; i < 8192 * 4 && 12500 + 8192 <= c.have; i += 64) {
                printf("IQ ");
                for (int j = 0; j < 64; j++) printf("%02x", b[i + j]);
                printf("\n");
                if ((i & 1023) == 0) vTaskDelay(1);
            }
        }
        grade(NAME[phase], c.buf, c.have, phase >= 2 ? tone : 0);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    s_verbose = false;
    rc = 0;
stop:;
    lr_wf_stats st;
    lr_wf_stop_if_stats(cap_consume, &c, &st);
    printf("lrb fmtx test: A blocks %u, restarts %u, lost pairs %lu, gaps %lu\n", atomic_load(&c.blocks),
           atomic_load(&c.resets), (unsigned long)st.lost_pairs, (unsigned long)st.gaps);
out:
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
    heap_caps_free(c.buf);
    return rc;
}

/* Grade whatever B is sending now at hz_b (keyed by someone else, the voice
   gateway): A captures 0.5 s on its narrow route 10 kHz below and prints
   the same report as `test`. */
int lrb_fmtx_a_check(uint32_t hz_b, uint32_t tone)
{
    cap_t c = { .cap = 62500 };
    c.buf = heap_caps_malloc(c.cap * 4, MALLOC_CAP_SPIRAM);
    if (!c.buf) return 1;
    if (!hold_a()) { heap_caps_free(c.buf); printf("check: mesh holds radio A\n"); return 1; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    int rc = 1;
    if (lr_wf_start_consumer(hz_b - DM_OFF_HZ, cap_consume, &c) == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(300));
        const unsigned r0 = atomic_load(&c.resets);
        atomic_store(&c.armed, true);
        const int64_t end = esp_timer_get_time() + 2000000;
        while (c.have < c.cap && esp_timer_get_time() < end) vTaskDelay(pdMS_TO_TICKS(10));
        atomic_store(&c.armed, false);
        printf("check: A captured %u pairs, stream restarts inside %u\n", (unsigned)c.have, atomic_load(&c.resets) - r0);
        lr_wf_stats st;
        lr_wf_stop_if_stats(cap_consume, &c, &st);
        grade("check", c.buf, c.have, tone);
        rc = 0;
    } else printf("check: radio A capture did not start\n");
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
    heap_caps_free(c.buf);
    return rc;
}

/* ---- relay: A receives, B sends ----------------------------------------- */

typedef struct {
    fmdemod_t d;
    float fr[64], pw[64];
    float noise;              /* channel power floor estimate */
    float sq_ratio;           /* open above noise x this */
    int hold;                 /* samples of tail left */
    bool open;
    uint32_t max_dev;
    atomic_uint opened, samples, dropped, blocks, resets;
    float level_db;
} relay_t;

static void relay_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    relay_t *r = ctx;
    if (!data) { atomic_fetch_add(&r->resets, 1); return; }
    atomic_fetch_add(&r->blocks, 1);
    const int16_t *iq = (const int16_t *)data;
    size_t pairs = bytes / 4;
    while (pairs) {
        const size_t take = pairs > 300 ? 300 : pairs;
        const size_t m = fmdemod_feed(&r->d, iq, take, r->fr, r->pw);
        iq += 2 * take; pairs -= take;
        int16_t pcm[64];
        for (size_t i = 0; i < m; i++) {
            /* Floor: follows down fast, up very slowly (a carrier never drags it up much). */
            const float p = r->pw[i] + 1.0f;
            r->noise = p < r->noise ? r->noise * 0.99f + p * 0.01f : r->noise * 0.99999f + p * 0.00001f;
            if (p > r->noise * r->sq_ratio) {
                if (!r->open) { r->open = true; atomic_fetch_add(&r->opened, 1); }
                r->hold = 25000 / 4;          /* 250 ms tail */
            } else if (r->hold > 0 && --r->hold == 0) r->open = false;
            float f = r->open ? r->fr[i] : 0.0f;
            if (f > (float)r->max_dev) f = (float)r->max_dev;
            if (f < -(float)r->max_dev) f = -(float)r->max_dev;
            pcm[i] = (int16_t)lrintf(f * 32767.0f / (float)r->max_dev);
        }
        if (m) {
            atomic_fetch_add(&r->samples, (unsigned)m);
            const size_t k = fmtx_push(pcm, m);
            if (k < m) atomic_fetch_add(&r->dropped, (unsigned)(m - k));
        }
    }
}

static int cmd_relay(uint32_t in_khz, uint32_t out_khz, unsigned secs, int dbm, uint32_t ctcss, float sq_db)
{
    relay_t *r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r) return 1;
    /* A's LO sits 10 kHz below the input channel (its DC off the channel). */
    const uint32_t lo = in_khz * 1000u - DM_OFF_HZ;
    fmdemod_init(&r->d, DM_OFF_HZ);
    r->noise = 1e12f;
    r->sq_ratio = powf(10.0f, sq_db / 10.0f);
    r->max_dev = MAX_DEV_HZ;
    if (!hold_a()) { heap_caps_free(r); printf("lrb fmtx relay: mesh holds radio A\n"); return 1; }
    fmtx_cfg_t fc = { .hz = out_khz * 1000u, .dbm = dbm, .dev_hz = MAX_DEV_HZ, .ctcss_tenths = ctcss };
    int rc = 1;
    if (fmtx_start(&fc)) goto out;
    /* Keep a quarter second of audio queued so A's block timing never runs B dry. */
    s_fm.mute = true;
    if (lr_wf_start_consumer(lo, relay_consume, r) != ESP_OK) { fmtx_stop(); printf("lrb fmtx relay: radio A capture did not start\n"); goto out; }
    printf("lrb fmtx relay: A hears %.4f MHz -> B sends %.4f MHz, %d dBm, squelch %.0f dB, CTCSS %.1f, %u s (any key ends)\n",
           in_khz / 1e3, out_khz / 1e3, dbm, (double)sq_db, ctcss / 10.0, secs);
    while (fmtx_level() < 25000 / 4) vTaskDelay(pdMS_TO_TICKS(5));
    s_fm.mute = false;
    const int64_t t0 = esp_timer_get_time();
    int64_t next = t0 + 5000000;
    while (esp_timer_get_time() - t0 < (int64_t)secs * 1000000) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (esp_timer_get_time() >= next) {
            next += 5000000;
            printf("  t=%llds open=%d opened %u floor %.1f dB queue %u ms dropped %u underruns %u\n",
                   (long long)((esp_timer_get_time() - t0) / 1000000), r->open, atomic_load(&r->opened),
                   (double)(10.0f * log10f(r->noise)), fmtx_level() * 1000 / LRB_FMTX_RATE,
                   atomic_load(&r->dropped), atomic_load(&s_fm.under));
        }
        if (key_pressed()) break;
    }
    lr_wf_stats st;
    lr_wf_stop_if_stats(relay_consume, r, &st);
    fmtx_stop();
    fmtx_print_stats("relay");
    printf("lrb fmtx relay: A blocks %u restarts %u lost pairs %lu gaps %lu, demod samples %u, opened %u\n",
           atomic_load(&r->blocks), atomic_load(&r->resets), (unsigned long)st.lost_pairs,
           (unsigned long)st.gaps, atomic_load(&r->samples), atomic_load(&r->opened));
    rc = 0;
out:
    ls_mesh_radio_hold_bg(false);
    heap_caps_free(r);
    return rc;
}

/* ---- console ------------------------------------------------------------ */

static uint32_t khz_arg(const char *s)
{
    return (uint32_t)lrint(atof(s) * 1000.0);
}

/* The bench options of one command back to the defaults, so a later
   lrb_fmtx_open from APRS, P25 or the gateway gets the engine setting alone. */
static void bench_reset(void)
{
    s_dump = 0; s_narrow = -1; s_cpu = -1; s_cpu_cyc = 0; s_cpu_tick = 0; s_cpu_guard = 0; s_cpu_lerp = true;
}

bool lrb_fmtx_engine_cpu(void) { return s_engine_cpu; }
void lrb_fmtx_set_engine_cpu(bool on) { s_engine_cpu = on; }

static int fmtx_command(int argc, char **argv);

int lrb_fmtx_command(int argc, char **argv)
{
    bench_reset();
    s_slices = 0;
    const int r = fmtx_command(argc, argv);
    bench_reset();
    return r;
}

static int fmtx_command(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "";
    if (!strcmp(sub, "engine")) {
        if (argc > 3 && (!strcmp(argv[3], "cpu") || !strcmp(argv[3], "host"))) s_engine_cpu = argv[3][0] == 'c';
        else if (argc > 3) { printf("lrb fmtx engine [cpu|host]\n"); return 1; }
        printf("lrb fmtx engine: %s\n", s_engine_cpu
               ? "cpu (radio B's own CPU writes each sample on its 32 MHz count; APRS, P25, gateway use it)"
               : "host (the P4's 25 kHz timer interrupt writes each sample)");
        return 0;
    }
    if (!strcmp(sub, "qbits")) {
        if (argc > 3) { const int n = atoi(argv[3]); if (n < 0 || n > 12) { printf("lrb fmtx qbits 0..12\n"); return 1; } s_qbits = (unsigned)n; }
        printf("lrb fmtx qbits: %u (both engines put each sample on a %u-word grid and carry the rest)\n", s_qbits,
               1u << s_qbits);
        return 0;
    }
    int dbm = -9;
    uint32_t ctcss = 0, dev = 2500, secs = 10;
    float sq = 10;
    uint32_t pos[4] = { 0 };
    int np = 0;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "dbm") && i + 1 < argc) { dbm = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "ctcss") && i + 1 < argc) { ctcss = (uint32_t)lrint(atof(argv[++i]) * 10); continue; }
        if (!strcmp(argv[i], "dev") && i + 1 < argc) { dev = (uint32_t)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "sq") && i + 1 < argc) { sq = (float)atof(argv[++i]); continue; }
        if (!strcmp(argv[i], "dump") && i + 1 < argc) { s_dump = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "pa") && i + 1 < argc) { s_slices = atoi(argv[++i]) & 7; continue; }
        if (!strcmp(argv[i], "narrow")) { s_narrow = 1; continue; }
        if (!strcmp(argv[i], "chip")) { s_narrow = 0; continue; }
        if (!strcmp(argv[i], "cpu")) { s_cpu = 1; continue; }
        if (!strcmp(argv[i], "host")) { s_cpu = 0; continue; }
        if (!strcmp(argv[i], "cyc") && i + 1 < argc) { s_cpu_cyc = (uint32_t)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "tick")) {
            s_cpu = 1;
            s_cpu_tick = i + 1 < argc && !strncmp(argv[i + 1], "0x", 2) ? (uint32_t)strtoul(argv[++i], NULL, 16) : LRB_FMC_TICK;
            continue;
        }
        if (!strcmp(argv[i], "guard") && i + 1 < argc) { s_cpu_guard = (uint32_t)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "nolerp")) { s_cpu_lerp = false; continue; }
        if (np < 4) pos[np++] = strchr(argv[i], '.') || atof(argv[i]) >= 100 ? khz_arg(argv[i]) : (uint32_t)atoi(argv[i]);
    }
    /* `cpu` paces by B's 32 MHz count unless `cyc N` asks for counted cycles */
    if (s_cpu_cyc) s_cpu = 1;
    if (dbm < -9 || dbm > 22) { printf("lrb fmtx: dbm -9..22\n"); return 1; }
    if (dev < 100 || dev > MAX_DEV_HZ) { printf("lrb fmtx: dev 100..%u Hz\n", MAX_DEV_HZ); return 1; }
    if (!strcmp(sub, "test")) {
        const uint32_t khz = np > 0 && pos[0] >= 100000 ? pos[0] : 915000;
        const uint32_t tone = np > 1 ? pos[1] / (pos[1] >= 100000 ? 1000 : 1) : 1000;
        return cmd_test(khz, tone ? tone : 1000, dev, dbm);
    }
    if (!strcmp(sub, "tone")) {
        if (np < 1 || pos[0] < 100000) { printf("usage: lrb fmtx tone <MHz> [Hz] [secs] [dev Hz] [dbm N] [ctcss Hz]\n"); return 1; }
        const uint32_t tone = np > 1 ? pos[1] / (pos[1] >= 100000 ? 1000 : 1) : 1000;
        if (np > 2) secs = pos[2] / (pos[2] >= 100000 ? 1000 : 1);
        if (secs > MAX_SECS) secs = MAX_SECS;
        fmtx_cfg_t fc = { .hz = pos[0] * 1000u, .dbm = dbm, .dev_hz = dev, .tone_hz = tone, .ctcss_tenths = ctcss };
        if (fmtx_start(&fc)) return 1;
        printf("lrb fmtx: %.4f MHz, %lu Hz tone at %lu Hz deviation, %d dBm, %lu s (any key ends)\n", pos[0] / 1e3,
               (unsigned long)tone, (unsigned long)dev, dbm, (unsigned long)secs);
        const int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
        while (esp_timer_get_time() < end) { vTaskDelay(pdMS_TO_TICKS(50)); if (key_pressed()) break; }
        fmtx_stop();
        fmtx_print_stats("tone");
        return 0;
    }
    if (!strcmp(sub, "relay")) {
        if (np < 2 || pos[0] < 100000 || pos[1] < 100000) {
            printf("usage: lrb fmtx relay <in MHz> <out MHz> [secs] [dbm N] [ctcss Hz] [sq dB]\n");
            return 1;
        }
        if (np > 2) secs = pos[2] / (pos[2] >= 100000 ? 1000 : 1);
        if (secs > MAX_SECS) secs = MAX_SECS;
        return cmd_relay(pos[0], pos[1], secs, dbm, ctcss, sq);
    }
    printf("lrb fmtx test [MHz] [tone Hz] [dev Hz] [dbm N] [cpu|host [cyc N]]\n"
           "  (cpu: radio B's own CPU writes the word on its 32 MHz count, no host interrupt a sample;\n"
           "   host: the P4's timer interrupt; cyc N: B counts cycles instead; guard N: B's interrupts\n"
           "   off N counts before each write; nolerp: bare sine table; works with any subcommand)\n"
           "lrb fmtx tone <MHz> [Hz] [secs] [dev Hz] [dbm N] [ctcss Hz]\n"
           "lrb fmtx relay <in MHz> <out MHz> [secs] [dbm N] [ctcss Hz] [sq dB]\n"
           "lrb fmtx engine [cpu|host]   the path APRS, P25 and the voice gateway key B with (RAM)\n");
    return 1;
}
