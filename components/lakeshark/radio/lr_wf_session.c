#include "../core/ls_mem_plain.h"
#include "esp_attr.h"
#include "lr_wf_session.h"
#include "lr_iq_spectrum.h"
#include "lr2021_iq_queue.h"
#include "lr_ddc.h"
#include "ls_lora.h"
#include "ls_lora_iq.h"
#include "ls_lora_lr20xx.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include "ls_cold.h"
#include "esp_log.h"
#ifdef ESP_PLATFORM
#include "esp_cpu.h"
#define WF_CYCLES() esp_cpu_get_cycle_count()
#else
#define WF_CYCLES() 0u
#endif

/* Wide hand-off: the capture task only copies each published block (1 KiB,
 * 512 IQ8 pairs, ~1125 a second at 576k) into a PSRAM ring; the owner task
 * on core 1 expands, down-converts and feeds. 128 slots hold 114 ms, against
 * the narrow queue's 20 ms, because a 4 KiB check batch lands four at once. */
#define WIDE_SLOTS       128u
#define WIDE_SLOT_BYTES  1024u
#define WIDE_SLOT_PAIRS  (WIDE_SLOT_BYTES / 2)
#define WIDE_CHUNK_PAIRS 256u
/* lr_ddc_out_max(512 pairs at 576k) is 113; leave room. */
#define WIDE_OUT_PAIRS   260u  /* also holds a 250k block after /2 */
/* Two check batches behind still counts as keeping up. */
#define WIDE_SPARE_SLOTS 8u
/* 31 ms of the narrow queue's 327. The owner shares core 0 with the capture
   and Bluetooth, so a few blocks waiting is ordinary; with one allowed, 34 a
   second were called late, and each restarted FM's squelch. */
#define NARROW_SPARE_SLOTS 12u
#define WIDE_RATE_HZ     576000u
#define WIDE_STATS_PAIRS WIDE_RATE_HZ  /* publish cycle averages about once a second */
_Static_assert((WIDE_SLOTS & (WIDE_SLOTS - 1)) == 0, "ring index wraps by mask");

typedef struct {
    atomic_uint write_index, read_index;
    struct { uint64_t first_pair; uint32_t bytes; } meta[WIDE_SLOTS];
    uint8_t data[WIDE_SLOTS][WIDE_SLOT_BYTES];
} wide_t;
/* The owner's per-sample state. Internal RAM measured no faster than PSRAM
   for the DDC (compute bound), so it stays in PSRAM; lr_ddc_t is ~22 KB,
   most of it the coefficient table. */
typedef struct {
    lr_ddc_t ddc;
    int16_t in[2 * WIDE_SLOT_PAIRS];
    int16_t out[2 * WIDE_OUT_PAIRS];
} wide_dsp_t;

typedef struct {
    lr2021_iq_queue queue;
    atomic_bool stop, done, capture_stop, capture_done;
    /* Set once whoever waits on this session stopped waiting (a bounded
       wait ran out): its holder may be gone, so no more consumer calls. */
    atomic_bool orphaned;
    /* The session pointer and the owner task each hold one; the last to let
       go frees it, so a session given up on is freed by its owner later. */
    atomic_int refs;
    lr20xx_stream_result_t result;
    esp_err_t error, capture_error;
    uint32_t hz;
    lr_wf_consumer_t consume;
    void *ctx;
    atomic_uint lost_pairs, gaps;
    /* This run's route, fixed while its capture task lives. */
    bool run_wide, run_chip, chip_plus, broadcast;
    /* Chip wide: the radio decimates (lr20xx_chip_ddc_live) and the capture
       task only widens its int8 pairs into the narrow queue's IQ16 blocks. */
    uint8_t chip_stage[1024] __attribute__((aligned(4)));
    size_t chip_n;
    uint64_t chip_first;
    lr20xx_chip_ddc_result_t chip_result;
    int32_t run_offset;
    lr20xx_iq_config_t iq;
    wide_t *wide;           /* PSRAM, from the first wide run to stop */
    wide_dsp_t *dsp;        /* PSRAM, same lifetime */
    bool ddc_ready;         /* dsp->ddc designed for WIDE_RATE_HZ at its offset */
    /* lr_wf_retune: the channel asked for (0: none) and when; the owner
       moves retune_t0 to retune_from and times the first block after. */
    atomic_uint retune_hz;
    int64_t retune_t0, retune_from;
} session_t;
static session_t *session;
static lr_wf_tap_t s_tap;
void lr_wf_set_tap(lr_wf_tap_t tap) { __atomic_store_n(&s_tap, tap, __ATOMIC_RELEASE); }
static inline void tap_block(const uint8_t *data, size_t bytes, uint32_t hz)
{
    const lr_wf_tap_t tap = __atomic_load_n(&s_tap, __ATOMIC_ACQUIRE);
    if (tap) tap(data, bytes, hz);
}

static atomic_bool wide_on, wide_force;
/* Chip wide is the default: the cheapest LR stream (no FIFO polling, no
   down-converter on the P4). A radio that refuses the program turns it off
   for the boot (chip_failed); `lora lrwide chip on` asks again. */
static atomic_bool wide_chip = true, chip_failed;
/* What a run takes: the setting, or an owner's pin (lr_wf_set_wide_force). */
static inline bool wide_want(void) { return atomic_load(&wide_on) || atomic_load(&wide_force); }
/* Chip wide: 1 MS/s on source 1, the LR2021 decimates by 8 to 125k itself,
   the channel a quarter rate above the LO. */
#define CHIP_CODE      0x19u      /* source-1 divider: 1 MS/s */
#define CHIP_RATE_HZ   1000000u
#define CHIP_OFFSET_HZ (CHIP_RATE_HZ / 4)
#define CHIP_DEC       8u
/* CIC2 /8 has gain 64, and source 1 carries 6-bit values under the FSK setup
   the raw routes use (-32..31, per lr2021-sdr's host SDR notes). Shift 6 left
   them at -32..31, two bits of the int8 unused: measured I/Q peaked
   near +-13 and rtl_tcp needed lr_shift 5. Shift 5 doubles that and cannot
   wrap (+-64). Shift 4 could: the fs/4 mix can turn -32 into +32, and
   32 * 64 / 16 is 128, unless the chip program saturates, which is unchecked. */
#define CHIP_SHIFT     5u
/* Weak: host tests link the session against a fake stream with no chip path. */
#pragma weak lr20xx_chip_ddc_live
#pragma weak lr20xx_stream_live_cancel
/* Bounded waits. A capture asked to stop ends within a poll, or within
   LR20XX_LIVE_IDLE_US when no samples come; these only run out when the
   radio driver itself is stuck. Then the session is given up instead of
   freezing whoever stops it: on 11-25 a UI-owned stop waited forever and the
   UI stall watchdog aborted. The owner's is the shorter, so a stop normally
   finds it done. */
#define CAPTURE_WAIT_US 1500000
#define STOP_WAIT_US    2000000
static bool wait_flag(atomic_bool *flag, int64_t us)
{
    const int64_t until = esp_timer_get_time() + us;
    while (!atomic_load_explicit(flag, memory_order_acquire)) {
        if (esp_timer_get_time() >= until) return false;
        vTaskDelay(1);
    }
    return true;
}
/* Sessions given up on whose owner task still runs. A new session would
   fight it for the radio, and its late restore of the LoRa setup would
   undo the new one's, so starts are refused until it ends. */
static atomic_uint s_orphans;
static void set_orphaned(session_t *s)
{
    if (!atomic_exchange(&s->orphaned, true)) atomic_fetch_add(&s_orphans, 1);
}
static void session_put(session_t *s)
{
    if (atomic_fetch_sub_explicit(&s->refs, 1, memory_order_acq_rel) != 1) return;
    const bool orphan = atomic_load(&s->orphaned);
    heap_caps_free(s->wide);
    heap_caps_free(s->dsp);
    heap_caps_free(s);
    if (orphan) atomic_fetch_sub(&s_orphans, 1);
}
void lr_wf_set_wide_chip(bool on) { atomic_store(&wide_chip, on); if (on) atomic_store(&chip_failed, false); }
/* The driver moved the I/Q bus to a slower clock: a chip route refused at the
   old one may start now. */
void lr_wf_chip_retry(void) { atomic_store(&chip_failed, false); }
bool lr_wf_wide_chip_on(void) { return atomic_load(&wide_chip); }
static inline bool chip_usable(void)
{
    return atomic_load(&wide_chip) && !atomic_load(&chip_failed) && lr20xx_chip_ddc_live;
}
bool lr_wf_shared_wide(void) { return atomic_load(&wide_on) || chip_usable(); }
static uint32_t chip_lo(uint32_t hz, bool *plus);
bool lr_wf_chip_wide_for(uint32_t hz) { return chip_usable() && chip_lo(hz, NULL); }
/* The LO for chip wide at hz: a quarter rate below, or above where below is
   out of range or on the other input. 0 when neither fits. */
static uint32_t chip_lo(uint32_t hz, bool *plus)
{
    const uint32_t caps = ls_lora_caps();
    for (int up = 0; up < 2; up++) {
        const uint32_t lo = up ? hz + CHIP_OFFSET_HZ : hz - CHIP_OFFSET_HZ;
        if (ls_lora_packet_rx_hz_ok(caps, lo) && lr20xx_path_for_hz(lo) == lr20xx_path_for_hz(hz)) {
            if (plus) *plus = up;
            return lo;
        }
    }
    return 0;
}
bool lr_wf_wide_on(void) { return atomic_load(&wide_on); }
void lr_wf_set_wide_force(bool on) { atomic_store(&wide_force, on); }
/* TIME MACHINE's copy of what the consumer gets (lr_wf_set_capture_tap). */
static _Atomic(lr_wf_capture_tap_t) s_capture_tap;
void lr_wf_set_capture_tap(lr_wf_capture_tap_t tap) { atomic_store(&s_capture_tap, tap); }
static inline void tap_out(uint32_t hz, const uint8_t *d, size_t bytes)
{
    const lr_wf_capture_tap_t t = atomic_load_explicit(&s_capture_tap, memory_order_acquire);
    if (t) t(hz, d, bytes);
}
void lr_wf_capture_narrow(uint32_t hz, const int16_t *pairs, int n)
{
    enum { UP = 4, IN = 64 };
    static EXT_RAM_BSS_ATTR int16_t out[IN * UP * 2];
    static int last[2];
    static bool running;
    if (!atomic_load_explicit(&s_capture_tap, memory_order_acquire)) { running = false; return; }
    if (!pairs || n <= 0) { if (running) tap_out(hz, NULL, 0); running = false; return; }
    if (!running) { last[0] = pairs[0]; last[1] = pairs[1]; running = true; }
    for (int at = 0; at < n;) {
        int k = 0;
        for (; k < IN && at < n; ++k, ++at)
            for (int c = 0; c < 2; ++c) {
                const int next = pairs[2 * at + c];
                for (int u = 0; u < UP; ++u)
                    out[2 * (UP * k + u) + c] = (int16_t)(last[c] + (next - last[c]) * (u + 1) / UP);
                last[c] = next;
            }
        tap_out(hz, (const uint8_t *)out, (size_t)k * UP * 4);
    }
}
static atomic_int wide_offset = LR_WF_WIDE_DEFAULT_HZ;
_Static_assert(LR_WF_WIDE_DEFAULT_HZ * 4 == WIDE_RATE_HZ, "default offset is lr_ddc's in/4 path");
static struct {
    atomic_bool active, wide, chip;
    atomic_uint channel_hz, lo_hz, rate_hz;
    atomic_uint ddc_mcycles, expand_mcycles;
    atomic_uint queue_high_water, queue_drops, fifo_overflows, fifo_full;
    atomic_uint runs, switches, in_pairs, out_pairs, ddc_dropped;
    atomic_uint bad_at_us, bad_drain_gap_us, bad_wake_late_us, bad_drain_us, bad_peak_fifo;
    atomic_uint bad_level_us, bad_read_us, bad_publish_us, bad_agc_us, bad_busy_us;
    atomic_uint retunes, retune_us, retune_max_us;
} st;

static void wide_clear_counters(void)
{
    atomic_store(&st.ddc_mcycles, 0); atomic_store(&st.expand_mcycles, 0);
    atomic_store(&st.queue_high_water, 0); atomic_store(&st.queue_drops, 0);
    atomic_store(&st.fifo_overflows, 0); atomic_store(&st.fifo_full, 0);
    atomic_store(&st.runs, 0); atomic_store(&st.switches, 0);
    atomic_store(&st.in_pairs, 0); atomic_store(&st.out_pairs, 0);
    atomic_store(&st.ddc_dropped, 0);
    atomic_store(&st.bad_at_us, 0); atomic_store(&st.bad_drain_gap_us, 0);
    atomic_store(&st.bad_wake_late_us, 0); atomic_store(&st.bad_drain_us, 0);
    atomic_store(&st.bad_peak_fifo, 0);
    atomic_store(&st.bad_level_us, 0); atomic_store(&st.bad_read_us, 0);
    atomic_store(&st.bad_publish_us, 0); atomic_store(&st.bad_agc_us, 0); atomic_store(&st.bad_busy_us, 0);
    atomic_store(&st.retunes, 0); atomic_store(&st.retune_us, 0); atomic_store(&st.retune_max_us, 0);
}
esp_err_t lr_wf_set_wide(bool on, int32_t offset_hz)
{
    const int32_t mag = offset_hz < 0 ? -offset_hz : offset_hz;
    if (mag < LR_WF_WIDE_OFFSET_MIN_HZ || mag > LR_WF_WIDE_OFFSET_MAX_HZ)
        return ESP_ERR_INVALID_ARG;
    atomic_store(&wide_offset, offset_hz);
    atomic_store(&wide_on, on);
    wide_clear_counters();
    return ESP_OK;
}
void lr_wf_wide_get(lr_wf_wide_status *out)
{
    *out = (lr_wf_wide_status){
        .on = atomic_load(&wide_on), .offset_hz = atomic_load(&wide_offset),
        .active = atomic_load(&st.active), .wide = atomic_load(&st.wide),
        .chip_on = atomic_load(&wide_chip), .chip = atomic_load(&st.chip),
        .chip_failed = atomic_load(&chip_failed),
        .channel_hz = atomic_load(&st.channel_hz), .lo_hz = atomic_load(&st.lo_hz),
        .rate_hz = atomic_load(&st.rate_hz),
        .ddc_mcycles = atomic_load(&st.ddc_mcycles),
        .expand_mcycles = atomic_load(&st.expand_mcycles),
        .queue_slots = WIDE_SLOTS, .queue_high_water = atomic_load(&st.queue_high_water),
        .queue_drops = atomic_load(&st.queue_drops),
        .fifo_overflows = atomic_load(&st.fifo_overflows), .fifo_full = atomic_load(&st.fifo_full),
        .runs = atomic_load(&st.runs), .switches = atomic_load(&st.switches),
        .in_pairs = atomic_load(&st.in_pairs), .out_pairs = atomic_load(&st.out_pairs),
        .ddc_dropped = atomic_load(&st.ddc_dropped),
        .bad_at_us = atomic_load(&st.bad_at_us), .bad_drain_gap_us = atomic_load(&st.bad_drain_gap_us),
        .bad_wake_late_us = atomic_load(&st.bad_wake_late_us), .bad_drain_us = atomic_load(&st.bad_drain_us),
        .bad_peak_fifo = atomic_load(&st.bad_peak_fifo),
        .bad_level_us = atomic_load(&st.bad_level_us), .bad_read_us = atomic_load(&st.bad_read_us),
        .bad_publish_us = atomic_load(&st.bad_publish_us), .bad_agc_us = atomic_load(&st.bad_agc_us),
        .bad_busy_us = atomic_load(&st.bad_busy_us),
        .retunes = atomic_load(&st.retunes), .retune_us = atomic_load(&st.retune_us),
        .retune_max_us = atomic_load(&st.retune_max_us),
    };
}
/* The first checked block of a run: the tune is confirmed, and a retune's
   cost is known. */
static void confirm(session_t *s, bool *confirmed)
{
    lr_spec_begin(s->hz); *confirmed = true;
    if (!s->retune_from) return;
    const uint32_t us = (uint32_t)(esp_timer_get_time() - s->retune_from);
    s->retune_from = 0;
    atomic_store(&st.retune_us, us);
    if (us > atomic_load(&st.retune_max_us)) atomic_store(&st.retune_max_us, us);
}
/* The setting differs from what this run streams. */
static bool switch_wanted(const session_t *s)
{
    if (s->broadcast) return false;
    const bool chip = chip_usable() && chip_lo(s->hz, NULL), on = wide_want() || chip;
    if (on != s->run_wide || chip != s->run_chip) return true;
    return on && !s->run_chip && atomic_load(&wide_offset) != s->run_offset;
}

static bool IRAM_ATTR collect(void *arg, const uint8_t *data, size_t bytes, uint64_t first)
{
    session_t *s = arg;
    if (atomic_load(&s->capture_stop)) return false;
    if (lr2021_iq_queue_push(&s->queue, data, bytes, first, 1)) return true;
    atomic_fetch_add(&s->lost_pairs, bytes / 4);
    atomic_fetch_add(&s->gaps, 1);
    return false; /* producer stops; next session starts a fresh generation */
}
/* Copy only: no DSP on the capture core. A full ring stops the producer. */
static bool IRAM_ATTR collect_wide(void *arg, const uint8_t *data, size_t bytes, uint64_t first,
                                   uint32_t rate, lr20xx_iq_format_t format)
{
    session_t *s = arg;
    wide_t *q = s->wide;
    if (atomic_load(&s->capture_stop)) return false;
    const unsigned w = atomic_load_explicit(&q->write_index, memory_order_relaxed);
    const unsigned r = atomic_load_explicit(&q->read_index, memory_order_acquire);
    if (rate == (s->broadcast ? 250000u : WIDE_RATE_HZ) && format == LR20XX_IQ8 && bytes && bytes <= WIDE_SLOT_BYTES &&
        !(bytes % 2) && w - r < WIDE_SLOTS) {
        const unsigned slot = w & (WIDE_SLOTS - 1);
        q->meta[slot].first_pair = first; q->meta[slot].bytes = bytes;
        memcpy(q->data[slot], data, bytes);
        atomic_store_explicit(&q->write_index, w + 1, memory_order_release);
        if (w + 1 - r > atomic_load(&st.queue_high_water)) atomic_store(&st.queue_high_water, w + 1 - r);
        return true;
    }
    atomic_fetch_add(&s->lost_pairs, bytes / 2);
    atomic_fetch_add(&s->gaps, 1);
    atomic_fetch_add(&st.queue_drops, 1);
    return false;
}
/* Chip wide: int8 pairs, already at 125k with the channel at 0 Hz, widened
   to IQ16 and pushed in 256-pair blocks, as the narrow stream pushes them. */
static bool collect_chip(void *arg, const uint8_t *iq8, size_t bytes, uint64_t first)
{
    session_t *s = arg;
    if (atomic_load(&s->capture_stop)) return false;
    const uint64_t have = s->chip_first + s->chip_n / 4;
    /* A lapped ring (the host stalled past the radio's 14 ms) is a jump in
       first: the part block goes, and the pump resets the decoders there. */
    if (s->chip_n && first != have) {
        atomic_fetch_add(&s->lost_pairs, (unsigned)(first - have + s->chip_n / 4));
        s->chip_n = 0;
    }
    if (!s->chip_n) s->chip_first = first;
    for (size_t k = 0; k < bytes; k++) {
        const int16_t v = (int16_t)((int8_t)iq8[k] * 256);
        s->chip_stage[s->chip_n++] = (uint8_t)v;
        s->chip_stage[s->chip_n++] = (uint8_t)((uint16_t)v >> 8);
        if (s->chip_n == sizeof(s->chip_stage)) {
            if (!lr2021_iq_queue_push(&s->queue, s->chip_stage, s->chip_n, s->chip_first, 1)) {
                atomic_fetch_add(&s->lost_pairs, (unsigned)(s->chip_n / 4));
                atomic_fetch_add(&s->gaps, 1);
                atomic_fetch_add(&st.queue_drops, 1);
                return false;
            }
            s->chip_first += s->chip_n / 4;
            s->chip_n = 0;
        }
    }
    atomic_fetch_add(&st.in_pairs, (unsigned)(bytes / 2) * CHIP_DEC);
    atomic_fetch_add(&st.out_pairs, (unsigned)(bytes / 2));
    return true;
}
static void capture(void *arg)
{
    session_t *s = arg;
    if (s->run_chip) {
        s->chip_n = 0; s->chip_first = 0;
        const lr20xx_chip_ddc_cfg_t cfg = {.lo_hz = s->iq.frequency_hz, .code = CHIP_CODE,
                                           .dec = CHIP_DEC, .shift = CHIP_SHIFT, .lrgain = true,
                                           .plus = s->chip_plus};
        s->capture_error = lr20xx_chip_ddc_live(&cfg, collect_chip, s, &s->chip_result);
        if (s->chip_result.laps) atomic_fetch_add(&st.fifo_overflows, s->chip_result.laps);
        if (!atomic_load(&s->capture_stop))
            ESP_LOGW("lr_wf", "chip wide run ended: %s, %lu pairs out, laps %lu, busy timeouts %lu, chip overruns %lu busy_max %lu",
                     esp_err_to_name(s->capture_error), (unsigned long)s->chip_result.out_pairs,
                     (unsigned long)s->chip_result.laps, (unsigned long)s->chip_result.timeouts,
                     (unsigned long)s->chip_result.chip_overruns, (unsigned long)s->chip_result.chip_busy_max);
        atomic_store_explicit(&s->capture_done, true, memory_order_release);
        vTaskDelete(NULL);
        return;
    }
    s->capture_error = s->run_wide ? lr20xx_stream_live(&s->iq, collect_wide, s, &s->result)
                                   : lr20xx_stream_source2_live(collect, s, &s->result);
    atomic_store_explicit(&s->capture_done, true, memory_order_release);
    vTaskDelete(NULL);
}

enum { RUN_STOP, RUN_SWITCH, RUN_FAIL, RUN_RETUNE };

/* The owner sleeps when its queue is empty. A receiver that uses all the time
   core 0 has left never empties it (FM drops the late blocks, so the run does
   not end either), IDLE0 then trips the 5 s task watchdog and each register
   dump stalls the panel (blue flashes). One tick now, as the capture's own
   loop takes; the queue holds far more than that. */
#define OWNER_UNRESTED_US 250000
static void owner_rest(int64_t *rested, bool slept)
{
    const int64_t now = esp_timer_get_time();
    if (!slept && now - *rested < OWNER_UNRESTED_US) return;
    if (!slept) vTaskDelay(1);
    *rested = esp_timer_get_time();
}

static int pump_narrow(session_t *s, bool *confirmed)
{
    uint64_t expected = 0;
    int64_t deadline = esp_timer_get_time() + 1000000, rested = esp_timer_get_time();
    while (!atomic_load(&s->stop) && !atomic_load_explicit(&s->capture_done, memory_order_acquire)) {
        if (atomic_load(&s->retune_hz)) return RUN_RETUNE;
        if (switch_wanted(s)) return RUN_SWITCH;
        const lr2021_iq_block *b = lr2021_iq_queue_peek(&s->queue);
        if (!b) {
            if (esp_timer_get_time() > deadline) { s->error = ESP_ERR_TIMEOUT; return RUN_FAIL; }
            vTaskDelay(1); owner_rest(&rested, true); continue;
        }
        owner_rest(&rested, false);
        if (s->run_chip && b->generation == 1 && b->first_pair > expected) {
            /* Chip wide keeps streaming across a host stall: the decoders
               restart there (NULL/0), as after a retune, and the run goes on. */
            atomic_fetch_add(&s->gaps, 1);
            if (s->consume) s->consume(s->ctx, NULL, 0, false);
            tap_out(s->hz, NULL, 0);
            expected = b->first_pair;
        }
        if (b->generation != 1 || b->first_pair != expected) {
            atomic_fetch_add(&s->gaps, 1);
            atomic_fetch_add(&s->lost_pairs, (b->first_pair > expected ? (uint32_t)(b->first_pair-expected) : 0));
            s->error = ESP_ERR_INVALID_RESPONSE; return RUN_FAIL;
        }
        if (!*confirmed) confirm(s, confirmed);
        const bool spare = atomic_load(&s->queue.write_index) - atomic_load(&s->queue.read_index) <= NARROW_SPARE_SLOTS;
        if (s->consume) s->consume(s->ctx, b->data, b->bytes, spare);
        tap_block(b->data, b->bytes, s->hz);
        tap_out(s->hz, b->data, b->bytes);
        lr_spec_feed(b->data, b->bytes, b->first_pair, b->generation,
                     (uint32_t)(esp_timer_get_time() / 1000), spare);
        expected += b->bytes / 4;
        lr2021_iq_queue_release(&s->queue);
        deadline = esp_timer_get_time() + 1000000;
    }
    return RUN_STOP;
}

/* Wide: IQ8 576k -> int16 -> lr_ddc -> 125k IQ16, delivered exactly as the
 * narrow blocks are. The spectrum counts output pairs as its own stream. */
static int pump_wide(session_t *s, bool *confirmed)
{
    wide_t *q = s->wide;
    uint64_t expected = 0, out_first = 0;
    uint64_t ddc_cycles = 0, expand_cycles = 0;
    uint32_t window = 0;
    int64_t deadline = esp_timer_get_time() + 1000000, rested = esp_timer_get_time();
    while (!atomic_load(&s->stop) && !atomic_load_explicit(&s->capture_done, memory_order_acquire)) {
        if (atomic_load(&s->retune_hz)) return RUN_RETUNE;
        if (switch_wanted(s)) return RUN_SWITCH;
        const unsigned r = atomic_load_explicit(&q->read_index, memory_order_relaxed);
        const unsigned w = atomic_load_explicit(&q->write_index, memory_order_acquire);
        if (w == r) {
            if (esp_timer_get_time() > deadline) { s->error = ESP_ERR_TIMEOUT; return RUN_FAIL; }
            vTaskDelay(1); owner_rest(&rested, true); continue;
        }
        owner_rest(&rested, false);
        const unsigned slot = r & (WIDE_SLOTS - 1);
        if (q->meta[slot].first_pair != expected) {
            atomic_fetch_add(&s->gaps, 1);
            atomic_fetch_add(&s->lost_pairs, (q->meta[slot].first_pair > expected ?
                (uint32_t)(q->meta[slot].first_pair - expected) : 0));
            s->error = ESP_ERR_INVALID_RESPONSE; return RUN_FAIL;
        }
        if (!*confirmed) confirm(s, confirmed);
        const bool spare = w - r <= WIDE_SPARE_SLOTS;
        const size_t pairs = q->meta[slot].bytes / 2;
        /* WFM needs the whole passband. Keep the observer, capture and
           waterfall contracts at 125k IQ16, including during a search. */
        if (s->broadcast) s->consume(s->ctx, q->data[slot], pairs * 2, spare);
        const uint32_t c0 = WF_CYCLES();
        wide_dsp_t *dsp = s->dsp;
        lr20xx_iq_expand8(q->data[slot], dsp->in, pairs);
        const uint32_t c1 = WF_CYCLES();
        const uint32_t dropped = dsp->ddc.dropped;
        const size_t n = lr_ddc_process(&dsp->ddc, dsp->in, pairs, dsp->out, WIDE_OUT_PAIRS);
        const uint32_t c2 = WF_CYCLES();
        /* WIDE SPAN view: the whole route, before the down-converter. One
           atomic load when nobody watches; a window every 25 ms when one does. */
        lr_span_feed(dsp->in, pairs, s->iq.frequency_hz, s->hz, s->broadcast ? 250000u : WIDE_RATE_HZ,
                     (uint32_t)(esp_timer_get_time() / 1000), spare);
        expand_cycles += c1 - c0; ddc_cycles += c2 - c1;
        if (dsp->ddc.dropped != dropped) atomic_fetch_add(&st.ddc_dropped, dsp->ddc.dropped - dropped);
        /* Release before feeding: the samples now live in dsp->out. */
        atomic_store_explicit(&q->read_index, r + 1, memory_order_release);
        for (size_t off = 0; off < n; off += WIDE_CHUNK_PAIRS) {
            const size_t k = n - off < WIDE_CHUNK_PAIRS ? n - off : WIDE_CHUNK_PAIRS;
            const uint8_t *d = (const uint8_t *)(dsp->out + 2 * off);
            if (!s->broadcast && s->consume) s->consume(s->ctx, d, k * 4, spare);
            tap_block(d, k * 4, s->hz);
            tap_out(s->hz, d, k * 4);
            lr_spec_feed(d, k * 4, out_first, 1, (uint32_t)(esp_timer_get_time() / 1000), spare);
            out_first += k;
        }
        expected += pairs;
        atomic_fetch_add(&st.in_pairs, (unsigned)pairs);
        atomic_fetch_add(&st.out_pairs, (unsigned)n);
        window += (uint32_t)pairs;
        if (window >= WIDE_STATS_PAIRS) {
            atomic_store(&st.ddc_mcycles, (unsigned)(ddc_cycles * 1000 / window));
            atomic_store(&st.expand_mcycles, (unsigned)(expand_cycles * 1000 / window));
            ddc_cycles = expand_cycles = 0; window = 0;
        }
        deadline = esp_timer_get_time() + 1000000;
    }
    return RUN_STOP;
}

/* Choose this run's route from the setting. Wide tunes the LO offset below
   the channel and points the down-converter back at it. */
static esp_err_t prepare_run(session_t *s)
{
    s->run_offset = s->broadcast ? 0 : atomic_load(&wide_offset);
    s->run_chip = !s->broadcast && chip_usable();
    if (s->run_chip) {
        /* The LO a quarter rate below the channel, or above it where below is
           out of the radio's range (the chip then mixes the other way). Same
           input either side; otherwise this channel runs the ordinary way. */
        const uint32_t lo = chip_lo(s->hz, &s->chip_plus);
        if (lo) {
            s->run_wide = true;
            s->iq = (lr20xx_iq_config_t){.route = LR20XX_IQ_SOURCE1, .code = CHIP_CODE, .frequency_hz = lo,
                                         .path = lr20xx_path_for_hz(lo)};
            return ESP_OK;
        }
        s->run_chip = false;
    }
    s->run_wide = s->broadcast || wide_want();
    if (!s->run_wide) return ESP_OK;
    const uint32_t lo = s->hz - (uint32_t)s->run_offset;
    if (!ls_lora_packet_rx_hz_ok(ls_lora_caps(), lo)) return ESP_ERR_INVALID_ARG;
    if (!s->wide) {
        s->wide = ls_mem_plain(heap_caps_malloc(sizeof(*s->wide), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!s->wide) return ESP_ERR_NO_MEM;
    }
    if (!s->dsp) {
        s->dsp = ls_mem_plain(heap_caps_malloc(sizeof(*s->dsp), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!s->dsp) return ESP_ERR_NO_MEM;
    }
    atomic_store(&s->wide->write_index, 0); atomic_store(&s->wide->read_index, 0);
    /* A hop at the same offset keeps the filter (its design is the slow
       part, a few thousand Kaiser taps) and only clears the stream state. */
    if (s->ddc_ready && s->dsp->ddc.offset_hz == s->run_offset) lr_ddc_reset(&s->dsp->ddc);
    else {
        s->ddc_ready = false;
        if (!lr_ddc_init(&s->dsp->ddc, s->broadcast ? 250000u : WIDE_RATE_HZ, s->run_offset, LR_DDC_OUT_HZ) ||
            lr_ddc_out_max(&s->dsp->ddc, WIDE_SLOT_PAIRS) > WIDE_OUT_PAIRS)
            return ESP_ERR_INVALID_ARG;
        s->ddc_ready = true;
    }
    s->iq = (lr20xx_iq_config_t){
        .route = s->broadcast ? LR20XX_IQ_SOURCE0_250 : LR20XX_IQ_SOURCE0_576, .frequency_hz = lo, .gain = 13,
        .path = lr20xx_path_for_hz(lo), .host_gain = true,
    };
    return ESP_OK;
}

static void owner(void *arg)
{
    session_t *s = arg;
    ls_lora_cfg_t saved;
    const ls_lora_cfg_t *previous = ls_lora_cfg();
    if (previous) saved = *previous; else ls_lora_cfg_default(&saved);
    ls_lora_cfg_t cfg = saved;
    cfg.freq_hz = s->hz; cfg.sf = 7; cfg.bw_hz = 31250; cfg.invert_iq = false;
    s->error = ls_lora_configure(&cfg);
    if (s->error == ESP_OK) s->error = lr20xx_set_agc_gain(0);
    if (s->error == ESP_OK) s->error = ls_lora_receive();
    bool confirmed = false;
    uint32_t modem_hz = s->hz;   /* where the modem is programmed; source 2 listens there */
    if (s->error != ESP_OK) goto restore;
    for (;;) {
        s->error = prepare_run(s);
        if (s->error != ESP_OK) goto restore;
        /* After a hop, narrow needs the modem on the new channel; wide set
           its own LO and left the modem where it was. */
        if (!s->run_wide && modem_hz != s->hz) {
            cfg.freq_hz = s->hz;
            s->error = ls_lora_configure(&cfg);
            if (s->error == ESP_OK) s->error = lr20xx_set_agc_gain(0);
            if (s->error == ESP_OK) s->error = ls_lora_receive();
            if (s->error != ESP_OK) goto restore;
            modem_hz = s->hz;
        }
        atomic_store(&s->capture_stop, false);
        atomic_store(&s->capture_done, false);
        /* Core 0 even when wide: core 1 has ls_tui (prio 4) under the owner's
           down-conversion, and capture there starved the UI into its 60 s
           stall abort. */
        /* Chip wide reads the radio's output ring in BUSY-spinning frames and
           has no FIFO deadline of its own (the radio buffers 3.5 ms): the
           owner's priority, not the top one. */
        if (xTaskCreatePinnedToCore(capture, "wf_iq_rx", 4096, s,
                                   s->run_chip ? 10 : configMAX_PRIORITIES - 1, NULL, 0) != pdPASS) {
            atomic_store(&s->capture_done, true);
            s->error = ESP_ERR_NO_MEM; goto restore;
        }
        atomic_store(&st.active, true); atomic_store(&st.wide, s->run_wide);
        atomic_store(&st.channel_hz, s->hz);
        atomic_store(&st.lo_hz, s->run_wide ? s->iq.frequency_hz : s->hz);
        atomic_store(&st.rate_hz, s->broadcast ? 250000u : s->run_chip ? CHIP_RATE_HZ : s->run_wide ? WIDE_RATE_HZ : LR_DDC_OUT_HZ);
        atomic_store(&st.chip, s->run_chip);
        if (s->run_wide) atomic_fetch_add(&st.runs, 1);
        /* Chip wide arrives as narrow-shaped 125k blocks. */
        const int why = s->run_wide && !s->run_chip ? pump_wide(s, &confirmed) : pump_narrow(s, &confirmed);
        atomic_store(&s->capture_stop, true);
        /* The sink alone cannot stop a capture that gets no samples. */
        if (lr20xx_stream_live_cancel) lr20xx_stream_live_cancel();
        if (!wait_flag(&s->capture_done, CAPTURE_WAIT_US)) {
            /* The capture is stuck in the driver. Report the session as
               failed now, so a stop does not wait on it, but keep s (the
               capture still writes into it) until the capture returns. */
            atomic_store(&st.active, false);
            if (s->run_wide) lr_span_end();
            if (!atomic_load(&s->orphaned) && s->consume) s->consume(s->ctx, NULL, 0, false);
            tap_out(s->hz, NULL, 0);
            if (confirmed) { lr_spec_end(); confirmed = false; }
            s->error = ESP_ERR_TIMEOUT;
            set_orphaned(s);
            atomic_store_explicit(&s->done, true, memory_order_release);
            ESP_LOGW("lr_wf", "capture did not stop in %d ms: session given up", CAPTURE_WAIT_US / 1000);
            while (!atomic_load_explicit(&s->capture_done, memory_order_acquire)) vTaskDelay(pdMS_TO_TICKS(10) ? pdMS_TO_TICKS(10) : 1);
            goto restore;
        }
        atomic_store(&st.active, false);
        if (s->result.overflows) atomic_fetch_add(&st.fifo_overflows, s->result.overflows);
        if (s->capture_error == ESP_ERR_INVALID_SIZE) atomic_fetch_add(&st.fifo_full, 1);
        if (s->result.overflows || s->capture_error == ESP_ERR_INVALID_SIZE) {
            const lr20xx_stream_result_t *r = &s->result;
            atomic_store(&st.bad_at_us, (unsigned)(r->first_fifo_error_us > 0 ? r->first_fifo_error_us : r->elapsed_us));
            atomic_store(&st.bad_drain_gap_us, (unsigned)r->max_drain_gap_us);
            atomic_store(&st.bad_wake_late_us, (unsigned)r->max_wake_latency_us);
            atomic_store(&st.bad_drain_us, (unsigned)r->max_drain_us);
            atomic_store(&st.bad_peak_fifo, r->max_fifo_level);
            atomic_store(&st.bad_level_us, (unsigned)r->max_level_us);
            atomic_store(&st.bad_read_us, (unsigned)r->max_read_us);
            atomic_store(&st.bad_publish_us, (unsigned)r->max_publish_us);
            atomic_store(&st.bad_agc_us, (unsigned)r->max_agc_us);
            atomic_store(&st.bad_busy_us, (unsigned)r->max_busy_us);
        }
        /* Account for checked blocks abandoned when capture ended; a switch
           drops them on purpose. */
        const bool moved = why == RUN_SWITCH || why == RUN_RETUNE;
        const lr2021_iq_block *left;
        while ((left = lr2021_iq_queue_peek(&s->queue))) {
            if (!moved) atomic_fetch_add(&s->lost_pairs, left->bytes/4);
            lr2021_iq_queue_release(&s->queue);
        }
        if (s->run_wide && !s->run_chip && !moved) {
            const unsigned w = atomic_load(&s->wide->write_index), r = atomic_load(&s->wide->read_index);
            for (unsigned i = r; i != w; ++i)
                atomic_fetch_add(&s->lost_pairs, s->wide->meta[i & (WIDE_SLOTS - 1)].bytes / 2);
        }
        if (s->run_wide) lr_span_end();
        /* Not to a holder that gave this session up: its ctx may be gone. */
        if (!atomic_load(&s->orphaned) && s->consume) s->consume(s->ctx, NULL, 0, false);
        tap_out(s->hz, NULL, 0);
        const esp_err_t recovery = s->run_chip ? s->chip_result.recovery_error : s->result.recovery_error;
        /* Chip wide that never delivered a pair (the radio refused the
           program, an older ROM): the ordinary route, for the rest of the boot. */
        if (s->run_chip && !atomic_load(&s->stop) && !s->chip_result.out_pairs && s->capture_error != ESP_OK) {
            atomic_store(&chip_failed, true);
            ESP_LOGW("lr_wf", "chip wide refused (%s): the ordinary route for this boot",
                     esp_err_to_name(s->capture_error));
            if (confirmed) { lr_spec_end(); confirmed = false; }
            continue;
        }
        if (moved && s->capture_error == ESP_OK && recovery == ESP_OK) {
            /* The new route confirms the tune again with its own first block. */
            if (confirmed) { lr_spec_end(); confirmed = false; }
            if (why == RUN_RETUNE) {
                s->retune_from = s->retune_t0;
                s->hz = atomic_exchange(&s->retune_hz, 0);
                atomic_fetch_add(&st.retunes, 1);
            } else atomic_fetch_add(&st.switches, 1);
            continue;
        }
        if (!atomic_load(&s->stop) && !atomic_load(&s->gaps)) atomic_fetch_add(&s->gaps, 1);
        if (s->capture_error != ESP_OK) s->error = s->capture_error;
        if (recovery != ESP_OK) s->error = recovery;
        if (!atomic_load(&s->stop) && s->error == ESP_OK) s->error = ESP_ERR_INVALID_STATE;
        break;
    }
restore:
    if (confirmed) lr_spec_end();
    esp_err_t restored = ls_lora_configure(&saved);
    /* Once given up, the reported result is final. */
    if (restored != ESP_OK && !atomic_load(&s->orphaned)) s->error = restored;
    atomic_store_explicit(&s->done, true, memory_order_release);
    session_put(s);
    vTaskDelete(NULL);
}
/* The SX1262: its own receiver task fills a ring at the same 125k IQ16, so
   this one only hands blocks on. ls_sx_wide_open saves the LoRa setup and
   ls_sx_voice_close puts it back. */
enum { SX_BEHIND_PAIRS = LR_DDC_OUT_HZ / 20 };   /* 50 ms, of the 131 the ring holds */
/* Core 1 has no time left while the signs are read, so the waterfall's
   transforms run on core 0 where nothing waits for them, on a PSRAM stack
   (nothing here writes flash). Without the memory they stay with the owner. */
typedef struct { TaskHandle_t task; atomic_bool stop, parked; } rows_t;
static void rows_task(void *arg)
{
    rows_t *r = arg;
    while (!atomic_load(&r->stop)) if (!lr_spec_help()) vTaskDelay(pdMS_TO_TICKS(10));
    atomic_store(&r->parked, true);
    vTaskSuspend(NULL);
}
static rows_t *rows_begin(void)
{
    rows_t *r = heap_caps_calloc(1, sizeof(*r) + LR_SPEC_QUEUE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r) return NULL;
    lr_spec_queue(r + 1);
    if (xTaskCreatePinnedToCoreWithCaps(rows_task, "wf_rows", 4096, r, 2, &r->task, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) return r;
    lr_spec_queue(NULL); heap_caps_free(r);
    return NULL;
}
static void rows_end(rows_t *r)
{
    if (!r) return;
    atomic_store(&r->stop, true);
    /* What it still reads is never freed. */
    while (!atomic_load(&r->parked) || eTaskGetState(r->task) != eSuspended) vTaskDelay(1);
    vTaskDeleteWithCaps(r->task);
    lr_spec_queue(NULL); heap_caps_free(r);
}
static void owner_sx(void *arg)
{
    unsigned full = 0;
    session_t *s = arg;
    int16_t *pairs = (int16_t *)s->chip_stage;
    const int cap = sizeof(s->chip_stage) / 4;
    bool confirmed = false;
    uint64_t first = 0;
    uint32_t generation = 1;
    s->error = ls_sx_wide_open(s->hz);
    atomic_store(&st.wide, false); atomic_store(&st.chip, false);
    atomic_store(&st.channel_hz, s->hz); atomic_store(&st.lo_hz, s->hz);
    atomic_store(&st.rate_hz, LR_DDC_OUT_HZ);
    atomic_store(&st.active, s->error == ESP_OK);
    rows_t *rows = s->error == ESP_OK ? rows_begin() : NULL;
    int64_t deadline = esp_timer_get_time() + 1000000;
    while (s->error == ESP_OK && !atomic_load(&s->stop)) {
        const uint32_t hop = atomic_exchange(&s->retune_hz, 0);
        if (hop) {
            ls_sx_voice_close();
            if (s->consume) s->consume(s->ctx, NULL, 0, false);
            tap_out(s->hz, NULL, 0);
            if (confirmed) { lr_spec_end(); confirmed = false; }
            s->retune_from = s->retune_t0;
            s->hz = hop; first = 0; generation = 1;
            atomic_store(&st.channel_hz, hop); atomic_store(&st.lo_hz, hop);
            atomic_fetch_add(&st.retunes, 1);
            s->error = ls_sx_wide_open(hop);
            deadline = esp_timer_get_time() + 1000000;
            continue;
        }
        bool gap;
        const int n = ls_sx_voice_read(pairs, cap, &gap);
        if (n < 0) { s->error = ESP_ERR_INVALID_STATE; break; }
        if (!n) {
            if (esp_timer_get_time() > deadline) { s->error = ESP_ERR_TIMEOUT; break; }
            vTaskDelay(1); continue;
        }
        if (!confirmed) confirm(s, &confirmed);
        else if (gap) {
            atomic_fetch_add(&s->gaps, 1);
            if (s->consume) s->consume(s->ctx, NULL, 0, false);
            tap_out(s->hz, NULL, 0);
            first = 0; ++generation;
        }
        const uint8_t *data = s->chip_stage;
        const size_t bytes = (size_t)n * 4;
        /* The pairs come in batches, so full blocks are the rule. Only a long
           run of them means this task is behind the radio. */
        full = n == cap ? full + (unsigned)n : 0;
        const bool spare = full < SX_BEHIND_PAIRS;
        if (s->consume) s->consume(s->ctx, data, bytes, spare);
        tap_block(data, bytes, s->hz);
        tap_out(s->hz, data, bytes);
        lr_spec_feed(data, bytes, first, generation, (uint32_t)(esp_timer_get_time() / 1000), spare);
        first += (unsigned)n;
        deadline = esp_timer_get_time() + 1000000;
    }
    ls_sx_voice_close();
    rows_end(rows);
    atomic_store(&st.active, false);
    if (!atomic_load(&s->orphaned) && s->consume) s->consume(s->ctx, NULL, 0, false);
    tap_out(s->hz, NULL, 0);
    if (confirmed) lr_spec_end();
    if (s->error != ESP_OK && !atomic_load(&s->gaps)) atomic_fetch_add(&s->gaps, 1);
    atomic_store_explicit(&s->done, true, memory_order_release);
    session_put(s);
    vTaskDelete(NULL);
}
/* start, stop and the stats readers run on different tasks (RF LAB, the
   waterfall, FM, native apps): one lock keeps a session from being freed
   while another task reads or replaces it. A flag and a 1-tick sleep, not a
   FreeRTOS mutex, so the host tests' task shims still stand in. Never taken
   by the owner or capture tasks, so a stop waiting on done under it cannot
   deadlock; and that wait is bounded (STOP_WAIT_US), so a stuck driver
   cannot hold every caller behind it. */
static atomic_bool s_session_busy;
static void session_lock(void)
{
    while (atomic_exchange_explicit(&s_session_busy, true, memory_order_acquire)) vTaskDelay(1);
}
static void session_unlock(void) { atomic_store_explicit(&s_session_busy, false, memory_order_release); }

esp_err_t lr_wf_retune(uint32_t hz)
{
    if (!hz || !ls_lora_packet_rx_hz_ok(ls_lora_caps(), hz)) return ESP_ERR_INVALID_ARG;
    if (wide_want() && !lr_wf_sx() &&
        !ls_lora_packet_rx_hz_ok(ls_lora_caps(), hz - (uint32_t)atomic_load(&wide_offset)))
        return ESP_ERR_INVALID_ARG;
    /* Under the session lock, so a stop cannot free the session mid-write. */
    session_lock();
    session_t *s = session;
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (s && s->broadcast && (hz < 87500000u || hz > 108000000u))
        err = ESP_ERR_INVALID_ARG;
    else if (s && !atomic_load_explicit(&s->done, memory_order_acquire)) {
        s->retune_t0 = esp_timer_get_time();
        atomic_store(&s->retune_hz, hz);
        err = ESP_OK;
    }
    session_unlock();
    return err;
}
static void get_stats_locked(lr_wf_stats *out)
{
    *out = (lr_wf_stats){0};
    if (!session) return;
    out->lost_pairs = atomic_load(&session->lost_pairs);
    out->gaps = atomic_load(&session->gaps);
    out->done = atomic_load_explicit(&session->done, memory_order_acquire);
    out->error = out->done ? session->error : ESP_OK;
}
static void stop_locked(lr_wf_stats *out)
{
    if (out) *out = (lr_wf_stats){0};
    session_t *s = session;
    if (!s) return;
    atomic_store(&s->stop, true);
    if (wait_flag(&s->done, STOP_WAIT_US)) {
        if (out) get_stats_locked(out);
    } else {
        /* The owner is stuck in the radio driver. Give the session up
           rather than hold s_session_busy (and every caller behind it)
           forever: no more consumer calls, the owner frees it when it ends,
           and new starts are refused until then. */
        set_orphaned(s);
        if (out) { get_stats_locked(out); out->done = true; out->error = ESP_ERR_TIMEOUT; }
        ESP_LOGW("lr_wf", "stop: owner did not finish in %d ms: session given up", STOP_WAIT_US / 1000);
    }
    session = NULL;
    session_put(s);
}
void lr_wf_stop(void) { lr_wf_stop_stats(NULL); }
bool lr_wf_stop_if(lr_wf_consumer_t consume, void *ctx)
{
    return lr_wf_stop_if_stats(consume, ctx, NULL);
}
bool lr_wf_stop_if_stats(lr_wf_consumer_t consume, void *ctx, lr_wf_stats *out)
{
    session_lock();
    const bool mine = session && session->consume == consume && session->ctx == ctx;
    if (mine) stop_locked(out);
    session_unlock();
    return mine;
}
void lr_wf_stop_stats(lr_wf_stats *out)
{
    session_lock();
    stop_locked(out);
    session_unlock();
}
esp_err_t lr_wf_start(uint32_t hz) { return lr_wf_start_consumer(hz, NULL, NULL); }
void lr_wf_get_stats(lr_wf_stats *out)
{
    session_lock();
    get_stats_locked(out);
    session_unlock();
}
static esp_err_t start_locked(uint32_t hz, lr_wf_consumer_t consume, void *ctx, bool broadcast);
esp_err_t lr_wf_start_broadcast(uint32_t hz, lr_wf_consumer_t consume)
{
    if (!consume || hz < 87500000u || hz > 108000000u) return ESP_ERR_INVALID_ARG;
    session_lock();
    const esp_err_t e = start_locked(hz, consume, NULL, true);
    session_unlock();
    return e;
}
LS_COLD esp_err_t lr_wf_start_consumer(uint32_t hz, lr_wf_consumer_t consume, void *ctx)
{
    session_lock();
    const esp_err_t e = start_locked(hz, consume, ctx, false);
    session_unlock();
    return e;
}
static esp_err_t start_locked(uint32_t hz, lr_wf_consumer_t consume, void *ctx, bool broadcast)
{
    if (session && (session->broadcast != broadcast || session->consume != consume || session->ctx != ctx))
        return ESP_ERR_INVALID_STATE;
    if (session && session->hz != hz) stop_locked(NULL);
    if (session) return atomic_load_explicit(&session->done, memory_order_acquire)
                         ? session->error : ESP_OK;
    if (!ls_lora_packet_rx_hz_ok(ls_lora_caps(), hz)) return ESP_ERR_INVALID_ARG;
    const bool sx = lr_wf_sx();
    if (sx && broadcast) return ESP_ERR_NOT_SUPPORTED;
    if (sx && (hz < 150000000u || hz > 960000000u)) return ESP_ERR_INVALID_ARG;
    if (wide_want() && !sx &&
        !ls_lora_packet_rx_hz_ok(ls_lora_caps(), hz - (uint32_t)atomic_load(&wide_offset)))
        return ESP_ERR_INVALID_ARG;
    if (!lr_wf_available()) return ESP_ERR_NOT_SUPPORTED;
    if ((sx && ls_sx_voice_active()) || lr20xx_stream_source2_active() || ls_lora_fsk_active() || ls_lora_scanning() ||
        atomic_load(&s_orphans))
        return ESP_ERR_INVALID_STATE;
    session_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) return ESP_ERR_NO_MEM;
    atomic_init(&s->stop, false); atomic_init(&s->done, false);
    atomic_init(&s->capture_stop, false); atomic_init(&s->capture_done, true);
    atomic_init(&s->orphaned, false); atomic_init(&s->refs, 2);
    s->broadcast = broadcast; s->hz = hz; s->consume = consume; s->ctx = ctx;
    atomic_init(&s->lost_pairs, 0); atomic_init(&s->gaps, 0); atomic_init(&s->retune_hz, 0);
    if (!lr2021_iq_queue_init(&s->queue) ||
        xTaskCreatePinnedToCore(sx ? owner_sx : owner, "wf_iq", 6144, s, 10, NULL, sx ? 1 : 0) != pdPASS) {
        heap_caps_free(s); return ESP_ERR_NO_MEM;
    }
    session = s;
    return ESP_OK;
}
