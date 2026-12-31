/* Burst mailboxes, file jobs and trigger ownership. Included by radio I/O. */
#include "ls_lap_burst.h"
#include "burst_trig.h"
#include "sx_sign_wide.h"
#include "ls_lap_burst_synth.h"
#include "bits_mod.h"
#include "dsp/spectrum.h"
#include "apps/subghz/subghz_file.h"
#include <inttypes.h>
#include <math.h>
#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
#include "esp_heap_caps.h"
#define BURST_ALLOC(n) heap_caps_malloc((n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define BURST_ALLOC(n) malloc(n)
#endif

#define BURST_BYTES (2u * 1024 * 1024)
#define BURST_SLOTS 8
#define BURST_FILE_SLOT LAP_RADIOS_MAX

typedef struct {
    lap_burst_meta_t meta;
    unsigned refs;
    int8_t iq[];
} burst_item_t;

typedef struct {
    FILE *fp;
    bool sub;
    uint64_t us;
} burst_source_t;

struct ls_lap_burst {
    int id;
    lap_burst_config_t cfg;
    lap_burst_status_t status;
    burst_item_t *waiting[BURST_SLOTS], *current;
    atomic_uint head, tail, bytes;
    atomic_uint bursts, dropped, ignored, floor, level, overflows;
    atomic_int adjusting;
    atomic_bool stop, done;
    bool started, live, sx, paused, reset, auto_gain;
    uint8_t kind;
    unsigned tries;
    int gain_step;
    burst_source_t source;
    burst_trig_t trig;
    void *scratch;
    unsigned context, source_flags;
    int sim_tx;
    int8_t spec_iq[2 * SPEC_FFT_N], spec_best[2 * SPEC_FFT_N];
    unsigned spec_at, spec_seen;        /* pairs: in spec_iq, and looked at since the last line */
    uint32_t spec_power, spec_best_power;
    bool spec_have;
    spectrum_t fft;
    float spectrum[SPEC_FFT_N], spectrum_line[SPEC_FFT_N];
    unsigned spectrum_seq, spectrum_held;       /* lines in spectrum[] nobody has read yet */
    atomic_uint top;                            /* loudest 1 ms since the last snapshot */
    bool level_read;
};

typedef struct {
    int id;
    lap_io_status_t status;
    char path[128];
    burst_item_t *item;
    FILE *fp;
    uint32_t written;
} burst_save_t;

typedef ls_lap_burst_t burst_row_t[LAP_RADIOS_MAX + 1];
static burst_row_t *bursts;
/* The most recently opened socket session, for the app burst console. */
static ls_lap_burst_t *sx_session;

void ls_lap_burst_sx_status(lap_burst_status_t *out)
{
    lk();
    *out = sx_session ? sx_session->status : (lap_burst_status_t){ .state = LAP_BURST_DONE };
    ul();
}

static LS_LAP_POOL burst_save_t saves[LS_LAP_CONTEXTS];
#define burst_slots (bursts[ls_lap_context_index()])
#define burst_save (saves[ls_lap_context_index()])

/* Gain ladder, in tenths of a dB relative to the lowest step. */
#define BURST_GAIN_STEP 38
#define BURST_GAIN_MAX (12 * BURST_GAIN_STEP)
/* LR2021 AUTO starts on step 7 and walks only steps 1, 2 and 7: those
   caught 9 of 9 bursts at 915 MHz, while steps 3..6, 10 and 13 (where the
   chip AGC idles on an empty band) caught 0 or 1 of 10. */
#define BURST_AUTO_START 7
#define BURST_SPECTRAL_TRIG_MAX 50      /* tenths of a dB; see lap_burst_start */

static int burst_auto_next(int step, int dir)
{
    if (dir < 0) return step > 2 ? 2 : 1;
    if (dir > 0) return step < 2 ? 2 : BURST_AUTO_START;
    return step;
}
#define BURST_A_RATE ls_lap_burst_a_rate
#define BURST_B_RATE 250000u

/* 250k by default: on a one-LR2021 board s0-576 kept total power steady, so
   captures had no envelope and the analyser read every one as "no signal";
   s0-250 (B's tap) triggered on power and a 1 kBd send decoded. 576k stays
   behind `app burst route 576` with the spectral trigger. */
uint32_t ls_lap_burst_a_rate = 250000u;
bool ls_lap_burst_a_s1 = false;
#define BURST_LR_BW 192000u

typedef struct { int radio, tx; uint64_t start, end; } burst_tx_window_t;
static LS_LAP_POOL burst_tx_window_t burst_windows[LS_LAP_CONTEXTS][8];
static LS_LAP_POOL unsigned burst_window_head[LS_LAP_CONTEXTS];

bool ls_lap_radio_b(const lap_radio_info_t *info)
{
    return info->kind == LAP_RADIO_KIND_LR2021 && !strcmp(info->name, "LR2021 B");
}

static bool burst_busy_except_locked(int radio, unsigned except)
{
    if (!bursts || radio < 0 || radio >= LAP_RADIOS_MAX)
        return false;
    for (unsigned i = 0; i < LS_LAP_CONTEXTS; ++i) {
        ls_lap_burst_t *b = &bursts[i][radio];
        if (i != except && b->id && b->status.state >= LAP_BURST_OPENING &&
            b->status.state < LAP_BURST_DONE)
            return true;
    }
    return false;
}

static bool burst_busy_locked(int radio)
{
    return burst_busy_except_locked(radio, LS_LAP_CONTEXTS);
}

static bool burst_other_locked(int radio)
{
    return burst_busy_except_locked(radio, ls_lap_context_index());
}

static bool burst_io_busy_locked(int radio)
{
    if (radio < 0)
        return false;
    for (unsigned i = 0; i < LS_LAP_CONTEXTS; ++i) {
        if (p4_rx_slots[i].id && p4_rx_slots[i].radio == radio && p4_rx_slots[i].kind != 4)
            return true;
        if (p4_tx_slots[i].radio == radio &&
            (atomic_load(&p4_physical_tx_slots[i]) || p4_tx_slots[i].status.state == LAP_IO_QUEUED ||
             p4_tx_slots[i].status.state == LAP_IO_RUNNING))
            return true;
    }
    return false;
}

bool ls_lap_burst_radio_busy(int radio)
{
    lk();
    bool busy = burst_busy_locked(radio);
    ul();
    return busy;
}

void ls_lap_tx_air_start(int radio, int tx, uint64_t us)
{
    unsigned i = ls_lap_context_index();
    lk();
    burst_windows[i][burst_window_head[i]++ % 8] =
        (burst_tx_window_t){ .radio = radio, .tx = tx, .start = us, .end = UINT64_MAX };
    ul();
}

void ls_lap_tx_air_end(int tx, uint64_t us)
{
    unsigned i = ls_lap_context_index();
    lk();
    if (burst_window_head[i]) {
        burst_tx_window_t *w = &burst_windows[i][(burst_window_head[i] - 1) % 8];
        if (w->tx == tx && w->end == UINT64_MAX)
            w->end = us;
    }
    ul();
}

static int burst_window(void *ctx, uint64_t us)
{
    ls_lap_burst_t *b = ctx;
    if (b->sim_tx)
        return b->sim_tx;
    if (b->status.radio < 0 || !try_lock())
        return 0;
    unsigned i = b->context, head = burst_window_head[i];
    int tx = 0;
    for (unsigned n = 0; n < head && n < 8; ++n) {
        const burst_tx_window_t *w = &burst_windows[i][(head - n - 1) % 8];
        if (w->radio != b->status.radio && us >= w->start &&
            (us <= w->end || us - w->end <= (uint64_t)b->trig.cfg.hang_ms * 1000)) {
            tx = w->tx;
            break;
        }
    }
    ul();
    return tx;
}

static void burst_put(burst_item_t *item)
{
    if (item && !--item->refs)
        free(item);
}

static bool burst_emit(void *ctx, const burst_trig_event_t *ev, const int8_t *iq)
{
    ls_lap_burst_t *b = ctx;
    if (b->auto_gain) {
        int dir = ev->flags & BURST_TRIG_CLIPPED ? -1 : ev->peak_tenths_dbfs < -300 ? 1 : 0;
        int next = burst_auto_next(b->gain_step, dir);
        if (next != b->gain_step)
            atomic_store(&b->adjusting, next - b->gain_step);
    }
    unsigned bytes = ev->pairs * 2;
    unsigned head = atomic_load_explicit(&b->head, memory_order_relaxed);
    unsigned tail = atomic_load_explicit(&b->tail, memory_order_acquire);
    bool fits = head - tail < BURST_SLOTS && bytes <= BURST_BYTES - atomic_load(&b->bytes);
    burst_item_t *item = fits ? BURST_ALLOC(sizeof(*item) + bytes) : NULL;
    if (!item) {
        atomic_fetch_add(&b->dropped, 1);
        return true;
    }
    unsigned seq = atomic_load(&b->bursts) + 1;
    item->refs = 1;
    item->meta = (lap_burst_meta_t){
        .size = sizeof(item->meta), .version = 1, .seq = seq,
        .start_us = ev->start_us, .center_hz = b->status.center_hz, .rate_hz = b->trig.cfg.rate,
        .pairs = ev->pairs, .trigger_pair = ev->trigger_pair, .gain_tenths_db = b->status.gain_tenths_db,
        .floor_tenths_dbfs = ev->floor_tenths_dbfs, .peak_tenths_dbfs = ev->peak_tenths_dbfs,
        .flags = ev->flags | b->source_flags | (ev->tx ? LAP_BURST_DURING_TX : 0), .tx = ev->tx,
    };
    memcpy(item->iq, iq, bytes);
    b->waiting[head % BURST_SLOTS] = item;
    atomic_fetch_add(&b->bytes, bytes);
    atomic_store_explicit(&b->head, head + 1, memory_order_release);
    atomic_store(&b->bursts, seq);
    bool keep = !b->cfg.count || seq < b->cfg.count;
    if (!keep)
        atomic_store(&b->done, true);
    return keep && !atomic_load(&b->adjusting);
}

/* A line is one short look at the band, and there are ten a second: the
   loudest look since the last line, or most short bursts would fall between
   two of them and be captured without ever showing. */
static void burst_spectrum_feed(ls_lap_burst_t *b, const int8_t *iq, size_t pairs)
{
    while (pairs) {
        unsigned take = SPEC_FFT_N - b->spec_at;
        if (take > pairs)
            take = (unsigned)pairs;
        for (unsigned i = 0; i < 2 * take; ++i)
            b->spec_power += (uint32_t)(iq[i] * iq[i]);
        memcpy(b->spec_iq + 2 * b->spec_at, iq, 2 * take);
        iq += 2 * take;
        pairs -= take;
        b->spec_at += take;
        if (b->spec_at < SPEC_FFT_N)
            return;
        if (try_lock()) {
            if (!b->spec_have || b->spec_power > b->spec_best_power) {
                memcpy(b->spec_best, b->spec_iq, sizeof(b->spec_best));
                b->spec_best_power = b->spec_power;
                b->spec_have = true;
            }
            b->spec_seen += SPEC_FFT_N;
            ul();
        }
        b->spec_at = b->spec_power = 0;
    }
}

/* With the lock held, or before the session runs. */
static void burst_spectrum_clear(ls_lap_burst_t *b)
{
    b->spec_at = b->spec_power = b->spec_seen = 0;
    b->spec_have = false;
    b->spectrum_seq = b->spectrum_held = 0;
}

uint8_t ls_lap_burst_kind(const ls_lap_burst_t *b)
{
    return b->kind;
}

void ls_lap_burst_sdr_ready(ls_lap_burst_t *b, uint64_t hz, uint32_t bw, int gain)
{
    /* A USB tuner's floor wanders at a fixed gain too (RTL at 433.92 and a
       manual 22.8 dB captured back to back), so every USB gain tracks it. */
    b->trig.cfg.track_idle_drift = true;
    /* A resumed USB stream also needs a fresh floor after its settling samples. */
    burst_trig_reset(&b->trig, false);
    lk();
    b->status.center_hz = hz;
    b->status.bandwidth_hz = bw;
    b->status.gain_tenths_db = gain;
    ul();
}

/* Called by the SDR producer between feeds, while it owns the trigger. */
bool ls_lap_burst_sdr_idle_floor(const ls_lap_burst_t *b, uint32_t *power_q8)
{
    *power_q8 = b->trig.floor_q8;
    return b->trig.have_floor && !b->trig.active;
}

void ls_lap_burst_sx_ready(ls_lap_burst_t *b, uint32_t bandwidth_hz)
{
    atomic_store(&b->floor, 2u * 256);
    atomic_store(&b->level, 2u * 256);
    lk();
    b->status.bandwidth_hz = bandwidth_hz;
    ul();
}

bool ls_lap_burst_edges(ls_lap_burst_t *b, const int32_t *runs, size_t count,
                        uint32_t deviation_hz, uint64_t first_us, bool truncated)
{
    if (atomic_load(&b->stop) || atomic_load(&b->done))
        return false;
    burst_trig_t *t = &b->trig;
    uint64_t span = 0;
    for (size_t i = 0; i < count; ++i)
        span += runs[i] < 0 ? -(int64_t)runs[i] : runs[i];
    int tx = burst_window(b, first_us);
    if (count < 2 || span < t->cfg.min_us || (t->cfg.only_tx && !tx)) {
        atomic_fetch_add(&b->ignored, 1);
        return true;
    }
    ls_burst_synth_result_t r = ls_burst_synth(runs, count, deviation_hz != 0, deviation_hz,
        t->pre_cap, t->cfg.max_ms, t->iq, t->max_pairs);
    if (!r.pairs) {
        atomic_fetch_add(&b->ignored, 1);
        return true;
    }
    uint64_t lead = r.trigger_pair * UINT64_C(1000000) / t->cfg.rate;
    burst_trig_event_t ev = {
        .start_us = first_us >= lead ? first_us - lead : 0,
        .pairs = r.pairs, .trigger_pair = r.trigger_pair, .tx = tx,
        .floor_tenths_dbfs = LS_BURST_SYNTH_FLOOR_TENTHS,
        .peak_tenths_dbfs = r.has_carrier ? LS_BURST_SYNTH_PEAK_TENTHS : LS_BURST_SYNTH_FLOOR_TENTHS,
        .flags = LAP_BURST_SYNTHETIC | (r.truncated || truncated ? LAP_BURST_TRUNCATED : 0),
    };
    atomic_store(&b->level, (r.has_carrier ? 10000u : 2u) * 256);
    atomic_store(&b->top, atomic_load(&b->level));
    burst_spectrum_feed(b, t->iq + 2 * r.trigger_pair, r.pairs - r.trigger_pair);
    /* Nothing more may come for a while: draw what there is. */
    if (try_lock()) {
        b->spec_seen = t->cfg.rate;
        ul();
    }
    return burst_emit(b, &ev, t->iq);
}

bool ls_lap_burst_push(ls_lap_burst_t *b, const int8_t *iq, size_t pairs, uint64_t us)
{
    if (atomic_load(&b->stop) || atomic_load(&b->done))
        return false;
    if (b->live && !b->gain_step)
        return true;
    burst_spectrum_feed(b, iq, pairs);
    burst_trig_feed(&b->trig, iq, pairs, us);
    atomic_store(&b->floor, b->trig.floor_q8);
    atomic_store(&b->level, b->trig.level_q8);
    if (b->trig.top_q8 > atomic_load(&b->top))
        atomic_store(&b->top, b->trig.top_q8);
    b->trig.top_q8 = 0;
    atomic_store(&b->ignored, b->trig.ignored);
    return !atomic_load(&b->done) && !atomic_load(&b->adjusting);
}

void ls_lap_burst_trig_stats(char *out, size_t cap)
{
    for (unsigned c = 0; bursts && c < LS_LAP_CONTEXTS; ++c)
        for (unsigned r = 0; r <= LAP_RADIOS_MAX; ++r) {
            burst_trig_t *t = &bursts[c][r].trig;
            if (!bursts[c][r].live || !t->spectral)
                continue;
            snprintf(out, cap, "APP OK trig ratio=%d/%d median=%d/%d flat=%d/%d"
                     " max rise=%d drop=%d flat_drop=%d starts power=%lu ratio=%lu flat=%lu"
                     " flat_thr=%d ignored=%lu",
                     (int)lroundf(10 * t->last_ratio_db), (int)lroundf(10 * t->ratio_floor_db),
                     (int)lroundf(10 * t->last_median_db), (int)lroundf(10 * t->median_floor_db),
                     (int)lroundf(10 * t->last_flat_db), (int)lroundf(10 * t->flat_floor_db),
                     (int)lroundf(10 * t->max_rise_db), (int)lroundf(10 * t->max_drop_db),
                     (int)lroundf(10 * t->max_flat_drop_db), (unsigned long)t->starts_power,
                     (unsigned long)t->starts_ratio, (unsigned long)t->starts_flat,
                     burst_trig_flat_tenths, (unsigned long)t->ignored);
            t->max_rise_db = t->max_drop_db = t->max_flat_drop_db = -99.0f;
            return;
        }
    snprintf(out, cap, "APP OK trig none (no live spectral capture)");
}

void ls_lap_burst_gap(ls_lap_burst_t *b)
{
    atomic_fetch_add(&b->overflows, 1);
    burst_trig_gap(&b->trig);
}

static ls_lap_burst_t *burst_find(int h)
{
    for (unsigned n = 0; bursts && h > 0 && n <= LAP_RADIOS_MAX; ++n)
        if (burst_slots[n].id == h && !atomic_load(&burst_slots[n].stop))
            return &burst_slots[n];
    return NULL;
}

int lap_burst_start(int radio, const lap_burst_config_t *cfg)
{
    int e = grant(LAP_CAP_RADIO_RX);
    if (e)
        return e;
    if (!ptr(cfg, sizeof(*cfg)) || radio < -1 || radio >= LAP_RADIOS_MAX)
        return LAP_RX_EINVAL;
    lap_burst_config_t c = *cfg;
    if (c.size != sizeof(c) || c.version != 1 || c.flags & ~LAP_BURST_ONLY_TX ||
        c.trigger_tenths_db < 0 || c.trigger_tenths_db > 600 ||
        c.pre_ms > 50 || c.hang_ms > 1000 || c.max_ms > 2000 ||
        c.reserved[0] || c.reserved[1] || c.reserved[2])
        return LAP_RX_EINVAL;
    if (!c.trigger_tenths_db) c.trigger_tenths_db = 60;
    if (!c.pre_ms) c.pre_ms = 2;
    if (!c.hang_ms) c.hang_ms = 12;
    if (!c.max_ms) c.max_ms = 300;
    lap_radio_info_t info = {0};
    unsigned index = radio < 0 ? BURST_FILE_SLOT : (unsigned)radio;
    if (radio < 0) {
        if (!(ls_lap_sys_caps() & LAP_HW_SD))
            return LAP_RX_ENODEV;
        if (!memchr(c.file, 0, sizeof(c.file)) || !ls_lap_plain_name(c.file, 32))
            return LAP_RX_EINVAL;
    } else {
        if (ls_lap_radio_snapshot(radio, &info) < 0 || !info.present)
            return LAP_RX_ENODEV;
        if (!(info.features & LAP_RXF_BURST))
            return LAP_RX_EUNSUPPORTED;
        bool sx = info.kind == LAP_RADIO_KIND_SX1262;
        bool lr = info.kind == LAP_RADIO_KIND_LR2021;
        bool secondary = ls_lap_radio_b(&info);
        if (info.busy || ((sx || (lr && !secondary)) && ls_lap_rx_socket_busy()))
            return LAP_RX_EBUSY;
        if (ls_lap_usb_sdr(info.kind) && ls_lap_rx_radio_busy(radio))
            return LAP_RX_EBUSY;
        if (!ls_lap_burst_range(radio, c.center_hz))
            return LAP_RX_ERANGE;
        if (sx) {
            /* Real I/Q where the board has it: asked for by its rate, or by
               asking for nothing. The rebuilt captures keep theirs. */
            if (lr_wf_sx() && (c.rate_hz ? c.rate_hz == LS_SX_WIDE_RATE : !c.bandwidth_hz)) {
                if (c.bandwidth_hz > LS_SX_WIDE_RATE) return LAP_RX_ERANGE;
                c.rate_hz = c.bandwidth_hz = LS_SX_WIDE_RATE;
            } else if ((c.rate_hz && c.rate_hz != LS_BURST_SYNTH_RATE_HZ) || c.bandwidth_hz > 467000u)
                return LAP_RX_ERANGE;
            else c.rate_hz = LS_BURST_SYNTH_RATE_HZ;
            /* Preserve zero bandwidth: it selects the RSSI envelope receiver. */
        } else if (ls_lap_usb_sdr(info.kind)) {
            const uint32_t rate = 250000u;
            if ((c.rate_hz && c.rate_hz != rate) || rate < info.min_rate || rate > info.max_rate ||
                c.bandwidth_hz > rate || (c.gain_tenths_db != LAP_GAIN_AUTO &&
                (c.gain_tenths_db < info.gain_min || c.gain_tenths_db > info.gain_max)))
                return LAP_RX_ERANGE;
            c.rate_hz = rate;
            if (!c.bandwidth_hz) c.bandwidth_hz = rate;
        } else {
            uint32_t rate = lr && !secondary ? BURST_A_RATE : BURST_B_RATE;
            uint32_t bw = secondary || BURST_A_RATE == 250000u ? BURST_LR_BW : 513000u;
            if ((lr && c.rate_hz && c.rate_hz != rate) ||
                (!lr && c.rate_hz && (c.rate_hz < info.min_rate || c.rate_hz > info.max_rate)) ||
                (lr && c.bandwidth_hz && c.bandwidth_hz != bw))
                return LAP_RX_ERANGE;
            if (!c.rate_hz) c.rate_hz = rate;
            if (!c.bandwidth_hz) c.bandwidth_hz = lr ? bw : c.rate_hz;
            if (c.bandwidth_hz > c.rate_hz)
                return LAP_RX_ERANGE;
        }
    }
    lk();
    if (!bursts) {
        burst_row_t *t = BURST_ALLOC(LS_LAP_CONTEXTS * sizeof(*t));
        if (!t) {
            ul();
            return LAP_RX_ENOMEM;
        }
        memset(t, 0, LS_LAP_CONTEXTS * sizeof(*t));
        __atomic_store_n(&bursts, t, __ATOMIC_RELEASE);
    }
    ls_lap_burst_t *b = &burst_slots[index];
    if (b->id || burst_busy_locked(radio) || burst_io_busy_locked(radio)) {
        ul();
        return LAP_RX_EBUSY;
    }
    b->id = handle();
    b->cfg = c;
    b->kind = info.kind;
    b->sx = radio >= 0 && info.kind == LAP_RADIO_KIND_SX1262;
    if (b->sx) sx_session = b;
    b->context = ls_lap_context_index();
    b->status = (lap_burst_status_t){
        .size = sizeof(b->status), .version = 1, .radio = radio,
        .center_hz = c.center_hz, .rate_hz = c.rate_hz, .bandwidth_hz = c.bandwidth_hz,
        .gain_tenths_db = c.gain_tenths_db, .state = LAP_BURST_OPENING,
        .floor_tenths_dbfs = -1200, .level_tenths_dbfs = -1200,
    };
    int h = b->id;
    ul();
    return h;
}

int lap_burst_status(int h, lap_burst_status_t *out)
{
    if (!ptr(out, sizeof(*out)))
        return LAP_RX_EINVAL;
    lk();
    ls_lap_burst_t *b = burst_find(h);
    if (b) {
        *out = b->status;
        b->level_read = true;
    }
    ul();
    return b ? 0 : LAP_RX_EINVAL;
}

static int burst_change(int h, uint64_t hz, int gain, bool tune)
{
    if (!ls_lap_api_inside())
        return LAP_RX_EINVAL;
    lk();
    ls_lap_burst_t *b = burst_find(h);
    if (!b || b->status.state < 0 || b->status.state == LAP_BURST_DONE) {
        ul();
        return LAP_RX_EINVAL;
    }
    lap_radio_info_t info;
    if (b->status.radio < 0 || ls_lap_radio_snapshot(b->status.radio, &info) < 0) {
        ul();
        return LAP_RX_EUNSUPPORTED;
    }
    if (tune && !ls_lap_burst_range(b->status.radio, hz)) {
        ul();
        return LAP_RX_ERANGE;
    }
    if (!tune && ls_lap_usb_sdr(b->kind) && gain != LAP_GAIN_AUTO &&
        (gain < info.gain_min || gain > info.gain_max)) {
        ul();
        return LAP_RX_ERANGE;
    }
    if (tune) b->cfg.center_hz = hz;
    else b->cfg.gain_tenths_db = gain;
    b->reset = true;
    ul();
    return 0;
}

int lap_burst_tune(int h, uint64_t hz) { return burst_change(h, hz, 0, true); }
int lap_burst_gain(int h, int32_t gain) { return burst_change(h, 0, gain, false); }

int lap_burst_next(int h, lap_burst_meta_t *meta)
{
    if (!ptr(meta, sizeof(*meta)))
        return LAP_RX_EINVAL;
    lk();
    ls_lap_burst_t *b = burst_find(h);
    int e = b ? 0 : LAP_RX_EINVAL;
    unsigned tail = b ? atomic_load_explicit(&b->tail, memory_order_relaxed) : 0;
    if (b && atomic_load_explicit(&b->head, memory_order_acquire) != tail) {
        burst_put(b->current);
        b->current = b->waiting[tail % BURST_SLOTS];
        *meta = b->current->meta;
        atomic_fetch_sub(&b->bytes, 2 * meta->pairs);
        atomic_store_explicit(&b->tail, tail + 1, memory_order_release);
        e = 1;
    }
    ul();
    return e;
}

int lap_burst_read(int h, uint32_t first, int8_t *iq, uint32_t max)
{
    lk();
    ls_lap_burst_t *b = ls_lap_api_inside() ? burst_find(h) : NULL;
    burst_item_t *item = b ? b->current : NULL;
    if (item)
        ++item->refs;
    ul();
    if (!item)
        return b ? LAP_RX_EAGAIN : LAP_RX_EINVAL;
    uint32_t pairs = first < item->meta.pairs ? item->meta.pairs - first : 0;
    if (pairs > max)
        pairs = max;
    int n = pairs;
    if (pairs) {
        if (ptr(iq, 2 * pairs))
            memcpy(iq, item->iq + 2 * first, 2 * pairs);
        else
            n = LAP_RX_EINVAL;
    }
    lk();
    burst_put(item);
    ul();
    return n;
}

void lap_burst_stop(int h)
{
    if (!ls_lap_api_inside())
        return;
    lk();
    ls_lap_burst_t *b = burst_find(h);
    if (b)
        atomic_store(&b->stop, true);
    ul();
}

int lap_burst_spectrum(int h, float *db, int bins, uint32_t *seq)
{
    if (bins < 8 || bins > SPEC_FFT_N || !ptr(db, bins * sizeof(*db)) ||
        (seq && !ptr(seq, sizeof(*seq))))
        return LAP_RX_EINVAL;
    lk();
    ls_lap_burst_t *b = burst_find(h);
    /* As lap_rx_spectrum: bins, 0 before the first line. */
    int e = !b ? LAP_RX_EINVAL : !b->spectrum_seq ? 0 : bins;
    if (e > 0) {
        for (int i = 0; i < bins; ++i) {
            float peak = b->spectrum[i * SPEC_FFT_N / bins];
            for (int n = i * SPEC_FFT_N / bins + 1; n < (i + 1) * SPEC_FFT_N / bins; ++n)
                if (b->spectrum[n] > peak)
                    peak = b->spectrum[n];
            db[i] = peak;
        }
        if (seq) *seq = b->spectrum_seq;
        b->spectrum_held = 0;
    }
    ul();
    return e;
}

int lap_burst_save(int h, const char *name)
{
    if (!(ls_lap_sys_caps() & LAP_HW_SD))
        return LAP_RX_ENODEV;
    char local[33];
    if (!strcopy(local, name, sizeof(local)) || !ls_lap_plain_name(local, 32))
        return LAP_RX_EINVAL;
    lk();
    ls_lap_burst_t *b = burst_find(h);
    int e = !b ? LAP_RX_EINVAL : !b->current ? LAP_RX_EAGAIN :
            burst_save.item ? LAP_RX_EBUSY : 0;
    if (!e) {
        burst_save.id = handle();
        burst_save.status = status_init();
        burst_save.item = b->current;
        ++b->current->refs;
        snprintf(burst_save.path, sizeof(burst_save.path), "%s/apps_data/%s/%s",
                 LS_LAP_SD_ROOT, p4_app_id, local);
        e = burst_save.id;
    }
    ul();
    return e;
}

static void burst_save_work(void)
{
    lk();
    burst_item_t *item = burst_save.item;
    int state = burst_save.status.state;
    ul();
    if (!item)
        return;
    const lap_burst_meta_t *m = &item->meta;
    bool complete = false;
    int e = state == LAP_IO_CANCELLED ? LAP_IO_ECANCELLED : atomic_load(&p4_file_fault);
    if (!e && !burst_save.fp) {
        make_dirs(burst_save.path);
        burst_save.fp = create_new(burst_save.path);
        if (!burst_save.fp)
            e = errno == EEXIST ? LAP_RX_EBUSY : LAP_RX_EIO;
        else {
            lap_record_config_t cfg = { .format = LAP_RECORD_IQ16, .rate_hz = m->rate_hz,
                                        .frequency_hz = m->center_hz };
            e = header(burst_save.fp, &cfg, true, NULL);
        }
        if (!e) {
            block_t marker = { .meta = { .reserved = 1, .timestamp_us = m->start_us,
                .frequency_hz = m->center_hz }, .rate = m->rate_hz };
            marker.bytes = 1 + snprintf((char *)marker.data, sizeof(marker.data),
                "burst size=%u version=%u seq=%" PRIu32 " start_us=%" PRIu64
                " center_hz=%" PRIu64 " rate_hz=%" PRIu32 " pairs=%" PRIu32
                " trigger_pair=%" PRIu32 " gain_tenths_db=%" PRId32
                " floor_tenths_dbfs=%d peak_tenths_dbfs=%d flags=%" PRIu32 " tx=%" PRId32,
                m->size, m->version, m->seq, m->start_us, m->center_hz, m->rate_hz,
                m->pairs, m->trigger_pair, m->gain_tenths_db, m->floor_tenths_dbfs,
                m->peak_tenths_dbfs, m->flags, m->tx);
            e = write_block(burst_save.fp, &marker);
        }
    }
    if (!e) {
        uint32_t at = burst_save.written, n = m->pairs - at;
        if (n > BLOCK / 4) n = BLOCK / 4;
        block_t block = { .bytes = n * 4, .rate = m->rate_hz, .meta = {
            .timestamp_us = m->start_us + (uint64_t)at * 1000000 / m->rate_hz,
            .frequency_hz = m->center_hz, .sequence = 1 + at / (BLOCK / 4),
        }};
        for (uint32_t j = 0; j < n * 2; ++j)
            put(block.data + 2 * j, (uint16_t)(item->iq[2 * at + j] * 256), 2);
        e = write_block(burst_save.fp, &block);
        burst_save.written += n;
        complete = burst_save.written == m->pairs;
    }
    if ((e || complete) && burst_save.fp) {
        if (fclose(burst_save.fp) && !e) e = LAP_RX_EIO;
        burst_save.fp = NULL;
        if (e) remove(burst_save.path);
    }
    lk();
    if (burst_save.status.state != LAP_IO_CANCELLED) {
        burst_save.status.state = e ? LAP_IO_FAILED : complete ? LAP_IO_DONE : LAP_IO_RUNNING;
        burst_save.status.error = e;
    }
    if (e || complete) {
        burst_put(item);
        burst_save.item = NULL;
        burst_save.written = 0;
    }
    ul();
}

static int burst_source_open(burst_source_t *source, const char *path, uint64_t *hz, uint32_t *rate)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return LAP_RX_EIO;
    char sig[4];
    int e = LAP_IO_EFORMAT;
    if (fread(sig, 1, 4, fp) == 4) {
        rewind(fp);
        if (!memcmp(sig, "LSR2", 4)) {
            lap_record_config_t c = {0};
            e = header(fp, &c, false, NULL);
            if (!e && c.format != LAP_RECORD_IQ16)
                e = LAP_IO_EFORMAT;
            if (!e && !c.rate_hz) {
                block_t block;
                int read;
                do {
                    read = read_block(fp, &block);
                } while (read > 0 && block.meta.reserved);
                if (read <= 0 || !block.rate || fseek(fp, 128, SEEK_SET))
                    e = LAP_IO_EFORMAT;
                else
                    c.rate_hz = block.rate;
            }
            if (!e) {
                *hz = c.frequency_hz;
                *rate = c.rate_hz;
            }
        } else {
            subghz_file_t sub;
            char line[512];
            if (subghz_file_load(path, &sub, NULL, 0, line, sizeof(line)) && subghz_file_is_iq(&sub)) {
                e = 0;
                source->sub = true;
                *hz = sub.freq_hz;
                *rate = sub.iq_rate;
            }
        }
    }
    if (e) fclose(fp);
    else source->fp = fp;
    return e;
}

static unsigned burst_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return c - 'a' + 10;
}

static int burst_file_tune(ls_lap_burst_t *b, uint64_t hz, uint32_t rate)
{
    if (!hz) hz = b->status.center_hz;
    if (!rate) rate = b->trig.cfg.rate;
    if (hz == b->status.center_hz && rate == b->trig.cfg.rate)
        return 0;
    burst_trig_finish(&b->trig);
    if (atomic_load(&b->done))
        return 0;
    if (rate != b->trig.cfg.rate) {
        burst_trig_config_t c = b->trig.cfg;
        c.rate = rate;
        size_t bytes = burst_trig_bytes(&c);
        if (!bytes)
            return LAP_IO_EFORMAT;
        void *scratch = BURST_ALLOC(bytes);
        if (!scratch)
            return LAP_RX_ENOMEM;
        uint32_t ignored = b->trig.ignored;
        burst_trig_init(&b->trig, &c, scratch, bytes, burst_window, burst_emit, b);
        b->trig.ignored = ignored;
        free(b->scratch);
        b->scratch = scratch;
    } else
        burst_trig_reset(&b->trig, false);
    lk();
    b->status.center_hz = hz;
    b->status.rate_hz = b->status.bandwidth_hz = rate;
    burst_spectrum_clear(b);
    ul();
    return 0;
}

static int burst_file_read(ls_lap_burst_t *b)
{
    burst_source_t *s = &b->source;
    size_t pairs;
    int8_t iq[BLOCK / 2];
    uint64_t us = s->us;
    if (s->sub) {
        char line[512];
        do {
            if (!fgets(line, sizeof(line), s->fp))
                return ferror(s->fp) ? LAP_RX_EIO : 0;
        } while (strncmp(line, "IQ_Data: ", 9));
        size_t len = strcspn(line + 9, "\r\n");
        if (!len || len > 128 || len % 8)
            return LAP_IO_EFORMAT;
        pairs = len / 8;
        for (size_t i = 0; i < 2 * pairs; ++i)
            iq[i] = (int8_t)((burst_nibble(line[11 + 4 * i]) << 4) | burst_nibble(line[12 + 4 * i]));
    } else {
        block_t block;
        int e = read_block(s->fp, &block);
        if (e <= 0)
            return e;
        if (block.meta.reserved)
            return 1;
        if (block.bytes % 4)
            return LAP_IO_EFORMAT;
        e = burst_file_tune(b, block.meta.frequency_hz, block.rate);
        if (e < 0)
            return e;
        if (block.meta.flags & (LAP_DATA_GAP | LAP_DATA_RETUNED))
            ls_lap_burst_gap(b);
        pairs = block.bytes / 4;
        for (size_t i = 0; i < 2 * pairs; ++i)
            iq[i] = (int8_t)block.data[2 * i + 1];
        us = block.meta.timestamp_us;
    }
    ls_lap_burst_push(b, iq, pairs, us);
    s->us = us + pairs * UINT64_C(1000000) / b->trig.cfg.rate;
    return 1;
}

static void burst_spectrum_work(ls_lap_burst_t *b)
{
    lk();
    if (!b->spec_have || b->spec_seen < b->trig.cfg.rate / 10) {
        ul();
        return;
    }
    int8_t iq[sizeof(b->spec_best)];
    memcpy(iq, b->spec_best, sizeof(iq));
    b->spec_have = false;
    b->spec_seen = 0;
    ul();
    for (unsigned n = 0; n < SPEC_FFT_N; ++n) {
        b->fft.re[n] = iq[2 * n] * (1.0f / 128) * b->fft.win[n];
        b->fft.im[n] = iq[2 * n + 1] * (1.0f / 128) * b->fft.win[n];
    }
    spectrum_context_accum(&b->fft);
    float *line = b->spectrum_line;
    spectrum_context_read_db(&b->fft, line, SPEC_FFT_N);
    lk();
    /* An app too busy to look (up to a second) gets what it missed in the next line. */
    const bool hold = b->spectrum_held && b->spectrum_held < 10;
    for (unsigned n = 0; n < SPEC_FFT_N; ++n)
        if (!hold || line[n] > b->spectrum[n])
            b->spectrum[n] = line[n];
    b->spectrum_held = hold ? b->spectrum_held + 1 : 1;
    ++b->spectrum_seq;
    ul();
    spectrum_context_reset(&b->fft);
}

static void burst_close_live(ls_lap_burst_t *b)
{
    if (b->live)
        ls_lap_burst_hw_stop(b, b->status.radio);
    b->started = false;
}

static void burst_cleanup(ls_lap_burst_t *b)
{
    burst_close_live(b);
    if (b->source.fp)
        fclose(b->source.fp);
    lk();
    while (b->tail != b->head)
        burst_put(b->waiting[b->tail++ % BURST_SLOTS]);
    burst_put(b->current);
    free(b->scratch);
    if (sx_session == b) sx_session = NULL;
    memset(b, 0, sizeof(*b));
    ul();
}

static int burst_gain_step(int gain)
{
    if (gain == LAP_GAIN_AUTO)
        return 0;
    if (gain < 0) gain = 0;
    if (gain > BURST_GAIN_MAX) gain = BURST_GAIN_MAX;
    return 1 + (gain + BURST_GAIN_STEP / 2) / BURST_GAIN_STEP;
}

/* Only live LR2021 streams settle and restart on the discrete gain ladder. */
static void burst_set_gain(ls_lap_burst_t *b, int gain, int adjust)
{
    if (b->live && b->kind == LAP_RADIO_KIND_LR2021) {
        b->auto_gain = gain == LAP_GAIN_AUTO;
        int step = b->auto_gain ? BURST_AUTO_START : burst_gain_step(gain);
        b->gain_step = adjust ? b->gain_step + adjust : step;
        b->status.gain_tenths_db = b->gain_step ? (b->gain_step - 1) * BURST_GAIN_STEP : LAP_GAIN_AUTO;
    } else {
        b->gain_step = 1;
        b->status.gain_tenths_db = ls_lap_usb_sdr(b->kind) ? gain :
                                  b->sx || gain == LAP_GAIN_AUTO ? 0 : gain;
    }
}

static int burst_init(ls_lap_burst_t *b, const lap_burst_config_t *cfg, const char *owner)
{
    int radio = b->status.radio;
    uint64_t hz = cfg->center_hz;
    uint32_t rate = cfg->rate_hz;
    const char *path = NULL;
    char local[128];
    if (radio < 0) {
        snprintf(local, sizeof(local), "%s/apps_data/%s/%s", LS_LAP_SD_ROOT, owner, cfg->file);
        path = local;
    }
#if !defined(ESP_PLATFORM) || defined(LS_LAP_HOST_TEST)
    if (radio >= 0) {
        lap_radio_info_t info;
        if (ls_lap_radio_snapshot(radio, &info) >= 0 && info.kind == LAP_RADIO_KIND_SIM) {
            b->source_flags |= LAP_BURST_SYNTHETIC;
            path = getenv("LAPSIM_BURST");
            if (path && !*path) path = NULL;
        }
    }
#endif
    if (path) {
        int e = burst_source_open(&b->source, path, &hz, &rate);
        if (e)
            return e;
        b->source_flags |= LAP_BURST_FROM_FILE;
    }
    b->live = radio >= 0 && !path && !(b->source_flags & LAP_BURST_SYNTHETIC);
    lap_radio_info_t info;
    const bool lr_a = b->live && ls_lap_radio_snapshot(radio, &info) >= 0 &&
                      info.kind == LAP_RADIO_KIND_LR2021 && !ls_lap_radio_b(&info);
    /* The A route can hold total power steady while a signal takes over. */
    const bool spectral = lr_a && rate == 576000u;
    /* The A routes' I/Q is level-scaled (s0-250, the default, and s0-576): a
       burst stands 6..7 dB over the floor whatever its power (SX at -48 and
       -38 dBm alike), so a trigger over 6 dB never fires there (12-05 on
       s0-250: +5 9/10, +6 9/10 then 7/10, +7 0/10). Cap it at 5 dB. */
    const int trig = lr_a && cfg->trigger_tenths_db > BURST_SPECTRAL_TRIG_MAX ? BURST_SPECTRAL_TRIG_MAX
                                                                              : cfg->trigger_tenths_db;
    burst_trig_config_t c = {
        .rate = rate, .pre_ms = cfg->pre_ms, .hang_ms = cfg->hang_ms, .max_ms = cfg->max_ms,
        .min_us = cfg->min_us, .trigger_tenths_db = trig,
        .only_tx = (cfg->flags & LAP_BURST_ONLY_TX) != 0, .spectral = spectral,
        .reseed_on_limit = b->live && ls_lap_usb_sdr(b->kind),
        .floor_min_q8 = b->live && b->sx && rate == LS_SX_WIDE_RATE ? SX_WIDE_BURST_NOISE_Q8 : 0,
    };
    size_t bytes = burst_trig_bytes(&c);
    if (!bytes)
        return LAP_IO_EFORMAT;
    b->scratch = BURST_ALLOC(bytes);
    if (!b->scratch)
        return LAP_RX_ENOMEM;
    burst_trig_init(&b->trig, &c, b->scratch, bytes, burst_window, burst_emit, b);
    spectrum_context_init(&b->fft);
    lk();
    b->status.center_hz = hz;
    b->status.rate_hz = rate;
    b->status.bandwidth_hz = path ? rate : cfg->bandwidth_hz;
    burst_set_gain(b, cfg->gain_tenths_db, 0);
    ul();
    return 0;
}

static void burst_snapshot(ls_lap_burst_t *b, int state)
{
    lk();
    b->status.state = state;
    b->status.bursts = atomic_load(&b->bursts);
    b->status.dropped = atomic_load(&b->dropped);
    unsigned tail = atomic_load(&b->tail);
    b->status.waiting = atomic_load(&b->head) - tail;
    b->status.ignored = atomic_load(&b->ignored);
    b->status.overflows = atomic_load(&b->overflows);
    b->status.floor_tenths_dbfs = burst_trig_dbfs(atomic_load(&b->floor));
    const unsigned top = atomic_exchange(&b->top, 0);
    const int16_t level = burst_trig_dbfs(top ? top : atomic_load(&b->level));
    if (b->level_read || level > b->status.level_tenths_dbfs)
        b->status.level_tenths_dbfs = level;
    b->level_read = false;
    if (state < 0)
        snprintf(b->status.why, sizeof(b->status.why), "%s",
                 state == LAP_IO_EFORMAT ? "invalid I/Q recording" :
                 state == LAP_RX_EBUSY ? "radio busy" :
                 state == LAP_RX_ENOMEM ? "burst memory unavailable" : "I/Q source failed");
    ul();
}

static void burst_apply(ls_lap_burst_t *b, const lap_burst_config_t *cfg, int adjust)
{
    burst_close_live(b);
    burst_trig_reset(&b->trig, false);
    atomic_store(&b->floor, 0);
    atomic_store(&b->level, 0);
    atomic_store(&b->top, 0);
    lk();
    burst_spectrum_clear(b);
    b->level_read = true;
    b->status.center_hz = cfg->center_hz;
    burst_set_gain(b, cfg->gain_tenths_db, adjust);
    ul();
}

#if !defined(ESP_PLATFORM) || defined(LS_LAP_HOST_TEST)
static void burst_sim_noise(ls_lap_burst_t *b, uint32_t pairs, uint64_t us);
#endif

static bool burst_work(void)
{
    bool pending = false;
    for (unsigned n = 0; bursts && n <= LAP_RADIOS_MAX; ++n) {
        ls_lap_burst_t *b = &burst_slots[n];
        lk();
        int id = b->id, state = b->status.state, radio = b->status.radio;
        bool pause = radio >= 0 && p4_tx.id && p4_tx.radio == radio &&
                     (p4_tx.status.state == LAP_IO_QUEUED || p4_tx.status.state == LAP_IO_RUNNING ||
                      atomic_load(&p4_physical_tx));
        bool reset = b->reset;
        if (!pause)
            b->reset = false;
        lap_burst_config_t cfg = b->cfg;
        char owner[sizeof(p4_app_id)];
        memcpy(owner, p4_app_id, sizeof(owner));
        ul();
        if (!id)
            continue;
        if (atomic_load(&b->stop)) {
            burst_cleanup(b);
            continue;
        }
        if (state < 0 || state == LAP_BURST_DONE)
            continue;
        pending = true;
        int e = 0;
        if (!b->scratch)
            e = burst_init(b, &cfg, owner);
        if (!e && atomic_load(&b->done)) {
            burst_close_live(b);
            if (b->source.fp) {
                fclose(b->source.fp);
                b->source.fp = NULL;
            }
            burst_snapshot(b, LAP_BURST_DONE);
            continue;
        }
        if (!e && pause) {
            if (!b->paused) {
                burst_close_live(b);
                burst_trig_reset(&b->trig, true);
                b->paused = true;
            }
            burst_snapshot(b, LAP_BURST_PAUSED);
            continue;
        }
        b->paused = false;
        int adjust = atomic_exchange(&b->adjusting, 0);
        if (!e && (reset || adjust))
            burst_apply(b, &cfg, reset ? 0 : adjust);
        if (!e && b->live) {
            if (!b->started) {
                e = ls_lap_burst_hw_start(b, radio, &cfg, b->gain_step);
                b->started = !e;
            }
            if (!e) {
                int gain = b->gain_step;
                e = ls_lap_burst_hw_poll(radio, &gain);
                if (!e && !b->gain_step && gain > 0) {
                    burst_apply(b, &cfg, gain);
                    e = LAP_RX_EAGAIN;
                }
            }
            if (e == LAP_RX_EAGAIN && ++b->tries < 250) {
                burst_snapshot(b, LAP_BURST_OPENING);
                continue;
            }
            if (e == LAP_RX_EAGAIN)
                e = LAP_RX_EBUSY;
            else
                b->tries = 0;
        } else if (!e && b->source.fp) {
            e = burst_file_read(b);
            if (e == 0) {
                burst_trig_finish(&b->trig);
                atomic_store(&b->ignored, b->trig.ignored);
                atomic_store(&b->done, true);
            } else if (e > 0)
                e = 0;
#if !defined(ESP_PLATFORM) || defined(LS_LAP_HOST_TEST)
        } else if (!e && b->source_flags == LAP_BURST_SYNTHETIC) {
            burst_sim_noise(b, b->trig.cfg.rate / 25, now_us());
#endif
        }
        if (e < 0) {
            burst_close_live(b);
            if (b->source.fp) {
                fclose(b->source.fp);
                b->source.fp = NULL;
            }
        }
        burst_spectrum_work(b);
        burst_snapshot(b, e < 0 ? e : LAP_BURST_LISTENING);
    }
    burst_save_work();
    lk();
    pending |= burst_save.item != NULL;
    ul();
    return pending;
}

#if !defined(ESP_PLATFORM) || defined(LS_LAP_HOST_TEST)
static bool burst_sim_accept(const ls_lap_burst_t *b, int radio, uint64_t hz)
{
    uint64_t center = b->status.center_hz;
    uint64_t diff = hz >= center ? hz - center : center - hz;
    return b->id && !atomic_load(&b->stop) && !atomic_load(&b->done) &&
           b->status.state == LAP_BURST_LISTENING && b->status.radio != radio &&
           b->source_flags == LAP_BURST_SYNTHETIC && diff <= b->status.bandwidth_hz / 2;
}

static void burst_sim_noise(ls_lap_burst_t *b, uint32_t pairs, uint64_t us)
{
    int8_t noise[512];
    uint32_t rng = 12345;
    for (size_t n = 0; n < sizeof(noise); ++n) {
        rng = rng * 1664525u + 1013904223u;
        noise[n] = (int8_t)((rng >> 30) - 1);
    }
    while (pairs && !atomic_load(&b->done)) {
        unsigned take = pairs > sizeof(noise) / 2 ? sizeof(noise) / 2 : pairs;
        ls_lap_burst_push(b, noise, take, us);
        pairs -= take;
    }
}

static uint64_t burst_sim_open(ls_lap_burst_t *b, int tx, uint64_t us)
{
    const uint32_t rate = b->trig.cfg.rate;
    uint32_t before = (b->trig.cfg.pre_ms + 5) * b->trig.block_pairs;
    uint64_t lead_us = (uint64_t)before * 1000000 / rate;
    if (us < lead_us) us = lead_us;
    burst_trig_reset(&b->trig, true);
    b->sim_tx = tx;
    burst_sim_noise(b, before, us - lead_us);
    return us;
}

static void burst_sim_close(ls_lap_burst_t *b, uint64_t us)
{
    uint32_t after = (b->trig.cfg.hang_ms + 2) * b->trig.block_pairs;
    burst_sim_noise(b, after, us);
    b->sim_tx = 0;
}

static void burst_sim_bits(int radio, int tx, const lap_bits_config_t *cfg,
                           const uint8_t *bits, uint64_t us, uint8_t amplitude)
{
    unsigned from = tx ? ls_lap_context_index() : 0;
    unsigned to = tx ? from + 1 : LS_LAP_CONTEXTS;
    for (unsigned i = from; bursts && i < to; ++i)
      for (unsigned n = 0; n < LAP_RADIOS_MAX; ++n) {
        ls_lap_burst_t *b = &bursts[i][n];
        if (!burst_sim_accept(b, radio, cfg->frequency_hz))
            continue;
        uint32_t rate = b->trig.cfg.rate;
        bits_mod_t m = {
            .rate = rate, .bitrate = cfg->bitrate, .deviation = cfg->deviation_hz,
            .modulation = cfg->modulation, .bt_tenths = cfg->bt_tenths, .amplitude = amplitude,
            .offset = (int64_t)cfg->frequency_hz - (int64_t)b->status.center_hz,
        };
        /* Resolve the OOK envelope even with the carrier at DC. */
        if (m.modulation == LAP_BITS_OOK && !m.offset)
            m.offset = 1000;
        size_t pairs = bits_mod_pairs(rate, m.bitrate, cfg->nbits);
        int8_t *iq = pairs && pairs <= BURST_BYTES / 2 ? malloc(2 * pairs) : NULL;
        if (!iq)
            continue;
        if (bits_mod_iq(&m, bits, cfg->nbits, iq, pairs)) {
            uint64_t start = burst_sim_open(b, tx, us);
            ls_lap_burst_push(b, iq, pairs, start);
            burst_sim_close(b, start + pairs * UINT64_C(1000000) / rate);
        }
        free(iq);
    }
}

void ls_lap_burst_sim_bits(int radio, int tx, const lap_bits_config_t *cfg,
                           const uint8_t *bits, uint64_t us)
{
    burst_sim_bits(radio, tx, cfg, bits, us, 94);
}

void ls_lap_burst_sim_iq(int radio, int tx, uint64_t hz, uint32_t rate,
                         const int8_t *iq, size_t pairs, uint64_t us)
{
    for (unsigned n = 0; bursts && n < LAP_RADIOS_MAX; ++n) {
        ls_lap_burst_t *b = &burst_slots[n];
        if (!burst_sim_accept(b, radio, hz))
            continue;
        uint32_t target = b->trig.cfg.rate;
        uint64_t start = burst_sim_open(b, tx, us), out = 0;
        int64_t offset = (int64_t)hz - (int64_t)b->status.center_hz;
        int8_t stage[512];
        const uint64_t total = ((uint64_t)pairs * target + rate - 1) / rate;
        while (out < total && !atomic_load(&b->done)) {
            unsigned take = total - out > sizeof(stage) / 2 ? sizeof(stage) / 2 : (unsigned)(total - out);
            for (unsigned i = 0; i < take; ++i) {
                size_t j = (out + i) * rate / target;
                double phase = 6.283185307179586 * offset * (out + i) / target;
                double c = cos(phase), s = sin(phase);
                double a = iq[2 * j], q = iq[2 * j + 1];
                stage[2 * i] = (int8_t)fmax(-128, fmin(127, lround(a * c - q * s)));
                stage[2 * i + 1] = (int8_t)fmax(-128, fmin(127, lround(a * s + q * c)));
            }
            ls_lap_burst_push(b, stage, take, start + out * 1000000 / target);
            out += take;
        }
        burst_sim_close(b, start + total * 1000000 / target);
    }
}

bool ls_lap_burst_sim_step(const char *command)
{
    if (strncmp(command, "burst=", 6))
        return false;
    char mod[5], hex[1021];
    double mhz, dbfs = -3;
    unsigned baud, dev;
    int n = 0;
    if (sscanf(command + 6, "%4[^,],%lf,%u,%u,%1020[0123456789abcdefABCDEF]%n",
               mod, &mhz, &baud, &dev, hex, &n) != 5)
        return false;
    const char *tail = command + 6 + n;
    if (*tail == ',') {
        int used = 0;
        if (sscanf(tail + 1, "%lf%n", &dbfs, &used) != 1)
            return false;
        tail += used + 1;
    }
    unsigned modulation = !strcmp(mod, "fsk") ? LAP_BITS_FSK :
                          !strcmp(mod, "gfsk") ? LAP_BITS_GFSK :
                          !strcmp(mod, "ook") ? LAP_BITS_OOK : 0;
    size_t len = strlen(hex);
    if (*tail || !modulation || len % 2 || !baud || !isfinite(mhz) || mhz <= 0 || mhz > 6000 ||
        !isfinite(dbfs) || dbfs > 0 || dbfs < -120 || (modulation == LAP_BITS_OOK && dev))
        return false;
    uint8_t bits[LAP_BITS_MAX / 8];
    for (size_t i = 0; i < len / 2; ++i)
        bits[i] = (uint8_t)(16 * burst_nibble(hex[2 * i]) + burst_nibble(hex[2 * i + 1]));
    lap_bits_config_t c = { .frequency_hz = (uint64_t)llround(mhz * 1000000),
        .bitrate = baud, .deviation_hz = dev, .nbits = len * 4, .modulation = modulation };
    burst_sim_bits(-1, 0, &c, bits, now_us(), (uint8_t)lround(127 * pow(10, dbfs / 20)));
    return true;
}
#endif

static int burst_save_status_locked(int h, lap_io_status_t *out)
{
    if (!valid(h, burst_save.id))
        return LAP_RX_EINVAL;
    *out = burst_save.status;
    return 0;
}

static void burst_end_locked(void)
{
    for (unsigned n = 0; bursts && n <= LAP_RADIOS_MAX; ++n)
        if (burst_slots[n].id)
            atomic_store(&burst_slots[n].stop, true);
    burst_save.id = 0;
    burst_save.status.state = LAP_IO_CANCELLED;
    burst_window_head[ls_lap_context_index()] = 0;
}
