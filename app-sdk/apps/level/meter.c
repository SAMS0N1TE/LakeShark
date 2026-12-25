/* See meter.h. */
#include "meter.h"

static void span_add(meter_span_t *s, float v)
{
    if (!s->n || v < s->lo) s->lo = v;
    if (!s->n || v > s->hi) s->hi = v;
    s->sum += v;
    s->n++;
}

static void roll_add(meter_roll_t *r, int64_t t, float db)
{
    if (r->period_us <= 0) return;
    if (!r->started) { r->started = true; r->t0 = t; }
    if (t - r->t0 >= r->period_us) {
        const int64_t k = (t - r->t0) / r->period_us;
        if (r->acc.n) {
            if (r->done_n == METER_ROLL_DONE) {
                memmove(r->done, r->done + 1, sizeof(r->done[0]) * (METER_ROLL_DONE - 1));
                r->done_n--;
                r->lost++;
            }
            r->done[r->done_n++] = (meter_ivl_t){ r->acc, r->gaps, r->idx };
        }
        r->idx += (uint32_t)k;
        r->t0 += k * r->period_us;
        memset(&r->acc, 0, sizeof(r->acc));
        r->gaps = 0;
    }
    span_add(&r->acc, db);
}

void meter_roll_init(meter_roll_t *r, uint32_t period_ms)
{
    memset(r, 0, sizeof(*r));
    r->period_us = (int64_t)period_ms * 1000;
}

bool meter_roll_take(meter_roll_t *r, meter_ivl_t *out)
{
    if (!r->done_n) return false;
    *out = r->done[0];
    r->done_n--;
    memmove(r->done, r->done + 1, sizeof(r->done[0]) * (size_t)r->done_n);
    return true;
}

void meter_roll_partial(const meter_roll_t *r, meter_ivl_t *out)
{
    *out = (meter_ivl_t){ r->acc, r->gaps, r->idx };
}

void meter_alarm_set(meter_alarm_t *a, bool on, bool above, float level, uint32_t hold_ms)
{
    if (a->above != above || a->level != level) {
        a->in = false;
        a->trips = 0;
        a->over_reads = 0;
        a->fired_any = false;
    }
    if (on && !a->on) {
        a->in = false;
        a->fired_any = false;
    }
    a->on = on;
    a->above = above;
    a->level = level;
    a->hold_ms = hold_ms;
}

bool meter_alarm_step(meter_alarm_t *a, float db, int64_t t_us, uint32_t reads)
{
    const bool past = a->above ? db >= a->level : db <= a->level;
    const bool back = a->above ? db < a->level - METER_ALARM_HYST : db > a->level + METER_ALARM_HYST;
    bool fire = false;
    if (!a->in && past) {
        a->in = true;
        a->trips++;
        a->at = db;
        if (a->on && (!a->fired_any || t_us - a->fired_us >= (int64_t)a->hold_ms * 1000)) {
            a->fired_any = true;
            a->fired_us = t_us;
            a->fired++;
            fire = true;
        }
    } else if (a->in && back) a->in = false;
    if (past) a->over_reads += reads;
    return fire;
}

uint32_t meter_alarm_secs(const meter_alarm_t *a)
{
    return a->over_reads / (1000000u / METER_READING_US);
}

void meter_set_avg(meter_t *m, int reads)
{
    m->avg_reads = reads < 1 ? 1 : reads;
    m->avg_sum = 0;
    m->avg_k = 0;
}

void meter_start(meter_t *m, uint32_t hz, uint32_t rate)
{
    memset(m, 0, sizeof(*m));
    burst_level_init(&m->lvl, rate, METER_FILTER_HZ, METER_READING_US);
    m->hz = hz;
    m->avg_reads = 1;
    meter_roll_init(&m->minute, 60000u);
}

void meter_feed(meter_t *m, const int16_t *iq, int n, uint64_t first, bool gap)
{
    if (gap && m->started) {        /* before the first reading nothing was lost: every session begins with one */
        m->gaps++;
        burst_level_restart(&m->lvl);
        m->log.gaps++;
        m->minute.gaps++;
        m->avg_sum = 0;
        m->avg_k = 0;
    }
    /* A block holds at most a few readings: the smallest is 2 ms. */
    while (n > 0) {
        const int part = n > 512 ? 512 : n;
        const int got = burst_level_feed(&m->lvl, iq, part, first, m->tt, m->db, 32);
        for (int k = 0; k < got; k++) {
            const int64_t t = m->tt[k];
            if (!m->started) { m->started = true; m->acc_t0 = t; }
            /* A reading a second or more after the first of the one being
               gathered closes that second. */
            if (t - m->acc_t0 >= 1000000) {
                m->second = m->acc;
                memset(&m->acc, 0, sizeof(m->acc));
                m->acc_t0 = t;
            }
            span_add(&m->acc, m->db[k]);
            span_add(&m->total, m->db[k]);
            m->now = m->db[k];
            m->have_now = true;
            m->reads++;
            roll_add(&m->log, t, m->db[k]);
            roll_add(&m->minute, t, m->db[k]);
            m->avg_sum += m->db[k];
            if (++m->avg_k >= (m->avg_reads > 0 ? m->avg_reads : 1)) {
                m->level = (float)(m->avg_sum / m->avg_k);
                m->have_level = true;
                meter_alarm_step(&m->alarm, m->level, t, (uint32_t)m->avg_k);
                m->avg_sum = 0;
                m->avg_k = 0;
            }
        }
        iq += 2 * part;
        first += (uint64_t)part;
        n -= part;
    }
}

static void span_line(char *out, const char *label, const meter_span_t *s)
{
    if (!s->n) snprintf(out, METER_LINE, "%-7s --", label);
    else snprintf(out, METER_LINE, "%-7s avg %6.1f min %6.1f max %6.1f", label,
                  s->sum / s->n, (double)s->lo, (double)s->hi);
}

int meter_lines(const meter_t *m, uint32_t next_hz, char (*out)[METER_LINE], int max)
{
    const uint32_t hz = m && m->hz ? m->hz : next_hz;
    int n = 0;
    if (n < max) snprintf(out[n++], METER_LINE, "FREQ    %.4f MHz", hz / 1e6);
    if (n < max) {
        if (m && m->have_now) snprintf(out[n++], METER_LINE, "NOW     %6.1f dBFS", (double)m->now);
        else snprintf(out[n++], METER_LINE, "NOW     no reading yet");
    }
    static const meter_span_t none;
    if (n < max) span_line(out[n++], "1 SEC", m ? &m->second : &none);
    if (n < max) span_line(out[n++], "START", m ? &m->total : &none);
    if (n < max) {
        float f = m && m->have_now ? (m->now - METER_BAR_LO) / (METER_BAR_HI - METER_BAR_LO) : 0.0f;
        if (f < 0) f = 0;
        if (f > 1) f = 1;
        const int fill = (int)(f * METER_BAR_CELLS + 0.5f);
        char bar[METER_BAR_CELLS + 1];
        for (int i = 0; i < METER_BAR_CELLS; i++) bar[i] = i < fill ? '#' : '.';
        bar[METER_BAR_CELLS] = 0;
        snprintf(out[n++], METER_LINE, "%.0f [%s] %.0f", (double)METER_BAR_LO, bar, (double)METER_BAR_HI);
    }
    if (n < max)
        snprintf(out[n++], METER_LINE, "READS   %lu  gaps %lu", (unsigned long)(m ? m->reads : 0),
                 (unsigned long)(m ? m->gaps : 0));
    return n;
}

void meter_minutes_clear(meter_minutes_t *mm)
{
    memset(mm, 0, sizeof(*mm));
}

static int32_t tod_back(int32_t tod, int32_t secs)
{
    if (tod < 0) return -1;
    return ((tod - secs) % 86400 + 86400) % 86400;
}

static void minute_put(meter_minutes_t *mm, meter_minute_t v)
{
    if (mm->n == METER_MINUTES) memmove(mm->v, mm->v + 1, sizeof(mm->v[0]) * (METER_MINUTES - 1));
    else mm->n++;
    mm->v[mm->n - 1] = v;
}

void meter_minutes_push(meter_minutes_t *mm, const meter_ivl_t *iv, int32_t tod)
{
    uint32_t holes = iv->idx > mm->next ? iv->idx - mm->next : 0;
    if (holes > METER_MINUTES) holes = METER_MINUTES;
    for (uint32_t i = holes; i > 0; i--)
        minute_put(mm, (meter_minute_t){ 0, 0, 0, 0, tod_back(tod, (int32_t)(60u * i)) });
    const meter_span_t *p = &iv->span;
    minute_put(mm, (meter_minute_t){ p->lo, p->hi, p->n ? (float)(p->sum / p->n) : 0.0f, p->n, tod });
    mm->next = iv->idx + 1;
}

const meter_minute_t *meter_minutes_ago(const meter_minutes_t *mm, int ago)
{
    return ago >= 0 && ago < mm->n ? &mm->v[mm->n - 1 - ago] : NULL;
}

void meter_tod_text(int32_t tod, char *out, size_t cap)
{
    if (tod < 0) snprintf(out, cap, "--:--:--");
    else snprintf(out, cap, "%02ld:%02ld:%02ld", (long)(tod / 3600), (long)(tod / 60 % 60), (long)(tod % 60));
}

static const char *alarm_word(const meter_alarm_t *a)
{
    return !a || !a->on ? "off" : a->in ? "past" : "clear";
}

int meter_csv_line(char *out, size_t cap, const meter_clock_t *c, uint32_t hz, uint32_t ivl_ms,
                   const meter_ivl_t *iv, int gain_tenths, const meter_alarm_t *a)
{
    char gain[12];
    if (gain_tenths == METER_GAIN_AUTO) snprintf(gain, sizeof(gain), "auto");
    else snprintf(gain, sizeof(gain), "%.1f", gain_tenths / 10.0);
    const meter_span_t *p = &iv->span;
    const int n = snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d,%.4f,%lu,%.1f,%.1f,%.1f,%lu,%lu,%s,%s\n",
                           c->year, c->month, c->day, c->hour, c->minute, c->second, hz / 1e6,
                           (unsigned long)(ivl_ms / 1000u), p->n ? p->sum / p->n : 0.0, (double)p->lo, (double)p->hi,
                           (unsigned long)p->n, (unsigned long)iv->gaps, gain, alarm_word(a));
    return n < 0 ? 0 : (size_t)n >= cap ? (int)cap - 1 : n;
}

#define CSV_PUT(...) do { if (len < (int)cap) { const int k_ = snprintf(out + len, cap - (size_t)len, __VA_ARGS__); \
                              if (k_ > 0) len += k_; } } while (0)

static void minute_row(char *out, size_t cap, int *plen, const meter_minute_t *v)
{
    int len = *plen;
    char t[12];
    meter_tod_text(v->tod, t, sizeof(t));
    if (v->n) CSV_PUT("%s,%.1f,%.1f,%.1f,%lu\n", t, (double)v->lo, (double)v->avg, (double)v->hi, (unsigned long)v->n);
    else CSV_PUT("%s,,,,0\n", t);
    *plen = len;
}

int meter_stats_csv(char *out, size_t cap, const meter_clock_t *c, uint32_t hz, const meter_span_t *session,
                    const meter_alarm_t *a, const meter_minutes_t *mm, const meter_ivl_t *part, int32_t part_tod)
{
    int len = 0;
    if (!cap) return 0;
    out[0] = 0;
    CSV_PUT("freq_mhz,%.4f\n", hz / 1e6);
    CSV_PUT("exported,%04d-%02d-%02d %02d:%02d:%02d\n", c->year, c->month, c->day, c->hour, c->minute, c->second);
    if (session->n) {
        CSV_PUT("session_min_dbfs,%.1f\n", (double)session->lo);
        CSV_PUT("session_avg_dbfs,%.1f\n", session->sum / session->n);
        CSV_PUT("session_max_dbfs,%.1f\n", (double)session->hi);
    }
    CSV_PUT("session_reads,%lu\n", (unsigned long)session->n);
    CSV_PUT("level_dbfs,%.1f\n", (double)a->level);
    CSV_PUT("level_side,%s\n", a->above ? "above" : "below");
    CSV_PUT("alarm,%s\n", a->on ? "on" : "off");
    CSV_PUT("time_past_level_s,%lu\n", (unsigned long)meter_alarm_secs(a));
    CSV_PUT("crossings,%lu\n", (unsigned long)a->trips);
    CSV_PUT("\nminute_start,min_dbfs,avg_dbfs,max_dbfs,reads\n");
    for (int i = mm->n - 1; i >= 0; i--) minute_row(out, cap, &len, meter_minutes_ago(mm, i));
    if (part && part->span.n) {
        const meter_span_t *p = &part->span;
        const meter_minute_t v = { p->lo, p->hi, (float)(p->sum / p->n), p->n, part_tod };
        minute_row(out, cap, &len, &v);
    }
    return len < (int)cap ? len : (int)cap - 1;
}
