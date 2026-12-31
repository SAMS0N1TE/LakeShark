/* See ls_dect_watch.h. */
#include "ls_dect_watch.h"

#include <math.h>
#include <string.h>

/* ---- receiving ------------------------------------------------------------ */

#define S_BITS 32
#define A_BITS 64
/* A reading counts for a burst from a little into it, while the filter fills,
   to a little before the end of the shortest full slot. */
#define LV_FROM 24
#define LV_TO 400
#define LV_AT 180

static uint64_t pos_at(int64_t us) { return us < 0 ? 0 : (uint64_t)us * 1152u / 1000u; }

void ls_dect_rx_begin(ls_dect_rx_t *r, int car, ls_dect_burst_fn out, void *ctx)
{
    memset(r, 0, sizeof(*r));
    r->car = (uint8_t)car;
    r->out = out;
    r->ctx = ctx;
}

static void hand(ls_dect_rx_t *r, int i)
{
    const ls_dect_burst_t b = {
        .a = r->wait[i].a, .ms = (uint32_t)(r->wait[i].pos / 1152u), .phase = (uint16_t)(r->wait[i].pos % LS_DECT_FRAME),
        .car = r->car, .dbm = r->wait[i].dbm < -127 ? LS_DECT_NO_DBM : (int8_t)lroundf(r->wait[i].dbm > 0 ? 0 : r->wait[i].dbm),
        .pp = r->wait[i].pp, .ok = ls_dect_ok(r->wait[i].a),
    };
    if (b.dbm == LS_DECT_NO_DBM && b.ok && r->aim <= r->pos) r->aim = r->wait[i].pos + LS_DECT_FRAME + LV_AT;
    r->nwait--;
    memmove(&r->wait[i], &r->wait[i + 1], (size_t)(r->nwait - i) * sizeof(r->wait[0]));
    r->out(r->ctx, &b);
}
static void level_to(ls_dect_rx_t *r, int i, uint64_t pos, float dbm)
{
    const uint64_t at = r->wait[i].pos;
    if (pos >= at + LV_FROM && pos <= at + LV_TO && dbm > r->wait[i].dbm) r->wait[i].dbm = dbm;
}
static void got(void *p, const ls_dect_sr_t *s, size_t bits)
{
    ls_dect_rx_t *r = p;
    const uint64_t end = r->pos + bits;
    if (end < S_BITS + A_BITS) return;
    if (r->nwait == (int)(sizeof(r->wait) / sizeof(r->wait[0]))) hand(r, 0);
    const int i = r->nwait++;
    r->wait[i].pos = end - S_BITS - A_BITS;
    r->wait[i].a = s->a;
    r->wait[i].pp = s->pp;
    r->wait[i].dbm = -200;
    for (unsigned k = 0; k < r->nlv && k < 8; k++) level_to(r, i, r->lv[k].pos, r->lv[k].dbm);
}

void ls_dect_rx_bits(ls_dect_rx_t *r, const uint8_t *d, size_t n, bool cut, int64_t end_us)
{
    const uint64_t bits = n * 8u, end = pos_at(end_us), start = end > bits ? end - bits : 0;
    if (!r->on || cut) {
        r->on = true;
        r->sr.need = 0;
        r->sr.w = 0;
        r->pos = start;
    /* The caller looks at its clock before it reads the bits, so a delay in
       between makes the bits look too early and never too late: the latest
       place a run was put is the right one. */
    } else if (start > r->pos) r->pos = start;
    ls_dect_feed(&r->sr, d, n, got, r);
    r->pos += bits;
    while (r->nwait && r->wait[0].pos + LV_TO + 200 < r->pos) hand(r, 0);
}

void ls_dect_rx_level(ls_dect_rx_t *r, float dbm, int64_t us)
{
    const uint64_t pos = pos_at(us);
    r->lv[r->nlv % 8].pos = pos;
    r->lv[r->nlv % 8].dbm = dbm;
    r->nlv = r->nlv + 1 >= 16 ? 8 : r->nlv + 1;
    for (int i = 0; i < r->nwait; i++) level_to(r, i, pos, dbm);
    if (pos + 60 >= r->aim) r->aim = 0;
}

int64_t ls_dect_rx_level_at(const ls_dect_rx_t *r) { return r->aim > r->pos ? (int64_t)(r->aim * 1000u / 1152u) : 0; }

void ls_dect_rx_end(ls_dect_rx_t *r) { while (r->nwait) hand(r, 0); }

/* ---- learning ------------------------------------------------------------- */

#define HALF ((int)(LS_DECT_FRAME / 2))
#define NEAR 150                        /* bits; two slots are 480 apart */

static int apart(uint16_t a, uint16_t b)
{
    const int d = (a + (int)LS_DECT_FRAME - b) % (int)LS_DECT_FRAME;
    return d > HALF ? (int)LS_DECT_FRAME - d : d;
}

void ls_dect_reset(ls_dect_watch_t *w)
{
    memset(w, 0, sizeof(*w));
    for (int i = 0; i < LS_DECT_CARS; i++) w->car[i].top = w->car[i].mean = LS_DECT_NO_DBM;
}

int ls_dect_find(const ls_dect_watch_t *w, uint64_t rfpi)
{
    for (int i = 0; i < w->nbase; i++) if (w->base[i].rfpi == rfpi) return i;
    return -1;
}

static int base_new(ls_dect_watch_t *w, uint64_t rfpi, uint32_t ms)
{
    if (w->nbase >= LS_DECT_BASES) { w->more = true; return -1; }
    ls_dect_base_t *b = &w->base[w->nbase];
    memset(b, 0, sizeof(*b));
    b->rfpi = rfpi;
    b->first_ms = b->last_ms = ms;
    b->dbm = b->best = b->visit = LS_DECT_NO_DBM;
    return w->nbase++;
}

static ls_dect_bearer_t *bearer_at(ls_dect_watch_t *w, int car, uint16_t phase, bool pp)
{
    ls_dect_bearer_t *q = NULL;
    int best = NEAR + 1;
    for (int i = 0; i < LS_DECT_BEARERS; i++) {
        ls_dect_bearer_t *k = &w->bearer[i];
        if (!k->used || k->car != car || k->pp != pp) continue;
        const int d = apart(k->phase, phase);
        if (d < best) { best = d; q = k; }
    }
    return q;
}
static ls_dect_bearer_t *bearer_new(ls_dect_watch_t *w)
{
    ls_dect_bearer_t *q = &w->bearer[0];
    for (int i = 0; i < LS_DECT_BEARERS; i++) {
        ls_dect_bearer_t *k = &w->bearer[i];
        if (!k->used) { q = k; break; }
        if ((int32_t)(k->last_ms - q->last_ms) < 0) q = k;
    }
    memset(q, 0, sizeof(*q));
    q->used = true;
    q->base = -1;
    q->dbm = q->level = LS_DECT_NO_DBM;
    return q;
}

static void learn(ls_dect_base_t *b, uint64_t t, uint16_t phase)
{
    int slot, cn;
    unsigned cars;
    uint16_t hlc;
    if (ls_dect_static(t, &slot, &cars, &cn)) {
        b->cars = (uint16_t)cars;
        b->has_cars = b->numbered = true;
        b->frame0 = (uint16_t)((phase + LS_DECT_FRAME - (uint32_t)slot * LS_DECT_SLOT) % LS_DECT_FRAME);
    } else if (ls_dect_caps(t, &hlc)) { b->hlc = hlc; b->has_caps = true; }
}

static void to_base(ls_dect_base_t *b, const ls_dect_burst_t *u, ls_dect_bearer_t *q)
{
    if (u->pp) {
        if (u->ms - b->pp_ms > LS_DECT_CALL_MS || !b->pp_run) { b->pp_run = 0; b->pp_first_ms = u->ms; }
        b->pp_run += 1 + q->early;
        b->pp_ms = u->ms;
        b->handset += 1 + q->early;
        q->early = 0;
        return;
    }
    b->bursts += 1 + q->early;
    q->early = 0;
    b->last_ms = u->ms;
    b->car = u->car;
    b->kind[ls_dect_ta(u->a)]++;
    if (b->numbered) b->frame0 = (uint16_t)((u->phase + LS_DECT_FRAME - (uint32_t)ls_dect_base_slot(b, u->phase) * LS_DECT_SLOT) % LS_DECT_FRAME);
    if (u->dbm != LS_DECT_NO_DBM) {
        if (u->dbm > b->visit) b->visit = u->dbm;
        if (u->dbm > b->best) b->best = u->dbm;
        if (b->dbm == LS_DECT_NO_DBM) b->dbm = u->dbm;
    }
    for (int i = 0; i < 2; i++) if (q->told[i]) { learn(b, q->told[i] - 1, q->told_at); q->told[i] = 0; }
    if (ls_dect_ta(u->a) == LS_DECT_QT) learn(b, ls_dect_tail(u->a), u->phase);
}

void ls_dect_burst(ls_dect_watch_t *w, const ls_dect_burst_t *u)
{
    if (u->car >= LS_DECT_CARS) return;
    ls_dect_car_t *c = &w->car[u->car];
    if (!u->ok) { c->bad++; return; }
    if (u->pp) { c->handset++; w->handset++; } else { c->bursts++; w->bursts++; }
    ls_dect_bearer_t *q = bearer_at(w, u->car, u->phase, u->pp);
    if (!q) { q = bearer_new(w); q->car = u->car; q->pp = u->pp; }
    q->phase = u->phase;
    q->last_ms = u->ms;
    q->n++;
    if (u->dbm > q->dbm) q->dbm = u->dbm;

    const uint64_t name = ls_dect_ta(u->a) == LS_DECT_NT ? ls_dect_tail(u->a) : 0;
    int b = -1;
    if (name) {
        b = ls_dect_find(w, name);
        /* A handset repeats the name of the base it talks to. It makes no
           entry of its own: the base itself has not been heard. */
        if (b < 0 && !u->pp) b = base_new(w, name, u->ms);
    }
    if (b < 0) b = q->base;
    if (b < 0 && u->pp) {               /* half a frame after the base's own */
        const ls_dect_bearer_t *o = bearer_at(w, u->car, (uint16_t)((u->phase + HALF) % LS_DECT_FRAME), false);
        if (o) b = o->base;
    }
    q->base = (int8_t)b;
    if (b >= 0) to_base(&w->base[b], u, q);
    else {
        q->early++;
        const uint64_t t = ls_dect_tail(u->a);
        const unsigned head = (unsigned)(t >> 36);
        if (!u->pp && ls_dect_ta(u->a) == LS_DECT_QT && (head <= 1 || head == 3)) {
            q->told[head == 3] = t + 1;
            if (head <= 1) q->told_at = u->phase;
        }
    }
}

void ls_dect_visit(ls_dect_watch_t *w, int car, uint32_t ms, int top, int mean, uint32_t now)
{
    if (car < 0 || car >= LS_DECT_CARS) return;
    ls_dect_car_t *c = &w->car[car];
    c->heard_ms += ms;
    c->last_ms = now;
    c->top = (int8_t)top;
    c->mean = (int8_t)mean;
    c->hist[c->visits++ % LS_DECT_HIST] = (int8_t)top;
    const uint32_t frames = ms / 10 ? ms / 10 : 1;
    for (int i = 0; i < LS_DECT_BEARERS; i++) {
        ls_dect_bearer_t *q = &w->bearer[i];
        if (!q->used || q->car != car) continue;
        if (!q->n && now - q->last_ms > LS_DECT_KEEP_MS) { q->used = false; continue; }
        const uint32_t p = q->n * 100u / frames;
        q->full = (uint8_t)(p > 100 ? 100 : q->n && !p ? 1 : p);
        q->level = q->dbm;
        q->n = 0;
        q->dbm = LS_DECT_NO_DBM;
    }
    for (int i = 0; i < w->nbase; i++) {
        ls_dect_base_t *b = &w->base[i];
        if (b->visit == LS_DECT_NO_DBM) continue;
        b->dbm = b->visit;
        b->hist[b->nhist++ % LS_DECT_HIST] = b->visit;
        b->visit = LS_DECT_NO_DBM;
    }
}

int ls_dect_base_slot(const ls_dect_base_t *b, uint16_t phase) { return b->numbered ? ls_dect_slot_at(phase, b->frame0) : -1; }

bool ls_dect_frame(const ls_dect_watch_t *w, uint16_t *frame0, int *base)
{
    int at = -1;
    for (int i = 0; i < w->nbase; i++)
        if (w->base[i].numbered && (at < 0 || w->base[i].bursts > w->base[at].bursts)) at = i;
    if (base) *base = at;
    *frame0 = 0;
    if (at >= 0) { *frame0 = w->base[at].frame0; return true; }
    uint32_t most = 0;
    for (int i = 0; i < w->nbase; i++) {
        if (w->base[i].bursts <= most) continue;
        for (int k = 0; k < LS_DECT_BEARERS; k++)
            if (w->bearer[k].used && !w->bearer[k].pp && w->bearer[k].base == i) { most = w->base[i].bursts; *frame0 = w->bearer[k].phase; break; }
    }
    return false;
}

bool ls_dect_in_call(const ls_dect_base_t *b, uint32_t now) { return b->pp_run >= 3 && now - b->pp_ms < LS_DECT_CALL_MS; }
