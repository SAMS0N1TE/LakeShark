/* SPDX-License-Identifier: GPL-3.0-or-later
   See ls_c6sdr.h. */
#include "ls_c6sdr.h"

void ls_c6sdr_init(ls_c6sdr_t *s, const ls_c6sdr_hw_t *hw, const ls_c6sdr_hello_t *about)
{
    memset(s, 0, sizeof(*s));
    s->hw = hw;
    s->about = *about;
    s->about.minor = LS_C6SDR_MINOR;
    s->about.caps |= LS_C6SDR_CAP_STATS;
}

static bool put(ls_c6sdr_t *s, uint8_t op, uint32_t seq, const void *body, size_t n)
{
    uint8_t msg[sizeof(ls_c6sdr_hdr_t) + sizeof(ls_c6sdr_hello_t)];
    if (n > sizeof(ls_c6sdr_hello_t)) return false;
    ls_c6sdr_hdr_t h = {.major = LS_C6SDR_MAJOR, .op = op, .bytes = (uint16_t)n, .seq = seq};
    memcpy(msg, &h, sizeof(h));
    if (body) memcpy(msg + sizeof(h), body, n);
    return s->hw->send(s->hw->ctx, msg, sizeof(h) + n);
}
static void status(ls_c6sdr_t *s, uint8_t op, uint32_t seq, int32_t e, uint32_t run)
{
    const ls_c6sdr_status_t r = {.status = e, .run = run, .boot = s->about.boot};
    put(s, op, seq, &r, sizeof(r));
}

/* Every way out of a run ends here. */
static uint32_t give_back(ls_c6sdr_t *s)
{
    const uint32_t run = s->plan.run;
    if (s->transmitting) {
        s->hw->off(s->hw->ctx);
        s->transmitting = s->keyed = false;
        s->cooldown = s->hw->now_us(s->hw->ctx) + 2000000;
    }
    if (s->claimed) s->hw->restore(s->hw->ctx);
    s->claimed = false;
    s->about.running = 0;
    s->plan.run = 0;
    s->tuned_khz = 0;
    return run;
}
static void ended(ls_c6sdr_t *s, int32_t why)
{
    s->stats.error = why;
    status(s, LS_C6SDR_ENDED, 0, why, give_back(s));
}

static int check(const ls_c6sdr_t *s, const ls_c6sdr_run_t *r)
{
    const ls_c6sdr_hello_t *a = &s->about;
    if (!(a->caps & LS_C6SDR_CAP_LOOKS)) return LS_C6SDR_E_UNSUPPORTED;
    if (!ls_c6sdr_has_rate(a, r->rate_khz) || r->format > LS_C6SDR_IQ8 || !(a->formats >> r->format & 1))
        return LS_C6SDR_E_UNSUPPORTED;
    if (r->timed && !(a->caps & LS_C6SDR_CAP_TIMED)) return LS_C6SDR_E_UNSUPPORTED;
    if (r->timed && (r->jitter_us || r->every_us > 500000 ||
        (r->every_us && r->every_us < 2000))) return LS_C6SDR_E_RANGE;
    if (!r->run || !r->steps || !r->pairs || r->pairs % 4 || r->pairs > a->max_pairs ||
        r->gain < LS_C6SDR_GAIN_AUTO || r->gain > a->max_gain) return LS_C6SDR_E_RANGE;
    const uint64_t last = r->start_khz + (uint64_t)r->step_khz * (r->steps - 1u);
    const int band = ls_c6sdr_band(a, r->start_khz, last);
    if (band < 0) return LS_C6SDR_E_RANGE;
    /* The other side picks the fixed step, so that it can say so. */
    return r->gain == LS_C6SDR_GAIN_AUTO && ls_c6sdr_auto_gain(a, band, last) != LS_C6SDR_GAIN_AUTO ? LS_C6SDR_E_RANGE : LS_C6SDR_OK;
}

static int start(ls_c6sdr_t *s, const ls_c6sdr_run_t *r)
{
    int e = check(s, r);
    if (e != LS_C6SDR_OK) return e;
    if (s->claimed && r->run == s->plan.run) return LS_C6SDR_OK;     /* asked twice: the answer got lost */
    if (!s->claimed) {                   /* a changed plan keeps the radio */
        e = s->hw->claim(s->hw->ctx);
        if (e != LS_C6SDR_OK) return e;
        s->claimed = true;
    }
    s->plan = *r;
    s->stats.runs++;
    s->stats.error = 0;
    s->prepared = false;
    s->look = s->skipped = 0;
    s->tuned_khz = 0;
    s->about.running = 1;
    return LS_C6SDR_OK;
}

static void finish_tx(ls_c6sdr_t *s, int error)
{
    s->stats.error = error;
    give_back(s);
    s->report.status = error;
    put(s, LS_C6SDR_TX | LS_C6SDR_REPLY, s->report.run, &s->report, sizeof(s->report));
}

static void begin_tx(ls_c6sdr_t *s, const ls_c6sdr_tx_t *t)
{
    int e = LS_C6SDR_E_UNSUPPORTED;
    if ((s->about.caps & LS_C6SDR_CAP_TX) && s->hw->tone && s->hw->off &&
        (!t->wave.packet_bytes || (s->hw->packet_claim && s->hw->packet)) &&
        (!t->wave.count || s->hw->attenuate)) {
        e = LS_C6SDR_E_RANGE;
        if (ls_c6_tx_valid(&t->wave) && t->run && t->boot == s->about.boot &&
            t->sum == ls_c6sdr_sum(0, t, offsetof(ls_c6sdr_tx_t, sum))) {
            e = LS_C6SDR_E_BUSY;
            if (!s->claimed && t->run != s->last_tx && s->heard_us >= s->cooldown) {
                s->last_tx = t->run;
                e = t->wave.packet_bytes ? s->hw->packet_claim(s->hw->ctx, &t->wave)
                                         : s->hw->claim(s->hw->ctx);
            }
        }
    }
    ls_c6sdr_report_t r = {.run=t->run, .boot=s->about.boot, .status=e};
    if (e) {
        s->stats.error = e;
        put(s, LS_C6SDR_TX | LS_C6SDR_REPLY, t->run, &r, sizeof(r));
        return;
    }
    s->report = r;
    s->wave = t->wave;
    s->plan = (ls_c6sdr_run_t){.run=t->run, .steps=1, .pairs=16380, .rate_khz=16000,
        .start_khz=ls_c6_center(t->wave.channel+t->wave.steps-1), .gain=-1};
    s->look = s->skipped = 0;
    s->about.running = 1;
    s->claimed = s->transmitting = true;
    s->pulse = s->heard_us;
    uint64_t now = s->hw->now_us(s->hw->ctx);
    if (now - s->pulse >= LS_C6_TX_LEASE / 2) {
        if (!s->hw->tx_ready || !s->hw->tx_ready(s->hw->ctx, t->run)) {
            finish_tx(s, LS_C6SDR_E_LEASE);
            return;
        }
        now = s->pulse = s->hw->now_us(s->hw->ctx);
    }
    int32_t wait = t->wave.first_us ? (int32_t)(t->wave.first_us - (uint32_t)now) : 0;
    if (wait < 0 || wait > 500000) { finish_tx(s, LS_C6SDR_E_RANGE); return; }
    s->deadline = now + wait;
}

void ls_c6sdr_message(ls_c6sdr_t *s, const void *data, size_t len)
{
    ls_c6sdr_hdr_t h;
    if (len < sizeof(h)) {
        if (s->transmitting) finish_tx(s, LS_C6SDR_E_STOPPED);
        return;
    }
    memcpy(&h, data, sizeof(h));
    const uint8_t *body = (const uint8_t *)data + sizeof(h);
    if (s->transmitting && (h.major != LS_C6SDR_MAJOR || h.bytes != len-sizeof(h))) {
        finish_tx(s, LS_C6SDR_E_STOPPED);
        return;
    }
    if (h.bytes > len - sizeof(h)) return;
    /* HELLO is answered to every major, so the other side can say which of
       the two is older. Nothing else is. */
    if (h.major != LS_C6SDR_MAJOR && h.op != LS_C6SDR_HELLO) return;
    s->heard_us = s->hw->now_us(s->hw->ctx);
    if (s->transmitting) {
        if (s->heard_us - s->pulse >= LS_C6_TX_LEASE) {
            finish_tx(s, LS_C6SDR_E_LEASE);
            if (h.op != LS_C6SDR_STOP) return;
        } else if (h.op == LS_C6SDR_PULSE && !h.bytes && h.seq == s->plan.run) {
            s->pulse = s->heard_us;
            return;
        }
        if (s->transmitting) finish_tx(s, LS_C6SDR_E_STOPPED);
        if (h.op != LS_C6SDR_STOP && h.op != LS_C6SDR_HELLO) return;
    }
    switch (h.op) {
    case LS_C6SDR_TX: {
        ls_c6sdr_tx_t t;
        if (h.bytes != sizeof(t) || len != sizeof(h)+sizeof(t)) return;
        memcpy(&t, body, sizeof(t));
        if (t.run == h.seq) begin_tx(s, &t);
        break;
    }
    case LS_C6SDR_HELLO:
        s->about.run = s->plan.run;
        s->about.next_look = s->look;
        if (s->hw->free_bytes) s->about.free_bytes = s->hw->free_bytes(s->hw->ctx);
        put(s, LS_C6SDR_HELLO | LS_C6SDR_REPLY, h.seq, &s->about, sizeof(s->about));
        break;
    case LS_C6SDR_RUN: {
        ls_c6sdr_run_t r;
        if (h.bytes < sizeof(r)) return;
        memcpy(&r, body, sizeof(r));
        status(s, LS_C6SDR_RUN | LS_C6SDR_REPLY, h.seq, start(s, &r), r.run);
        break;
    }
    case LS_C6SDR_CREDIT: {
        ls_c6sdr_credit_t c;
        if (h.bytes < sizeof(c)) return;
        memcpy(&c, body, sizeof(c));
        if (s->about.running && c.run == s->plan.run && (int32_t)(c.until - s->plan.until) > 0) s->plan.until = c.until;
        break;
    }
    case LS_C6SDR_STOP:
        status(s, LS_C6SDR_STOP | LS_C6SDR_REPLY, h.seq, LS_C6SDR_OK, give_back(s));
        break;
    case LS_C6SDR_CONFIRM: {
        const int e = s->hw->confirm ? s->hw->confirm(s->hw->ctx) : LS_C6SDR_E_UNSUPPORTED;
        if (e == LS_C6SDR_OK) s->about.trial = 0;
        status(s, LS_C6SDR_CONFIRM | LS_C6SDR_REPLY, h.seq, e, 0);
        break;
    }
    case LS_C6SDR_STATS:
        put(s, LS_C6SDR_STATS | LS_C6SDR_REPLY, h.seq, &s->stats, sizeof(s->stats));
        break;
    case LS_C6SDR_MEMORY: {
        ls_c6sdr_memory_t m = {0};
        if (s->hw->memory) s->hw->memory(s->hw->ctx, &m);
        put(s, LS_C6SDR_MEMORY | LS_C6SDR_REPLY, h.seq, &m, sizeof(m));
        break;
    }
    default: break;
    }
}

static inline int sx10(uint32_t v) { return (int)((v & 1023u) ^ 512u) - 512; }

/* Samples from..from+n of the capture into the message. Q comes out of the
   converter mirrored; it is turned here so nobody after this has to know. */
static bool fill(uint8_t *out, const uint32_t *w, unsigned n, unsigned format)
{
    bool clipped = false;
    int16_t v[8];
    for (unsigned i = 0; i < n; i += 4, w += 4) {
        for (unsigned k = 0; k < 4; k++) {
            const int a = sx10(w[k]), b = sx10(w[k] >> 10);
            clipped |= a >= 511 || a <= -512 || b >= 511 || b <= -512;
            v[2 * k] = (int16_t)a;
            v[2 * k + 1] = (int16_t)(b == -512 ? 511 : -b);
        }
        if (format == LS_C6SDR_IQ8) for (unsigned k = 0; k < 8; k++) *out++ = (uint8_t)(int8_t)(v[k] >> 2);
        else { ls_c6sdr_pack10(out, v); out += 10; }
    }
    return clipped;
}

static bool send_look(ls_c6sdr_t *s, const uint32_t *words, uint32_t t_us, uint32_t khz)
{
    const ls_c6sdr_run_t *p = &s->plan;
    const unsigned per = p->format == LS_C6SDR_IQ8 ? LS_C6SDR_BODY / 8 * 4 : LS_C6SDR_BODY / 10 * 4;   /* whole fours */
    ls_c6sdr_look_t l = {.run = p->run, .boot = s->about.boot, .look = s->look, .time_us = t_us,
        .center_khz = khz, .filter_khz = s->filter_khz, .skipped = s->skipped, .pairs = p->pairs,
        .step = (uint16_t)(s->look % p->steps), .pieces = (uint8_t)((p->pairs + per - 1) / per),
        .rate_khz = p->rate_khz, .format = p->format, .gain = (uint8_t)(words[p->pairs - 1] >> 20)};
    uint8_t *const msg = s->hw->look_message;
    uint8_t *const body = msg + sizeof(ls_c6sdr_hdr_t) + sizeof(l);
    bool clipped = false;
    for (unsigned from = 0; from < p->pairs; from += per, l.piece++) {
        const unsigned n = p->pairs - from < per ? p->pairs - from : per;
        clipped |= fill(body, words + from, n, p->format);
        l.flags = clipped ? LS_C6SDR_F_CLIPPED : 0;     /* the last piece knows about all */
        l.offset = (uint32_t)ls_c6sdr_look_bytes(p->format, from);
        l.bytes = (uint16_t)ls_c6sdr_look_bytes(p->format, n);
        l.sum = 0;
        l.sum = ls_c6sdr_sum(ls_c6sdr_sum(0, &l, sizeof(l)), body, l.bytes);
        const ls_c6sdr_hdr_t h = {.major = LS_C6SDR_MAJOR, .op = LS_C6SDR_LOOK,
                                  .bytes = (uint16_t)(sizeof(l) + l.bytes), .seq = l.look};
        memcpy(msg, &h, sizeof(h));
        memcpy(msg + sizeof(h), &l, sizeof(l));
        if (!s->hw->send(s->hw->ctx, msg, sizeof(h) + sizeof(l) + l.bytes)) return false;
        s->stats.queued++;
    }
    return true;
}

/* Return to the queue between slices. No link operation while keyed. */
static bool tx_step(ls_c6sdr_t *s)
{
    const ls_c6sdr_hw_t *hw = s->hw;
    const ls_c6sdr_wave_t *p = &s->wave;
    ls_c6sdr_report_t *r = &s->report;
    void *c = hw->ctx;
    uint64_t now = hw->now_us(c);
    if (now - s->pulse >= LS_C6_TX_LEASE) { finish_tx(s, LS_C6SDR_E_LEASE); return false; }
    if (now < s->deadline) {
        uint64_t left = s->deadline - now;
        hw->pause_us(c, left > 200 ? 200 : (uint32_t)left);
        if (left > 200) return true;
        now = hw->now_us(c);
        if (now < s->deadline) return true;
        if (now - s->pulse >= LS_C6_TX_LEASE) { finish_tx(s, LS_C6SDR_E_LEASE); return false; }
    }
    if (!s->keyed) {
        if (!r->bursts && p->first_us && now - s->deadline > 100) {
            finish_tx(s, LS_C6SDR_E_RANGE);
            return false;
        }
        if (p->packet_bytes) {
            if (!r->bursts) r->first_us = (uint32_t)now;
            if (hw->packet(c, p->payload, p->packet_bytes)) goto fail;
            goto complete;
        }
        unsigned channel = p->channel + r->bursts % p->steps;
        int e = hw->tone(c, channel, p->backoff_db);
        if (e) { finish_tx(s, e); return false; }
        now = hw->now_us(c);
        if (!r->bursts) r->first_us = (uint32_t)now;
        s->keyed = true;
        s->deadline = now + p->dwell_us;
        /* One microsecond clock for all points. Abort on a missed point. */
        for (unsigned i=0; i<p->count; i++) {
            uint64_t due = now + i*32;
            uint64_t at = hw->now_us(c);
            if (at < due) hw->pause_us(c, (uint32_t)(due-at));
            if (hw->now_us(c) >= due+32 || hw->attenuate(c, p->envelope[i])) goto fail;
        }
        if (!p->count) return true;
        /* Finish the last 32 us here. Going back through the Hosted queue
         * with the tone enabled can stretch the final point by milliseconds. */
        uint64_t at = hw->now_us(c);
        if (at < s->deadline) hw->pause_us(c, (uint32_t)(s->deadline-at));
        if (hw->now_us(c) >= s->deadline+32) goto fail;
    }
    hw->off(c);
complete:
    r->off_us = (uint32_t)hw->now_us(c);
    s->keyed = false;
    if (++r->bursts < p->steps * p->repeats) {
        s->deadline = hw->now_us(c) + LS_C6_TX_GAP;
        return true;
    }
    if (p->listen) {
        const uint32_t *words = NULL;
        s->filter_khz = 15000;
        if (hw->tune(c, s->plan.start_khz, 16000, -1, s->filter_khz)) goto fail;
        if (hw->prepare) hw->prepare(c, s->plan.pairs);
        if (hw->capture(c, 16000, s->plan.pairs, &words, &r->rx_us) || !words ||
            !send_look(s, words, r->rx_us, s->plan.start_khz)) goto fail;
    }
    finish_tx(s, LS_C6SDR_OK);
    return false;
fail:
    finish_tx(s, LS_C6SDR_E_RADIO);
    return false;
}

bool ls_c6sdr_step(ls_c6sdr_t *s)
{
    if (s->transmitting) return tx_step(s);
    if (!s->about.running) return false;
    const ls_c6sdr_hw_t *hw = s->hw;
    if (hw->now_us(hw->ctx) - s->heard_us > LS_C6SDR_LEASE_MS * 1000ull) { ended(s, LS_C6SDR_E_LEASE); return false; }
    const ls_c6sdr_run_t *p = &s->plan;
    if ((int32_t)(p->until - s->look) <= 0) return false;
    if (p->timed && s->look && !p->every_us) return false;
    const uint32_t khz = p->start_khz + p->step_khz * (s->look % p->steps);
    if (khz != s->tuned_khz) {
        s->filter_khz = ls_c6sdr_filter(&s->about, p->filter_khz, p->rate_khz);
        if (hw->tune(hw->ctx, khz, p->rate_khz, p->gain, s->filter_khz) != LS_C6SDR_OK) { ended(s, LS_C6SDR_E_RADIO); return false; }
        s->tuned_khz = khz;
        s->stats.tuned++;
    }
    if (!s->prepared && hw->prepare) {
        hw->prepare(hw->ctx, p->pairs);
        s->prepared = true;
    }
    /* The task wakes on a tick. Without this a signal that repeats with the
       tick would sit at the same place in every look, or never be in one. */
    if (p->timed) {
        uint32_t target = p->first_us + s->look * p->every_us;
        int32_t left = (int32_t)(target - (uint32_t)hw->now_us(hw->ctx));
        if (left < 0 && p->every_us && left >= -500000) {
            uint32_t missed = 1 + (uint32_t)(-left) / p->every_us;
            s->skipped += missed;
            s->plan.first_us += missed * p->every_us;
            left += missed * p->every_us;
        }
        if (left < 0 || left > 500000) { ended(s, LS_C6SDR_E_RANGE); return false; }
        // Keep STOP and lease processing responsive while waiting.
        if (left > 4000) { hw->pause_us(hw->ctx, 2000); return true; }
        if (left > hw->arm_us) hw->pause_us(hw->ctx, (uint32_t)left - hw->arm_us);
    }
    if (p->jitter_us) hw->pause_us(hw->ctx, hw->random(hw->ctx) % p->jitter_us);
    const uint32_t *words = NULL;
    uint32_t at = p->timed ? p->first_us + s->look * p->every_us : (uint32_t)hw->now_us(hw->ctx);
    if (hw->capture(hw->ctx, p->rate_khz, p->pairs, &words, &at) != LS_C6SDR_OK || !words) { ended(s, LS_C6SDR_E_RADIO); return false; }
    s->stats.valid++;
    for (unsigned i = 1; i < p->pairs; ++i) {
        if ((words[i] ^ words[0]) & 0xfffffu) { s->stats.varied++; break; }
    }
    s->stats.late_us = p->timed ? (int32_t)(at - (p->first_us + s->look * p->every_us)) : 0;
    if (p->timed && (uint32_t)s->stats.late_us > 20u) {
        ended(s, LS_C6SDR_E_RADIO);
        return false;
    }
    s->prepared = false;
    const uint64_t start_us = hw->now_us(hw->ctx);
    if (!send_look(s, words, at, khz)) { s->skipped++; s->stats.refused++; }
    else s->stats.sent++;
    s->stats.queue_us = (uint32_t)(hw->now_us(hw->ctx) - start_us);
    s->look++;
    return true;
}

static bool recover(ls_c6trial_t *t)
{
    const ls_c6trial_ops_t *ops = t->ops;
    if (!ops->select_other(ops->ctx)) return false;
    ops->restart(ops->ctx);
    return true;
}

void ls_c6trial_begin(ls_c6trial_t *t, const ls_c6trial_ops_t *ops, uint64_t now_ms, bool fault_reset)
{
    *t = (ls_c6trial_t){.ops = ops, .start_ms = now_ms};
    const ls_c6boot_state_t state = ops->load(ops->ctx, &t->count);
    if (state == LS_C6_BOOT_UNREADABLE) return; /* a kept image with unknown history */
    if (state == LS_C6_BOOT_KEPT) {
        t->watching = true;
        /* A power cut, external reset or deliberate restart before the deadline
         * cancels the unfinished attempt. A panic or watchdog confirms it. */
        if (t->count.pending && !fault_reset) t->count.starts--;
        if (t->count.starts == LS_C6_BOOT_LIMIT) {
            /* A working link can still clear the count if there's no return slot. */
            t->watching = !recover(t);
            return;
        }
        t->count.starts++;
        t->count.pending = true;
        t->recorded = ops->save(ops->ctx, t->count);
        return;
    }
    t->on = true;
    /* Nothing to go back to (the other slot is empty or damaged): restarting
       would only loop, so this image stays and says so. */
    t->no_way_back = !ops->select_other(ops->ctx);
}
void ls_c6trial_link(ls_c6trial_t *t, uint64_t now_ms)
{
    if (!t->linked) { t->linked = true; t->link_ms = now_ms; }
}
void ls_c6trial_tick(ls_c6trial_t *t, uint64_t now_ms)
{
    if (!t->on || t->no_way_back) return;
    if (t->linked ? now_ms - t->link_ms >= LS_C6TRIAL_LINK_MS : now_ms - t->start_ms >= LS_C6TRIAL_START_MS)
        t->ops->restart(t->ops->ctx);
}
bool ls_c6trial_confirm(ls_c6trial_t *t)
{
    if (t->on && !t->no_way_back && t->ops->keep(t->ops->ctx)) t->on = false;
    return !t->on;
}

bool ls_c6boot_tick(ls_c6trial_t *t, uint64_t now_ms, uint64_t hosted_ms)
{
    if (!t->watching) return false;
    const ls_c6trial_ops_t *ops = t->ops;
    const bool expired = now_ms - t->start_ms >= LS_C6TRIAL_START_MS;
    if (hosted_ms && now_ms >= hosted_ms + LS_C6_BOOT_GOOD_MS) {
        t->watching = !ops->save(ops->ctx, (ls_c6boot_count_t){0}) && !expired;
    } else if (expired) {
        t->watching = false;
        if (t->recorded) {
            t->count.pending = false;
            if (!ops->save(ops->ctx, t->count)) return false;
            if (t->count.starts == LS_C6_BOOT_LIMIT) recover(t);
            else ops->restart(ops->ctx);
        }
    }
    return t->watching;
}
