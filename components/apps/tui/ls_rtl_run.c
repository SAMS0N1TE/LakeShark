/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_rtl_run.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ls_rtl_wf.h"
#include "ls_wf_source.h"

#if defined(ESP_PLATFORM) || defined(LS_RTL_RUN_TEST)
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "radio_endpoint.h"
#include "rtlsdr_dev.h"
#include "rx_gain.h"

_Static_assert(LS_RTL_COLS >= LS_WF_BINS_MAX, "a column for every point the picture takes");

#define ROWS     4                       /* a slow frame loses none */
#define BLOCK    16384                   /* one USB transfer, 3.2 ms at the full rate */
#define SETTLE   BLOCK                   /* the transfer that was filling while the tuner moved */
#define LIVE_US  50000                   /* a live row */
#define LOOKS(rate) ((rate) > 2000000 ? 1 : 2)   /* transforms of a live block: a third of core 0 at most */
#define STALE    17                      /* blocks: what the USB ring holds, and the one on its way */
#define LOSS_US  2000000                 /* the share of lost samples is taken over this long */
#define PART_US  100000                  /* a long row is shown as it grows */
#define UNREAD_US 1000000

typedef struct { float db[LS_RTL_COLS]; ls_rtl_plan_t p; uint32_t us; } made_t;
typedef struct {
    ls_rtl_wf_t w;                       /* the worker's alone */
    uint8_t iq[BLOCK];
    float db[LS_RTL_COLS];
    ls_radio_session_t *radio;
    ls_rtl_plan_t plan;
    ls_rtl_agc_t agc;
    unsigned at;                         /* the order the worker is on */
    uint32_t rate;                       /* the dongle's now, 0 while it is not running */
    int gain, asked;                     /* its gain, tenths, and what was asked for: it has steps */
    uint64_t lost_seen, lost;            /* USB bytes that never came, by the transport's count */
    bool lost_known;
    uint32_t span_got, span_lost;        /* bytes since span_at */
    int64_t span_at;
    int lost_pct;
    uint32_t hop_us, rows;
    /* From here on under the lock. */
    unsigned order;
    ls_rtl_plan_t ask;
    int ask_gain;
    int64_t read;                        /* when the UI last looked for a row */
    made_t row[ROWS], part;
    unsigned head, count;
    bool part_new;
    const char *why;
    char note[48];
    SemaphoreHandle_t lock;
    TaskHandle_t task;
    atomic_bool quit, parked;
} run_t;
static run_t *R;
static uint32_t s_ask[4];                /* what the running order was made of */

static void take(run_t *r) { xSemaphoreTake(r->lock, portMAX_DELAY); }
static void give(run_t *r) { xSemaphoreGive(r->lock); }
static void say(run_t *r, const char *why) { take(r); r->why = why; give(r); }

/* Another order, or nobody there to look at this one. */
static bool unread(const run_t *r) { return esp_timer_get_time() - r->read > UNREAD_US; }
static bool changed(run_t *r)
{
    take(r);
    const bool yes = r->at != r->order || unread(r);
    give(r);
    return yes || atomic_load(&r->quit);
}

static void let_go(run_t *r)
{
    if (r->radio) ls_radio_release(r->radio);
    r->radio = NULL;
    r->rate = 0;
}

/* The dongle, when who had it has let go. */
static bool hold(run_t *r)
{
    if (r->radio) return true;
    const ls_radio_requirements_t need = {
        .required_caps = LS_RADIO_RX_IQ_U8, .min_hz = 24000000, .max_hz = 1766000000,
        .sample_rate_hz = r->plan.rate, .iq_format = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .preferred_endpoint_id = LS_RADIO_ENDPOINT_RTL_USB,
    };
    const ls_radio_err_t e = ls_radio_acquire("falls", &need, &r->radio);
    if (e == LS_RADIO_OK) { say(r, "RTL-SDR starting"); return true; }
    r->radio = NULL;
    say(r, e == LS_RADIO_ERR_BUSY ? "RTL-SDR is changing over" : "Waiting for the RTL-SDR on USB");
    return false;
}

static int wanted_gain(run_t *r)
{
    take(r);
    const int g = r->ask_gain;
    give(r);
    return g ? g : ls_rtl_agc_tenths(&r->agc);
}
static void set_gain(run_t *r, int tenths)
{
    int got = tenths;
    r->asked = tenths;
    if (ls_radio_iq_set_gain(r->radio, LS_RADIO_GAIN_MANUAL, tenths, &got) == LS_RADIO_OK) r->gain = got;
}
/* The GAIN keys say who chose it. The tuner itself is always told a step. */
static void say_auto(run_t *r)
{
    take(r);
    const bool on = !r->ask_gain;
    give(r);
    rx_meter_t *m = rx_rtl_meter();
    if (m && m->automatic != on) m->automatic = on;
}

/* The rate and the first tune of the plan. */
static bool run_rate(run_t *r)
{
    const uint32_t hz = ls_rtl_tune(&r->plan, 0);
    if (r->rate == r->plan.rate) {
        uint64_t at;
        return ls_radio_iq_retune(r->radio, hz, false, &at) == LS_RADIO_OK;
    }
    if (r->rate) (void)ls_radio_iq_stop(r->radio);
    r->rate = 0;
    const ls_radio_iq_config_t cfg = {
        .center_hz = hz, .sample_rate_hz = r->plan.rate,
        .gain_mode = LS_RADIO_GAIN_MANUAL, .gain_tenths_db = r->asked = wanted_gain(r),
    };
    ls_radio_iq_config_t got;
    if (ls_radio_iq_configure(r->radio, &cfg, &got) != LS_RADIO_OK) return false;
    r->gain = got.gain_tenths_db;
    if (ls_radio_iq_start(r->radio) != LS_RADIO_OK) return false;
    rtl_adapter_hop_mode(true);
    r->rate = r->plan.rate;
    r->lost_known = false;
    r->span_at = 0;
    r->lost_pct = 0;
    return true;
}

/* The share of samples that never came: a stray block is under one percent. */
static void loss(run_t *r)
{
    const int64_t now = esp_timer_get_time();
    if (r->span_at && now - r->span_at < LOSS_US) return;
    const uint64_t all = (uint64_t)r->span_got + r->span_lost;
    r->lost_pct = r->span_at && all ? (int)((r->span_lost * 100ull + all / 2) / all) : 0;
    r->span_at = now;
    r->span_got = r->span_lost = 0;
}

/* n bytes that follow on each other. 0 done, 1 another order, -1 no stream. */
static int fill(run_t *r, int n)
{
    int have = 0, empty = 0;
    while (have < n) {
        if (changed(r)) return 1;
        size_t got = 0;
        ls_radio_iq_read_receipt_t seen;
        const ls_radio_err_t e = ls_radio_iq_read_observed(r->radio, r->iq + have, (size_t)(n - have), 20, &got, &seen);
        if (e == LS_RADIO_ERR_TIMEOUT) { if (++empty > 25) return -1; continue; }
        if (e != LS_RADIO_OK) return -1;
        have += (int)got;
        r->span_got += (uint32_t)got;
        /* A sweep drops what came between two tunes itself. */
        const uint64_t lost = seen.transport.ring_rejected_bytes + seen.transport.transfer_error_events * BLOCK;
        if (r->lost_known && lost > r->lost_seen && r->plan.steps == 1) {
            r->lost += lost - r->lost_seen;
            r->span_lost += (uint32_t)(lost - r->lost_seen);
            ls_rtl_broken(&r->w);
        }
        r->lost_seen = lost;
        r->lost_known = true;
    }
    return 0;
}

/* A row for the picture; false while the last ones still wait. */
static bool room(run_t *r)
{
    take(r);
    const bool yes = r->count < ROWS;
    give(r);
    return yes;
}
static void publish(run_t *r, uint32_t us, bool done)
{
    const int mid = r->plan.cols / 2;
    float level = r->db[mid];
    for (int c = mid - 1; c <= mid + 1; c += 2) if (r->db[c] > level) level = r->db[c];
    take(r);
    r->rows += done;
    if (r->at == r->order && (!done || r->count < ROWS)) {
        made_t *m = done ? &r->row[(r->head + r->count++) % ROWS] : &r->part;
        memcpy(m->db, r->db, sizeof(m->db));
        m->p = r->plan;
        m->us = us;
        r->part_new = !done;
        r->why = NULL;
        /* Live: how strong it is on the frequency FREQ shows. */
        if (r->plan.steps > 1) snprintf(r->note, sizeof(r->note), "%.2f MS/s, %d tunes", r->plan.rate / 1e6, r->plan.steps);
        else if (r->lost_pct) snprintf(r->note, sizeof(r->note), "%d dBFS  lost %d%%", (int)level, r->lost_pct);
        else snprintf(r->note, sizeof(r->note), "%d dBFS", (int)level);
    }
    give(r);
}
/* True when the gain is another one from here on. */
static bool agc(run_t *r, int peak, int clip)
{
    (void)ls_rtl_agc_row(&r->agc, peak, clip);
    const int now = wanted_gain(r);
    const bool other = now != r->asked;
    if (other) set_gain(r, now);
    say_auto(r);
    return other;
}

/* One pass. */
static int sweep(run_t *r)
{
    const int64_t start = esp_timer_get_time();
    int64_t shown = start;
    int peak = 0, clip = 0, bad = 0;
    for (int k = 0; k < r->plan.steps; k++) {
        uint64_t at;
        const int64_t t = esp_timer_get_time();
        if (ls_radio_iq_retune(r->radio, ls_rtl_tune(&r->plan, k), false, &at) != LS_RADIO_OK) {
            if (++bad > 8) return -1;
            continue;                    /* its columns stay as they were */
        }
        r->hop_us += ((int32_t)(esp_timer_get_time() - t) - (int32_t)r->hop_us) / 16;
        bad = 0;
        int e = fill(r, SETTLE);
        if (!e) e = fill(r, BLOCK);
        if (e) return e;
        int c;
        const int p = ls_rtl_peak(r->iq, BLOCK / 2, &c);
        if (p > peak) peak = p;
        if (c > clip) clip = c;
        ls_rtl_feed(&r->w, r->iq, BLOCK / 2, BLOCK / 2 / r->plan.n);
        (void)ls_rtl_step(&r->w, k, (float)r->gain / 10.0f, r->db);
        const int64_t now = esp_timer_get_time();
        if (now - shown > PART_US && k + 1 < r->plan.steps) { shown = now; publish(r, (uint32_t)(now - start), false); }
        if (k % 8 == 7) vTaskDelay(1);
    }
    while (!room(r)) { if (changed(r)) return 1; vTaskDelay(1); }
    publish(r, (uint32_t)(esp_timer_get_time() - start), true);
    (void)agc(r, peak, clip);
    return 0;
}

/* One live row. */
static int live(run_t *r)
{
    const int64_t start = esp_timer_get_time();
    int peak = 0, clip = 0;
    for (int blocks = 0;; blocks++) {
        const int e = fill(r, BLOCK);
        if (e) return e;
        if (blocks % 4 == 0) {
            int c;
            const int p = ls_rtl_peak(r->iq, BLOCK / 2, &c);
            if (p > peak) peak = p;
            if (c > clip) clip = c;
        }
        ls_rtl_feed(&r->w, r->iq, BLOCK / 2, LOOKS(r->plan.rate));
        if (blocks % 16 == 15) vTaskDelay(1);
        const uint32_t us = (uint32_t)(esp_timer_get_time() - start);
        if (us < LIVE_US || !r->w.looks || !room(r)) continue;
        loss(r);
        if (ls_rtl_live_row(&r->w, (float)r->gain / 10.0f, r->db)) publish(r, us, true);
        if (!agc(r, peak, clip)) return 0;
        /* A change takes longer than the ring holds, and what is in it came
           with the old gain. */
        r->lost_known = false;
        for (int i = 0; i < STALE; i++) { const int e2 = fill(r, BLOCK); if (e2) return e2; }
        ls_rtl_broken(&r->w);
        r->span_at = 0;
        return 0;
    }
}

static void worker(void *arg)
{
    run_t *r = arg;
    ls_rtl_agc_reset(&r->agc);
    while (!atomic_load(&r->quit)) {
        take(r);
        const bool fresh = r->at != r->order;
        r->at = r->order;
        r->plan = r->ask;
        const bool rest = unread(r);
        give(r);
        /* Nobody looks: somebody else may have the dongle. */
        if (rest) { let_go(r); vTaskDelay(pdMS_TO_TICKS(50)); continue; }
        if (!hold(r)) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }
        int e = 0;
        if (fresh || r->rate != r->plan.rate) {
            for (int i = 0; i < LS_RTL_COLS; i++) r->db[i] = LS_RTL_EMPTY;
            ls_rtl_begin(&r->w, &r->plan);
            if (!run_rate(r)) e = -1;
            else if (r->plan.steps == 1) e = fill(r, SETTLE);
        }
        if (!e) e = r->plan.steps > 1 ? sweep(r) : live(r);
        if (e < 0) {
            say(r, "The RTL-SDR does not answer");
            let_go(r);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
    let_go(r);
    atomic_store(&r->parked, true);
    for (;;) vTaskSuspend(NULL);         /* deleted from outside: this code may be unloaded after that */
}

void ls_rtl_run_end(void)
{
    run_t *r = R;
    if (!r) return;
    atomic_store(&r->quit, true);
    while (!atomic_load(&r->parked) || eTaskGetState(r->task) != eSuspended) vTaskDelay(1);
    vTaskDeleteWithCaps(r->task);
    vSemaphoreDelete(r->lock);
    heap_caps_free(r);
    R = NULL;
}

static bool want(uint32_t lo, uint32_t hi, int cols, int gain)
{
    run_t *r = R;
    if (r && atomic_load(&r->quit)) {
        if (!atomic_load(&r->parked) || eTaskGetState(r->task) != eSuspended) return true;   /* it is on its way out */
        ls_rtl_run_end();
        r = NULL;
    }
    const uint32_t ask[4] = { lo, hi, (uint32_t)cols, 1 };
    const bool same = r && !memcmp(ask, s_ask, sizeof(ask));
    ls_rtl_plan_t p;
    if (!same && !ls_rtl_plan(&p, lo, hi, cols)) return false;
    if (!r) {
        r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!r) return false;
        if (!(r->lock = xSemaphoreCreateMutex())) { heap_caps_free(r); return false; }
        r->why = "RTL-SDR starting";
    }
    take(r);
    r->ask_gain = gain;
    r->read = esp_timer_get_time();
    if (!same) {
        r->ask = p;
        r->order++;
        r->head = r->count = 0;
        r->part_new = false;
        memcpy(s_ask, ask, sizeof(ask));
    }
    give(r);
    if (R) return true;
    /* Core 0, low: the screen has core 1. No flash or NVS is written on it. */
    if (xTaskCreatePinnedToCoreWithCaps(worker, "rtl_rows", 6144, r, 2, &r->task, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        vSemaphoreDelete(r->lock);
        heap_caps_free(r);
        return false;
    }
    R = r;
    return true;
}

static int row(ls_wf_rtl_row_t *out)
{
    run_t *r = R;
    static char note[48];                /* the UI's copy */
    if (!r) return -1;
    int got = 0;
    take(r);
    const made_t *m = NULL;
    if (r->count) { m = &r->row[r->head]; r->head = (r->head + 1) % ROWS; r->count--; out->done = true; }
    else if (r->part_new) { m = &r->part; r->part_new = false; out->done = false; }
    if (m) {
        memcpy(out->db, m->db, sizeof(out->db));
        out->n = m->p.cols; out->lo = m->p.lo; out->hi = m->p.hi; out->row_us = m->us;
        out->points = m->p.steps > 1 ? (uint32_t)(m->p.cols * m->p.per)
                                     : (uint32_t)((uint64_t)(m->p.hi - m->p.lo) * (unsigned)(m->p.n * m->p.r) / m->p.rate);
        memcpy(note, r->note, sizeof(note));
        out->note = note;
        got = 1;
    } else if (r->why) { out->note = r->why; got = -1; }
    give(r);
    return got;
}

static void stop(void) { if (R) atomic_store(&R->quit, true); }

static int status(char *buf, int n)
{
    const run_t *r = R;
    if (!r) return snprintf(buf, n, "RTL off\n");
    return snprintf(buf, n, "RTL rate=%lu n=%d tunes=%d hop_us=%lu gain=%d rows=%lu lost=%llu\n", (unsigned long)r->rate, r->plan.n, r->plan.steps,
                    (unsigned long)r->hop_us, r->gain, (unsigned long)r->rows, (unsigned long long)r->lost);
}

void ls_rtl_source_register(bool on)
{
    static const ls_wf_rtl_ops_t OPS = { want, row, stop, status };
    ls_wf_source_rtl_register(on ? &OPS : NULL);
}
#else
/* The simulator has no dongle: FM's own picture stands in for it. */
void ls_rtl_source_register(bool on) { (void)on; }
void ls_rtl_run_end(void) { }
#endif
