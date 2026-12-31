/* PAGER RECON: which UHF paging channels around here carry POCSAG, at what
   rate and polarity, how cleanly, and how many pagers they address - without
   reading anyone's messages unless OPTIONS is told to.

   One FSK session at a time on the LoRa chip, hopped across a channel plan
   (pager_recon.h says which channels and why). Each visit opens the session
   with the probe the channel last answered to, or the next one to try, and
   reads the instantaneous RSSI for CHECK_MS. A channel no louder than the
   floor plus MARGIN_DB is left at once; one above it is listened to for the
   dwell, stepping through the probes until one decodes, and then staying on
   that one. The first pass only measures, so the floor is the median of
   every channel's level rather than a guess.

   The native stream uses chip clock recovery at the selected probe baud.
   The sign stream samples FSK signs and hunts all POCSAG rates in software. The packet method keeps the hardware sync probes available
   for comparison. Message text is opt-in for either method. */
#include "../ls_experiments.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "fm_state.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "p25_state.h"
#include "pager_recon.h"
#include "exp_views.h"
#include "pager_iq.h"
#include "pager_iq_radio.h"
#include "lr_wf_session.h"
#include "pocsag.h"
#include "ls_rx_head.h"
#include "rx_pocsag.h"
#include "settings.h"
#include "ls_textpack.h"

#define MHZ_LO 150.0
#define MHZ_HI 1100.0
#define CHECK_MS   40          /* the RSSI look before deciding to listen    */
#define MARGIN_DB  6.0f        /* above the floor is a carrier               */
#define NOW_MS     100         /* how often the NOW level is read listening  */
#define LOCK_QUIET 3           /* loud visits with no frame before re-probing */
#define SINGLE_QUIET_US (60LL * 1000000)
#define FLEX_RECHECK 4         /* a known FLEX channel is re-synced 1 in 4   */
#define ROWS 10
#define PAGES EXP_PGR_PAGES
#define LINE_PAGES 3          /* of them, in the text readout */
#define FILTER_HZ 11700u       /* Carson for 2400 bps at 4.5 kHz, rounded up */
#define BURST_MAX 3            /* batches in an opt-in fixed-length capture   */
#define SYNC_BYTES 4           /* the frame sync that opens every batch       */
#define BURST_BYTES(n) ((n) * PGR_BATCH_BYTES + ((n) - 1) * SYNC_BYTES)

extern const ls_experiment_t exp_pagers;

/* ---------------------------------------------------------- settings -- */

/* What the next start uses. The plan PGR_PLAN_N is one frequency. Set from
   OPTIONS or the console, read by start on the worker. */
static volatile int s_set_plan = PGR_PLAN_UHF;
/* LR2021 receive gain: step 13 with boost 7 (stored +1) decoded the 152.600
   pager cleanest; `gain 0 0` returns to the chip's AGC. Not saved. */
static volatile uint8_t s_gain_step = 13, s_boost_step = 8;
static volatile uint32_t s_set_hz = 929612500u;
static volatile int s_set_dwell = 6;
static volatile bool s_set_text;
static volatile int s_set_method;  /* 0 native stream, 1 packet, 2 sign stream */
static int s_once_method = -1;
static bool s_stream_on, s_native_on, s_save_failed;
static int s_native_index;
static pgr_stream_t s_stream;
static uint32_t s_stream_frames[3], s_stream_pages[3], s_stream_cw[3], s_stream_fixed[3], s_stream_bad[3];
/* A console start updates the saved one-frequency choice. */
static volatile uint32_t s_once_hz;
/* The probe a ONE FREQ run listens with, from OPTIONS; -1 steps through them
   all, as a scan does. */
static volatile int s_set_probe = -1;
/* Optional receive-only bench overrides, consumed by the next start. */
static int s_once_probe = -1, s_fixed_probe = -1;
static uint32_t s_once_bw, s_once_dev, s_rx_bw = FILTER_HZ, s_rx_dev;
/* The preamble detector in bits, or -1 for the probe's own (detector_bits). */
static int s_once_detect = -1, s_rx_detect = -1;
/* Batches per fixed-length capture: 1 is the ordinary one-batch session. */
static uint8_t s_once_batches, s_rx_batches = 1;

static bool s_iq_on;

static void load_settings(void)
{
    settings_pagers_t cfg;
    settings_get_pagers(&cfg);
    s_set_plan = cfg.plan; s_set_hz = cfg.hz; s_set_dwell = cfg.dwell;
    s_set_probe = cfg.probe; s_set_method = cfg.method;
}

static bool save_settings(void)
{
    const settings_pagers_t cfg = { .hz = s_set_hz, .plan = s_set_plan,
        .dwell = s_set_dwell, .probe = s_set_probe, .method = s_set_method };
    return settings_set_pagers(&cfg);
}

/* ------------------------------------------------------------- state -- */

typedef struct {
    uint32_t hz;
    float    last_avg, peak;
    bool     measured;
    uint32_t hot;                  /* visits above the floor              */
    int8_t   lock;                 /* the probe that decoded, or -1       */
    uint8_t  next_probe;           /* the one to try next when unlocked   */
    uint8_t  quiet;                /* loud visits since the last frame    */
    uint8_t  probes_seen;          /* bit per probe that ever decoded     */
    uint32_t syncs, frames, pages, codewords, fixed, bad;
    uint32_t flex;                 /* FLEX syncs with a valid mode code   */
    int8_t   flex_mode;
    int64_t  last_us, last_hot_us;
    pgr_capset_t caps;
} chan_t;

typedef enum { ST_HOP, ST_CHECK, ST_LISTEN, ST_STOPPED } st_t;

static EXT_RAM_BSS_ATTR chan_t s_ch[PGR_CH_MAX];
static EXT_RAM_BSS_ATTR float s_levels[PGR_CH_MAX];
static EXT_RAM_BSS_ATTR uint8_t s_buf[BURST_BYTES(BURST_MAX)];
static int s_n, s_plan, s_cur, s_probe, s_pass, s_dwell_s;
static bool s_single, s_session, s_text_on;
static st_t s_st;
static int64_t s_t0, s_dwell_end, s_slice_end, s_now_t, s_view_t, s_last_batch_us, s_retry_at;
static float s_chk_max, s_chk_sum, s_floor;
static int s_chk_n, s_n_levels;
static bool s_have_floor, s_flex_visit;
static uint32_t s_visit_frames, s_hop_errors, s_read_errors, s_seams;
static uint64_t s_stream_bytes;
static uint32_t s_stream_starts, s_stream_restarts, s_sync_ok, s_sync_fail;
static unsigned s_stream_faults;
static bool s_stream_fresh, s_stats_valid;
static lr20xx_gfsk_rx_stats_t s_stats_prev;

/* The chip counters are 16-bit and reset when packet type is programmed.
   Baseline each session, accumulate modulo deltas, and retain on read faults. */
static void stream_stats(bool baseline)
{
    lr20xx_gfsk_rx_stats_t stats;
    if (!s_stream_on || (!s_native_on && s_set_method != 2) ||
        !s_session || lr20xx_get_gfsk_rx_stats(&stats) != ESP_OK) return;
    if (!baseline && s_stats_valid) {
        s_sync_ok += (uint16_t)(stats.sync_ok - s_stats_prev.sync_ok);
        s_sync_fail += (uint16_t)(stats.sync_fail - s_stats_prev.sync_fail);
    }
    s_stats_prev = stats;
    s_stats_valid = true;
}

/* The packet decoder and the optional message log. */
static fm_state_t *s_text_state;
static EXT_RAM_BSS_ATTR ls_rx_head_t s_text_head;   /* the POCSAG plugin on batches */
static void *s_text;                                 /* its state, NULL when off */
static EXT_RAM_BSS_ATTR uint32_t s_plan_hz[PGR_CH_MAX];

/* ------------------------------------------------------------- view -- */

typedef enum { K_QUIET, K_CARRIER, K_FLEX, K_POCSAG } kind_t;

typedef struct {
    uint32_t hz;
    uint8_t  kind;
    int8_t   lock, flex_mode;
    uint8_t  probes_seen;
    float    peak;
    uint32_t syncs, frames, pages, codewords, fixed, bad, flex, hot;
    uint16_t caps;
    bool     caps_over, measured;
    float    avg;
    int64_t  last_us;
} row_t;

typedef struct { uint32_t hz, cap; char type; char text[44]; } pgr_page_t;

/* The newest pages first, with the channel each came in on. Worker only. */
static EXT_RAM_BSS_ATTR pgr_page_t s_pages[PAGES];
static int s_n_pages;

typedef struct {
    bool     started;               /* has run since boot; kept after stop */
    bool     single;
    uint32_t cur_hz;
    int      plan, n, pass, cur, dwell_s;
    uint8_t  st;
    char     tag[7];
    bool     have_now, have_floor;
    float    now, floor;
    int      n_kind[4];
    row_t    rows[ROWS];
    int      n_rows;
    row_t    focus;
    bool     have_focus;
    pgr_page_t   pages[PAGES];
    int      n_pages;
    bool     text_on;
    uint32_t hop_errors, read_errors, seams, total_frames, total_pages, total_bad, total_cw, total_fixed;
    bool stream, native, iq;
    int trim_hz;
    float bias;
    uint64_t stream_bytes;
    uint32_t stream_starts, stream_restarts, sync_ok, sync_fail;
    int64_t  at_us;
} view_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static EXT_RAM_BSS_ATTR view_t s_view;
static EXT_RAM_BSS_ATTR view_t s_next;     /* built by the worker, then copied in */
/* Every channel as last seen, under s_lock: the one in hand is copied in as
   it changes, so a hop costs one row and not the whole plan. */
static EXT_RAM_BSS_ATTR row_t s_rows[PGR_CH_MAX];
static EXT_RAM_BSS_ATTR exp_rate_t s_rate;  /* batches, by ten seconds; under s_lock */
#define RATE_US 10000000

static kind_t kind_of(const chan_t *c)
{
    if (c->frames) return K_POCSAG;
    if (c->flex) return K_FLEX;
    if (c->hot) return K_CARRIER;
    return K_QUIET;
}

static void row_of(row_t *r, const chan_t *c)
{
    r->hz = c->hz;
    r->kind = (uint8_t)kind_of(c);
    r->lock = c->lock;
    r->flex_mode = c->flex_mode;
    r->probes_seen = c->probes_seen;
    r->peak = c->peak;
    r->syncs = c->syncs;
    r->frames = c->frames;
    r->pages = c->pages;
    r->codewords = c->codewords;
    r->fixed = c->fixed;
    r->bad = c->bad;
    r->flex = c->flex;
    r->hot = c->hot;
    r->caps = c->caps.n;
    r->caps_over = c->caps.overflow;
    r->last_us = c->frames || c->flex ? c->last_us : c->last_hot_us;
    r->measured = c->measured;
    r->avg = c->last_avg;
}

/* How a channel ranks in the table: POCSAG first by frames, then FLEX by
   syncs, then carriers by how often they were up. */
static uint64_t rank_of(const chan_t *c)
{
    const kind_t k = kind_of(c);
    const uint32_t n = k == K_POCSAG ? c->frames : k == K_FLEX ? c->flex : c->hot;
    return ((uint64_t)k << 32) | n;
}

static void publish_row(int i)
{
    if (i < 0 || i >= s_n) return;
    row_t r;
    memset(&r, 0, sizeof(r));
    row_of(&r, &s_ch[i]);
    portENTER_CRITICAL(&s_lock);
    s_rows[i] = r;
    portEXIT_CRITICAL(&s_lock);
}

static void count_batches(int64_t now, unsigned n)
{
    if (!n) return;
    portENTER_CRITICAL(&s_lock);
    exp_rate_add(&s_rate, now, RATE_US, n);
    portEXIT_CRITICAL(&s_lock);
}

static void publish(int64_t now)
{
    publish_row(s_cur);
    if (!s_iq_on) stream_stats(false);
    view_t *v = &s_next;
    memset(v, 0, sizeof(*v));
    v->started = true;
    v->single = s_single;
    v->plan = s_plan;
    v->n = s_n;
    v->pass = s_pass;
    v->cur = s_cur;
    v->cur_hz = s_cur < s_n ? s_ch[s_cur].hz : 0;
    v->dwell_s = s_dwell_s;
    v->st = (uint8_t)s_st;
    const pgr_probe_t *p = pgr_probe(s_probe);
    snprintf(v->tag, sizeof(v->tag), "%s", s_iq_on ? "IQ" : s_stream_on && s_set_method == 2 ? "sign" : p ? p->tag : "");
    v->have_floor = s_have_floor;
    v->floor = s_floor;
    v->text_on = s_text_on;
    v->hop_errors = s_hop_errors;
    v->read_errors = s_read_errors;
    v->seams = s_seams;
    v->stream = s_stream_on && (s_iq_on || s_set_method == 2 || s_native_on);
    v->iq = s_iq_on;
    v->native = s_native_on;
    v->trim_hz = s_stream.trim_hz;
    v->bias = s_stream.bias;
    v->stream_bytes = s_stream_bytes;
    v->stream_starts = s_stream_starts;
    v->stream_restarts = s_stream_restarts;
    v->sync_ok = s_sync_ok;
    v->sync_fail = s_sync_fail;
    v->at_us = now;

    bool used[PGR_CH_MAX] = { 0 };
    for (int i = 0; i < s_n; i++) {
        v->n_kind[kind_of(&s_ch[i])]++;
        v->total_frames += s_ch[i].frames;
        v->total_pages += s_ch[i].pages;
        v->total_bad += s_ch[i].bad;
        v->total_cw += s_ch[i].codewords;
        v->total_fixed += s_ch[i].fixed;
    }
    for (int r = 0; r < ROWS; r++) {
        int best = -1;
        uint64_t best_rank = 0;
        for (int i = 0; i < s_n; i++) {
            if (used[i] || kind_of(&s_ch[i]) == K_QUIET) continue;
            const uint64_t rk = rank_of(&s_ch[i]);
            if (best < 0 || rk > best_rank) { best = i; best_rank = rk; }
        }
        if (best < 0) break;
        used[best] = true;
        row_of(&v->rows[v->n_rows++], &s_ch[best]);
    }
    /* The detail line: the channel in hand if it has decoded, else the
       busiest POCSAG channel. */
    const chan_t *f = NULL;
    if (s_cur < s_n && s_ch[s_cur].frames) f = &s_ch[s_cur];
    else if (v->n_rows && v->rows[0].kind == K_POCSAG)
        for (int i = 0; i < s_n; i++) if (s_ch[i].hz == v->rows[0].hz) f = &s_ch[i];
    if (f) { row_of(&v->focus, f); v->have_focus = true; }

    if (s_text_on) {
        memcpy(v->pages, s_pages, sizeof(s_pages));
        v->n_pages = s_n_pages;
    }
    portENTER_CRITICAL(&s_lock);
    /* The level is set_now's, which writes it straight in. */
    v->have_now = s_view.have_now;
    v->now = s_view.now;
    s_view = *v;
    portEXIT_CRITICAL(&s_lock);
    s_view_t = now;
}

static void set_now(float dbm)
{
    portENTER_CRITICAL(&s_lock);
    s_view.now = dbm;
    s_view.have_now = true;
    portEXIT_CRITICAL(&s_lock);
}

/* ------------------------------------------------------------- radio -- */

/* What the radio is asked to hand over per packet for this probe. */
static uint8_t probe_payload(const pgr_probe_t *p)
{
    return (uint8_t)(p->kind == PGR_POCSAG ? BURST_BYTES(s_rx_batches) : p->payload_bytes);
}

/* A POCSAG probe listens behind a 16-bit preamble detector on a part that
   has one: the LR2021 decodes no batch with it off, live or from a bench
   transmitter, and the first batch after each preamble with it on. FLEX
   and parts without the detector keep it off. */
static uint8_t detector_bits(const pgr_probe_t *p)
{
    if (s_rx_detect >= 0) return (uint8_t)s_rx_detect;
    return p->kind == PGR_POCSAG && (ls_lora_caps() & LS_LORA_CAP_FSK_DETECT) ? 16 : 0;
}

static esp_err_t open_session(uint32_t hz, int probe)
{
    if (s_iq_on) {
        if (s_session) pgr_iq_radio_end();
        s_session = false;
        pgr_stream_seam(&s_stream);
        for (int i = 0; i < 3; i++)
            pocsag_sample_rate(s_stream.decoder[i], PGR_IQ_OUTPUT_RATE);
        const esp_err_t err = pgr_iq_radio_begin(hz);
        s_session = err == ESP_OK;
        s_stream_fresh = true;
        s_probe = probe;
        return err;
    }
    if (s_session) { stream_stats(false); ls_lora_fsk_end(); s_session = false; }
    const pgr_probe_t *p = pgr_probe(probe);
    s_native_on = s_stream_on && s_set_method == 0 && p->kind == PGR_POCSAG;
    if (s_stream_on && (s_set_method == 2 || s_native_on)) {
        s_native_index = p->baud == 512 ? 0 : p->baud == 1200 ? 1 : 2;
        for (int i = 0; i < 3; i++) pocsag_reset(s_stream.decoder[i]);
        memset(s_stream.counts, 0, sizeof(s_stream.counts));
        memset(s_stream.caps, 0, sizeof(s_stream.caps));
        memset(s_stream_frames, 0, sizeof(s_stream_frames));
        memset(s_stream_pages, 0, sizeof(s_stream_pages));
        memset(s_stream_cw, 0, sizeof(s_stream_cw));
        memset(s_stream_fixed, 0, sizeof(s_stream_fixed));
        memset(s_stream_bad, 0, sizeof(s_stream_bad));
        s_stream.trim_hz = s_stream.want_trim_hz = 0;
        s_stream.bias = 0;
        pgr_stream_seam(&s_stream);
        p25_lr_cfg_t gain;
        p25_lr_get_cfg(&gain);
        const ls_fsk_cfg_t cfg = {
            .freq_hz = hz, .bitrate = s_native_on ? p->baud : PGR_STREAM_RATE,
            .deviation_hz = s_native_on && s_rx_dev ? s_rx_dev : 4500,
            .bandwidth_hz = ls_lora_fsk_bw_snap(s_native_on ? s_rx_bw : PGR_STREAM_BW),
            /* Native: clock recovery at the probe baud and its full sync.
               Sign sampling retains the short trigger without a preamble gate. */
            .sync_word = s_native_on ? p->sync_word : 0xCC000000u,
            .sync_bits = s_native_on ? 32 : 8, .stream = true,
            .stream_sync_prefix = s_native_on,
            .preamble_detect_bits = s_native_on ? detector_bits(p) : 0,
            .rx_gain_step = s_native_on ? s_gain_step : gain.rx_gain_step,
            .rx_boost_step = s_native_on ? s_boost_step : gain.rx_boost_step,
            .pulse_shape = s_native_on ? 0 : gain.pulse_shape,
        };
        const esp_err_t err = ls_lora_fsk_begin(&cfg);
        s_session = err == ESP_OK;
        s_stream_fresh = true;
        s_stream_faults = 0;
        s_stats_valid = false;
        stream_stats(true);
        s_probe = probe;
        return err;
    }
    const ls_fsk_cfg_t cfg = {
        .freq_hz = hz,
        .bitrate = p->baud,
        .deviation_hz = s_rx_dev ? s_rx_dev : p->deviation_hz,
        .bandwidth_hz = ls_lora_fsk_bw_snap(s_rx_bw),
        .sync_word = p->sync_word,
        .payload_bytes = probe_payload(p),
        .preamble_detect_bits = detector_bits(p),
        .rx_gain_step = (ls_lora_caps() & LS_LORA_CAP_FSK_STREAM) ? s_gain_step : 0,
        .rx_boost_step = (ls_lora_caps() & LS_LORA_CAP_FSK_STREAM) ? s_boost_step : 0,
    };
    const esp_err_t err = ls_lora_fsk_begin(&cfg);
    s_session = err == ESP_OK;
    s_probe = probe;
    return err;
}

static bool flex_channel(const chan_t *c) { return c->flex >= 2 && c->lock < 0; }

static int first_probe(const chan_t *c)
{
    if (s_fixed_probe >= 0) return s_fixed_probe;
    if (c->lock >= 0) return c->lock;
    if (flex_channel(c)) return pgr_probe_is_flex(c->next_probe) ? c->next_probe : 6;
    return c->next_probe;
}

static void next_channel(int64_t now)
{
    chan_t *c = &s_ch[s_cur];
    if (s_st == ST_LISTEN && c->lock >= 0 && !s_visit_frames && !pgr_probe_is_flex(c->lock)) {
        if (++c->quiet >= LOCK_QUIET) { c->lock = -1; c->quiet = 0; }
    }
    publish_row(s_cur);
    if (++s_cur >= s_n) {
        s_cur = 0;
        if (s_n_levels) {
            s_floor = pgr_median(s_levels, s_n_levels);
            s_have_floor = true;
        }
        s_n_levels = 0;
        s_pass++;
    }
    s_st = ST_HOP;
    publish(now);
}

static void begin_listen(int64_t now)
{
    s_st = ST_LISTEN;
    s_dwell_end = now + (int64_t)s_dwell_s * 1000000;
    s_slice_end = now + (int64_t)pgr_probe(s_probe)->slice_ms * 1000;
    /* A known FLEX channel is only re-synced, for one slice. */
    if (s_flex_visit) s_dwell_end = s_slice_end;
    s_visit_frames = 0;
    s_now_t = now;
}

/* ----------------------------------------------------------- packets -- */

/* The pages the decoder finished on this batch, newest first, in front of
   the ones already held. */
static void take_pages(uint32_t hz, uint32_t before, uint32_t after)
{
    int fresh = (int)(after - before);
    if (fresh <= 0 || s_text_state->page_count <= 0) return;
    if (fresh > PAGES) fresh = PAGES;
    if (fresh > s_text_state->page_count) fresh = s_text_state->page_count;
    for (int i = PAGES - 1; i >= fresh; i--) s_pages[i] = s_pages[i - fresh];
    for (int i = 0; i < fresh; i++) {
        const int idx = (s_text_state->page_head - 1 - i + 2 * FM_PAGE_LOG_MAX) % FM_PAGE_LOG_MAX;
        const fm_page_t *pg = &s_text_state->pages[idx];
        pgr_page_t *o = &s_pages[i];
        o->hz = hz;
        o->cap = pg->address;
        o->type = pg->type;
        snprintf(o->text, sizeof(o->text), "%s", pg->text);
    }
    s_n_pages += fresh;
    if (s_n_pages > PAGES) s_n_pages = PAGES;
}

/* One POCSAG batch the radio delivered, counted when it is real; returns
   whether it was. `k` is its place in the capture and `prev_ok` whether the
   batch just before it was accepted: only then does it continue a message. */
static bool take_batch(int64_t now, chan_t *c, const pgr_probe_t *p, const uint8_t *data, int k, bool prev_ok)
{
    pgr_batch_t b;
    pgr_scan_batch(data, p->inverted, &b);
    if (!pgr_batch_real(&b)) return false;
    c->frames++;
    count_batches(now, 1);
    c->codewords += 16;
    c->fixed += b.fixed;
    c->bad += b.bad;
    for (int i = 0; i < b.n_caps; i++) pgr_capset_add(&c->caps, b.caps[i]);
    c->last_us = now;
    c->lock = (int8_t)s_probe;
    c->quiet = 0;
    c->probes_seen |= (uint8_t)(1u << s_probe);
    s_visit_frames++;

    if (s_text) {
        /* A batch is 544 bits; one that follows the last by about that is
           the same transmission, which keeps a message whole across it. */
        const int64_t period = 544LL * 1000000 / p->baud;
        const bool contiguous = k ? prev_ok :
            (s_last_batch_us && llabs(now - s_last_batch_us - period) <= period / 10 + 20000);
        const uint32_t before = rx_pocsag_pages(s_text);
        const ls_rx_block_t b = { .input = LS_RX_BATCH, .data = data, .n = PGR_BATCH_BYTES,
            .rate_hz = (uint32_t)p->baud, .at_us = now,
            .flags = (uint8_t)((p->inverted ? LS_RX_B_INVERTED : 0) | (contiguous ? LS_RX_B_CONTIGUOUS : 0)) };
        ls_rx_head_feed(&s_text_head, &b);
        const uint32_t after = rx_pocsag_pages(s_text);
        c->pages += after - before;
        if (s_text_on) take_pages(c->hz, before, after);
    }
    s_last_batch_us = now;
    return true;
}

static void on_packet(int64_t now, const uint8_t *data)
{
    chan_t *c = &s_ch[s_cur];
    const pgr_probe_t *p = pgr_probe(s_probe);
    c->syncs++;
    if (p->kind == PGR_FLEX) {
        const int mode = pgr_flex_mode(data, p->inverted);
        if (mode < 0) return;
        c->flex++;
        c->flex_mode = (int8_t)mode;
        c->last_us = now;
        c->next_probe = (uint8_t)s_probe;
        c->probes_seen |= (uint8_t)(1u << s_probe);
        /* Named: the rest of the dwell is better spent elsewhere. */
        if (!s_single) s_dwell_end = now;
        return;
    }
    /* A fixed-length capture is s_rx_batches batches with the next frame
       sync in front of each after the first. The hardware matched only the
       first sync, so each later one is checked here, and the first that is
       not exact ends the walk: what follows it cannot be trusted to be
       aligned. Batches before it were whole and stay counted. A batch that
       is not accepted breaks message continuity, so a later one cannot
       splice a page across the data between. */
    const int batches = s_rx_batches;
    bool prev_ok = false;
    for (int k = 0; k < batches; k++) {
        const uint8_t *at = data + k * (PGR_BATCH_BYTES + SYNC_BYTES);
        if (k) {
            const uint8_t *sync = at - SYNC_BYTES;
            const uint32_t w = p->sync_word;
            const uint8_t want[SYNC_BYTES] = { (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w };
            if (memcmp(sync, want, SYNC_BYTES)) { s_last_batch_us = 0; break; }
            c->syncs++;
        }
        prev_ok = take_batch(now, c, p, at, k, prev_ok);
        if (batches > 1 && !prev_ok) s_last_batch_us = 0;
    }
}

/* -------------------------------------------------------- experiment -- */

static void text_free(void)
{
    if (s_text) { ls_rx_head_detach_all(&s_text_head); s_text = NULL; }
    if (s_text_state) { heap_caps_free(s_text_state); s_text_state = NULL; }
}

static bool pagers_start(char *why, size_t n)
{
    load_settings();
    const uint32_t caps = ls_lora_caps();
    if (!(caps & LS_LORA_CAP_FSK)) { LS_SNPUTS(t_exp_pagers_no_fsk_receiver_on, why, n, "No FSK receiver on this chip"); return false; }
    if (!(caps & LS_LORA_CAP_RSSI_INST)) { LS_SNPUTS(t_exp_pagers_this_chip_gives_no, why, n, "This chip gives no RSSI reading"); return false; }

    int method = s_once_method >= 0 ? s_once_method : s_set_method;
    s_once_method = -1;
    /* The SX1262 has no stream receiver. Its I/Q does the same work on one
       POCSAG channel: all three rates, either polarity, no sync to guess. */
    if (method != 1 && lr_wf_sx() && (s_once_hz || s_set_plan == PGR_PLAN_N) &&
        !pgr_probe_is_flex(s_once_hz ? s_once_probe : s_set_probe)) method = 3;
    s_iq_on = method == 3;
    if (s_iq_on && ((!s_once_hz && s_set_plan != PGR_PLAN_N) ||
        pgr_probe_is_flex(s_once_hz ? s_once_probe : s_set_probe))) {
        LS_SNPUTS(t_exp_pagers_iq_needs_one_freq, why, n, "IQ needs ONE FREQ and a POCSAG probe or AUTO"); return false;
    }
    s_stream_on = method != 1 && (caps & LS_LORA_CAP_FSK_STREAM);
    s_native_on = s_stream_on && method == 0;
    if (method == 2 && !(caps & LS_LORA_CAP_FSK_STREAM)) {
        LS_SNPUTS(t_exp_pagers_this_chip_has_no, why, n, "This chip has no FSK stream receiver"); return false;
    }
    if (method == 2 || s_iq_on) s_stream_on = true;
    const uint32_t once = s_once_hz;
    if (once) {
        s_set_plan = PGR_PLAN_N; s_set_hz = once; s_set_probe = s_once_probe;
        s_set_method = method;
    }
    if (!save_settings()) { LS_SNPUTS(t_exp_pagers_start_settings_could_not, why, n, "Start settings could not be saved"); return false; }
    s_once_hz = 0;
    s_fixed_probe = once ? s_once_probe : s_set_plan == PGR_PLAN_N ? s_set_probe : -1;
    s_rx_bw = once && s_once_bw ? s_once_bw : FILTER_HZ;
    s_rx_dev = once ? s_once_dev : 0;
    s_rx_detect = once ? s_once_detect : -1;
    s_rx_batches = once && s_once_batches ? s_once_batches : 1;
    s_once_probe = -1;
    s_once_bw = s_once_dev = 0;
    s_once_detect = -1;
    s_once_batches = 0;
    const int plan = once ? PGR_PLAN_N : s_set_plan;
    memset(s_ch, 0, sizeof(s_ch));
    uint32_t *hz = s_plan_hz;
    if (plan == PGR_PLAN_N) {
        hz[0] = once ? once : s_set_hz;
        s_n = 1;
    } else {
        s_n = pgr_plan((pgr_plan_t)plan, hz, PGR_CH_MAX);
    }
    for (int i = 0; i < s_n; i++) {
        s_ch[i].hz = hz[i];
        s_ch[i].lock = -1;
        s_ch[i].flex_mode = -1;
        s_ch[i].last_us = s_ch[i].last_hot_us = -1;
    }
    s_plan = plan;
    s_single = plan == PGR_PLAN_N;
    s_dwell_s = s_set_dwell;
    s_cur = s_probe = 0;
    /* One frequency has no floor to learn, so nothing to survey. */
    s_pass = s_single ? 1 : 0;
    s_have_floor = false;
    s_floor = 0;
    s_n_levels = 0;
    s_session = false;
    s_hop_errors = s_read_errors = s_seams = 0;
    s_stream_bytes = 0;
    s_stream_starts = s_stream_restarts = s_sync_ok = s_sync_fail = 0;
    s_stats_valid = false;
    memset(s_stream_frames, 0, sizeof(s_stream_frames));
    memset(s_stream_pages, 0, sizeof(s_stream_pages));
    memset(s_stream_cw, 0, sizeof(s_stream_cw));
    memset(s_stream_fixed, 0, sizeof(s_stream_fixed));
    memset(s_stream_bad, 0, sizeof(s_stream_bad));
    s_retry_at = 0;
    s_last_batch_us = 0;
    s_n_pages = 0;
    s_st = ST_HOP;

    text_free();
    s_text_on = s_set_text;
    if (s_text_on) {
        s_text_state = heap_caps_calloc(1, sizeof(*s_text_state), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_text_state) { LS_SNPUTS(t_exp_pagers_no_psram_for_the, why, n, "No PSRAM for the paging decoder"); return false; }
    }

    if (!s_stream_on) {
        const ls_rx_stream_t chip = { .front = LS_RX_FRONT_NONE, .inputs = LS_RX_BATCH };
        ls_rx_head_init(&s_text_head, &chip);
        if (ls_rx_head_attach(&s_text_head, &rx_pocsag, why, n) >= 0)
            s_text = ls_rx_head_state(&s_text_head, &rx_pocsag);
        if (s_text) rx_pocsag_bind(s_text, s_text_state);
        if (!s_text || !rx_pocsag_prepare(s_text, 1200)) {
            text_free(); LS_SNPUTS(t_exp_pagers_no_memory_for_the, why, n, "No memory for the paging decoder"); return false;
        }
    }
    if (s_stream_on && !pgr_stream_init(&s_stream, s_text_state)) {
        text_free(); LS_SNPUTS(t_exp_pagers_no_memory_for_the_2, why, n, "No memory for the stream decoder"); return false;
    }

    /* The first channel is opened here so a chip that refuses the session
       says so now, not as a silent hop error. */
    const esp_err_t err = open_session(s_ch[0].hz, first_probe(&s_ch[0]));
    if (err != ESP_OK) {
        pgr_stream_free(&s_stream);
        text_free();
        LS_SNPRINTF(t_exp_pagers_4f_mhz_refused_s, why, n, "%.4f MHz refused: %s", s_ch[0].hz / 1e6, esp_err_to_name(err));
        return false;
    }
    const int64_t now = esp_timer_get_time();
    s_st = s_single ? ST_LISTEN : ST_CHECK;
    s_t0 = now;
    s_chk_max = -200.0f; s_chk_sum = 0; s_chk_n = 0;
    s_flex_visit = false;
    if (s_single) begin_listen(now);
    portENTER_CRITICAL(&s_lock);
    memset(&s_view, 0, sizeof(s_view));
    memset(&s_rate, 0, sizeof(s_rate));
    portEXIT_CRITICAL(&s_lock);
    for (int i = 0; i < s_n; i++) publish_row(i);
    publish(now);
    return true;
}

static void pagers_stop(void)
{
    publish(esp_timer_get_time());
    if (s_session) {
        if (s_iq_on) pgr_iq_radio_end();
        else ls_lora_fsk_end();
    }
    s_session = false;
    pgr_stream_free(&s_stream);
    text_free();
    /* What was found stays on screen. */
    portENTER_CRITICAL(&s_lock);
    s_view.st = ST_STOPPED;
    s_view.have_now = false;
    portEXIT_CRITICAL(&s_lock);
}

static void poll_check(int64_t now)
{
    float dbm;
    const esp_err_t err = ls_lora_rssi_inst(&dbm);
    if (err == ESP_OK) {
        if (dbm > s_chk_max) s_chk_max = dbm;
        s_chk_sum += dbm;
        s_chk_n++;
    } else if (err == ESP_ERR_INVALID_STATE) {
        ls_lora_fsk_receive();
    }
    if (now - s_t0 < CHECK_MS * 1000 || s_chk_n < 3) {
        /* A chip that never gives a reading still moves on. */
        if (now - s_t0 < 10 * CHECK_MS * 1000) return;
    }
    chan_t *c = &s_ch[s_cur];
    if (s_chk_n) {
        const float avg = s_chk_sum / (float)s_chk_n;
        c->last_avg = avg;
        if (!c->measured || s_chk_max > c->peak) c->peak = s_chk_max;
        c->measured = true;
        if (s_n_levels < PGR_CH_MAX) s_levels[s_n_levels++] = avg;
        set_now(avg);
    }
    /* The survey pass only measures. */
    if (s_pass == 0 || !s_chk_n || !s_have_floor || s_chk_max < s_floor + MARGIN_DB) {
        next_channel(now);
        return;
    }
    c->hot++;
    c->last_hot_us = now;
    s_flex_visit = flex_channel(c);
    if (s_flex_visit && c->hot % FLEX_RECHECK != 0) { next_channel(now); return; }
    begin_listen(now);
}

static void poll_listen(int64_t now)
{
    chan_t *c = &s_ch[s_cur];
    if (s_stream_on && (s_iq_on || s_set_method == 2 || s_native_on)) {
        uint8_t data[260];
        float demod[64];
        unsigned blocks = 0;
        for (;;) {
            bool restarted = false;
            const int got = s_iq_on ? pgr_iq_radio_read(demod, 64) :
                ls_lora_fsk_stream_read(data, sizeof(data), &restarted);
            if (got < 0) {
                s_read_errors++;
                pgr_stream_seam(&s_stream);
                if (s_iq_on) {
                    s_seams++;
                    pgr_iq_radio_end(); s_session = false;
                    s_st = ST_HOP; s_retry_at = now + 1000000;
                    return;
                }
                /* Like P25, allow transient faults; rebuild a session
                   after 50 consecutive failures. Normal RxDone re-arm
                   is done inside stream_read after draining the tail. */
                if (++s_stream_faults >= 50) {
                    stream_stats(false);
                    (void)ls_lora_fsk_end();
                    s_session = false;
                    s_st = ST_HOP;
                    s_retry_at = now;
                    return;
                }
                break;
            }
            s_stream_faults = 0;
            if (!got) break;
            s_stream_bytes += (unsigned)got * (s_iq_on ? 20u : 1u);
            if (s_stream_fresh) { s_stream_starts++; s_stream_fresh = false; }
            else if (restarted) s_stream_restarts++;
            /* restarted also marks FIFO loss, not just a new packet. */
            if (restarted) { s_seams++; pgr_stream_seam(&s_stream); }
            if (s_iq_on) {
                for (int i = 0; i < 3; i++) {
                    pocsag_process(s_stream.decoder[i], demod, got);
                    pgr_stream_count_t *b = &s_stream.counts[i];
                    for (int k = 0; k < b->n_caps; k++)
                        pgr_capset_add(&s_stream.caps[i], b->caps[k]);
                    b->n_caps = 0;
                }
            } else if (s_native_on) {
                pocsag_process_bits(s_stream.decoder[s_native_index], data, (size_t)got);
                pgr_stream_count_t *b = &s_stream.counts[s_native_index];
                for (int k = 0; k < b->n_caps; k++)
                    pgr_capset_add(&s_stream.caps[s_native_index], b->caps[k]);
                b->n_caps = 0;
            } else pgr_stream_feed(&s_stream, data, (size_t)got);
            const int best = s_native_on ? s_native_index : pgr_stream_best(&s_stream);
            for (int i = 0; i < 3; i++) {
                pocsag_ctx_t *d = s_stream.decoder[i];
                const pgr_stream_count_t *b = &s_stream.counts[i];
                const uint32_t frames = b->frames, pages = pocsag_n_pages(d);
                const uint32_t cw = (uint32_t)b->clean + b->fixed + b->bad;
                if (i == best && frames) {
                    c->frames += frames - s_stream_frames[i];
                    count_batches(now, frames - s_stream_frames[i]);
                    c->syncs += frames - s_stream_frames[i];
                    s_visit_frames += frames - s_stream_frames[i];
                    c->pages += pages - s_stream_pages[i];
                    c->codewords += cw - s_stream_cw[i];
                    c->fixed += b->fixed - s_stream_fixed[i];
                    c->bad += b->bad - s_stream_bad[i];
                    if (cw != s_stream_cw[i]) {
                        c->lock = (int8_t)((i == 0 ? 2 : i == 1 ? 0 : 4) + pocsag_inverted(d));
                        c->quiet = 0;
                        c->probes_seen |= (uint8_t)(1u << c->lock);
                        c->last_us = now;
                    }
                    for (int k = 0; k < s_stream.caps[i].n; k++)
                        pgr_capset_add(&c->caps, s_stream.caps[i].v[k]);
                    if (s_text_on) take_pages(c->hz, s_stream_pages[i], pages);
                    s_stream_frames[i] = frames;
                    s_stream_pages[i] = pages;
                    s_stream_cw[i] = cw;
                    s_stream_fixed[i] = b->fixed;
                    s_stream_bad[i] = b->bad;
                }
            }
            /* Retuning empties the FIFO. Let an acquired batch finish first. */
            if (!s_iq_on && !s_native_on && s_stream.want_trim_hz != s_stream.trim_hz &&
                !pocsag_synced(s_stream.decoder[best])) {
                const uint32_t hz = (uint32_t)((int64_t)c->hz + s_stream.want_trim_hz);
                if (ls_lora_fsk_retune(hz) == ESP_OK) {
                    s_stream.trim_hz = s_stream.want_trim_hz;
                    pgr_stream_seam(&s_stream);
                } else s_read_errors++;
                break;
            }
            /* P25 drains again with >=64 bytes; a short read yields so
               the chip can fill while the experiment worker sleeps. */
            if (s_iq_on ? ++blocks >= 32 : got < 64) break;
        }
    } else {
        float rssi;
        const int got = ls_lora_fsk_poll(s_buf, sizeof(s_buf), &rssi);
        if (got > 0 && got == (int)probe_payload(pgr_probe(s_probe))) on_packet(now, s_buf);
    }

    if (!s_iq_on && now - s_now_t >= NOW_MS * 1000) {
        s_now_t = now;
        float dbm;
        const esp_err_t err = ls_lora_rssi_inst(&dbm);
        if (err == ESP_OK) {
            set_now(dbm);
            if (!c->measured || dbm > c->peak) c->peak = dbm;
            c->measured = true;
        } else if (err == ESP_ERR_INVALID_STATE) {
            ls_lora_fsk_receive();
        }
    }

    if (!s_single && now >= s_dwell_end) { next_channel(now); return; }

    if (s_iq_on || (s_stream_on && !s_native_on && s_set_method == 2)) return;

    /* One frequency, locked, gone quiet for a minute: probe again. */
    if (s_single && s_fixed_probe < 0 && c->lock >= 0 && c->last_us >= 0 && now - c->last_us > SINGLE_QUIET_US) {
        c->lock = -1;
        c->next_probe = (uint8_t)((s_probe + 1) % PGR_N_PROBES);
        s_slice_end = now;
    }
    if (s_fixed_probe < 0 && c->lock < 0 && now >= s_slice_end) {
        /* Step to the next probe on the same channel. A FLEX channel only
           has the FLEX probes to step through. */
        int p = (s_probe + 1) % PGR_N_PROBES;
        if (s_flex_visit && !pgr_probe_is_flex(p)) p = 6;
        c->next_probe = (uint8_t)p;
        if (open_session(c->hz, p) != ESP_OK) {
            s_hop_errors++;
            s_retry_at = now + 1000000;
            if (s_single) s_st = ST_HOP;
            else next_channel(now);
            return;
        }
        s_slice_end = now + (int64_t)pgr_probe(p)->slice_ms * 1000;
    }
}

static void pagers_poll(void)
{
    const int64_t now = esp_timer_get_time();
    switch (s_st) {
    case ST_HOP: {
        if (now < s_retry_at) return;
        chan_t *c = &s_ch[s_cur];
        if (open_session(c->hz, first_probe(c)) != ESP_OK) {
            /* Not this channel; the next is tried in a second, not on the
               next poll, so a chip refusing everything is not hammered. */
            s_hop_errors++;
            s_retry_at = now + 1000000;
            s_st = ST_CHECK;
            next_channel(now);
            return;
        }
        s_t0 = now;
        s_chk_max = -200.0f; s_chk_sum = 0; s_chk_n = 0;
        s_flex_visit = false;
        if (s_single) begin_listen(now);
        else s_st = ST_CHECK;
        break;
    }
    case ST_CHECK:  poll_check(now); break;
    case ST_LISTEN: poll_listen(now); break;
    case ST_STOPPED: return;
    }
    if (now - s_view_t >= 250000) publish(now);
}

/* ------------------------------------------------------------ readout -- */

static const char *kind_name(uint8_t k)
{
    static const char *const N[] = { "-", "CARR", "FLEX", "POC" };
    return k < 4 ? N[k] : "?";
}

static void fmt_ber(char *out, size_t n, const row_t *r)
{
    const float b = pgr_ber_pct(r->fixed, r->bad, r->codewords);
    if (b < 0) snprintf(out, n, "-");
    else if (b < 10.0f) snprintf(out, n, "%.1f%%", (double)b);
    else snprintf(out, n, "%.0f%%", (double)b);
}

static void fmt_caps(char *out, size_t n, const row_t *r)
{
    if (r->kind != K_POCSAG) snprintf(out, n, "-");
    else snprintf(out, n, "%u%s", (unsigned)r->caps, r->caps_over ? "+" : "");
}

static void row_line(char *out, const row_t *r, int64_t at)
{
    char rate[8], ber[8], caps[8], age[8];
    char syncs[12], frames[12];
    pgr_age(age, sizeof(age), r->last_us < 0 ? -1 : at - r->last_us);
    if (r->kind == K_POCSAG) {
        const pgr_probe_t *p = pgr_probe(r->lock);
        snprintf(rate, sizeof(rate), "%s", p ? p->tag : "?");
        snprintf(syncs, sizeof(syncs), "%lu", (unsigned long)r->syncs);
        snprintf(frames, sizeof(frames), "%lu", (unsigned long)r->frames);
    } else if (r->kind == K_FLEX) {
        snprintf(rate, sizeof(rate), "%s", pgr_flex_mode_name(r->flex_mode));
        snprintf(syncs, sizeof(syncs), "%lu", (unsigned long)r->flex);
        snprintf(frames, sizeof(frames), "-");
    } else {
        snprintf(rate, sizeof(rate), "%.0fdB", (double)r->peak);
        snprintf(syncs, sizeof(syncs), "%lu", (unsigned long)r->syncs);
        snprintf(frames, sizeof(frames), "-");
    }
    fmt_ber(ber, sizeof(ber), r);
    fmt_caps(caps, sizeof(caps), r);
    char line[96];
    LS_SNPRINTF(t_exp_pagers_8_4f_4s_6s, line, sizeof(line), "%8.4f %-4s %-6s%5s %5s %5s %3s %4s",
             r->hz / 1e6, kind_name(r->kind), rate, syncs, frames, ber, caps, age);
    snprintf(out, LS_EXP_LINE, "%.*s", LS_EXP_LINE - 1, line);
}

static int pagers_lines(char (*out)[LS_EXP_LINE], int max)
{
    view_t *v = heap_caps_malloc(sizeof(*v), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!v) {
        if (max > 0) LS_SNPUTS(t_exp_pagers_no_memory_for_the_3, out[0], LS_EXP_LINE, "no memory for the readout");
        return max > 0 ? 1 : 0;
    }
    portENTER_CRITICAL(&s_lock);
    *v = s_view;
    portEXIT_CRITICAL(&s_lock);
    int n = 0;
    if (s_save_failed && n < max) LS_SNPUTS(t_exp_pagers_settings_not_saved_retry, out[n++], LS_EXP_LINE, "Settings not saved; retry OPTIONS");

    if (!v->started) {
        load_settings();
        const int plan = s_set_plan;
        if (n < max) {
            if (plan == PGR_PLAN_N) snprintf(out[n++], LS_EXP_LINE, "ONE FREQ %.4f MHz", s_set_hz / 1e6);
            else snprintf(out[n++], LS_EXP_LINE, "SCAN %s, dwell %d s", pgr_plan_name((pgr_plan_t)plan), s_set_dwell);
        }
        if (n < max) {
            if (s_set_method == 3)
                LS_SNPUTS(t_exp_pagers_iq_pocsag_512_1200, out[n++], LS_EXP_LINE, "IQ: POCSAG 512/1200/2400, N+I");
            else if (plan == PGR_PLAN_N && s_set_probe >= 0)
                snprintf(out[n++], LS_EXP_LINE, "probe %s only", pgr_probe(s_set_probe)->tag);
            else
                LS_SNPUTS(t_exp_pagers_pocsag_512_1200_2400, out[n++], LS_EXP_LINE, "POCSAG 512/1200/2400 N+I, FLEX sync");
        }
        if (n < max) snprintf(out[n++], LS_EXP_LINE, "message text %s", s_set_text ? "SHOWN" : "off");
        heap_caps_free(v);
        return n;
    }

    if (n < max) {
        if (v->single) snprintf(out[n++], LS_EXP_LINE, "ONE FREQ  %.4f MHz", v->cur_hz / 1e6);
        else if (v->have_floor)
            LS_SNPRINTF(t_exp_pagers_scan_s_d_ch, out[n++], LS_EXP_LINE, "SCAN %s %d ch  pass %d  floor %.0f",
                     pgr_plan_name((pgr_plan_t)v->plan), v->n, v->pass, (double)v->floor);
        else LS_SNPRINTF(t_exp_pagers_scan_s_d_ch_2, out[n++], LS_EXP_LINE, "SCAN %s %d ch  surveying", pgr_plan_name((pgr_plan_t)v->plan), v->n);
    }
    if (n < max) {
        static const char *const ST[] = { "hop", "check", "listen", "stopped" };
        char lvl[16] = "";
        if (v->have_now) snprintf(lvl, sizeof(lvl), "%.0f dBm", (double)v->now);
        if (v->st == ST_STOPPED) LS_SNPRINTF(t_exp_pagers_stopped_after_pass_d, out[n++], LS_EXP_LINE, "stopped after pass %d", v->pass);
        else LS_SNPRINTF(t_exp_pagers_now_8_4f_6s, out[n++], LS_EXP_LINE, "NOW %8.4f %-6s %-6s %s", v->cur_hz / 1e6, v->tag, ST[v->st % 4], lvl);
    }
    if (n < max)
        LS_SNPRINTF(t_exp_pagers_pocsag_d_flex_d, out[n++], LS_EXP_LINE, "POCSAG %d  FLEX %d  CARRIER %d  QUIET %d",
                 v->n_kind[K_POCSAG], v->n_kind[K_FLEX], v->n_kind[K_CARRIER], v->n_kind[K_QUIET]);
    if (n < max) {
        LS_SNPRINTF(t_exp_pagers_s_frames_lu_pages, out[n++], LS_EXP_LINE, "%s frames %lu pages %lu err %lu",
                 v->iq ? "IQ" : v->stream ? "STREAM" : "PACKET", (unsigned long)v->total_frames,
                 (unsigned long)v->total_pages, (unsigned long)(v->read_errors + v->total_bad));
        if (v->iq && n < max)
            LS_SNPRINTF(t_exp_pagers_125k_iq_25k_demod, out[n++], LS_EXP_LINE, "125k IQ > 25k demod, gaps %lu", (unsigned long)v->seams);
        if (v->stream && !v->native && !v->iq && n < max)
            LS_SNPRINTF(t_exp_pagers_trim_d_hz_bias, out[n++], LS_EXP_LINE, "trim %+d Hz bias %+.2f gaps %lu",
                     v->trim_hz, (double)v->bias, (unsigned long)v->seams);
        if (v->stream && n < max)
            LS_SNPRINTF(t_exp_pagers_bytes_llu_starts_lu, out[n++], LS_EXP_LINE, "bytes %llu starts %lu restarts %lu",
                     (unsigned long long)v->stream_bytes, (unsigned long)v->stream_starts,
                     (unsigned long)v->stream_restarts);
        if (v->stream && !v->iq && n < max)
            LS_SNPRINTF(t_exp_pagers_chip_sync_ok_lu, out[n++], LS_EXP_LINE, "chip sync-ok +%lu sync-fail +%lu",
                     (unsigned long)v->sync_ok, (unsigned long)v->sync_fail);
    }
    if (n < max)
        LS_SNPRINTF(t_exp_pagers_bch_ok_lu_fixed, out[n++], LS_EXP_LINE, "BCH ok %lu fixed %lu lost %lu",
            (unsigned long)(v->total_cw - v->total_fixed - v->total_bad),
            (unsigned long)v->total_fixed, (unsigned long)v->total_bad);
    if (v->n_rows && n < max)
        LS_SNPUTS(t_exp_pagers_mhz_kind_rate_sync, out[n++], LS_EXP_LINE, "MHZ      KIND RATE   SYNC   FRM   BER CAP LAST");
    for (int i = 0; i < v->n_rows && n < max; i++) row_line(out[n++], &v->rows[i], v->at_us);
    if (!v->n_rows && n < max) snprintf(out[n++], LS_EXP_LINE, "%s", v->iq ? "Waiting for POCSAG sync" : "nothing above the floor yet");

    if (v->have_focus && n < max) {
        const row_t *f = &v->focus;
        LS_SNPRINTF(t_exp_pagers_4f_bch_ok_lu, out[n++], LS_EXP_LINE, "%.4f BCH ok %lu fixed %lu lost %lu",
                 f->hz / 1e6, (unsigned long)(f->codewords - f->fixed - f->bad),
                 (unsigned long)f->fixed, (unsigned long)f->bad);
        if (n < max) {
            char seen[40] = "";
            for (int p = 0; p < PGR_N_PROBES; p++)
                if (f->probes_seen & (1u << p)) {
                    const size_t l = strlen(seen);
                    snprintf(seen + l, sizeof(seen) - l, "%s%s", l ? " " : "", pgr_probe(p)->tag);
                }
            char line[96];
            if (v->iq) snprintf(line, sizeof(line), "  heard as %s, I/Q", seen);
            else LS_SNPRINTF(t_exp_pagers_heard_as_s_peak, line, sizeof(line), "  heard as %s, peak %.0f dBm", seen, (double)f->peak);
            snprintf(out[n++], LS_EXP_LINE, "%.*s", LS_EXP_LINE - 1, line);
        }
    }
    if (v->text_on) {
        for (int i = 0; i < v->n_pages && i < LINE_PAGES && n < max; i++) {
            const pgr_page_t *p = &v->pages[i];
            snprintf(out[n++], LS_EXP_LINE, "%.4f %7lu %c %s", p->hz / 1e6, (unsigned long)p->cap,
                     p->type ? p->type : '?', p->text);
        }
    } else if (v->n_kind[K_POCSAG] && n < max) {
        LS_SNPUTS(t_exp_pagers_message_text_off_options, out[n++], LS_EXP_LINE, "message text off (OPTIONS)");
    }
    if (v->hop_errors && n < max) LS_SNPRINTF(t_exp_pagers_sessions_refused_lu, out[n++], LS_EXP_LINE, "sessions refused %lu", (unsigned long)v->hop_errors);
    heap_caps_free(v);
    return n;
}

void exp_pgr_view(exp_pgr_view_t *out)
{
    memset(out, 0, sizeof(*out));
    portENTER_CRITICAL(&s_lock);
    const view_t *v = &s_view;
    out->started = v->started;
    out->running = v->started && v->st != ST_STOPPED;
    out->single = v->single;
    out->listening = v->st == ST_LISTEN;
    out->text_on = v->text_on;
    out->have_now = v->have_now;
    out->have_floor = v->have_floor;
    out->n = v->n;
    out->cur = v->cur;
    out->pass = v->pass;
    out->dwell_s = v->dwell_s;
    out->now = v->now;
    out->floor = v->floor;
    memcpy(out->tag, v->tag, sizeof(v->tag));
    for (int i = 0; i < 4; i++) out->n_kind[i] = v->n_kind[i];
    out->frames = v->total_frames;
    out->pages = v->total_pages;
    out->refused = v->hop_errors;
    out->n_pages = v->text_on ? v->n_pages : 0;
    for (int i = 0; i < out->n_pages; i++) {
        out->page[i].hz = v->pages[i].hz;
        out->page[i].cap = v->pages[i].cap;
        out->page[i].type = v->pages[i].type;
        memcpy(out->page[i].text, v->pages[i].text, sizeof(out->page[i].text));
    }
    out->rate = s_rate;
    const int plan = v->plan;
    portEXIT_CRITICAL(&s_lock);
    if (!out->started) {
        load_settings();
        out->single = s_set_plan == PGR_PLAN_N;
        out->dwell_s = s_set_dwell;
        out->text_on = s_set_text;
    }
    const int p = out->started ? plan : s_set_plan;
    snprintf(out->plan, sizeof(out->plan), "%s", p == PGR_PLAN_N ? "ONE FREQ" : pgr_plan_name((pgr_plan_t)p));
}

int exp_pgr_channels(exp_pgr_ch_t *out, int max)
{
    portENTER_CRITICAL(&s_lock);
    const bool started = s_view.started;
    int n = started ? s_view.n : 0;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        const row_t *r = &s_rows[i];
        out[i] = (exp_pgr_ch_t){ .hz = r->hz, .kind = r->kind, .measured = r->measured, .caps_over = r->caps_over,
                                 .peak = r->peak, .avg = r->avg, .frames = r->frames, .pages = r->pages,
                                 .codewords = r->codewords, .fixed = r->fixed, .bad = r->bad, .flex = r->flex,
                                 .hot = r->hot, .caps = r->caps, .last_us = r->last_us };
        out[i].tag[0] = (char)(r->kind == K_POCSAG ? 1 + r->lock : r->kind == K_FLEX ? 1 + r->flex_mode : 0);
    }
    portEXIT_CRITICAL(&s_lock);
    for (int i = 0; i < n; i++) {
        const int k = out[i].tag[0] - 1;
        const pgr_probe_t *p = out[i].kind == EXP_PGR_POCSAG ? pgr_probe(k) : NULL;
        snprintf(out[i].tag, sizeof(out[i].tag), "%s", p ? p->tag : out[i].kind == EXP_PGR_FLEX ? pgr_flex_mode_name(k) : "");
    }
    if (started) return n;
    load_settings();
    uint32_t hz[PGR_CH_MAX];
    n = 1;
    hz[0] = s_set_hz;
    if (s_set_plan != PGR_PLAN_N) n = pgr_plan((pgr_plan_t)s_set_plan, hz, PGR_CH_MAX);
    if (n > max) n = max;
    for (int i = 0; i < n; i++) out[i] = (exp_pgr_ch_t){ .hz = hz[i], .last_us = -1 };
    return n;
}

/* ------------------------------------------------------------ console -- */

static bool parse_mhz(const char *text, double *mhz)
{
    char *end = NULL;
    const double v = strtod(text, &end);
    if (end == text || *end || !(v >= MHZ_LO && v <= MHZ_HI)) return false;
    *mhz = v;
    return true;
}

/* `exp pagers start 929.6125` saves and listens to one channel;
   `... MHz stream` selects native baud, `... MHz sign` hunts all rates
   from sign samples, `... MHz iq` checks all POCSAG rates from raw I/Q,
   and `... MHz packet` selects fixed packets. `... MHz probe BW dev detect` also pins the probe, the filter, the
   deviation and the LR2021's preamble detector in bits (0 off, 8/16/24/32;
   left out, detector_bits decides). A sixth
   argument, `batches` 1-3, asks a fixed POCSAG probe for that many batches
   in one capture (132 bytes for 2, 200 for 3, each later batch behind its
   own frame sync, which is checked); nothing is delivered until the whole
   capture has arrived. `exp pagers start uhf` or `onsite` picks the plan.
   No argument restores the saved start. A trailing stream/packet/sign/iq after
   a fixed probe selects that method; optional batches still select packet. */
static bool pagers_configure(int argc, char **argv, char *why, size_t n)
{
    load_settings();
    double mhz;
    s_once_hz = s_once_bw = s_once_dev = s_once_batches = 0;
    s_once_detect = s_once_probe = -1;
    s_once_method = -1;
    if (argc > 2) {
        const char *method = argv[argc - 1];
        if (!strcmp(method, "stream") || !strcmp(method, "packet") || !strcmp(method, "sign") || !strcmp(method, "iq")) {
            s_once_method = !strcmp(method, "stream") ? 0 : !strcmp(method, "packet") ? 1 : !strcmp(method, "iq") ? 3 : 2;
            argc--;
        }
    }
    /* `gain G B`: chip gain step 0-13 (0 = AGC) and receive boost 0-7 for the
       next sessions; not saved. */
    if (argc == 3 && !strcmp(argv[0], "gain")) {
        const int g = atoi(argv[1]), b = atoi(argv[2]);
        if (g < 0 || g > 13 || b < 0 || b > 7) { snprintf(why, n, "gain 0-13 boost 0-7"); return false; }
        s_gain_step = (uint8_t)g;
        s_boost_step = (uint8_t)(b ? b + 1 : 0);
        return true;
    }
    if (argc == 1 && (!strcmp(argv[0], "uhf") || !strcmp(argv[0], "onsite"))) {
        s_set_plan = !strcmp(argv[0], "uhf") ? PGR_PLAN_UHF : PGR_PLAN_ONSITE;
        if (save_settings()) return true;
        LS_SNPUTS(t_exp_pagers_start_settings_could_not, why, n, "Start settings could not be saved"); return false;
    }
    if (argc < 1 || argc > 6 || !parse_mhz(argv[0], &mhz)) {
        LS_SNPRINTF(t_exp_pagers_0f_0f_mhz_iq, why, n, "%.0f-%.0f MHz [iq|stream|sign|packet|probe [BW [dev [detect 0|8|16|24|32 [batches 1-3]]]]] | uhf | onsite",
                 MHZ_LO, MHZ_HI);
        return false;
    }
    if (argc == 2 && (!strcmp(argv[1], "stream") || !strcmp(argv[1], "sign") || !strcmp(argv[1], "packet") || !strcmp(argv[1], "iq"))) {
        s_once_method = !strcmp(argv[1], "stream") ? 0 : !strcmp(argv[1], "sign") ? 2 : !strcmp(argv[1], "iq") ? 3 : 1;
        s_once_hz = (uint32_t)(mhz * 1e6 + 0.5);
        return true;
    }
    /* Fixed probes use the saved method; a batches argument selects packet. */
    if (argc == 6) s_once_method = 1; /* legacy multi-batch packet capture */
    int probe = -1;
    uint32_t bw = FILTER_HZ, dev = 0;
    if (argc >= 2) {
        for (int i = 0; i < PGR_N_PROBES; i++)
            if (!strcmp(argv[1], pgr_probe(i)->tag)) probe = i;
        if (probe < 0) { LS_SNPUTS(t_exp_pagers_method_iq_stream_sign, why, n, "method: iq, stream, sign, packet; probe: 512N/I, 1200N/I, 2400N/I, FLEXN/I"); return false; }
        dev = pgr_probe(probe)->deviation_hz;
    }
    for (int i = 2; i < argc && i < 4; i++) {
        char *end;
        const unsigned long v = strtoul(argv[i], &end, 10);
        if (end == argv[i] || *end || v < 600 || v > 200000) {
            LS_SNPUTS(t_exp_pagers_bw_deviation_must_be, why, n, "BW/deviation must be 600-200000 Hz"); return false;
        }
        if (i == 2) bw = (uint32_t)v; else dev = (uint32_t)v;
    }
    if (probe >= 0 && bw < pgr_probe(probe)->baud + 2 * dev) {
        LS_SNPUTS(t_exp_pagers_filter_must_contain_bitrate, why, n, "filter must contain bitrate + 2*deviation"); return false;
    }
    int detect = -1;
    if (argc >= 5) {
        char *end;
        const unsigned long v = strtoul(argv[4], &end, 10);
        if (end == argv[4] || *end || v > 32 || v % 8) {
            LS_SNPUTS(t_exp_pagers_detect_bits_0_off, why, n, "detect bits: 0 (off), 8, 16, 24 or 32"); return false;
        }
        detect = (int)v;
    }
    uint8_t batches = 1;
    if (argc == 6) {
        char *end;
        const unsigned long v = strtoul(argv[5], &end, 10);
        if (end == argv[5] || *end || v < 1 || v > BURST_MAX) {
            LS_SNPUTS(t_exp_pagers_batches_1_default_2, why, n, "batches: 1 (default), 2 or 3"); return false;
        }
        if (v > 1 && pgr_probe_is_flex(probe)) {
            LS_SNPUTS(t_exp_pagers_batches_2_3_need, why, n, "batches 2-3 need a fixed POCSAG probe, not FLEX"); return false;
        }
        batches = (uint8_t)v;
    }
    s_once_probe = probe;
    s_once_batches = batches;
    s_once_bw = bw;
    s_once_dev = dev;
    s_once_detect = detect;
    s_once_hz = (uint32_t)(mhz * 1e6 + 0.5);
    return true;
}

/* ------------------------------------------------------------ OPTIONS -- */

static void restart(void) { s_save_failed = !save_settings(); if (s_save_failed) return; if (ls_exp_running() == &exp_pagers) ls_exp_start(&exp_pagers); }

static int s_scan_plan = PGR_PLAN_UHF;     /* what exp_pgr_only(0) goes back to */
void exp_pgr_only(uint32_t hz)
{
    load_settings();
    if (s_set_plan != PGR_PLAN_N) s_scan_plan = s_set_plan;
    if (hz) { s_set_hz = hz; s_set_plan = PGR_PLAN_N; s_set_probe = -1; }
    else s_set_plan = s_scan_plan;
    restart();
}

static const char *const PLAN_NAMES[] = { "UHF PAGING", "ON-SITE", "ONE FREQ" };
static int o_plan(const ls_opt_t *o) { (void)o; load_settings(); return s_set_plan; }
static void o_set_plan(const ls_opt_t *o, int v) { (void)o; load_settings(); s_set_plan = v < 0 || v > PGR_PLAN_N ? 0 : v; restart(); }

static double o_freq(const ls_opt_t *o) { (void)o; load_settings(); return s_set_hz / 1e6; }
static void o_set_freq(const ls_opt_t *o, double v)
{
    (void)o; load_settings();
    s_set_hz = (uint32_t)(v * 1e6 + 0.5);
    s_set_plan = PGR_PLAN_N;
    restart();
}
static void o_show_freq(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%.4f MHz", s_set_hz / 1e6); }

static double o_dwell(const ls_opt_t *o) { (void)o; load_settings(); return s_set_dwell; }
static void o_set_dwell(const ls_opt_t *o, double v) { (void)o; load_settings(); s_set_dwell = (int)(v + 0.5); restart(); }
static void o_show_dwell(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%d s", s_set_dwell); }

/* A known channel is heard on its own probe far more often than by
   stepping through all eight, each listening a twelfth of the time. In the
   order of the probe table. */
static const char *const PROBE_NAMES[PGR_N_PROBES + 1] = {
    "AUTO", "1200N", "1200I", "512N", "512I", "2400N", "2400I", "FLEXN", "FLEXI" };
static int o_probe(const ls_opt_t *o) { (void)o; load_settings(); return s_set_probe + 1; }
static void o_set_probe(const ls_opt_t *o, int v)
{
    (void)o; load_settings();
    s_set_probe = v <= 0 || v > PGR_N_PROBES ? -1 : v - 1;
    restart();
}

static const char *const TEXT_NAMES[] = { "OFF", "SHOWN" };
static int o_text(const ls_opt_t *o) { (void)o; return s_set_text ? 1 : 0; }
static void o_set_text(const ls_opt_t *o, int v) { (void)o; s_set_text = v != 0; restart(); }

static const char *const METHOD_NAMES[] = { "NATIVE STREAM", "PACKET", "SIGN STREAM", "RAW IQ" };
static int o_method(const ls_opt_t *o) { (void)o; load_settings(); return s_set_method; }
static void o_set_method(const ls_opt_t *o, int v) { (void)o; load_settings(); s_set_method = v >= 0 && v <= 3 ? v : 0; restart(); }

static const ls_opt_t OPTS[] = {
    { .label = "CHANNELS", .kind = LS_OPT_CYCLE, .names = PLAN_NAMES, .n = 3, .get = o_plan, .set = o_set_plan },
    { .label = "FREQUENCY", .kind = LS_OPT_NUMBER, .num = o_freq, .set_num = o_set_freq,
      .lo = MHZ_LO, .hi = MHZ_HI, .unit = "MHz, one channel", .show = o_show_freq },
    { .label = "DWELL", .kind = LS_OPT_NUMBER, .num = o_dwell, .set_num = o_set_dwell,
      .lo = 2, .hi = 60, .unit = "seconds on a live channel", .show = o_show_dwell },
    { .label = "SHOW TEXT", .kind = LS_OPT_TOGGLE, .names = TEXT_NAMES, .get = o_text, .set = o_set_text },
    { .label = "PROBE", .kind = LS_OPT_CYCLE, .names = PROBE_NAMES, .n = PGR_N_PROBES + 1,
      .get = o_probe, .set = o_set_probe },
    { .label = "RECEIVE", .kind = LS_OPT_CYCLE, .names = METHOD_NAMES, .n = 4,
      .get = o_method, .set = o_set_method },
};

const ls_experiment_t exp_pagers = {
    .id = "pagers",
    .name = "PAGER RECON",
    .sub = "POCSAG channels, VHF and UHF",
    .maturity = LS_EXP_TRYING,
    .needs = "a paging transmitter in range",
    .start = pagers_start,
    .stop = pagers_stop,
    .poll = pagers_poll,
    .lines = pagers_lines,
    .configure = pagers_configure,
    .opts = OPTS,
    .n_opts = (int)(sizeof(OPTS) / sizeof(OPTS[0])),
};
