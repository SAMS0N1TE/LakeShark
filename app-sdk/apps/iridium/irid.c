/* See irid.h. */
#include "irid.h"
#include <math.h>
#include <string.h>

void irid_clear(irid_t *r) { memset(r, 0, sizeof(*r)); }
bool irid_start(irid_t *r, uint32_t rate_hz, uint32_t center_hz, float over_db)
{
    r->held = r->run = 0;
    r->blocks = 0;
    r->synced = false;
    memset(r->floor, 0, sizeof(r->floor));
    memset(r->seen, 0, sizeof(r->seen));
    /* Two milliseconds a look: the plain start of a burst lasts 2.56. */
    for (r->n = 64; r->n < LAP_FFT_MAX && (float)r->n * 1.5f < (float)rate_hz * 0.002f; r->n *= 2) {}
    r->hop = r->n / 2;
    r->rate = (float)rate_hz;
    r->bin_hz = r->rate / (float)r->n;
    r->zero = (float)r->n / 2 + (float)((int32_t)(IRID_RING_HZ - center_hz)) / r->bin_hz;
    r->lo = (int)(r->zero - IRID_REACH_HZ / r->bin_hz);
    r->hi = (int)(r->zero + IRID_REACH_HZ / r->bin_hz);
    if (r->lo < 4) r->lo = 4;
    if (r->hi > r->n - 5) r->hi = r->n - 5;
    r->over = powf(10, over_db / 10);
    return rate_hz >= 60000 && r->hi - r->lo > 40 && lap_fft_init(&r->fft, r->n);
}

static void ended(irid_t *r)
{
    /* One to four looks long: the start of a burst. Longer is a carrier. */
    if (r->run >= 1 && r->run <= 4) irid_burst(r, r->run_t, r->run_hz, r->run_snr);
    else if (r->run > 4) r->steady++;
    r->run = 0;
}
static void look(irid_t *r)
{
    lap_fft_power(&r->fft, r->iq, r->p);
    const float *p = r->p;
    r->blocks++;
    const int settle = 200;                     /* looks that only learn the noise */
    int top = 0;
    float best = 0;
    for (int k = r->lo; k <= r->hi; k++) {
        float *f = &r->floor[k];
        if (r->blocks <= (uint32_t)settle) *f += (p[k] - *f) / (float)r->blocks;
        else {
            const float q = p[k] / (*f + 1e-20f);
            if (q > best) { best = q; top = k; }
            *f += ((q > 4 ? 4 * *f : p[k]) - *f) / 500;      /* a burst moves it little, a carrier that stays is taken in */
        }
        r->seen[k] = p[k] > r->seen[k] ? p[k] : r->seen[k] * 0.994f + *f * 0.006f;
    }
    if (r->blocks <= (uint32_t)settle) return;
    bool tone = best > r->over;
    if (tone) {                                 /* all in one place: data is spread over fifty times that */
        float in = 0, all = 0;
        for (int k = top - 10; k <= top + 10; k++) {
            if (k < 0 || k >= r->n) continue;
            const float e = fmaxf(0, p[k] - r->floor[k >= r->lo && k <= r->hi ? k : top]);
            all += e;
            if (k >= top - 2 && k <= top + 2) in += e;
        }
        tone = in > 0.8f * all;
    }
    if (r->run && (!tone || (top - r->run_at > 1 || r->run_at - top > 1))) ended(r);
    if (!tone) return;
    if (!r->run++) { r->run_p = 0; r->run_t = (float)r->t; }
    r->run_at = top;
    if (p[top] > r->run_p) {
        r->run_p = p[top];
        r->run_hz = (lap_fft_top(p, r->n, top) - r->zero) * r->bin_hz;
        r->run_snr = lap_fft_db(best);
    }
}
void irid_feed(irid_t *r, const int16_t *iq, int pairs, double seconds, bool gap)
{
    if (!r->fft.n) return;
    if (gap || !r->synced) { r->held = 0; r->synced = true; }
    for (int i = 0; i < pairs;) {
        int m = r->n - r->held;
        if (m > pairs - i) m = pairs - i;
        memcpy(r->iq + 2 * r->held, iq + 2 * i, (size_t)m * 4);
        r->held += m; i += m;
        if (r->held < r->n) break;
        r->t = seconds + (double)((float)i / r->rate);
        look(r);
        memmove(r->iq, r->iq + 2 * r->hop, (size_t)(r->n - r->hop) * 4);
        r->held = r->n - r->hop;
    }
}

const irid_burst_t *irid_ago(const irid_t *r, int back)
{
    if (back < 0 || back >= IRID_LOG || (uint32_t)back >= r->bursts) return NULL;
    return &r->log[(r->bursts - 1 - (uint32_t)back) % IRID_LOG];
}
int irid_rate(const irid_t *r, float now, float seconds)
{
    int n = 0;
    for (const irid_burst_t *b; (b = irid_ago(r, n)) && b->t > now - seconds;) n++;
    return n;
}
float irid_floor_db(const irid_t *r)
{
    float s = 0;
    for (int k = r->lo; k <= r->hi; k++) s += r->floor[k];
    return lap_fft_db(s / (float)(r->hi - r->lo + 1));
}

/* Where this satellite should be heard at t, and how far off that may be. */
static float expect(const irid_sat_t *s, float t, float *give)
{
    if (s->fitted) {
        float f;
        lap_pass_at(&s->fit, t, NULL, NULL, &f);
        *give = 500 + 25 * (t - s->last);
        return f + s->fit.offset_hz;
    }
    /* Falling, by 400 Hz a second at the very most. */
    const float dt = t - s->last;
    float slope = -60;
    int k = s->n - 1;
    while (k > 0 && s->last - s->o[k].t < 15) k--;
    if (k >= 0 && s->last - s->o[k].t > 5) slope = (s->last_hz - s->o[k].hz) / (s->last - s->o[k].t);
    if (slope > 0) slope = 0;
    if (slope < -400) slope = -400;
    *give = 400 + 60 * dt;
    return s->last_hz + slope * dt;
}
void irid_burst(irid_t *r, float t, float hz, float snr)
{
    irid_sat_t *own = NULL, *spare = NULL;
    float best = 1e9f;
    for (int i = 0; i < IRID_SATS; i++) {
        irid_sat_t *s = &r->sat[i];
        if (!s->id) { if (!spare) spare = s; continue; }
        float give;
        const float off = fabsf(hz - expect(s, t, &give));
        if (t - s->last < 100 && off < give && off < best) { best = off; own = s; }
    }
    if (!own && spare) {
        own = spare;
        memset(own, 0, sizeof(*own));
        own->id = -1 - (int)(r->bursts & 0xffff);       /* no number until it called four times */
        own->first = t;
        own->gap = 1;
    }
    r->log[r->bursts++ % IRID_LOG] = (irid_burst_t){ t, hz, snr, own ? own->id : 0 };
    if (!own) return;
    if (++own->bursts == 4) {
        const int was = own->id;
        own->id = ++r->ids;
        for (int i = 0; i < IRID_LOG; i++) if (r->log[i].sat == was) r->log[i].sat = own->id;
    }
    own->last = t;
    own->last_hz = hz;
    if (snr > own->best) own->best = snr;
    if (own->n && t - own->o[own->n - 1].t < own->gap) return;
    if (own->n == IRID_OBS) {                   /* full: every other one goes */
        for (int i = 0; i < IRID_OBS / 2; i++) own->o[i] = own->o[2 * i];
        own->n = IRID_OBS / 2;
        own->gap *= 2;
    }
    own->o[own->n++] = (lap_pass_obs_t){ t, hz };
}

float irid_ready(const irid_sat_t *s)
{
    if (s->fitted) return 1;
    const float a = (float)s->bursts / 12, b = (s->last - s->first) / 90;
    const float f = a < b ? a : b;
    return f > 0.95f ? 0.95f : f;
}
static void fit(irid_t *r, irid_sat_t *s, float now)
{
    s->tried = now;
    s->tried_n = s->n;
    static lap_pass_obs_t o[IRID_OBS];
    const float known = r->offset_known ? r->offset : 0;
    for (int i = 0; i < s->n; i++) o[i] = (lap_pass_obs_t){ s->o[i].t, s->o[i].hz - known };
    lap_pass_t p;
    /* A radio whose error is known from an earlier pass may drift by 1 kHz. */
    if (!lap_pass_fit(o, s->n, IRID_RING_HZ, LAP_PASS_IRIDIUM_KM, r->offset_known ? 1000 : 18000, &p)) return;
    p.offset_hz += known;
    const bool good = p.sure && s->bursts >= 8 && p.used * 5 >= (s->n < LAP_PASS_READINGS ? s->n : LAP_PASS_READINGS) * 4;
    if (good || !s->fitted) s->fit = p;
    if (good) s->fitted = true;
}
static void finish(irid_t *r, irid_sat_t *s)
{
    irid_pass_t *v = &r->over_now;
    memset(v, 0, sizeof(*v));
    v->bursts = (uint16_t)s->bursts;
    v->best = (uint8_t)s->best;
    v->seconds = (uint16_t)(s->last - s->first);
    /* Lost long before it was nearest: that would be a guess. */
    v->sure = s->fitted && s->fit.t0 < s->last + 60;
    v->t0 = v->sure ? s->fit.t0 : (s->first + s->last) / 2;
    if (!v->sure) return;
    v->km = (uint16_t)s->fit.near_km; v->km_err = (uint16_t)s->fit.near_err;
    v->top = (uint8_t)s->fit.top_deg; v->top_err = (uint8_t)s->fit.top_err;
    /* Heard on both sides of its nearest: the middle is this radio's error. */
    if (s->first < s->fit.t0 - 30 && s->last > s->fit.t0 + 30) {
        r->offset = r->offset_known ? (r->offset + s->fit.offset_hz) / 2 : s->fit.offset_hz;
        r->offset_known = true;
    }
}
int irid_tick(irid_t *r, float now)
{
    int work = -1;
    float oldest = 1e9f;
    for (int i = 0; i < IRID_SATS; i++) {
        irid_sat_t *s = &r->sat[i];
        if (!s->id) continue;
        if (s->fitted && !s->told && now >= s->fit.t0) {
            s->told = true;
            /* Did the one that was foretold come? */
            if (r->next_err > 0 && fabsf(s->fit.t0 - r->next_t) < 90) r->spacing = IRID_FOLLOW_S + s->fit.t0 - r->next_t;
            if (now - s->fit.t0 < 20) {
                r->next_t = s->fit.t0 + (r->spacing > 0 ? r->spacing : IRID_FOLLOW_S);
                r->next_err = 20 + s->fit.t0_err;
                r->nearest = s->id;
                return IRID_NEAREST;
            }
        }
        const float quiet = now - s->last;
        if (quiet > 100 || (s->bursts < 4 && quiet > 30)) {
            const bool real = s->fitted || (s->bursts >= 8 && s->last - s->first > 30);
            if (s->fitted && s->fit.t0 <= now && s->fit.t0 < s->last + 60) { r->next_t = s->fit.t0 + (r->spacing > 0 ? r->spacing : IRID_FOLLOW_S); r->next_err = 20 + s->fit.t0_err; }
            if (real) finish(r, s);
            s->id = 0;
            if (real) return IRID_OVER;
            continue;
        }
        if (s->n >= 6 && s->last - s->first >= 20 && s->n != s->tried_n && now - s->tried > 3 && s->tried < oldest) { oldest = s->tried; work = i; }
    }
    if (r->next_err > 0 && now > r->next_t + 120) {     /* it was not heard: the one after it, less surely */
        r->next_t += r->spacing > 0 ? r->spacing : IRID_FOLLOW_S;
        r->next_err += 40;
        if (r->next_err > 150) r->next_err = 0;
    }
    if (work >= 0) fit(r, &r->sat[work], now);
    return IRID_NONE;
}
bool irid_since(const irid_pass_t *v, uint32_t now, uint32_t *seconds)
{
    if (!v->when || v->when > now) return false;
    *seconds = now - v->when;
    return true;
}
const irid_sat_t *irid_best(const irid_t *r, float now)
{
    const irid_sat_t *b = NULL;
    float score = 1e9f;
    for (int i = 0; i < IRID_SATS; i++) {
        const irid_sat_t *s = &r->sat[i];
        if (s->id <= 0) continue;
        const float to = s->fit.t0 - now, q = s->fitted ? (to < 0 ? -4 * to : to) : 5000 - (float)s->bursts;
        if (q < score) { score = q; b = s; }
    }
    return b;
}
