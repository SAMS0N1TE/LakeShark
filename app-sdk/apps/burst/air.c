/* See air.h. */
#include "air.h"

#define RUN_ON_US    1500000            /* pulses for longer than this, 5 ms or more apart, are not one message */
#define PULSE_EVERY  5000

void air_start(air_t *a, burst_level_t *lvl, uint32_t join_us)
{
    memset(a, 0, sizeof(*a));
    a->lvl = lvl;
    a->join_us = join_us;
    a->last = -1;
    a->t0 = -1;
    a->over_us = INT64_MAX;
    a->reading_us = burst_level_us(lvl);
    if (!a->reading_us) a->reading_us = 1;
    lap_due_init(&a->due, 6000);
}

/* A time as a count of readings. One is 51.2 us, say: whole microseconds would be
   out by a dozen after a tenth of a second. */
static int64_t readings(const air_t *a, int64_t us) { return us * a->lvl->rate / ((int64_t)a->lvl->filt * a->lvl->win * 1000000); }
static float hz_of(const air_t *a, float re, float im) { return re != 0 || im != 0 ? burst_level_hz(a->lvl, re, im) : 0; }

/* The readings of [start, start + len), without the pulses of others in it. A
   reading's place is counted back from the newest; a hole in the stream moves
   what lies before it, which a message shorter than one never sees. */
static void keep_shape(air_t *a, int who, int64_t start, uint32_t len, int own)
{
    air_sender_t *s = &a->s[who];
    const int id = a->due.s[who].id;
    if (s->id != id) { memset(s, 0, sizeof(*s)); s->id = id; }
    int64_t back = readings(a, a->t - start);
    const int64_t have = a->nread < AIR_RING ? a->nread : AIR_RING;
    if (back >= have) {                     /* longer than what is kept: the end of it */
        const int64_t less = (back - have + 1) * a->reading_us;
        if (less >= len) return;
        back = have - 1;
        len -= (uint32_t)less;
    }
    air_shape_t *p = &s->shape[s->head];
    s->head = (s->head + 1) % AIR_KEEP;
    if (s->n < AIR_KEEP) s->n++;
    p->t_us = start;
    p->len_us = len;
    const uint32_t from = a->nread - 1 - (uint32_t)back;
    uint32_t use = (uint32_t)readings(a, len) + 1;
    if (use > (uint32_t)back + 1) use = (uint32_t)back + 1;
    for (uint32_t c = 0; c < AIR_WIDE; c++) {
        const uint32_t lo = c * use / AIR_WIDE;
        uint32_t hi = (c + 1) * use / AIR_WIDE;
        if (hi <= lo) hi = lo + 1;
        uint8_t most = 0;
        for (uint32_t i = lo; i < hi && i < use; i++) {
            const uint32_t at = (from + i) % AIR_RING;
            if (a->whose[at] && a->whose[at] != own) continue;
            if (a->level[at] > most) most = a->level[at];
        }
        p->v[c] = most;
    }
}

static void news(air_t *a, int kind, int who, int missed)
{
    if (a->nnews == AIR_NEWS) { memmove(a->news, a->news + 1, sizeof(a->news[0]) * (AIR_NEWS - 1)); a->nnews--; }
    a->news[a->nnews++] = (air_news_t){ kind, who, missed, a->t };
}

/* A sender that got a place of its own brings its shapes along: they were the kind's. */
static void out(air_t *a, int64_t start, uint32_t len, int pulses, float peak, float hz, int own)
{
    const lap_due_event_t e = { .t_us = start, .len_us = len, .pulses = (uint16_t)(pulses > 65535 ? 65535 : pulses), .db = peak, .hz = hz };
    const int known = a->due.found;
    const int who = lap_due_add(&a->due, &e);
    a->count++;
    a->last = who;
    a->last_us = start;
    a->last_len_us = len;
    if (a->s[who].id != a->due.s[who].id) {
        /* new here: take the shapes of the kind it was found in, those at its own times */
        memset(&a->s[who], 0, sizeof(a->s[who]));
        a->s[who].id = a->due.s[who].id;
        if (a->due.found > known && a->due.s[who].count > 1)
            for (int i = 0; i < LAP_DUE_SENDERS; i++) {
                if (i == who || a->s[i].id != a->due.s[i].id || !a->s[i].id) continue;
                air_sender_t *from = &a->s[i], *to = &a->s[who];
                int kept = 0;
                static air_shape_t old[AIR_KEEP];
                const int n = from->n;
                for (int k = 0; k < n; k++) old[k] = from->shape[(from->head - n + k + 2 * AIR_KEEP) % AIR_KEEP];
                from->n = from->head = 0;
                for (int k = 0; k < n; k++) {
                    bool its = false;
                    for (unsigned b = 0; b < LAP_DUE_KEPT; b++) if (lap_due_at(&a->due.s[who], b) == old[k].t_us) its = true;
                    air_sender_t *x = its ? to : from;
                    x->shape[x->head] = old[k];
                    x->head = (x->head + 1) % AIR_KEEP;
                    if (x->n < AIR_KEEP) x->n++;
                    kept += its;
                }
                if (kept) break;
            }
    }
    if (own) keep_shape(a, who, start, len, own);
    if (a->s[who].gone) { a->s[who].gone = false; news(a, AIR_BACK, who, 0); }
}

static void finish(air_t *a, int i)
{
    air_open_t *o = &a->open[i];
    if (!o->run_on) {
        const int64_t len = o->end_us - o->start_us;
        out(a, o->start_us, (uint32_t)(len < 1 ? 1 : len), o->pulses, o->peak, hz_of(a, o->re, o->im), i + 1);
    }
    o->on = false;
}

/* The message a pulse belongs to: the one at its frequency, or a new one. A
   short pulse does not know its frequency well. */
static int whose(air_t *a, float hz, int seen)
{
    const float reach = seen * a->lvl->win >= 64 ? 8000 : 25000;
    int best = -1, spare = -1, oldest = 0;
    float least = reach;
    for (int i = 0; i < AIR_ONCE; i++) {
        const air_open_t *o = &a->open[i];
        if (!o->on) { spare = i; continue; }
        const float off = fabsf(hz_of(a, o->re, o->im) - hz);
        if (off < least) { least = off; best = i; }
        if (o->end_us < a->open[oldest].end_us) oldest = i;
    }
    if (best >= 0) return best;
    if (spare < 0) { finish(a, oldest); spare = oldest; }
    memset(&a->open[spare], 0, sizeof(a->open[0]));
    a->open[spare].peak = -200;
    return spare;
}

static __attribute__((noinline)) void over(air_t *a)
{
    a->over_us = INT64_MAX;
    for (int i = 0; i < AIR_ONCE; i++)
        if (a->open[i].on && a->open[i].end_us + (int64_t)a->join_us < a->over_us) a->over_us = a->open[i].end_us + (int64_t)a->join_us;
}

/* apart, so that a quiet reading does not save and load all the registers these two need */
static __attribute__((noinline)) void pulse(air_t *a, const burst_t *b)
{
    const float re = a->re - a->quiet_re * (float)a->seen, im = a->im - a->quiet_im * (float)a->seen, hz = hz_of(a, re, im);
    const int i = whose(a, hz, a->seen);
    air_open_t *o = &a->open[i];
    if (!o->on) { o->on = true; o->start_us = b->start_us; }
    o->pulses++;
    o->end_us = b->start_us + b->len_us;
    o->re += re;
    o->im += im;
    if (b->peak_db > o->peak) o->peak = b->peak_db;
    /* its readings are its own */
    const int64_t back = readings(a, a->t - b->start_us), n = readings(a, b->len_us);
    for (int64_t k = back; k >= 0 && k >= back - n; k--)
        if (k < AIR_RING && k < a->nread) a->whose[(a->nread - 1 - (uint32_t)k) % AIR_RING] = (uint8_t)(i + 1);
    if (o->run_on) { out(a, b->start_us, b->len_us, 1, b->peak_db, hz, i + 1); return; }
    if (o->npulse < AIR_PULSES) o->pulse[o->npulse++] = *b;
    if (o->pulses >= 8 && o->end_us - o->start_us > RUN_ON_US && o->end_us - o->start_us > (int64_t)o->pulses * PULSE_EVERY) {
        /* It never pauses: a beacon, a reader, a machine. Its pulses are the thing that repeats. */
        o->run_on = true;
        const float mean = hz_of(a, o->re, o->im);
        for (int k = 0; k < o->npulse; k++) out(a, o->pulse[k].start_us, o->pulse[k].len_us, 1, o->pulse[k].peak_db, mean, 0);
    }
}

static __attribute__((noinline)) void ended(air_t *a)
{
    for (int i = 0; i < AIR_ONCE; i++)
        if (a->open[i].on && a->t - a->open[i].end_us > (int64_t)a->join_us) finish(a, i);
    over(a);
}

void air_reading(air_t *a, int64_t t_us, float db, const float turn[2], bool before, const burst_det_t *d, const burst_t *b)
{
    if (a->t0 < 0) a->t0 = t_us;
    if (b) { pulse(a, b); over(a); }    /* it ended before this reading */
    a->t = t_us;
    const float up = (db - d->floor_db) * 2;
    a->level[a->nread % AIR_RING] = up < 0 ? 0 : up > 255 ? 255 : (uint8_t)up;
    a->whose[a->nread++ % AIR_RING] = 0;
    if (d->open) {
        if (!before || b) { a->re = a->im = 0; a->seen = 0; }
        a->re += turn[0];
        a->im += turn[1];
        a->seen++;
        return;
    }
    if (!d->pending) {
        a->quiet_re += (turn[0] - a->quiet_re) * 0.02f;
        a->quiet_im += (turn[1] - a->quiet_im) * 0.02f;
    }
    if (t_us > a->over_us) ended(a);
}

int air_patience(const lap_due_sender_t *s)
{
    const float f = (float)(s->missed + 1) / (float)(s->count + s->missed + 2);
    int m = 1;
    float p = f;
    while (p > 0.001f && m < 20) { p *= f; ++m; }
    return m < 3 ? 3 : m;
}

void air_watch(air_t *a)
{
    for (int i = 0; i < LAP_DUE_SENDERS; i++) {
        const lap_due_sender_t *s = &a->due.s[i];
        air_sender_t *x = &a->s[i];
        if (!s->id || !s->period_us || x->id != s->id || x->gone) continue;
        int missed;
        lap_due_next(s, a->t, &missed);
        if (missed < air_patience(s)) continue;
        x->gone = true;
        news(a, AIR_GONE, i, missed);
    }
}

const air_shape_t *air_shape(const air_t *a, int sender, int back)
{
    if (sender < 0 || sender >= LAP_DUE_SENDERS || !a->s[sender].id || a->s[sender].id != a->due.s[sender].id) return NULL;
    const air_sender_t *s = &a->s[sender];
    if (back < 0 || back >= s->n) return NULL;
    return &s->shape[(s->head - 1 - back + 2 * AIR_KEEP) % AIR_KEEP];
}

float air_alike(const air_shape_t *x, const air_shape_t *y)
{
    float best = 0;
    for (int off = -4; off <= 4; off++) {
        float mx = 0, my = 0, xx = 0, yy = 0, xy = 0;
        int n = 0;
        for (int i = 4; i < AIR_WIDE - 4; i++) { mx += x->v[i]; my += y->v[i+off]; n++; }
        mx /= (float)n; my /= (float)n;
        for (int i = 4; i < AIR_WIDE - 4; i++) {
            const float p = (float)x->v[i] - mx, q = (float)y->v[i+off] - my;
            xx += p*p; yy += q*q; xy += p*q;
        }
        /* two that stand level all the way through are the same shape */
        const float flat = 16.0f * (float)n;
        const float c = xx < flat && yy < flat ? 1 : xx > 0 && yy > 0 ? xy / sqrtf(xx * yy) : 0;
        if (c > best) best = c;
    }
    const float a = (float)x->len_us, b = (float)y->len_us;
    return best * (a < b ? a / b : b / a);
}
