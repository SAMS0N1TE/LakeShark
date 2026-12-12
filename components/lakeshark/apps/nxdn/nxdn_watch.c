#include "nxdn_watch.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nxdn_symsync.h"

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#define NXDN_WORK EXT_RAM_BSS_ATTR
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
#define LOCK() portENTER_CRITICAL(&s_lock)
#define UNLOCK() portEXIT_CRITICAL(&s_lock)
#else
#define NXDN_WORK
#define LOCK() do { } while (0)
#define UNLOCK() do { } while (0)
#endif

#define HIST 512u
#define PEND 8
#define HUNT_RHO 0.80f
#define GRAY_RHO 0.50f
#define KEEP_RHO 0.45f
#define SOFT_GAIN 36.0f
#define MAX_MISS 4
#define SPAN (NXDN_FSW_SYMS + NXDN_BODY_SYMS)
#define DC_HALF 16
#define DC_TRACK 0.0625f
#define RETIME 5
#define REFINE 3
#define SEG 24
#define SPS 10.0f
#define LAG 2u

static const float RRC[51] = {
     0.008296182f,  0.009814062f,  0.010336751f,  0.009666932f,  0.007721221f,  0.004553221f,
     0.000364146f, -0.004501144f, -0.009573439f, -0.014292968f, -0.018055279f, -0.020265396f,
    -0.020395366f, -0.018039707f, -0.012963163f, -0.005135712f,  0.005249236f,  0.017775984f,
     0.031827811f,  0.046627161f,  0.061291724f,  0.074901745f,  0.086572703f,  0.095526880f,
     0.101157307f,  0.103078214f,  0.101157307f,  0.095526880f,  0.086572703f,  0.074901745f,
     0.061291724f,  0.046627161f,  0.031827811f,  0.017775984f,  0.005249236f, -0.005135712f,
    -0.012963163f, -0.018039707f, -0.020395366f, -0.020265396f, -0.018055279f, -0.014292968f,
    -0.009573439f, -0.004501144f,  0.000364146f,  0.004553221f,  0.007721221f,  0.009666932f,
     0.010336751f,  0.009814062f,  0.008296182f,
};

static const int8_t FSW[NXDN_FSW_SYMS] = {-3, 1, -3, 3, -3, -3, 3, 3, -1, 3};

typedef struct {
    uint32_t at, base;
    float shift;
    int8_t pol;
    bool grid, synced, strong;
} pend_t;

typedef struct {
    nxdn_symsync_t ss;
    float fir[51];
    unsigned fir_at, half;
    float pair;
    float y[HIST];
    float rho[HIST];
    uint32_t sat[HIST];
    float sfr[HIST];
    uint32_t n, last;
    pend_t pend[PEND];
    unsigned npend;
    int8_t pol;
    bool locked, decim;
    unsigned miss;
    uint32_t syncs, frames, flywheel, unlocks, frame_at;
    uint16_t baud;
    nxdn_rx_t rx;
} lane_t;

static NXDN_WORK lane_t s_lane[2];
static NXDN_WORK nxdn_watch_t s_pub;
static NXDN_WORK int8_t s_soft[2 * NXDN_BODY_SYMS];
static NXDN_WORK float s_y[SPAN];
static NXDN_WORK float s_dc[SPAN];
static NXDN_WORK float s_res[SPAN + 1];
static NXDN_WORK int8_t s_q[SPAN];
static NXDN_WORK nxdn_rx_t s_try;
static NXDN_WORK uint8_t s_hold[4][NXDN_VCW_DIBITS];
static unsigned s_held;
static bool s_started, s_any;
static unsigned s_active;
static uint32_t s_audio, s_muted, s_call_sym, s_call_start;
static nxdn_pcm_fn s_pcm;
static void *s_pcm_ctx;

static void on_voice(void *ctx, const uint8_t d[NXDN_VCW_DIBITS])
{
    lane_t *l = (lane_t *)ctx;
    const bool clear = l->rx.call_live && l->rx.call.cipher == 0;
    if (clear) s_audio++;
    else s_muted++;
    if (s_pcm) s_pcm(d, clear, s_pcm_ctx);
}

static void hold_voice(void *ctx, const uint8_t d[NXDN_VCW_DIBITS])
{
    (void)ctx;
    if (s_held < 4) memcpy(s_hold[s_held++], d, NXDN_VCW_DIBITS);
}

static void commit(lane_t *l)
{
    s_try.voice = l->rx.voice;
    s_try.ctx = l->rx.ctx;
    l->rx = s_try;
    for (unsigned i = 0; i < s_held; i++) on_voice(l, s_hold[i]);
    s_held = 0;
}

static void lane_reset(lane_t *l, bool decim)
{
    memset(l, 0, sizeof(*l));
    nxdn_symsync_reset(&l->ss, SPS);
    l->decim = decim;
    l->baud = decim ? 2400 : 4800;
    l->rx.voice = on_voice;
    l->rx.ctx = l;
    nxdn_rx_reset(&l->rx);
}

void nxdn_watch_reset(void)
{
    LOCK();
    lane_reset(&s_lane[0], true);
    lane_reset(&s_lane[1], false);
    memset(&s_pub, 0, sizeof(s_pub));
    s_pub.rx.ran = -1;
    s_any = false;
    s_active = 0;
    s_audio = s_muted = s_call_sym = s_call_start = 0;
    s_started = true;
    UNLOCK();
}

void nxdn_watch_on_voice(nxdn_pcm_fn fn, void *ctx)
{
    s_pcm = fn;
    s_pcm_ctx = ctx;
}

static float slice(float v)
{
    return v > 2.0f ? 3.0f : v > 0.0f ? 1.0f : v > -2.0f ? -1.0f : -3.0f;
}

static float fsw_rho_of(const float *y, int8_t pol)
{
    float m = 0.0f;
    for (int i = 0; i < NXDN_FSW_SYMS; i++) m += y[i];
    m *= 1.0f / NXDN_FSW_SYMS;
    float c = 0.0f, e = 0.0f;
    for (int i = 0; i < NXDN_FSW_SYMS; i++) {
        c += (float)(FSW[i] * pol) * (y[i] - m);
        e += (y[i] - m) * (y[i] - m);
    }
    return e > 0.0f ? c / sqrtf(74.0f * e) : 0.0f;
}

static bool fsw_fit(const float *y, int8_t pol, float *gain, float *off)
{
    float sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int i = 0; i < NXDN_FSW_SYMS; i++) {
        const float q = (float)(FSW[i] * pol);
        sx += q; sy += y[i]; sxx += q * q; sxy += q * y[i];
    }
    const float d = (float)NXDN_FSW_SYMS * sxx - sx * sx;
    if (d <= 0.0f) return false;
    *gain = ((float)NXDN_FSW_SYMS * sxy - sx * sy) / d;
    *off = (sy - *gain * sx) / (float)NXDN_FSW_SYMS;
    return *gain > 0.0f;
}

static int fsw_errors(const float *y, int8_t pol)
{
    float a, b;
    if (!fsw_fit(y, pol, &a, &b)) return NXDN_FSW_SYMS;
    int e = 0;
    for (int i = 0; i < NXDN_FSW_SYMS; i++)
        if (slice((y[i] - b) / a * (float)pol) != (float)FSW[i]) e++;
    return e;
}

static void recent(const lane_t *l, uint32_t end, float *out)
{
    for (int i = 0; i < NXDN_FSW_SYMS; i++) out[i] = l->y[(end - NXDN_FSW_SYMS + (uint32_t)i) & (HIST - 1u)];
}

static float sample_at(const lane_t *l, uint32_t k, float shift)
{
    const unsigned j = k & (HIST - 1u);
    return nxdn_symsync_sample(&l->ss, l->sat[j], l->sfr[j] + shift);
}

static float even_at(const lane_t *l, uint32_t from, int i, float shift)
{
    return sample_at(l, from, shift + (float)i * SPS);
}

static float retime(const lane_t *l, const pend_t *p)
{
    const uint32_t from = p->at - NXDN_FSW_SYMS;
    float best = -2.0f, bt = p->shift;
    for (int t = -RETIME; t <= RETIME; t++) {
        const float sh = p->shift + (float)t;
        float w[NXDN_FSW_SYMS];
        for (int i = 0; i < NXDN_FSW_SYMS; i++) w[i] = even_at(l, from, i, sh);
        const float r = fsw_rho_of(w, p->pol) - 0.002f * (float)(t < 0 ? -t : t);
        if (r > best) {
            best = r;
            bt = sh;
        }
    }
    for (int i = 0; i < SPAN; i++) s_y[i] = even_at(l, from, i, bt);
    return bt;
}

static float fit_error(const lane_t *l, uint32_t from, int lo, int hi, float shift, float inv)
{
    float e = 0.0f;
    for (int i = lo; i < hi; i++) {
        const float v = (even_at(l, from, i, shift) - s_dc[i]) * inv;
        const float d = v - slice(v);
        e += d * d;
    }
    return e;
}

static int best_shift(const lane_t *l, uint32_t from, int lo, int hi, float base, float inv)
{
    float best = 0.0f;
    int bs = 0;
    for (int t = -REFINE; t <= REFINE; t++) {
        const float e = fit_error(l, from, lo, hi, base + (float)t, inv);
        if (t == -REFINE || e < best) {
            best = e;
            bs = t;
        }
    }
    return bs;
}

static bool refine(const lane_t *l, const pend_t *p, float bt, float a)
{
    const uint32_t from = p->at - NXDN_FSW_SYMS;
    const float inv = 1.0f / a;
    const float base = bt + (float)best_shift(l, from, 0, SPAN, bt, inv);
    float sc = 0.0f, st = 0.0f, scc = 0.0f, sct = 0.0f;
    int n = 0;
    for (int lo = 0; lo < SPAN; lo += SEG, n++) {
        const int hi = lo + SEG < SPAN ? lo + SEG : SPAN;
        const float c = 0.5f * (float)(lo + hi) - 0.5f * (float)SPAN;
        const float t = (float)best_shift(l, from, lo, hi, base, inv);
        sc += c; st += t; scc += c * c; sct += c * t;
    }
    const float d = (float)n * scc - sc * sc;
    float m = d > 0.0f ? ((float)n * sct - sc * st) / d : 0.0f;
    const float lim = (float)(2 * REFINE) / (float)SPAN;
    m = m > lim ? lim : m < -lim ? -lim : m;
    const float k = (st - m * sc) / (float)n;
    if (base == bt && fabsf(k) + fabsf(m) * 0.5f * (float)SPAN < 0.5f) return false;
    for (int i = 0; i < SPAN; i++) s_y[i] = even_at(l, from, i, base + k + m * ((float)i - 0.5f * (float)SPAN));
    return true;
}

static bool calibrate(int8_t pol, float *gain)
{
    float a, b;
    if (!fsw_fit(s_y, pol, &a, &b)) return false;
    for (int i = 0; i < SPAN; i++) {
        const float q = i < NXDN_FSW_SYMS ? (float)(FSW[i] * pol) : slice((s_y[i] - b) / a);
        s_dc[i] = b;
        if (i >= NXDN_FSW_SYMS) b += DC_TRACK * (s_y[i] - a * q - b);
    }
    for (int pass = 0; pass < 3; pass++) {
        float sqy = 0.0f, sqq = 0.0f;
        for (int i = 0; i < SPAN; i++) {
            const float q = i < NXDN_FSW_SYMS ? (float)(FSW[i] * pol) : slice((s_y[i] - s_dc[i]) / a);
            s_q[i] = (int8_t)q;
            sqy += q * (s_y[i] - s_dc[i]);
            sqq += q * q;
        }
        if (!(sqy > 0.0f)) break;
        a = sqy / sqq;
        float run = 0.0f;
        for (int i = 0; i < SPAN; i++) {
            s_res[i] = run;
            run += s_y[i] - a * (float)s_q[i];
        }
        s_res[SPAN] = run;
        for (int i = 0; i < SPAN; i++) {
            const int lo = i - DC_HALF < 0 ? 0 : i - DC_HALF;
            const int hi = i + DC_HALF + 1 > SPAN ? SPAN : i + DC_HALF + 1;
            s_dc[i] = (s_res[hi] - s_res[lo]) / (float)(hi - lo);
        }
    }
    *gain = a;
    return true;
}

static unsigned frame(lane_t *l, const pend_t *p)
{
    const float bt = retime(l, p);
    float a;
    if (!calibrate(p->pol, &a)) return 0;
    if (refine(l, p, bt, a) && !calibrate(p->pol, &a)) return 0;
    const float inv = 1.0f / a;
    for (int i = 0; i < NXDN_BODY_SYMS; i++) {
        const int k = NXDN_FSW_SYMS + i;
        const float v = (s_y[k] - s_dc[k]) * inv * (float)p->pol;
        float hi = -v * SOFT_GAIN, lo = (fabsf(v) - 2.0f) * SOFT_GAIN;
        hi = hi > 127.0f ? 127.0f : hi < -127.0f ? -127.0f : hi;
        lo = lo > 127.0f ? 127.0f : lo < -127.0f ? -127.0f : lo;
        s_soft[2 * i] = (int8_t)lrintf(hi);
        s_soft[2 * i + 1] = (int8_t)lrintf(lo);
    }
    s_try = l->rx;
    s_try.voice = hold_voice;
    s_try.ctx = NULL;
    s_held = 0;
    return nxdn_rx_frame(&s_try, s_soft);
}

static void publish(unsigned li)
{
    lane_t *l = &s_lane[li];
    LOCK();
    s_pub.rx = l->rx;
    s_pub.rx.voice = NULL;
    s_pub.rx.ctx = NULL;
    s_pub.rate = l->baud == 2400 ? 4800 : 9600;
    s_pub.locked = l->locked;
    s_pub.inverted = l->pol < 0;
    s_pub.syncs = l->syncs;
    s_pub.frames = l->frames;
    s_pub.flywheel = l->flywheel;
    s_pub.unlocks = s_lane[0].unlocks + s_lane[1].unlocks;
    s_pub.audio = s_audio;
    s_pub.muted = s_muted;
    s_pub.symbols = l->n;
    s_pub.live = l->rx.call_live;
    s_pub.call_ms = l->rx.call_live ? (uint32_t)((uint64_t)(l->n - s_call_start) * 1000u / l->baud) : 0;
    s_pub.quiet_ms = (uint32_t)((uint64_t)(l->n - l->frame_at) * 1000u / l->baud);
    UNLOCK();
}

static void unlock(lane_t *l)
{
    l->locked = false;
    l->miss = 0;
    l->rx.sf_next = -1;
}

static void got_frame(lane_t *l, unsigned li, const pend_t *p)
{
    if (p->grid && (!l->locked || p->base != l->last)) return;
    const bool was_live = l->rx.call_live;
    const unsigned got = frame(l, p);
    const bool strong_crc = (got & (NXDN_GOT_FACCH | NXDN_GOT_CAC | NXDN_GOT_UDCH)) != 0;
    const bool good = strong_crc || ((got & NXDN_GOT_SACCH) && (p->strong || p->grid));
    if (good || (p->grid && l->locked)) commit(l);
    s_held = 0;
    if (good || (p->grid && p->synced && (got & NXDN_GOT_LICH))) {
        l->locked = true;
        l->miss = 0;
        l->pol = p->pol;
        l->last = p->at;
        l->frames++;
        l->frame_at = l->n;
        if (!was_live && l->rx.call_live) s_call_start = l->n;
        if (l->rx.call_live) s_call_sym = l->n;
        if (got & NXDN_GOT_REL) unlock(l);
        s_active = li;
        s_any = true;
        publish(li);
    } else if (p->grid && l->locked) {
        l->last = p->at;
        if (++l->miss >= MAX_MISS) {
            unlock(l);
            l->unlocks++;
            l->rx.call_live = false;
            if (s_active == li) publish(li);
        }
    }
}

static void queue(lane_t *l, uint32_t at, float shift, int8_t pol, bool grid, bool synced, bool strong)
{
    for (unsigned i = 0; i < l->npend; i++)
        if (l->pend[i].at == at) {
            if (grid) {
                l->pend[i].grid = true;
                l->pend[i].synced = synced;
                l->pend[i].base = l->last;
            }
            return;
        }
    if (l->npend >= PEND) return;
    pend_t *p = &l->pend[l->npend++];
    p->at = at;
    p->base = l->last;
    p->shift = shift;
    p->pol = pol;
    p->grid = grid;
    p->synced = synced;
    p->strong = strong;
}

static void lane_symbol(lane_t *l, unsigned li, const nxdn_symbol_t *sym)
{
    const unsigned j = l->n & (HIST - 1u);
    l->y[j] = sym->value;
    l->sat[j] = sym->at;
    l->sfr[j] = sym->frac;
    l->n++;
    if (l->n < NXDN_FSW_SYMS) return;
    float w[NXDN_FSW_SYMS];
    recent(l, l->n, w);
    const float r = fsw_rho_of(w, 1);
    l->rho[l->n & (HIST - 1u)] = r;
    const uint32_t due = l->last + NXDN_FRAME_SYMS;
    const bool near_grid = l->locked && l->n + 3u >= due && l->n <= due + 3u;
    float best = fabsf(r), shift = 0.0f;
    const int8_t pol = r > 0.0f ? 1 : -1;
    if (best >= GRAY_RHO && best < 0.97f && !near_grid) {
        for (int t = -7; t <= 5; t += 2) {
            float v[NXDN_FSW_SYMS];
            for (int i = 0; i < NXDN_FSW_SYMS; i++) v[i] = even_at(l, l->n - NXDN_FSW_SYMS, i, (float)t);
            const float rt = fsw_rho_of(v, pol);
            if (rt > best) {
                best = rt;
                shift = (float)t;
                memcpy(w, v, sizeof(w));
            }
        }
    }
    if (best >= HUNT_RHO && !near_grid) {
        const int e = fsw_errors(w, pol);
        if (e <= 3) {
            queue(l, l->n, shift, pol, false, true, shift == 0.0f ? e <= 1 : e == 0);
            l->syncs++;
        }
    }
    if (l->locked && l->n == due + 1u) {
        uint32_t best = due;
        float br = l->rho[due & (HIST - 1u)] * (float)l->pol;
        for (uint32_t k = due - 1u; k != due + 2u; k++) {
            const float rk = l->rho[k & (HIST - 1u)] * (float)l->pol;
            if (rk > br) {
                br = rk;
                best = k;
            }
        }
        const bool synced = br >= KEEP_RHO;
        if (synced) l->syncs++;
        else l->flywheel++;
        queue(l, synced ? best : due, 0.0f, l->pol, true, synced, true);
    }
    for (unsigned i = 0; i < l->npend;) {
        if (l->n - l->pend[i].at >= NXDN_BODY_SYMS + LAG) {
            const pend_t p = l->pend[i];
            l->pend[i] = l->pend[--l->npend];
            got_frame(l, li, &p);
        } else {
            i++;
        }
    }
    if (l->rx.call_live && l->n - s_call_sym > (uint32_t)l->baud) {
        l->rx.call_live = false;
        if (s_active == li) publish(li);
    }
}

static void lane_push(lane_t *l, unsigned li, float x)
{
    if (l->decim) {
        if (!l->half) {
            l->pair = x;
            l->half = 1;
            return;
        }
        l->half = 0;
        l->fir[l->fir_at] = 0.5f * (x + l->pair);
        float acc = 0.0f;
        unsigned j = l->fir_at;
        for (unsigned t = 0; t < 51; t++) {
            acc += RRC[t] * l->fir[j];
            j = j ? j - 1u : 50u;
        }
        l->fir_at = l->fir_at == 50u ? 0u : l->fir_at + 1u;
        x = acc;
    }
    nxdn_symbol_t sym;
    if (nxdn_symsync_push(&l->ss, x, &sym)) lane_symbol(l, li, &sym);
}

void nxdn_watch_samples(const int16_t *samples, int count)
{
    if (!samples || count <= 0) return;
    if (!s_started) nxdn_watch_reset();
    for (int i = 0; i < count; i++) {
        const float x = (float)samples[i];
        lane_push(&s_lane[0], 0, x);
        lane_push(&s_lane[1], 1, x);
    }
    if (!s_any) {
        LOCK();
        s_pub.symbols = s_lane[1].n;
        s_pub.syncs = s_lane[0].syncs + s_lane[1].syncs;
        UNLOCK();
    } else {
        publish(s_active);
    }
}

bool nxdn_watch_get(nxdn_watch_t *out)
{
    if (!out || !s_started) return false;
    LOCK();
    *out = s_pub;
    UNLOCK();
    return true;
}

int nxdn_watch_format(const nxdn_watch_t *w, char *out, int cap)
{
    if (!w || !out || cap <= 0) return 0;
    const nxdn_rx_t *r = &w->rx;
    int n = snprintf(out, (size_t)cap,
                     "nxdn%u %s%s ran=%d frames=%lu syncs=%lu fly=%lu lichbad=%lu sacch=%lu/%lu facch=%lu/%lu cac=%lu/%lu udch=%lu/%lu sf=%lu vcw=%lu audio=%lu muted=%lu calls=%lu",
                     (unsigned)(w->rate / 100u), w->locked ? "LOCK" : "HUNT", w->inverted ? " INV" : "",
                     (int)r->ran, (unsigned long)w->frames, (unsigned long)w->syncs,
                     (unsigned long)w->flywheel, (unsigned long)r->lich_bad,
                     (unsigned long)r->sacch_ok, (unsigned long)(r->sacch_ok + r->sacch_bad),
                     (unsigned long)r->facch_ok, (unsigned long)(r->facch_ok + r->facch_bad),
                     (unsigned long)r->cac_ok, (unsigned long)(r->cac_ok + r->cac_bad),
                     (unsigned long)r->udch_ok, (unsigned long)(r->udch_ok + r->udch_bad),
                     (unsigned long)r->superframes, (unsigned long)r->voice_cw,
                     (unsigned long)w->audio, (unsigned long)w->muted, (unsigned long)r->calls);
    if (n < 0 || n >= cap) return n < 0 ? 0 : cap - 1;
    if (r->call.msg) {
        int k = snprintf(out + n, (size_t)(cap - n), " %s %s %u src %u%s%s", nxdn_msg_name(r->call.msg),
                         r->call.group ? "TG" : "UNIT", (unsigned)r->call.dst, (unsigned)r->call.src,
                         r->call.cipher ? " ENC" : "", w->live ? " LIVE" : "");
        if (k > 0) n += k < cap - n ? k : cap - n - 1;
    }
    if (r->site.have && n < cap - 1) {
        int k = snprintf(out + n, (size_t)(cap - n), " site cat%u sys %lu site %u", (unsigned)r->site.cat,
                         (unsigned long)r->site.sys, (unsigned)r->site.site);
        if (k > 0) n += k < cap - n ? k : cap - n - 1;
    }
    return n;
}
