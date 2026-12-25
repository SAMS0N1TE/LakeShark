/* SPDX-License-Identifier: GPL-3.0-only
 * See lap_due.h. */
#include "lap_due.h"
#include <math.h>
#include <string.h>

#define MIN_PERIOD 2000                 /* microseconds */
/* How many chains chance may give in a whole sitting. It is shared out over the
   searches, one at every time that comes, so the thousandth is as strict as all
   before it together. */
#define CHANCE     0.03f

void lap_due_init(lap_due_t *d, float apart_hz)
{
    memset(d, 0, sizeof(*d));
    d->apart_hz = apart_hz;
}

int64_t lap_due_at(const lap_due_sender_t *s, unsigned back)
{
    if (back >= s->n || back >= LAP_DUE_KEPT) return -1;
    return s->at[(s->n - 1 - back) % LAP_DUE_KEPT];
}

static uint32_t slack(uint32_t period, uint32_t wander)
{
    const uint32_t a = 3 * wander + 300 + period / 200, most = period / 8;
    return a > most ? most : a;
}

static bool alike(const lap_due_t *d, const lap_due_sender_t *s, const lap_due_event_t *e)
{
    const float len = (float)e->len_us, more = len > s->len_us ? len : s->len_us, off = fabsf(len - s->len_us);
    if (fabsf(e->hz - s->hz) > d->apart_hz) return false;
    if (off > 0.25f * more && off > 400) return false;
    const float p = (float)e->pulses;
    if (e->pulses && s->pulses > 0 && fabsf(p - s->pulses) > 2 + 0.2f * (p > s->pulses ? p : s->pulses)) return false;
    return fabsf(e->db - s->db) < 12;
}

static void heard(lap_due_sender_t *s, const lap_due_event_t *e)
{
    const float g = s->count < 7 ? 1.0f / (float)(s->count + 1) : 0.125f;
    s->len_us += g * ((float)e->len_us - s->len_us);
    s->pulses += g * ((float)e->pulses - s->pulses);
    s->db += g * (e->db - s->db);
    s->hz += g * (e->hz - s->hz);
    if (!s->count) s->first_us = e->t_us;
    s->count++;
    s->last_us = e->t_us;
    s->at[s->n++ % LAP_DUE_KEPT] = e->t_us;
}

/* The intervals of a kind, the shortest first. */
static int intervals(lap_due_t *d, const lap_due_sender_t *s)
{
    uint32_t *const v = d->work.gap;
    int n = 0;
    for (unsigned k = 0; k + 1 < LAP_DUE_KEPT && k + 1 < s->n; k++) {
        const int64_t dt = lap_due_at(s, k) - lap_due_at(s, k + 1);
        const uint32_t x = dt > UINT32_MAX ? UINT32_MAX : (uint32_t)dt;
        int i = n++;
        while (i > 0 && v[i-1] > x) { v[i] = v[i-1]; --i; }
        v[i] = x;
    }
    return n;
}
/* The middle half of them, when they agree. */
static void range_of(lap_due_t *d, lap_due_sender_t *s)
{
    const uint32_t *const v = d->work.gap;
    const int n = intervals(d, s);
    s->lo_us = s->hi_us = 0;
    if (n < 5) return;
    const uint32_t lo = v[n/4], hi = v[(3*n)/4], mid = v[n/2];
    if (hi - lo <= mid / 3) { s->lo_us = lo; s->hi_us = hi; }
}

static int room(lap_due_t *d, int64_t now)
{
    int worst = 0;
    float low = 1e30f;
    for (int i = 0; i < LAP_DUE_SENDERS; i++) {
        const lap_due_sender_t *s = &d->s[i];
        if (!s->id) { worst = i; break; }
        /* the one that says least: few times, long ago */
        const float age = (float)((double)(now - s->last_us) * 1e-6), worth = (float)s->count * (s->period_us ? 4.0f : 1.0f) / (30 + age);
        if (worth < low) { low = worth; worst = i; }
    }
    memset(&d->s[worst], 0, sizeof(d->s[0]));
    d->s[worst].id = ++d->found;
    return worst;
}

/* A chain through the newest time of a kind. Fills `in` with its members, newest
   first, and gives how many. */
static int chain(lap_due_t *d, const lap_due_sender_t *s, uint8_t *in, uint32_t *period, uint32_t *wander, uint32_t *empty, float *by_chance)
{
    const int have = s->n < LAP_DUE_KEPT ? (int)s->n : LAP_DUE_KEPT;
    if (have < 4) return 0;
    int64_t *const t = d->work.t;
    const int ng = intervals(d, s);
    const uint32_t mid = d->work.gap[ng/2];
    const double spread = ng >= 5 ? (double)(d->work.gap[(9*ng)/10] - d->work.gap[ng/10]) : 0;
    for (int k = 0; k < have; k++) t[k] = lap_due_at(s, (unsigned)k);
    const double whole = (double)(t[0] - t[have-1]);
    int best = 0, tried = 0;
    const float most = CHANCE / ((float)s->count * (float)(s->count + 1));
    float best_p = most;
    /* a close fit first, then one for a clock that is not so good */
    for (int fine = 1; fine >= 0; fine--) for (int i = 1; i < have; i++) for (int part = 1; part <= 3; part++) {
        const int64_t gap = (t[0] - t[i]) / part;
        if (gap < MIN_PERIOD || gap > UINT32_MAX || (double)gap < 1.2 * (double)s->len_us) continue;
        ++tried;
        const double T0 = (double)gap, tol = 300 + T0 / (fine ? 1000 : 100);
        double T = T0;
        uint8_t mine[LAP_DUE_KEPT];
        int n = 0, places = 0, at = 0;
        mine[n++] = 0;
        double off = 0;
        for (int j = 1; j < have; ) {
            /* the time nearest to the next places of the grid, counted from the last hit */
            const double back = (double)(t[at] - t[j]), m = (double)(int32_t)(back / T < 1000 ? back / T + 0.5 : 1000);
            if (m < 1) { ++j; continue; }
            if (m > 6) break;
            int hit = -1;
            double least = tol * (m > 1 ? 1.4 : 1);
            for (int k = j; k < have; k++) {
                const double x = (double)(t[at] - t[k]) - m * T;
                if (x > least) break;
                if (fabs(x) <= least) { least = fabs(x); hit = k; }
            }
            if (hit < 0) { ++j; continue; }
            places += (int)m;
            off += least;
            mine[n++] = (uint8_t)hit;
            at = hit;
            j = hit + 1;
            T = (double)(t[0] - t[at]) / places;            /* the longer the chain, the better the period is known */
            if (fabs(T - T0) > T0 / 50) break;
        }
        if (n < 4 || n * 10 < (places + 1) * 6) continue;
        /* Times thrown at random: how often does each place have one in reach? Two of
           the chain are free, they made the grid. */
        double dense = (double)have / whole * 2 * tol;
        /* times that already keep about this distance fall near its places more often */
        if (spread > 2 * tol && (double)mid > 0.7 * T && (double)mid < 1.4 * T && 2 * tol / spread > dense) dense = 2 * tol / spread;
        double p = (double)tried;
        for (int k = 2; k < n; k++) p *= (dense < 1 ? dense : 1) * (double)(places - k + 2) / (double)(k - 1);
        if (p > most) continue;
        /* more members, then the better odds; half the period fills half the places */
        if (n > best || (n == best && p < best_p)) {
            best = n;
            best_p = (float)p;
            for (int k = 0; k < n; k++) in[k] = mine[k];
            *period = (uint32_t)(T + 0.5);
            *wander = (uint32_t)(off / (n - 1));
            *empty = (uint32_t)(places + 1 - n);
            *by_chance = (float)p;
        }
    }
    return best;
}

/* A kind without the n times in `in`; free when none is left. */
static void take_out(lap_due_t *d, lap_due_sender_t *k, const uint8_t *in, int n)
{
    const int have = k->n < LAP_DUE_KEPT ? (int)k->n : LAP_DUE_KEPT;
    int64_t *const rest = d->work.rest;
    int nr = 0;
    for (int i = 0, j = 0; i < have; i++) {
        if (j < n && in[j] == i) { ++j; continue; }
        rest[nr++] = lap_due_at(k, (unsigned)i);
    }
    if (!nr) { memset(k, 0, sizeof(*k)); return; }
    k->n = 0;
    for (int i = nr - 1; i >= 0; i--) k->at[k->n++] = rest[i];
    k->count = (uint32_t)nr;
    k->first_us = rest[nr-1];
    k->last_us = rest[0];
    range_of(d, k);
}

int lap_due_add(lap_due_t *d, const lap_due_event_t *e)
{
    int who = -1;
    float least = 1;
    /* the one that is expected now */
    for (int i = 0; i < LAP_DUE_SENDERS; i++) {
        const lap_due_sender_t *s = &d->s[i];
        if (!s->id || !s->period_us || !alike(d, s, e)) continue;
        const int64_t since = e->t_us - s->last_us;
        const int64_t m = (since + s->period_us / 2) / s->period_us;
        if (m < 1 || m > 200) continue;
        const int64_t x = since - m * (int64_t)s->period_us;
        /* the period is only known so well, and that adds up over what was missed */
        const uint32_t reach = slack(s->period_us, s->wander_us) + (uint32_t)(m - 1) * (s->period_us / 400);
        const float off = (float)(double)(x < 0 ? -x : x) / (float)(reach < s->period_us / 5 ? reach : s->period_us / 5);
        if (off < least) { least = off; who = i; }
    }
    if (who >= 0) {
        lap_due_sender_t *s = &d->s[who];
        const int64_t since = e->t_us - s->last_us, m = (since + s->period_us / 2) / s->period_us;
        const float x = (float)(int32_t)(since - m * (int64_t)s->period_us);
        s->missed += (uint32_t)(m - 1);
        s->period_us += (uint32_t)(int32_t)(x / (float)(int32_t)m * 0.2f);     /* a float would not hold the microseconds of a minute */
        s->wander_us = (uint32_t)((float)s->wander_us + 0.2f * (fabsf(x) - (float)s->wander_us) + 0.5f);
        heard(s, e);
        return who;
    }
    /* a kind without a rhythm so far */
    float near = 1e30f;
    for (int i = 0; i < LAP_DUE_SENDERS; i++) {
        const lap_due_sender_t *s = &d->s[i];
        if (!s->id || s->period_us || !alike(d, s, e)) continue;
        const float off = fabsf(e->hz - s->hz) / (d->apart_hz > 1 ? d->apart_hz : 1) + fabsf(e->db - s->db) / 12;
        if (off < near) { near = off; who = i; }
    }
    if (who < 0) {
        who = room(d, e->t_us);
        lap_due_sender_t *s = &d->s[who];
        s->len_us = (float)e->len_us; s->pulses = e->pulses; s->db = e->db; s->hz = e->hz;
        heard(s, e);
        return who;
    }
    lap_due_sender_t *k = &d->s[who];
    heard(k, e);
    uint8_t in[LAP_DUE_KEPT];
    uint32_t period = 0, wander = 0, empty = 0;
    float odds = 0;
    /* a busy kind (every pulse of something that never stops) is searched at every eighth time */
    const int n = k->count > LAP_DUE_KEPT && (k->count & 7) ? 0 : chain(d, k, in, &period, &wander, &empty, &odds);
    if (n) {
        /* one that was away and starts anew, at other times: it keeps its place */
        for (int i = 0; i < LAP_DUE_SENDERS; i++) {
            lap_due_sender_t *s = &d->s[i];
            const int64_t from = lap_due_at(k, in[n-1]);
            if (!s->id || !s->period_us || !alike(d, s, e) || from - s->last_us < 3 * (int64_t)s->period_us) continue;
            if (fabsf((float)s->period_us - (float)period) > (float)period * 0.01f) continue;
            s->missed += (uint32_t)((from - s->last_us) / s->period_us) + empty;
            s->count += (uint32_t)n;
            s->period_us = period;
            s->wander_us = wander;
            for (int j = n - 1; j >= 0; j--) s->at[s->n++ % LAP_DUE_KEPT] = lap_due_at(k, in[j]);
            s->last_us = e->t_us;
            take_out(d, k, in, n);
            return i;
        }
        const int have = k->n < LAP_DUE_KEPT ? (int)k->n : LAP_DUE_KEPT;
        int64_t *const mine = d->work.mine;
        for (int i = 0; i < n; i++) mine[i] = lap_due_at(k, in[i]);
        lap_due_sender_t *s = k;
        int at = who;
        if (n < have) {                       /* the others stay a kind of their own */
            d->work.was = *k;
            at = room(d, e->t_us);
            s = &d->s[at];
            const int id = s->id;
            *s = d->work.was;
            s->id = id;
            if (at != who) take_out(d, k, in, n);
        }
        s->n = 0;
        for (int i = n - 1; i >= 0; i--) s->at[s->n++] = mine[i];
        s->count = (uint32_t)n;
        s->first_us = mine[n-1];
        s->last_us = mine[0];
        s->period_us = period;
        s->wander_us = wander;
        s->missed = empty;
        s->lo_us = s->hi_us = 0;
        s->chance = odds;
        return at;
    }
    range_of(d, k);
    return who;
}

int64_t lap_due_next(const lap_due_sender_t *s, int64_t now, int *missed)
{
    if (missed) *missed = 0;
    if (!s->period_us) return -1;
    const int64_t late = 3 * (int64_t)s->wander_us + s->period_us / 50, since = now - s->last_us - late;
    const int64_t gone = since > 0 ? since / s->period_us : 0;
    if (missed) *missed = gone > 9999 ? 9999 : (int)gone;
    return s->last_us + (gone + 1) * (int64_t)s->period_us;
}
