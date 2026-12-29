/* SPDX-License-Identifier: GPL-3.0-or-later
   See c6_sdr.h. Three kinds of callers: the link's receive task (ls_c6_sdr_rx,
   which only copies and wakes), the reader inside iq_read_look, and one
   control call at a time (s_ctl). s_lock guards what they share and is never
   held across a send or a wait. */
#include "c6_sdr.h"
#include <stdio.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ls_cold.h"

#define SLOTS        3u
#define KEEP_MS      500u        /* a word to the coprocessor at least this often: its lease is 2 s */
#define SILENT_MS    100u
#define QUIET_MS     1000u       /* nothing heard for this long: ask */
#define ASKS         3u          /* unanswered: it is gone */
#define TRIES        3u
#define LEFT_MS      5000u       /* nobody read for this long: the listeners get the radio back */
#define CONSENT_US   30000000ull
#define JITTER_US    500u
#define PROBE_MAX_MS 64000u

enum { SLOT_FREE = 0, SLOT_FILLING, SLOT_READY, SLOT_READING };
typedef struct {
    uint8_t *data;               /* PSRAM, as sent */
    uint8_t state;
    uint32_t have;               /* bit per piece */
    ls_c6sdr_look_t look;
    uint32_t lost;
    uint64_t first_us, arrival_us;
    uint32_t pos;                /* pairs already read */
} slot_t;

typedef struct {
    const ls_c6_sdr_board_t *b;
    ls_c6_sdr_status_t st;
    ls_c6sdr_hello_t hello;
    /* the run */
    ls_c6sdr_run_t plan;
    int want_gain;               /* before the band's own rule */
    bool streaming, ended, gone, cancel, paused, run_ok, consent;
    uint32_t next, granted;      /* first look not seen yet; what the coprocessor may send */
    uint32_t done;               /* looks that arrived whole */
    uint32_t limit;              /* zero for continuous requests */
    uint32_t fails, asks;
    uint64_t heard_us, said_us, asked_us, consent_us, read_us, paused_us;
    slot_t slot[SLOTS];
    /* a control call and its answer */
    uint8_t want_op;
    uint32_t want_seq, seq, run_no;
    bool answered;
    uint8_t answer_major;
    size_t answer_len;
    uint8_t answer[sizeof(ls_c6sdr_hello_t)];
    /* asking who is there */
    uint32_t probe_ms;
    uint64_t probe_at_us;
} drv_t;
static EXT_RAM_BSS_ATTR drv_t D;
static SemaphoreHandle_t s_lock, s_ctl;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }
static uint64_t now(void) { return D.b->now_us(D.b->ctx); }
static void why(const char *text) { snprintf(D.st.why, sizeof(D.st.why), "%s", text); }

static bool say(uint8_t op, uint32_t seq, const void *body, size_t n)
{
    uint8_t m[sizeof(ls_c6sdr_hdr_t) + sizeof(ls_c6sdr_tx_t)];
    if (n > sizeof(m)-sizeof(ls_c6sdr_hdr_t)) return false;
    const ls_c6sdr_hdr_t h = {.major = LS_C6SDR_MAJOR, .op = op, .bytes = (uint16_t)n, .seq = seq};
    memcpy(m, &h, sizeof(h));
    if (n) memcpy(m + sizeof(h), body, n);
    return D.b->send(D.b->ctx, m, sizeof(h) + n);
}

/* s_ctl held. One question, repeated when it or its answer gets lost. */
LS_COLD static bool ask(uint8_t op, const void *body, size_t n, uint32_t each_ms, void *out, size_t want)
{
    lock();
    const uint32_t seq = D.want_seq = ++D.seq;
    D.want_op = op | LS_C6SDR_REPLY;
    D.answered = false;
    unlock();
    bool got = false;
    for (unsigned t = 0; t < TRIES && !got; t++) {
        say(op, seq, body, n);
        const uint64_t until = now() + each_ms * 1000ull;
        for (uint64_t at = now(); at < until && !got; at = now()) {
            D.b->wait(D.b->ctx, 1, (uint32_t)((until - at + 999) / 1000));
            lock();
            got = D.answered;
            unlock();
        }
    }
    lock();
    D.want_op = 0;
    got = got && D.answer_len >= want;
    if (got && out) memcpy(out, D.answer, want);
    unlock();
    return got;
}

/* ---- what arrives ------------------------------------------------------- */

static slot_t *slot_in(uint8_t state)
{
    for (unsigned i = 0; i < SLOTS; i++) if (D.slot[i].state == state) return &D.slot[i];
    return NULL;
}
static void rx_look(const uint8_t *body, size_t len)
{
    ls_c6sdr_look_t l;
    if (len < sizeof(l) || !D.streaming) return;
    memcpy(&l, body, sizeof(l));
    if (l.run != D.plan.run || l.boot != D.hello.boot) return;       /* of an older run */
    const uint32_t sum = l.sum;
    l.sum = 0;
    const size_t total = ls_c6sdr_look_bytes(D.plan.format, D.plan.pairs);
    if (l.bytes != len - sizeof(l) || l.pairs != D.plan.pairs || l.format != D.plan.format || l.rate_khz != D.plan.rate_khz ||
        l.step != l.look % D.plan.steps || l.center_khz != D.plan.start_khz + D.plan.step_khz * l.step ||
        !l.pieces || l.pieces > 32 || l.piece >= l.pieces || (uint64_t)l.offset + l.bytes > total ||
        ls_c6sdr_sum(ls_c6sdr_sum(0, &l, sizeof(l)), body + sizeof(l), l.bytes) != sum) {
        D.st.bad_pieces++;
        return;
    }
    slot_t *s = slot_in(SLOT_FILLING);
    if (s && s->look.look != l.look) {
        if ((int32_t)(l.look - s->look.look) < 0) return;
        s->state = SLOT_FREE;                                        /* it lost a piece: all of it goes */
        s = NULL;
    }
    if (!s) {
        if ((int32_t)(l.look - D.next) < 0) return;                  /* a late piece of a dropped one */
        D.next = l.look + 1;
        s = slot_in(SLOT_FREE);
        if (!s) return;
        s->state = SLOT_FILLING;
        s->first_us = now();
        s->have = 0;
        s->pos = 0;
    }
    memcpy(s->data + l.offset, body + sizeof(l), l.bytes);
    s->look = l;                                                     /* the last piece carries the flags */
    s->have |= 1u << l.piece;
    if (s->have != (l.pieces == 32 ? UINT32_MAX : (1u << l.pieces) - 1)) return;
    s->state = SLOT_READY;
    s->arrival_us = now();
    D.st.transfer_us = (uint32_t)(s->arrival_us - s->first_us);
    s->lost = l.look + 1 - ++D.done;
    D.fails = 0;
    D.st.looks++;
    D.st.skipped = l.skipped;
}

void ls_c6_sdr_rx(const void *data, size_t len)
{
    ls_c6sdr_hdr_t h;
    if (!D.b || len < sizeof(h)) return;
    memcpy(&h, data, sizeof(h));
    if (h.bytes > len - sizeof(h)) return;
    const uint8_t *body = (const uint8_t *)data + sizeof(h);
    const bool hello = h.op == (LS_C6SDR_HELLO | LS_C6SDR_REPLY);
    if (h.major != LS_C6SDR_MAJOR && !hello) return;
    int wake = -1;
    lock();
    D.heard_us = now();
    D.asks = 0;
    if (h.op == LS_C6SDR_LOOK) {
        /* Count arrivals even while STOP drains the last queued packets.
           Only rx_look may admit samples to the current run. */
        D.st.pieces++;
        rx_look(body, h.bytes);
        wake = 0;
    } else if (h.op == LS_C6SDR_ENDED && h.bytes >= sizeof(ls_c6sdr_status_t)) {
        ls_c6sdr_status_t e;
        memcpy(&e, body, sizeof(e));
        if (D.streaming && e.run == D.plan.run && e.boot == D.hello.boot) {
            D.ended = true;
            why(e.status == LS_C6SDR_E_LEASE ? "nobody read for two seconds" :
                e.status == LS_C6SDR_E_RANGE && D.plan.timed ? "capture time out of range" :
                "the coprocessor's radio failed");
        }
        wake = 0;
    } else {
        if (hello && D.streaming && h.major == LS_C6SDR_MAJOR && h.bytes >= sizeof(ls_c6sdr_hello_t)) {
            ls_c6sdr_hello_t a;
            memcpy(&a, body, sizeof(a));
            if (a.boot != D.hello.boot) { D.gone = true; why("the coprocessor restarted"); }
            else if (!a.running || a.run != D.plan.run) D.ended = D.run_ok;
            else if ((int32_t)(a.next_look - D.next) > 0) D.next = a.next_look;     /* the last ones never came */
            wake = 0;
        }
        if (D.want_op == h.op && D.want_seq == h.seq) {
            D.answer_len = h.bytes < sizeof(D.answer) ? h.bytes : sizeof(D.answer);
            memcpy(D.answer, body, D.answer_len);
            D.answer_major = h.major;
            D.answered = true;
            wake = 1;
        }
    }
    unlock();
    if (wake >= 0) D.b->wake(D.b->ctx, wake);
}

/* ---- a run --------------------------------------------------------------- */

static void resume_services(void)
{
    lock();
    const bool was = D.paused;
    D.paused = false;
    unlock();
    if (was) D.b->resume(D.b->ctx);
}
LS_COLD static void slots_free(void)
{
    for (unsigned i = 0; i < SLOTS; i++) {
        heap_caps_free(D.slot[i].data);
        D.slot[i] = (slot_t){0};
    }
}
LS_COLD static bool slots_make(void)
{
    for (unsigned i = 0; i < SLOTS; i++) {
        D.slot[i] = (slot_t){.data = heap_caps_malloc(ls_c6sdr_look_bytes(D.plan.format, D.plan.pairs), MALLOC_CAP_SPIRAM)};
        if (!D.slot[i].data) { slots_free(); return false; }
    }
    return true;
}
LS_COLD static ls_radio_err_t from_status(int32_t e)
{
    switch (e) {
    case LS_C6SDR_OK: return LS_RADIO_OK;
    case LS_C6SDR_E_UNSUPPORTED: case LS_C6SDR_E_RANGE: return LS_RADIO_ERR_UNSUPPORTED;
    case LS_C6SDR_E_MEMORY: return LS_RADIO_ERR_NO_MEMORY;
    case LS_C6SDR_E_BUSY: return LS_RADIO_ERR_BUSY;
    default: return LS_RADIO_ERR_IO;
    }
}
/* s_ctl held. Sends the plan under a new number; old looks no longer count. */
LS_COLD static ls_radio_err_t run(void)
{
    lock();
    if (!++D.run_no) ++D.run_no;
    D.plan.run = D.run_no;
    D.plan.until = D.granted = D.limit && D.limit < SLOTS ? D.limit : SLOTS;
    D.next = D.done = 0;
    D.ended = D.run_ok = false;
    D.st.why[0] = 0;
    D.heard_us = D.said_us = now();
    D.asks = 0;
    for (unsigned i = 0; i < SLOTS; i++) D.slot[i].state = SLOT_FREE;
    const ls_c6sdr_run_t p = D.plan;
    unlock();
    ls_c6sdr_status_t r;
    if (!ask(LS_C6SDR_RUN, &p, sizeof(p), 300, &r, sizeof(r))) { why("the coprocessor does not answer"); return LS_RADIO_ERR_TIMEOUT; }
    if (r.status == LS_C6SDR_E_MEMORY) why("no memory on the coprocessor right now");
    else if (r.status != LS_C6SDR_OK) why("the coprocessor refused");
    lock();
    D.run_ok = r.status == LS_C6SDR_OK;
    unlock();
    return from_status(r.status);
}
/* s_ctl held. */
LS_COLD static bool halt(void)
{
    lock();
    D.streaming = false;
    slots_free();
    unlock();
    ls_c6sdr_status_t r;
    /* Without an answer its two second lease gives the radio back. */
    const bool ok = ask(LS_C6SDR_STOP, NULL, 0, 200, &r, sizeof(r));
    if (!ok) { lock(); D.gone = true; unlock(); why("the coprocessor does not answer"); }
    resume_services();
    return ok;
}

/* The reader and the service tick both come by here while a run is on. */
static void watch(void)
{
    const uint64_t t = now();
    bool hello = false, over = false;
    lock();
    if (D.streaming && !D.gone) {
        if (t - D.heard_us >= QUIET_MS * 1000ull && t - D.asked_us >= QUIET_MS * 1000ull) {
            if (D.asks >= ASKS) { D.gone = true; why("the coprocessor does not answer"); }
            else { D.asks++; D.asked_us = t; hello = true; }
        }
    }
    if (D.gone && D.streaming) { D.streaming = false; slots_free(); over = true; }
    unlock();
    if (hello) say(LS_C6SDR_HELLO, 0, NULL, 0);
    if (over) resume_services();
}
/* Reader only: this is the sign of life, so an app that stopped reading lets
   the coprocessor have its radio back. */
static void grant(void)
{
    ls_c6sdr_credit_t c = {0};
    const uint64_t t = now();
    lock();
    if (D.streaming && D.run_ok && !D.ended) {
        uint32_t room = 0;
        for (unsigned i = 0; i < SLOTS; i++) room += D.slot[i].state == SLOT_FREE;
        uint32_t until = D.next + room;
        if (D.limit && until > D.limit) until = D.limit;
        /* No look for a while: the last word may have got lost. */
        const uint32_t each = t - D.heard_us >= SILENT_MS * 1000ull ? SILENT_MS : KEEP_MS;
        if ((int32_t)(until - D.granted) > 0 || t - D.said_us >= each * 1000ull) {
            if ((int32_t)(until - D.granted) > 0) D.granted = until;
            D.said_us = t;
            c = (ls_c6sdr_credit_t){.run = D.plan.run, .until = D.granted};
        }
    }
    unlock();
    if (c.run) say(LS_C6SDR_CREDIT, 0, &c, sizeof(c));
}

/* ---- the endpoint --------------------------------------------------------- */

LS_COLD static int step_for(ls_radio_gain_mode_t mode, int tenths)
{
    const int g = tenths < 0 ? 0 : tenths / 10;
    return mode == LS_RADIO_GAIN_AUTO ? LS_C6SDR_GAIN_AUTO : g > D.hello.max_gain ? D.hello.max_gain : g;
}
/* Lock held, frequencies in the plan. */
LS_COLD static int gain_plan(void)
{
    const uint64_t last = D.plan.start_khz + (uint64_t)D.plan.step_khz * (D.plan.steps - 1u);
    const int band = ls_c6sdr_band(&D.hello, D.plan.start_khz, last);
    const int g = D.want_gain >= 0 || band < 0 ? D.want_gain : ls_c6sdr_auto_gain(&D.hello, band, last);
    D.plan.gain = (int16_t)g;
    return g;
}
LS_COLD static ls_radio_err_t op_configure(void *ctx, const ls_radio_iq_config_t *q, ls_radio_iq_config_t *a)
{
    (void)ctx;
    const uint32_t rate = q->sample_rate_hz / 1000, khz = (uint32_t)(q->center_hz / 1000);
    if (q->sample_rate_hz % 1000 || !ls_c6sdr_has_rate(&D.hello, rate) || ls_c6sdr_band(&D.hello, khz, khz) < 0)
        return LS_RADIO_ERR_UNSUPPORTED;
    xSemaphoreTake(s_ctl, portMAX_DELAY);
    lock();
    D.want_gain = step_for(q->gain_mode, q->gain_tenths_db);
    D.limit = 0;
    D.plan = (ls_c6sdr_run_t){.start_khz = khz, .steps = 1, .pairs = D.hello.max_pairs & ~3u, .rate_khz = rate, .format = D.hello.formats & (1u << LS_C6SDR_IQ10) ? LS_C6SDR_IQ10 : LS_C6SDR_IQ8,
        .filter_khz = q->bandwidth_hz / 1000, .jitter_us = JITTER_US};
    const int gain = gain_plan();
    unlock();
    xSemaphoreGive(s_ctl);
    *a = *q;
    a->center_hz = (uint64_t)khz * 1000;
    a->bandwidth_hz = ls_c6sdr_filter(&D.hello, q->bandwidth_hz / 1000, rate) * 1000;
    a->gain_mode = gain < 0 ? LS_RADIO_GAIN_AUTO : LS_RADIO_GAIN_MANUAL;     /* what the band allows */
    a->gain_tenths_db = gain < 0 ? 0 : gain * 10;
    return LS_RADIO_OK;
}
LS_COLD ls_radio_err_t ls_c6_sdr_limit(unsigned pairs, unsigned looks)
{
    if (!D.b || !pairs || pairs % 4 || !looks) return LS_RADIO_ERR_INVALID;
    xSemaphoreTake(s_ctl, portMAX_DELAY);
    lock();
    ls_radio_err_t e = D.streaming ? LS_RADIO_ERR_BUSY :
        pairs > D.hello.max_pairs ? LS_RADIO_ERR_INVALID : LS_RADIO_OK;
    if (e == LS_RADIO_OK) {
        D.plan.pairs = pairs;
        D.limit = looks;
    }
    unlock();
    xSemaphoreGive(s_ctl);
    return e;
}
static bool allowed(void)
{
    char who[32] = "";
    const ls_c6_sdr_claim_t c = D.b->claim(D.b->ctx, who);
    lock();
    const bool yes = D.consent && now() - D.consent_us < CONSENT_US;
    D.consent = false;
    const bool refused = c == LS_C6_SDR_NO || (c == LS_C6_SDR_ASK && !yes);
    if (refused) snprintf(D.st.why, sizeof(D.st.why), "in use by %.31s", who);
    unlock();
    return !refused;
}
LS_COLD static ls_radio_err_t op_start(void *ctx)
{
    (void)ctx;
    if (!allowed()) return LS_RADIO_ERR_BUSY;
    xSemaphoreTake(s_ctl, portMAX_DELAY);
    ls_radio_err_t e = LS_RADIO_ERR_NO_MEMORY;
    lock();
    slots_free();
    const bool room = slots_make();
    D.cancel = D.gone = false;
    D.fails = 0;
    D.streaming = room;
    D.read_us = now();
    D.paused = room;
    D.paused_us = now();
    unlock();
    if (room) {
        if (!D.b->pause(D.b->ctx)) {
            lock();
            D.paused = D.streaming = false;
            slots_free();
            unlock();
            why("wireless busy");
            xSemaphoreGive(s_ctl);
            return LS_RADIO_ERR_BUSY;
        }
        e = run();
        if (e != LS_RADIO_OK) {
            char kept[sizeof(D.st.why)];
            memcpy(kept, D.st.why, sizeof(kept));
            halt();                      /* it may have started and only its answer got lost */
            why(kept);
        }
    } else why("no memory");
    xSemaphoreGive(s_ctl);
    return e;
}
LS_COLD static ls_radio_err_t op_stop(void *ctx)
{
    (void)ctx;
    xSemaphoreTake(s_ctl, portMAX_DELAY);
    lock();
    const bool on = D.streaming;
    unlock();
    if (on) halt();
    else resume_services();
    xSemaphoreGive(s_ctl);
    return LS_RADIO_OK;                  /* the run is over here in every case */
}
static void op_cancel(void *ctx)
{
    (void)ctx;
    lock();
    D.cancel = true;
    unlock();
    D.b->wake(D.b->ctx, 0);
}
LS_COLD static ls_radio_err_t replan(uint32_t start_khz, uint32_t step_khz, uint16_t steps)
{
    xSemaphoreTake(s_ctl, portMAX_DELAY);
    lock();
    D.plan.start_khz = start_khz;
    D.plan.step_khz = step_khz;
    D.plan.steps = steps;
    gain_plan();
    const bool on = D.streaming;
    unlock();
    const ls_radio_err_t e = on ? run() : LS_RADIO_OK;
    xSemaphoreGive(s_ctl);
    return e;
}
LS_COLD static ls_radio_err_t op_gain(void *ctx, ls_radio_gain_mode_t mode, int tenths, int *actual)
{
    (void)ctx;
    lock();
    D.want_gain = step_for(mode, tenths);
    unlock();
    const ls_radio_err_t e = replan(D.plan.start_khz, D.plan.step_khz, D.plan.steps);
    *actual = D.plan.gain < 0 ? 0 : D.plan.gain * 10;
    return e;
}
LS_COLD static ls_radio_err_t op_retune(void *ctx, uint64_t hz, bool fast, uint64_t *actual)
{
    (void)ctx; (void)fast;
    const uint32_t khz = (uint32_t)(hz / 1000);
    *actual = (uint64_t)khz * 1000;
    return replan(khz, 0, 1);
}
LS_COLD static ls_radio_err_t op_timing(void *ctx, bool timed, uint32_t first, uint32_t every, uint16_t jitter)
{
    (void)ctx;
    if (timed && !(D.hello.caps & LS_C6SDR_CAP_TIMED)) return LS_RADIO_ERR_UNSUPPORTED;
    if (every && (every < 2000 || every > 500000)) return LS_RADIO_ERR_INVALID;
    xSemaphoreTake(s_ctl, portMAX_DELAY);
    lock();
    D.plan.timed = timed;
    D.plan.first_us = first;
    D.plan.every_us = every;
    D.plan.jitter_us = jitter;
    bool on = D.streaming;
    unlock();
    ls_radio_err_t e = on ? run() : LS_RADIO_OK;
    xSemaphoreGive(s_ctl);
    return e;
}
LS_COLD static ls_radio_err_t op_sweep(void *ctx, uint64_t start_hz, uint32_t step_hz, uint16_t steps)
{
    (void)ctx;
    if (start_hz % 1000 || step_hz % 1000) return LS_RADIO_ERR_UNSUPPORTED;
    return replan((uint32_t)(start_hz / 1000), step_hz / 1000, steps);
}

/* Lock held: samples of the oldest whole look. */
static size_t take(int16_t *iq, size_t pairs, ls_radio_look_t *out)
{
    slot_t *s = slot_in(SLOT_READING);
    if (!s) {
        for (unsigned i = 0; i < SLOTS; i++) {
            slot_t *const k = &D.slot[i];
            if (k->state == SLOT_READY && (!s || (int32_t)(k->look.look - s->look.look) < 0)) s = k;
        }
        if (!s) return 0;
        s->state = SLOT_READING;
    }
    const ls_c6sdr_look_t *l = &s->look;
    size_t n = l->pairs - s->pos;
    if (n > pairs) n = pairs;
    const uint8_t *p = s->data + ls_c6sdr_look_bytes(l->format, s->pos);
    if (l->format == LS_C6SDR_IQ8) for (size_t i = 0; i < n * 2; i++) iq[i] = (int16_t)((int8_t)p[i] * 256);
    else for (size_t i = 0; i < n; i += 4, p += 10) ls_c6sdr_unpack10(iq + 2 * i, p);
    *out = (ls_radio_look_t){.look = l->look, .lost = s->lost, .step = l->step,
        .flags = l->flags & LS_C6SDR_F_CLIPPED ? LS_RADIO_LOOK_CLIPPED : 0,
        .first_pair = s->pos, .pairs = l->pairs, .center_hz = (uint64_t)l->center_khz * 1000,
        .sample_rate_hz = l->rate_khz * 1000, .bandwidth_hz = l->filter_khz * 1000,
        .gain_step = l->gain, .arrival_us = s->arrival_us, .device_us = l->time_us};
    s->pos += (uint32_t)n;
    if (s->pos >= l->pairs) { s->state = SLOT_FREE; D.st.reads++; }
    D.st.lost = s->lost;
    return n;
}
void ls_c6_sdr_interrupt(void)
{
    if (D.b) D.b->wake(D.b->ctx, 1);
}

LS_COLD ls_radio_err_t ls_c6_sdr_send(const ls_c6sdr_wave_t *p, ls_c6sdr_report_t *r,
    int16_t *iq, ls_radio_look_t *look, const uint32_t *cancel, uint32_t token)
{
    if (!D.b || !(D.hello.caps & LS_C6SDR_CAP_TX)) return LS_RADIO_ERR_UNSUPPORTED;
    if (!ls_c6_tx_valid(p) || (p->listen && (!iq || !look))) return LS_RADIO_ERR_INVALID;
    if (!allowed() || !xSemaphoreTake(s_ctl, 0)) return LS_RADIO_ERR_BUSY;
    ls_radio_err_t e = LS_RADIO_ERR_BUSY;
    lock();
    if (D.streaming || D.gone) { unlock(); goto done; }
    if (!++D.run_no) ++D.run_no;
    ls_c6sdr_tx_t tx = {.run=D.run_no, .boot=D.hello.boot, .wave=*p};
    tx.sum = ls_c6sdr_sum(0, &tx, offsetof(ls_c6sdr_tx_t, sum));
    D.plan = (ls_c6sdr_run_t){.run=tx.run, .steps=1, .pairs=16380, .rate_khz=16000,
        .start_khz=ls_c6_center(p->channel+p->steps-1)};
    if (p->listen && !slots_make()) { unlock(); e=LS_RADIO_ERR_NO_MEMORY; goto done; }
    D.paused = true;
    D.paused_us = now();
    unlock();
    if (!D.b->pause(D.b->ctx)) {
        lock();
        D.paused = false;
        slots_free();
        unlock();
        goto done;
    }
    lock();
    D.streaming = p->listen;
    D.next = D.done = 0;
    D.want_seq = tx.run;
    D.want_op = LS_C6SDR_TX | LS_C6SDR_REPLY;
    D.answered = false;
    unlock();
    e = LS_RADIO_ERR_STOPPED;
    if (__atomic_load_n(cancel, __ATOMIC_ACQUIRE) == token &&
        say(LS_C6SDR_TX, tx.run, &tx, sizeof(tx))) {
        uint64_t end = now()+1200000, pulse = now()+25000;
        e = LS_RADIO_ERR_TIMEOUT;
        while (now() < end) {
            if (__atomic_load_n(cancel, __ATOMIC_ACQUIRE) != token) { e=LS_RADIO_ERR_STOPPED; break; }
            lock();
            bool got = D.answered;
            if (got) {
                e = LS_RADIO_ERR_IO;
                if (D.answer_len == sizeof(*r)) {
                    memcpy(r, D.answer, sizeof(*r));
                    if (r->run == tx.run && r->boot == tx.boot) e = from_status(r->status);
                    if (!e && (r->bursts != p->steps*p->repeats ||
                        (p->listen && take(iq, 16380, look) != 16380))) e = LS_RADIO_ERR_IO;
                }
            }
            unlock();
            if (got) break;
            if (now() >= pulse) {
                if (!say(LS_C6SDR_PULSE, tx.run, NULL, 0)) break;
                pulse = now()+25000;
            }
            D.b->wait(D.b->ctx, 1, 10);
        }
    }
    lock();
    D.want_op = 0;
    unlock();
    if (!halt() && !e) e = LS_RADIO_ERR_IO;
done:
    xSemaphoreGive(s_ctl);
    return e;
}

static ls_radio_err_t op_read(void *ctx, int16_t *iq, size_t pairs, uint32_t timeout_ms, size_t *got, ls_radio_look_t *look)
{
    (void)ctx;
    pairs &= ~(size_t)3;                 /* the samples travel in fours */
    if (!pairs) return LS_RADIO_ERR_INVALID;
    const uint64_t until = now() + timeout_ms * 1000ull;
    for (;;) {
        watch();
        lock();
        D.read_us = now();
        const bool gone = D.gone, cancel = D.cancel, ended = D.ended && D.streaming;
        *got = gone || cancel || !D.streaming ? 0 : take(iq, pairs, look);
        const bool again = ended && !*got;
        if (again) D.fails++;
        const bool tired = D.fails > 3 || (again && D.plan.timed);
        unlock();
        if (gone) return LS_RADIO_ERR_DISCONNECTED;
        if (cancel) return LS_RADIO_ERR_STOPPED;
        if (tired) return LS_RADIO_ERR_IO;
        grant();
        if (*got) return LS_RADIO_OK;
        if (again) {
            /* The coprocessor stopped, by its lease or a hiccup. The person
               who started this run has not ended it. */
            if (xSemaphoreTake(s_ctl, 0) == pdTRUE) {
                D.st.restarts++;
                run();
                xSemaphoreGive(s_ctl);
            }
        }
        const uint64_t t = now();
        if (t >= until) return LS_RADIO_ERR_TIMEOUT;
        const uint32_t left = (uint32_t)((until - t + 999) / 1000);
        D.b->wait(D.b->ctx, 0, left < 100 ? left : 100);
    }
}

/* ---- who is there --------------------------------------------------------- */

LS_COLD static void enrol(void)
{
    static const ls_radio_driver_ops_t ops = {
        .iq_configure = op_configure, .iq_set_gain = op_gain, .iq_start = op_start, .iq_retune = op_retune,
        .iq_stop = op_stop, .cancel_read = op_cancel, .iq_read_look = op_read, .iq_sweep = op_sweep, .iq_timing = op_timing,
    };
    ls_radio_range_t bands[LS_C6SDR_BANDS], rates[LS_C6SDR_RATES];
    size_t n = 0, m = 0;
    while (m < LS_C6SDR_BANDS && D.hello.band[m].max_khz) {
        bands[m] = (ls_radio_range_t){(uint64_t)D.hello.band[m].min_khz * 1000, (uint64_t)D.hello.band[m].max_khz * 1000};
        m++;
    }
    for (int r = LS_C6SDR_RATES - 1; r >= 0; r--)        /* the registry wants the lowest first */
        if (D.hello.rate_khz[r]) { rates[n].min_hz = rates[n].max_hz = (uint64_t)D.hello.rate_khz[r] * 1000; n++; }
    if (!n || !m || D.hello.max_pairs < 4) return;
    const ls_radio_endpoint_t ep = {.endpoint_id = LS_RADIO_ENDPOINT_COPROCESSOR,
        .name = D.hello.chip == 5 ? "ESP32-C5" : "ESP32-C6",
        .capabilities = LS_RADIO_RX_IQ_LOOKS, .iq_formats = LS_RADIO_IQ_FORMAT_S16_INTERLEAVED,
        .frequency_ranges = bands, .frequency_range_count = m, .tuner_model_known = true,
        .sample_rate_ranges = rates, .sample_rate_range_count = n, .ops = &ops};
    /* BUSY while an app still holds the session of the last time: next tick. */
    D.st.registered = ls_radio_endpoint_register(&ep) == LS_RADIO_OK;
}

LS_COLD void ls_c6_sdr_tick(void)
{
    if (!D.b) return;
    watch();
    lock();
    const bool gone = D.gone, busy = D.streaming, left = busy && !gone && now() - D.read_us > LEFT_MS * 1000ull;
    unlock();
    /* An app that hangs must not keep Remote ID deaf. It has to start again,
       and then the board is asked again who is listening. */
    if (left && xSemaphoreTake(s_ctl, 0) == pdTRUE) {
        lock();
        D.cancel = true;
        unlock();
        if (halt()) why("nobody read for five seconds");
        xSemaphoreGive(s_ctl);
    }
    if (gone) {
        if (D.st.registered) ls_radio_endpoint_unregister(LS_RADIO_ENDPOINT_COPROCESSOR);
        lock();
        D.st.registered = D.st.answers = D.gone = false;
        D.probe_ms = 0;
        D.probe_at_us = 0;
        unlock();
    }
    if (busy || D.st.registered) return;
    const uint64_t t = now();
    if (D.probe_at_us && t < D.probe_at_us) return;
    xSemaphoreTake(s_ctl, portMAX_DELAY);
    ls_c6sdr_hello_t a;
    const bool ok = ask(LS_C6SDR_HELLO, NULL, 0, 200, &a, sizeof(a));
    lock();
    D.st.answers = ok;
    D.st.older = ok && D.answer_major < LS_C6SDR_MAJOR;
    D.st.newer = ok && D.answer_major > LS_C6SDR_MAJOR;
    const bool fits = ok && D.answer_major == LS_C6SDR_MAJOR;
    if (fits) {
        D.hello = a;
        D.st.boot = a.boot;
        D.st.trial = a.trial;
        memcpy(D.st.image, a.image, sizeof(D.st.image));
        D.st.image[sizeof(D.st.image) - 1] = 0;
    }
    /* An image without this never answers: ask rarely, it will not change
       until the coprocessor restarts. */
    D.probe_ms = !D.probe_ms ? 2000 : D.probe_ms < PROBE_MAX_MS ? D.probe_ms * 2 : PROBE_MAX_MS;
    D.probe_at_us = t + D.probe_ms * 1000ull;
    unlock();
    if (fits && a.running) {             /* this side restarted in the middle of a run */
        ls_c6sdr_status_t r;
        ask(LS_C6SDR_STOP, NULL, 0, 200, &r, sizeof(r));
    }
    xSemaphoreGive(s_ctl);
    if (fits && (a.caps & LS_C6SDR_CAP_LOOKS)) enrol();
}

LS_COLD void ls_c6_sdr_init(const ls_c6_sdr_board_t *board)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_ctl) s_ctl = xSemaphoreCreateMutex();
    if (!s_lock || !s_ctl) return;
    slots_free();
    memset(&D, 0, sizeof(D));
    D.run_no = (uint32_t)board->now_us(board->ctx);      /* not the numbers of the last start */
    D.seq = D.run_no;
    D.b = board;
}
LS_COLD void ls_c6_sdr_consent(void)
{
    if (!D.b) return;
    lock();
    D.consent_us = now();
    D.consent = true;
    unlock();
}
bool ls_c6_sdr_pausing(void) { return __atomic_load_n(&D.paused, __ATOMIC_ACQUIRE); }
LS_COLD void ls_c6_sdr_status(ls_c6_sdr_status_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!D.b) return;
    lock();
    *out = D.st;
    out->running = D.streaming;
    out->paused_us = D.paused ? D.paused_us : 0;
    unlock();
}
LS_COLD static ls_radio_err_t idle_ask(uint8_t op, void *out, size_t n)
{
    if (!D.b) return LS_RADIO_ERR_UNAVAILABLE;
    xSemaphoreTake(s_ctl, portMAX_DELAY);
    lock();
    const bool busy = D.streaming;
    unlock();
    const bool ok = !busy && ask(op, NULL, 0, 500, out, n);
    xSemaphoreGive(s_ctl);
    return busy ? LS_RADIO_ERR_BUSY : ok ? LS_RADIO_OK : LS_RADIO_ERR_TIMEOUT;
}
LS_COLD ls_radio_err_t ls_c6_sdr_memory(ls_c6sdr_memory_t *out) { return idle_ask(LS_C6SDR_MEMORY, out, sizeof(*out)); }
LS_COLD ls_radio_err_t ls_c6_sdr_stats(ls_c6sdr_stats_t *out)
{
    if (!(D.hello.caps & LS_C6SDR_CAP_STATS)) return LS_RADIO_ERR_UNSUPPORTED;
    return idle_ask(LS_C6SDR_STATS, out, sizeof(*out));
}
LS_COLD ls_radio_err_t ls_c6_sdr_confirm(void)
{
    ls_c6sdr_status_t r;
    const ls_radio_err_t e = idle_ask(LS_C6SDR_CONFIRM, &r, sizeof(r));
    if (e != LS_RADIO_OK) return e;
    if (r.status == LS_C6SDR_OK) D.st.trial = false;
    return from_status(r.status);
}
