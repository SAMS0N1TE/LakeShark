/* Linear transponder on the dual LR2021 (`lrb xp`).

   Radio A receives a passband (+-10 kHz around `in`) and radio B sends it
   again, live, around `out`, upright or inverted, like a satellite's linear
   transponder: every signal inside it (SSB, CW, FM, data, the noise) comes
   out at its own offset with its own shape. A's 125 kS/s I/Q is shifted to
   the passband centre, low-passed (77 taps: flat to 10.5 kHz, -60 dB from
   16.5 kHz), halved to 62500 pairs/s and levelled (peak follower, instant
   attack, 2 s release), given to B as phase steps of at most 100 degrees on
   a radius of at least 6 (B loses the rest of a bigger step for good), then
   streamed by B as I/Q (lrb_ssb.c: seam fade, crystal drift counter-rotation). A CW beacon at +11 kHz carries the ID
   (20 wpm) at key-up, every 10 minutes, and before B lets go. With `sq dB`
   B keys only while the passband is that far over its floor (for signals
   that come and go; a carrier there from the start becomes the floor).

     lrb xp [in MHz] [out MHz] [secs N] [dbm N] [inv] [sq dB] [dry]
     lrb xp test [in MHz] [out MHz] [secs N] [dbm N] [inv] [dump] [lim deg] [rmin R]
                 [synth dB] [tones 1..3] [real] [rate 62500|125000]
         A records N s (<= 4) of the passband; B sends it through the same
         chain while A records B; A lines the two up (per 4 ms window: B's
         stream slips at every run seam) and measures how well B reproduced
         its input: SNR, B's offset and drift, B's output outside the
         passband, the beacon's ID. synth: tones over noise in place of A's
         record. Test options stay set for later runs.
   Defaults: in 162.550 (NOAA weather may be relayed, 97.113), out 910.000,
   0 dBm, 30 s (test: 3 s). */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"
#include "lr_wf_session.h"

#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

bool ls_mesh_radio_hold_bg(bool hold);
int lrb_iqs_open(uint32_t hz, uint32_t rate, int dbm);
size_t lrb_iqs_push(const int8_t *p, size_t pairs);
bool lrb_iqs_done(void);
int lrb_iqs_close(void);
unsigned lrb_iqs_queued(void);
unsigned long long lrb_iqs_zero_pairs(void);
int lr20xx_iq_gain_mode_swap(int mode);
void lrb_b64_line(unsigned idx, const uint8_t *p, size_t n);
const char *lrb_gw_call(void);
const char *lrb_morse(char c);
void lrb_cw_decode(const uint8_t *on, size_t n, char *out, size_t max);

#define PS        (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define A_RATE    125000
#define OFF_HZ    10000            /* A's LO under the passband centre: 2/25 of a turn a sample */
static unsigned s_rate = 62500;    /* B's pairs/s: A's rate halved (`rate 125000`: A's rate) */
#define RATE      s_rate
#define NT        77               /* the low-pass before the halving */
#define PASS_HZ   10500.0f
#define STOP_HZ   16500.0f
#define BEACON_HZ 11000.0f
#define PEAK_R    46.0f            /* B's I/Q radius for the passband's peaks (near-linear to ~50 on the 0 dBm table) */
#define CLIP_R    56.0f
#define BEACON_R  12.0f
#define REL       0.999992f        /* peak follower release a pair: 2 s */
#define WPM       20
#define DIT       (RATE * 12 / (10 * WPM))   /* 3750 pairs, 60 ms */
#define RAMP      (RATE / 200)               /* 5 ms edges */
#define ID_EVERY  (600LL * 1000000)
#define KEY_HANG  (1500LL * 1000)
#define RAW_CAP   65536u           /* A's raw pairs queued for the DSP task: 0.52 s */
#define Q_TARGET  4096u            /* pairs kept queued in B's stream: 66 ms */
#define Q_SLACK   2000u
#define CH        1024u            /* raw pairs a DSP pass */

/* ---- A's raw I/Q queue ------------------------------------------------------------ */

typedef struct {
    int16_t *raw;
    unsigned cap;
    atomic_uint wr, rd, drops, blocks, resets;
} rawq_t;

static rawq_t *rawq_new(unsigned cap)
{
    rawq_t *r = heap_caps_calloc(1, sizeof(*r), PS);
    if (!r) return NULL;
    r->raw = heap_caps_malloc((size_t)cap * 4, PS);
    if (!r->raw) { free(r); return NULL; }
    r->cap = cap;
    return r;
}

static void rawq_free(rawq_t *r) { if (r) { free(r->raw); free(r); } }

static void rawq_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    rawq_t *r = ctx;
    if (!data) { atomic_fetch_add(&r->resets, 1); return; }
    atomic_fetch_add(&r->blocks, 1);
    const unsigned w = atomic_load_explicit(&r->wr, memory_order_relaxed), rd = atomic_load_explicit(&r->rd, memory_order_acquire);
    size_t n = bytes / 4;
    const size_t room = r->cap - (w - rd);
    if (n > room) { atomic_fetch_add(&r->drops, (unsigned)(n - room)); n = room; }
    const unsigned at = w % r->cap;
    const size_t first = n < r->cap - at ? n : r->cap - at;
    memcpy(r->raw + 2 * at, data, first * 4);
    if (n > first) memcpy(r->raw, data + first * 4, (n - first) * 4);
    atomic_store_explicit(&r->wr, w + (unsigned)n, memory_order_release);
}

static size_t rawq_pull(rawq_t *r, int16_t *out, size_t n)
{
    const unsigned rd = atomic_load_explicit(&r->rd, memory_order_relaxed), w = atomic_load_explicit(&r->wr, memory_order_acquire);
    if (n > w - rd) n = w - rd;
    const unsigned at = rd % r->cap;
    const size_t first = n < r->cap - at ? n : r->cap - at;
    memcpy(out, r->raw + 2 * at, first * 4);
    if (n > first) memcpy(out + 2 * first, r->raw, (n - first) * 4);
    atomic_store_explicit(&r->rd, rd + (unsigned)n, memory_order_release);
    return n;
}

static bool s_chip_was;

static bool a_start(uint32_t lo_hz, rawq_t *r)
{
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb xp: mesh holds radio A\n"); return false; }
    s_chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    const esp_err_t e = lr_wf_start_consumer(lo_hz, rawq_consume, r);
    if (e != ESP_OK) {
        printf("lrb xp: radio A did not start (%s)\n", esp_err_to_name(e));
        lr_wf_set_wide_chip(s_chip_was);
        ls_mesh_radio_hold_bg(false);
        return false;
    }
    return true;
}

static void a_stop(rawq_t *r, lr_wf_stats *st)
{
    lr_wf_stats s;
    lr_wf_stop_if_stats(rawq_consume, r, st ? st : &s);
    lr_wf_set_wide_chip(s_chip_was);
    ls_mesh_radio_hold_bg(false);
}

/* ---- the front end: shift, low-pass, halve ---------------------------------------- */

typedef struct {
    float h[NT];
    float xr[2 * NT], xi[2 * NT];
    float cr[25], ci[25];
    int k, rot;
    bool odd;
} fe_t;

static float bessel_i0(float x)
{
    float s = 1, t = 1;
    for (int k = 1; k < 40; k++) {
        const float u = x / (2.0f * k);
        t *= u * u;
        s += t;
        if (t < 1e-9f * s) break;
    }
    return s;
}

static fe_t *fe_new(void)
{
    fe_t *f = heap_caps_calloc(1, sizeof(*f), PS);
    if (!f) return NULL;
    const float fc = 0.5f * (PASS_HZ + STOP_HZ) / A_RATE, beta = 5.65f, i0b = bessel_i0(beta);
    const int M = (NT - 1) / 2;
    float sum = 0;
    for (int n = 0; n < NT; n++) {
        const float t = (float)(n - M), r = t / M;
        const float w = bessel_i0(beta * sqrtf(fmaxf(0.0f, 1.0f - r * r))) / i0b;
        f->h[n] = w * (n == M ? 2 * fc : sinf(2 * (float)M_PI * fc * t) / ((float)M_PI * t));
        sum += f->h[n];
    }
    for (int n = 0; n < NT; n++) f->h[n] /= sum;
    for (int i = 0; i < 25; i++) {
        const double a = -2 * M_PI * (double)OFF_HZ * i / A_RATE;
        f->cr[i] = (float)cos(a);
        f->ci[i] = (float)sin(a);
    }
    return f;
}

/* n raw pairs at 125k in, about n/2 complex pairs at 62.5k out (re, im) */
static size_t fe_run(fe_t *f, const int16_t *iq, size_t n, float *out)
{
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        const float a = iq[2 * i], b = iq[2 * i + 1], c = f->cr[f->rot], s = f->ci[f->rot];
        if (++f->rot == 25) f->rot = 0;
        const float x = a * c - b * s, y = a * s + b * c;
        f->xr[f->k] = f->xr[f->k + NT] = x;
        f->xi[f->k] = f->xi[f->k + NT] = y;
        if (++f->k == NT) f->k = 0;
        if (RATE != A_RATE) {
            f->odd = !f->odd;
            if (!f->odd) continue;
        }
        const float *pr = f->xr + f->k, *pi = f->xi + f->k;
        float sr = 0, si = 0;
        for (int j = 0; j < NT; j++) { sr += f->h[j] * pr[j]; si += f->h[j] * pi[j]; }
        out[2 * m] = sr;
        out[2 * m + 1] = si;
        m++;
    }
    return m;
}

/* ---- the beacon's keyer ------------------------------------------------------------ */

typedef struct {
    int8_t seg[256];         /* dits: > 0 key down, < 0 key up */
    unsigned n, i, left;
    int ramp;
    bool active;
} cwk_t;

static void cwk_start(cwk_t *c, const char *text)
{
    memset(c, 0, sizeof(*c));
    for (const char *p = text; *p && c->n < sizeof(c->seg) - 12; p++) {
        if (*p == ' ') { if (c->n) c->seg[c->n - 1] = -7; continue; }
        const char *m = lrb_morse(*p);
        if (!m) continue;
        for (; *m; m++) { c->seg[c->n++] = *m == '.' ? 1 : 3; c->seg[c->n++] = -1; }
        c->seg[c->n - 1] = -3;
    }
    if (c->n) c->seg[c->n - 1] = -3;
    c->active = c->n > 0;
    c->left = c->active ? (unsigned)abs(c->seg[0]) * DIT : 0;
}

/* the key's next value, 0..1 with raised-cosine edges */
static float cwk_next(cwk_t *c)
{
    if (!c->active) return 0;
    const bool down = c->seg[c->i] > 0;
    if (down && c->ramp < RAMP) c->ramp++;
    else if (!down && c->ramp > 0) c->ramp--;
    if (--c->left == 0) {
        if (++c->i == c->n) c->active = false;
        else c->left = (unsigned)abs(c->seg[c->i]) * DIT;
    }
    return 0.5f - 0.5f * cosf((float)M_PI * c->ramp / RAMP);
}

/* ---- level, beacon, B's I/Q ---------------------------------------------------------- */

typedef struct {
    float env, floor_p, sq_ratio, last_p;
    int hold;
    bool open, inv;
    cwk_t cw;
    float br, bi, bsr, bsi;
    float ph;                /* the phase B was last given (s_lim) */
    unsigned clips, limited;
    double p_sum;
    unsigned p_n;
} lev_t;

/* largest phase step a pair given to B, rad; 0: off. NOAA passband (mostly
   noise) at 62500/s, A's copy of B vs B's stream in 4 ms windows: off -9.5 dB median
   (B's phase random-walks at every null), 30 deg 13.8, 60 deg 15.0, 100 deg 14.0 with
   0.4% of windows under 10 dB (60: 9.9%). At 125000/s B did not follow at all (r 0.06). */
static float s_lim = 100.0f * (float)M_PI / 180.0f;
static float s_rmin = 6;     /* smallest radius given to B while s_lim is on */

static void lev_init(lev_t *a, bool inv, float sq_db)
{
    memset(a, 0, sizeof(*a));
    a->inv = inv;
    a->floor_p = 1e30f;
    a->sq_ratio = powf(10.0f, sq_db / 10.0f);
    a->br = 1;
    const float w = 2 * (float)M_PI * BEACON_HZ / RATE;
    a->bsr = cosf(w);
    a->bsi = sinf(w);
}

/* a block's passband power: the floor (down at once, up 1 dB/s) and the squelch */
static void lev_measure(lev_t *a, const float *z, size_t m)
{
    if (!m) return;
    float p = 0;
    for (size_t i = 0; i < m; i++) p += z[2 * i] * z[2 * i] + z[2 * i + 1] * z[2 * i + 1];
    const float pb = (float)(p / m) + 1e-6f;
    a->last_p = pb;
    a->p_sum += pb;
    a->p_n++;
    a->floor_p = pb < a->floor_p ? pb : a->floor_p * (1.0f + 0.2303f * m / RATE);
    if (pb > a->floor_p * a->sq_ratio) { a->open = true; a->hold = RATE / 4; }
    else if (a->hold > 0 && (a->hold -= (int)m) <= 0) a->open = false;
}

static void lev_out(lev_t *a, const float *z, size_t m, int8_t *q)
{
    for (size_t i = 0; i < m; i++) {
        float x = z[2 * i], y = a->inv ? -z[2 * i + 1] : z[2 * i + 1];
        const float mag = sqrtf(x * x + y * y);
        a->env = mag > a->env ? mag : a->env * REL;
        float g = a->env > 1e-3f ? PEAK_R / a->env : 0;
        float k = 0;
        if (a->cw.active) { k = cwk_next(&a->cw); g *= (PEAK_R - BEACON_R) / PEAK_R; }
        x *= g;
        y *= g;
        if (k > 0) { x += BEACON_R * k * a->br; y += BEACON_R * k * a->bi; }
        const float nr = a->br * a->bsr - a->bi * a->bsi;
        a->bi = a->br * a->bsi + a->bi * a->bsr;
        a->br = nr;
        float r = sqrtf(x * x + y * y);
        if (r > CLIP_R) { const float s = CLIP_R / r; x *= s; y *= s; r = CLIP_R; a->clips++; }
        if (s_lim > 0) {
            /* B carries phase as steps it can only take so big: near an envelope null the
               wanted step is up to 180 deg, B takes part of it and the rest is lost for
               good (its phase random-walks). Give B only steps it can take, and a radius
               it holds a phase at; the error stays where the envelope is small. */
            const float ph = atan2f(y, x);
            float d = ph - a->ph;
            if (d > (float)M_PI) d -= 2 * (float)M_PI;
            else if (d < -(float)M_PI) d += 2 * (float)M_PI;
            if (d > s_lim) { d = s_lim; a->limited++; }
            else if (d < -s_lim) { d = -s_lim; a->limited++; }
            a->ph += d;
            if (a->ph > (float)M_PI) a->ph -= 2 * (float)M_PI;
            else if (a->ph < -(float)M_PI) a->ph += 2 * (float)M_PI;
            if (r < s_rmin) r = s_rmin;
            x = r * cosf(a->ph);
            y = r * sinf(a->ph);
        }
        q[2 * i] = (int8_t)lrintf(x);
        q[2 * i + 1] = (int8_t)lrintf(y);
    }
    const float s = 1.0f / sqrtf(a->br * a->br + a->bi * a->bi);
    a->br *= s;
    a->bi *= s;
}

/* ---- live ------------------------------------------------------------------------------ */

typedef struct {
    rawq_t *rq;
    lev_t *lev;
    uint32_t out_hz;
    int dbm;
    bool keyed, dry;
    float secs;
    atomic_bool quit, done, up;
    int err;
    unsigned keyups, ids, adj_drop, adj_dup;
    float air_s;
} xp_t;

static TaskHandle_t s_xp_task;

static void reap(TaskHandle_t *h)
{
    if (!*h) return;
    for (int i = 0; i < 400 && eTaskGetState(*h) != eSuspended; i++) vTaskDelay(pdMS_TO_TICKS(5));
    if (eTaskGetState(*h) == eSuspended) { vTaskDeleteWithCaps(*h); *h = NULL; }
}

static void xp_task(void *arg)
{
    xp_t *x = arg;
    lev_t *a = x->lev;
    fe_t *fe = fe_new();
    int16_t *raw = ls_mem_plain(heap_caps_malloc(CH * 4, PS));
    float *z = ls_mem_plain(heap_caps_malloc((CH + 2) * 2 * sizeof(float), PS));
    int8_t *q = heap_caps_malloc((CH + 4) * 2, PS);
    const char *call = lrb_gw_call();
    x->err = (!fe || !raw || !z || !q) ? -4 : 0;
    const int64_t t0 = esp_timer_get_time();
    int64_t last_id = t0 - ID_EVERY, last_open = t0, up_t = 0, last_adj = 0;
    bool up = false, closing = false, ending = false;
    while (!x->err) {
        int64_t now = esp_timer_get_time();
        if (!ending && (atomic_load(&x->quit) || now - t0 >= (int64_t)(x->secs * 1e6f))) ending = true;
        const size_t n = rawq_pull(x->rq, raw, CH);
        const size_t m = n ? fe_run(fe, raw, n, z) : 0;
        lev_measure(a, z, m);
        const bool open = !x->keyed || a->open;
        if (open) last_open = now;
        if (!up) {
            if (ending) break;
            if (!open) { if (!n) vTaskDelay(pdMS_TO_TICKS(2)); continue; }
            /* key up: 70 ms of input queued first, so B's stream starts with a margin */
            vTaskDelay(pdMS_TO_TICKS(70));
            now = esp_timer_get_time();
            if (*call && now - last_id >= ID_EVERY) { cwk_start(&a->cw, call); x->ids++; last_id = now; }
            x->err = x->dry ? 0 : lrb_iqs_open(x->out_hz, RATE, x->dbm);
            if (x->err) break;
            up = true; closing = false; x->keyups++; up_t = last_adj = now;
            atomic_store(&x->up, true);
            printf("  %.1f s: B up%s\n", (now - t0) / 1e6, a->cw.active ? " (ID)" : "");
        }
        if (!closing && (ending || now - last_open >= KEY_HANG)) {
            closing = true;
            if (*call && !a->cw.active) { cwk_start(&a->cw, call); x->ids++; last_id = now; }
        } else if (closing && open && !ending) closing = false;
        if (closing && !a->cw.active) {
            const int e = x->dry ? 0 : lrb_iqs_close();
            if (!x->err) x->err = e;
            up = false;
            atomic_store(&x->up, false);
            x->air_s += (now - up_t) / 1e6f;
            printf("  %.1f s: B down after %.1f s\n", (now - t0) / 1e6, (now - up_t) / 1e6);
            continue;
        }
        if (*call && !a->cw.active && now - last_id >= ID_EVERY) { cwk_start(&a->cw, call); x->ids++; last_id = now; }
        if (!m) { vTaskDelay(pdMS_TO_TICKS(2)); continue; }
        size_t k = m;
        lev_out(a, z, m, q);
        if (x->dry) continue;
        /* A's and B's crystals differ by a few ppm: hold B's queue near Q_TARGET,
           one pair at most every 0.25 s */
        const unsigned lvl = lrb_iqs_queued();
        if (now - last_adj >= 250000 && now - up_t > 500000) {
            if (lvl > Q_TARGET + Q_SLACK && k > 1) { k--; x->adj_drop++; last_adj = now; }
            else if (lvl < Q_TARGET - Q_SLACK) { q[2 * k] = q[2 * k - 2]; q[2 * k + 1] = q[2 * k - 1]; k++; x->adj_dup++; last_adj = now; }
        }
        size_t sent = 0;
        while (sent < k && !lrb_iqs_done()) {
            sent += lrb_iqs_push(q + 2 * sent, k - sent);
            if (sent < k) vTaskDelay(pdMS_TO_TICKS(2));
        }
        if (lrb_iqs_done()) { const int e = lrb_iqs_close(); x->err = e ? e : -5; up = false; break; }
    }
    if (up) {
        const int e = x->dry ? 0 : lrb_iqs_close();
        if (!x->err) x->err = e;
        x->air_s += (esp_timer_get_time() - up_t) / 1e6f;
    }
    atomic_store(&x->up, false);
    free(fe); free(raw); free(z); free(q);
    atomic_store(&x->done, true);
    vTaskSuspend(NULL);
}

static int xp_run(uint32_t in_hz, uint32_t out_hz, float secs, int dbm, bool inv, bool keyed, float sq_db, bool dry)
{
    const char *call = lrb_gw_call();
    if (!*call) printf("lrb xp: no call set (lrb gw call <CALL>): no ID will be sent\n");
    rawq_t *r = rawq_new(RAW_CAP);
    lev_t *a = heap_caps_calloc(1, sizeof(lev_t), PS);
    xp_t *x = heap_caps_calloc(1, sizeof(xp_t), PS);
    if (!r || !a || !x) { rawq_free(r); free(a); free(x); printf("lrb xp: out of memory\n"); return 1; }
    lev_init(a, inv, sq_db);
    x->rq = r; x->lev = a; x->out_hz = out_hz; x->dbm = dbm; x->keyed = keyed; x->dry = dry; x->secs = secs;
    if (!a_start(in_hz - OFF_HZ, r)) { rawq_free(r); free(a); free(x); return 1; }
    reap(&s_xp_task);
    if (xTaskCreatePinnedToCoreWithCaps(xp_task, "xp", 6144, x, 8, &s_xp_task, 0, PS) != pdPASS) {
        a_stop(r, NULL); rawq_free(r); free(a); free(x); return 1;
    }
    printf("lrb xp: A's passband %.4f MHz +-10 kHz -> B %s at %.4f MHz, %d dBm, %s, beacon +11 kHz ID %s, %.0f s\n",
           in_hz / 1e6, inv ? "inverted" : "upright", out_hz / 1e6, dbm,
           dry ? "dry (B stays off)" : keyed ? "B keyed by the passband" : "B up the whole time", *call ? call : "(none)",
           (double)secs);
    const int64_t t0 = esp_timer_get_time();
    int64_t next = t0 + 5000000;
    while (!atomic_load(&x->done)) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (esp_timer_get_time() >= next) {
            next += 5000000;
            printf("  t=%llds passband %+.1f dB over its floor (%.1f dB), gain %.1f dB, B %s, queued %u ms, "
                   "A drops %u, adjust -%u +%u, B dry pairs %llu\n",
                   (long long)((esp_timer_get_time() - t0) / 1000000), (double)(10 * log10f(a->last_p / a->floor_p)),
                   (double)(10 * log10f(a->floor_p)), (double)(20 * log10f(PEAK_R / (a->env + 1e-6f))),
                   atomic_load(&x->up) ? "up" : "down", lrb_iqs_queued() * 1000 / RATE, atomic_load(&r->drops), x->adj_drop,
                   x->adj_dup, lrb_iqs_zero_pairs());
        }
    }
    lr_wf_stats st;
    a_stop(r, &st);
    printf("lrb xp: B %s (%d), %u key-ups, %.1f s on air, %u IDs, peaks clipped %u, A blocks %u restarts %u lost pairs %lu "
           "queue drops %u, queue adjust -%u +%u, B dry pairs %llu\n",
           x->err ? "error" : "done", x->err, x->keyups, (double)x->air_s, x->ids, a->clips, atomic_load(&r->blocks),
           atomic_load(&r->resets), (unsigned long)st.lost_pairs, atomic_load(&r->drops), x->adj_drop, x->adj_dup,
           lrb_iqs_zero_pairs());
    rawq_free(r); free(a); free(x);
    return 0;
}

/* ---- test: A records the passband, B sends it, A checks B ------------------------------- */

static void fft128(float *re, float *im, const float *cs, const float *sn)
{
    const int N = 128;
    for (int i = 1, j = 0; i < N; i++) {
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= N; len <<= 1) {
        const int step = N / len, half = len / 2;
        for (int i = 0; i < N; i += len)
            for (int k = 0; k < half; k++) {
                const float wr = cs[k * step], wi = -sn[k * step];
                const int p = i + k, q = p + half;
                const float tr = re[q] * wr - im[q] * wi, ti = re[q] * wi + im[q] * wr;
                re[q] = re[p] - tr; im[q] = im[p] - ti;
                re[p] += tr; im[p] += ti;
            }
    }
}

typedef struct { float cs[64], sn[64], win[128], re[128], im[128]; } fftw_t;

static void fftw_init(fftw_t *w)
{
    for (int k = 0; k < 64; k++) { w->cs[k] = cosf(2 * (float)M_PI * k / 128); w->sn[k] = sinf(2 * (float)M_PI * k / 128); }
    for (int n = 0; n < 128; n++) w->win[n] = 0.5f - 0.5f * cosf(2 * (float)M_PI * n / 128);
}

/* power spectrum of 128 pairs, bins in FFT order */
static void psd128(fftw_t *w, const float *z, float *p)
{
    for (int n = 0; n < 128; n++) { w->re[n] = z[2 * n] * w->win[n]; w->im[n] = z[2 * n + 1] * w->win[n]; }
    fft128(w->re, w->im, w->cs, w->sn);
    for (int k = 0; k < 128; k++) p[k] = w->re[k] * w->re[k] + w->im[k] * w->im[k];
}

/* power outside the passband (16.6..31 kHz both sides) over power inside (+-10.3 kHz), dB */
static float out_of_band_db(fftw_t *w, const float *z, size_t n)
{
    double in = 0, out = 0;
    float p[128];
    for (size_t f = 0; f + 128 <= n; f += 128) {
        psd128(w, z + 2 * f, p);
        for (int k = 0; k < 128; k++) {
            const int b = k < 64 ? k : k - 128, m = abs(b);
            if (m <= 21) in += p[k];
            else if (m >= 34 && m <= 63) out += p[k];
        }
    }
    return in > 0 ? 10 * log10f((float)((out + 1e-12) / in)) : -99;
}

/* 128-bin rows, 8 spectra (16.4 ms) a row, 1 dB a step under the loudest bin */
static void dump_wf(const char *tag, fftw_t *w, const float *z, size_t n)
{
    const size_t rows = n / 1024;
    float *db = ls_mem_plain(heap_caps_malloc(rows * 128 * sizeof(float), PS));
    uint8_t *u = heap_caps_malloc(rows * 128, PS);
    if (!db || !u) { free(db); free(u); return; }
    float p[128], top = -1e9f;
    for (size_t r = 0; r < rows; r++) {
        float acc[128] = { 0 };
        for (int f = 0; f < 8; f++) {
            psd128(w, z + 2 * (r * 1024 + f * 128), p);
            for (int k = 0; k < 128; k++) acc[k] += p[k];
        }
        for (int k = 0; k < 128; k++) {
            const int b = (k + 64) & 127;   /* DC in the middle */
            const float v = 10 * log10f(acc[b] + 1e-9f);
            db[r * 128 + k] = v;
            if (v > top) top = v;
        }
    }
    for (size_t i = 0; i < rows * 128; i++) {
        const float v = db[i] - top + 255;
        u[i] = v < 0 ? 0 : v > 255 ? 255 : (uint8_t)lrintf(v);
    }
    printf("XPWF %s begin %u 128\n", tag, (unsigned)rows);
    for (size_t k = 0, idx = 0; k < rows * 128; k += 56, idx++) lrb_b64_line((unsigned)idx, u + k, rows * 128 - k < 56 ? rows * 128 - k : 56);
    printf("XPWF %s end\n", tag);
    free(db); free(u);
}

/* instantaneous frequency (rad a pair) averaged over 5 pairs: 12500 a second */
static size_t ifreq5(const float *z, size_t n, float *out)
{
    size_t m = 0;
    for (size_t i = 1; i + 5 <= n; i += 5) {
        float s = 0;
        for (int k = 0; k < 5; k++) {
            const float *a = z + 2 * (i + k), *b = a - 2;
            s += atan2f(a[1] * b[0] - a[0] * b[1], a[0] * b[0] + a[1] * b[1]);
        }
        out[m++] = s / 5;
    }
    return m;
}

static float s_synth;   /* test: > 0 replaces A's record with tones over noise this many dB down */
static int s_tones = 3; /* how many of them: +2 kHz, -5 kHz (-6 dB), +8 kHz (-12 dB) */

static int cmp_f(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static int xp_test(uint32_t in_hz, uint32_t out_hz, float secs, int dbm, bool inv, bool dump)
{
    const char *call = *lrb_gw_call() ? lrb_gw_call() : "TEST";
    int rc = 1;
    rawq_t *r = NULL;
    fe_t *fe = NULL;
    lev_t *a = NULL;
    fftw_t *fw = NULL;
    float *rec = NULL, *txf = NULL, *rx = NULL, *ft = NULL, *fr = NULL, *snr = NULL, *ph = NULL, *srt = NULL, *fhz = NULL, *ftm = NULL;
    int8_t *txq = NULL;
    lr_wf_stats st;
    /* 1: A records the passband */
    r = rawq_new((unsigned)((secs + 0.4f) * A_RATE));
    if (!r) { printf("lrb xp test: out of memory\n"); goto out; }
    if (!a_start(in_hz - OFF_HZ, r)) goto out;
    vTaskDelay(pdMS_TO_TICKS((uint32_t)(secs * 1000.0f) + 400));
    a_stop(r, &st);
    const unsigned nraw = atomic_load(&r->wr);
    fe = fe_new();
    rec = ls_mem_plain(heap_caps_malloc((nraw + 2) * 2 * sizeof(float), PS));   /* halved or not (rate 125000) */
    if (!fe || !rec) { printf("lrb xp test: out of memory\n"); goto out; }
    const size_t nrec = fe_run(fe, r->raw, nraw, rec);
    free(fe); fe = NULL;
    if (s_synth) {
        /* in place of the record: tones (+2 kHz, -5 kHz at -6 dB, +8 kHz at -12 dB) over noise s_synth dB down */
        const float nz = powf(10.0f, -s_synth / 20.0f);
        uint32_t seed = 12345;
        for (size_t n = 0; n < nrec; n++) {
            float re = 0, im = 0;
            const float f1 = 2 * (float)M_PI * 2000.0f / RATE, f2 = -2 * (float)M_PI * 5000.0f / RATE, f3 = 2 * (float)M_PI * 8000.0f / RATE;
            re += cosf(f1 * (n % 62500)); im += sinf(f1 * (n % 62500));
            if (s_tones > 1) { re += 0.5f * cosf(f2 * (n % 62500)); im += 0.5f * sinf(f2 * (n % 62500)); }
            if (s_tones > 2) { re += 0.25f * cosf(f3 * (n % 62500)); im += 0.25f * sinf(f3 * (n % 62500)); }
            seed = seed * 1664525u + 1013904223u;
            const float u1 = ((seed >> 8) + 1) / 16777217.0f;
            seed = seed * 1664525u + 1013904223u;
            const float u2 = (seed >> 8) / 16777216.0f, g = sqrtf(-2 * logf(u1)) * nz * 0.7071f;
            re += g * cosf(2 * (float)M_PI * u2); im += g * sinf(2 * (float)M_PI * u2);
            rec[2 * n] = 1000 * re;
            rec[2 * n + 1] = 1000 * im;
        }
        printf("lrb xp test: synthetic input (%d tones, noise %.0f dB down) in place of A's record, B at %u pairs/s\n", s_tones,
               (double)s_synth, RATE);
    }
    const size_t skip = RATE / 4;   /* A settling at the start */
    if (nrec < skip + RATE) { printf("lrb xp test: A recorded only %u pairs\n", (unsigned)nrec); goto out; }
    const size_t ntx = nrec - skip;
    /* 2: B's stream: the levelled passband, the ID on the beacon from the start */
    a = heap_caps_calloc(1, sizeof(lev_t), PS);
    txq = heap_caps_malloc(ntx * 2, PS);
    if (!a || !txq) { printf("lrb xp test: out of memory\n"); goto out; }
    lev_init(a, inv, 0);
    lev_measure(a, rec + 2 * skip, ntx);
    const float in_db = 10 * log10f(a->last_p);
    cwk_start(&a->cw, call);
    lev_out(a, rec + 2 * skip, ntx, txq);
    unsigned id_pairs = 0;
    {
        cwk_t c;
        cwk_start(&c, call);
        while (c.active) { cwk_next(&c); id_pairs++; }
    }
    printf("lrb xp test: A recorded %.2f s of %.4f MHz +-10 kHz (power %.1f dB, lost %lu); B's stream %.2f s %s, ID \"%s\" "
           "%.2f s on +11 kHz, %u peaks clipped, %u pairs %u/s, phase steps limited %.1f%% (lim %.0f deg, rmin %.0f)\n",
           ntx / (double)RATE, in_hz / 1e6, (double)in_db, (unsigned long)st.lost_pairs, ntx / (double)RATE,
           inv ? "inverted" : "upright", call, id_pairs / (double)RATE, a->clips, (unsigned)ntx, RATE,
           100.0 * a->limited / ntx, (double)(s_lim * 180 / (float)M_PI), (double)s_rmin);
    free(rec); rec = NULL;
    /* 3: B sends it, A records B (gain held: B is read by level) */
    rawq_free(r);
    r = rawq_new((unsigned)((ntx / (double)RATE + 1.0) * A_RATE));
    if (!r) { printf("lrb xp test: out of memory\n"); goto out; }
    const int gain_was = lr20xx_iq_gain_mode_swap(2);
    int berr = -9;
    if (a_start(out_hz - OFF_HZ, r)) {
        vTaskDelay(pdMS_TO_TICKS(300));
        berr = lrb_iqs_open(out_hz, RATE, dbm);
        if (!berr) {
            size_t sent = 0;
            while (sent < ntx && !lrb_iqs_done()) {
                sent += lrb_iqs_push(txq + 2 * sent, ntx - sent);
                if (sent < ntx) vTaskDelay(pdMS_TO_TICKS(10));
            }
            berr = lrb_iqs_close();
        }
        vTaskDelay(pdMS_TO_TICKS(150));
        a_stop(r, &st);
    }
    lr20xx_iq_gain_mode_swap(gain_was);
    const unsigned nraw2 = atomic_load(&r->wr);
    printf("lrb xp test: B sent %.2f s at %.4f MHz %d dBm (B %d, dry pairs %llu); A captured %u pairs (lost %lu)\n",
           ntx / (double)RATE, out_hz / 1e6, dbm, berr, lrb_iqs_zero_pairs(), nraw2, (unsigned long)st.lost_pairs);
    if (berr || nraw2 < A_RATE) goto out;
    /* 4: A's record of B through the same front end */
    fe = fe_new();
    rx = ls_mem_plain(heap_caps_malloc((nraw2 + 2) * 2 * sizeof(float), PS));
    txf = ls_mem_plain(heap_caps_malloc(ntx * 2 * sizeof(float), PS));
    if (!fe || !rx || !txf) { printf("lrb xp test: out of memory\n"); goto out; }
    const size_t nrx = fe_run(fe, r->raw, nraw2, rx);
    /* B's splatter needs A's record before the low-pass: shifted only, 125k, bins of 977 Hz */
    float raw_oob = -99;
    fw = heap_caps_malloc(sizeof(fftw_t), PS);
    float *zz = ls_mem_plain(heap_caps_malloc(384 * sizeof(float), PS));
    if (fw && zz) {
        fftw_init(fw);
        float *p = zz + 256;
        double in = 0, outp = 0;
        const unsigned b0 = nraw2 / 4, b1 = nraw2 * 3 / 4;   /* the middle half: B on */
        for (unsigned f = b0; f + 128 <= b1; f += 128) {
            for (int n = 0; n < 128; n++) {
                const float a = r->raw[2 * (f + n)], b = r->raw[2 * (f + n) + 1];
                const unsigned k = (f + n) % 25;
                zz[2 * n] = a * fe->cr[k] - b * fe->ci[k];
                zz[2 * n + 1] = a * fe->ci[k] + b * fe->cr[k];
            }
            psd128(fw, zz, p);
            for (int k = 0; k < 128; k++) {
                const int m = abs(k < 64 ? k : k - 128);
                if (m <= 10) in += p[k];
                else if (m >= 17 && m <= 32) outp += p[k];
            }
        }
        if (in > 0) raw_oob = 10 * log10f((float)((outp + 1e-12) / in));
    }
    free(zz);
    rawq_free(r); r = NULL;
    for (size_t i = 0; i < 2 * ntx; i++) txf[i] = txq[i];
    /* B on: the first 10 ms over 5% of the strongest */
    size_t on = 0;
    {
        const size_t FR = 625, nf = nrx / FR;
        float emax = 0;
        for (size_t f = 0; f < nf; f++) {
            float e = 0;
            for (size_t i = f * FR; i < (f + 1) * FR; i++) e += rx[2 * i] * rx[2 * i] + rx[2 * i + 1] * rx[2 * i + 1];
            if (e > emax) emax = e;
        }
        for (size_t f = 0; f < nf; f++) {
            float e = 0;
            for (size_t i = f * FR; i < (f + 1) * FR; i++) e += rx[2 * i] * rx[2 * i] + rx[2 * i + 1] * rx[2 * i + 1];
            if (e > 0.05f * emax) { on = f * FR; break; }
        }
    }
    /* 5: line up by instantaneous frequency (12500/s), B's offset from the mean difference */
    ft = ls_mem_plain(heap_caps_malloc((ntx / 5 + 1) * sizeof(float), PS));
    fr = ls_mem_plain(heap_caps_malloc((nrx / 5 + 1) * sizeof(float), PS));
    if (!ft || !fr) { printf("lrb xp test: out of memory\n"); goto out; }
    const size_t nft = ifreq5(txf, ntx, ft), nfr = ifreq5(rx, nrx, fr);
    const size_t s0 = 2500;
    if (nft < s0 + 2500) goto out;
    const size_t W = nft - s0 < 2500 ? nft - s0 : 2500;   /* before B's first run seam */
    double mt = 0, vt = 0;
    for (size_t i = 0; i < W; i++) mt += ft[s0 + i];
    mt /= W;
    for (size_t i = 0; i < W; i++) vt += (ft[s0 + i] - mt) * (ft[s0 + i] - mt);
    const long c0 = (long)(on / 5 + s0);
    long L_best = -1;
    double rho_best = -2;
    /* the P4 has no double FPU: float in every per-sample loop */
    for (size_t i = 0; i < W; i++) ft[s0 + i] -= (float)mt;
    for (long L = c0 - 1250; L <= c0 + 1250; L++) {
        if (((L - c0) & 127) == 0) vTaskDelay(1);   /* let IDLE0 feed the watchdog */
        if (L < 0 || (size_t)L + W > nfr) continue;
        float sxy = 0, sy = 0, syy = 0;
        const float *yv = fr + L, *xv = ft + s0;
        for (size_t i = 0; i < W; i++) {
            const float y = yv[i];
            sxy += y * xv[i];
            sy += y;
            syy += y * y;
        }
        const double vy = (double)syy - (double)sy * sy / W, rho = vy > 0 && vt > 0 ? sxy / sqrt(vt * vy) : 0;
        if (rho > rho_best) { rho_best = rho; L_best = L; }
    }
    for (size_t i = 0; i < W; i++) ft[s0 + i] += (float)mt;
    if (L_best < 0) { printf("lrb xp test: B's stream not found in A's record\n"); goto out; }
    /* the same match near the end: does B's pair clock run at A's halved rate? */
    {
        const size_t W2 = 2500;
        if (nft > s0 + W2 + 200) {
            const size_t s1 = nft - W2 - 50;
            double m2 = 0, v2 = 0;
            for (size_t i = 0; i < W2; i++) m2 += ft[s1 + i];
            m2 /= W2;
            for (size_t i = 0; i < W2; i++) v2 += (ft[s1 + i] - m2) * (ft[s1 + i] - m2);
            const long e = L_best + (long)(s1 - s0);
            long L2 = -1;
            double rb = -2;
            for (long L = e - 120; L <= e + 120; L++) {
                if (L < 0 || (size_t)L + W2 > nfr) continue;
                float sxy = 0, sy = 0, syy = 0;
                for (size_t i = 0; i < W2; i++) {
                    const float y = fr[L + i];
                    sxy += y * (ft[s1 + i] - (float)m2);
                    sy += y;
                    syy += y * y;
                }
                const double vy = (double)syy - (double)sy * sy / W2, rho = vy > 0 && v2 > 0 ? sxy / sqrt(v2 * vy) : 0;
                if (rho > rb) { rb = rho; L2 = L; }
            }
            printf("lrb xp test: match at the start r %.3f; near the end (%.2f s later) r %.3f, %+ld samples at 12500/s from where a "
                   "steady clock puts it\n", rho_best, (s1 - s0) / 12500.0, rb, L2 - e);
        }
    }
    /* B's offset: the frequency of rx x conj(tx) at that lag (the mean instantaneous
       frequency is no good here: in a noise-like passband it follows random windings).
       Products summed 8 pairs at a time (7812/s), searched +-2 kHz in 2 Hz steps, for
       each pair lag within +-6; the strongest line wins. */
    double dw = 0;   /* rad a pair */
    long lag = 5 * (L_best - (long)s0);
    {
        const size_t n0 = 5 * s0, nn = ((size_t)RATE / 4 < ntx - n0 ? (size_t)RATE / 4 : ntx - n0) & ~7u, nb = nn / 8;
        float *pb = ls_mem_plain(heap_caps_malloc(nb * 2 * sizeof(float), PS));
        if (!pb) { printf("lrb xp test: out of memory\n"); goto out; }
        double best = -1;
        long lb = lag;
        for (long d = -6; d <= 6; d++) {
            vTaskDelay(1);
            const long lg = lag + d;
            if ((long)n0 + lg < 0 || n0 + lg + nn > nrx) continue;
            for (size_t b = 0; b < nb; b++) {
                float sr = 0, si = 0;
                for (size_t n = n0 + 8 * b; n < n0 + 8 * b + 8; n++) {
                    const float xr = rx[2 * (n + lg)], xi = rx[2 * (n + lg) + 1], tr = txf[2 * n], ti = txf[2 * n + 1];
                    sr += xr * tr + xi * ti;
                    si += xi * tr - xr * ti;
                }
                pb[2 * b] = sr;
                pb[2 * b + 1] = si;
            }
            for (int fh = -2000; fh <= 2000; fh += 2) {
                const double om = -2 * M_PI * fh * 8.0 / RATE;
                const float cr = (float)cos(om), ci = (float)sin(om);
                float pr = 1, pi = 0, sr = 0, si = 0;
                for (size_t b = 0; b < nb; b++) {
                    sr += pb[2 * b] * pr - pb[2 * b + 1] * pi;
                    si += pb[2 * b] * pi + pb[2 * b + 1] * pr;
                    const float t = pr * cr - pi * ci;
                    pi = pr * ci + pi * cr;
                    pr = t;
                }
                const double m = (double)sr * sr + (double)si * si;
                if (m > best) { best = m; lb = lg; dw = 2 * M_PI * fh / RATE; }
            }
        }
        free(pb);
        lag = lb;
    }
    /* 6: SNR in 256-pair windows; B's frequency from the window phases, seams skipped */
    const size_t WN = 256;
    size_t nw = 0;
    while ((nw + 1) * WN <= ntx && (long)((nw + 1) * WN) + lag <= (long)nrx) nw++;
    if (lag < 0 || nw < 50) { printf("lrb xp test: overlap too short (lag %ld)\n", lag); goto out; }
    snr = ls_mem_plain(heap_caps_malloc(nw * sizeof(float), PS));
    ph = ls_mem_plain(heap_caps_malloc(nw * sizeof(float), PS));
    srt = ls_mem_plain(heap_caps_malloc(nw * sizeof(float), PS));
    fhz = ls_mem_plain(heap_caps_malloc(nw * sizeof(float), PS));
    ftm = ls_mem_plain(heap_caps_malloc(nw * sizeof(float), PS));
    if (!snr || !ph || !srt || !fhz || !ftm) { printf("lrb xp test: out of memory\n"); goto out; }
    double f0 = 0, f1 = 0;   /* B's extra offset (Hz) = f0 + f1 t, over the base dw */
    unsigned seams = 0, slips = 0;
    long slip_pairs = 0;
    float *tw = ls_mem_plain(heap_caps_malloc(2 * WN * sizeof(float), PS));
    if (!tw) { printf("lrb xp test: out of memory\n"); goto out; }
    for (int pass = 0; pass < 2; pass++) {
        /* B's stream pauses at its run seams and comes back late: each window takes the
           best lag from the last one's -3..+48 pairs */
        long lw = lag;
        slips = 0; slip_pairs = 0;
        for (size_t w = 0; w < nw; w++) {
            if ((w & 31) == 0) vTaskDelay(1);
            const size_t n0 = w * WN;
            const double t_mid = (n0 + WN / 2) / (double)RATE;
            const double om = dw + 2 * M_PI * (f0 + f1 * t_mid) / RATE;
            float pr = (float)cos(om * n0), pi = (float)sin(om * n0);
            const float cr = (float)cos(om), ci = (float)sin(om);
            float sxx = 0;
            for (size_t i = 0; i < WN; i++) {
                /* t' = tx e^{j om n} */
                const size_t n = n0 + i;
                tw[2 * i] = txf[2 * n] * pr - txf[2 * n + 1] * pi;
                tw[2 * i + 1] = txf[2 * n] * pi + txf[2 * n + 1] * pr;
                sxx += tw[2 * i] * tw[2 * i] + tw[2 * i + 1] * tw[2 * i + 1];
                const float t = pr * cr - pi * ci;
                pi = pr * ci + pi * cr;
                pr = t;
            }
            double best = -1, b_sig = 0, b_syy = 0;
            float b_r = 0, b_i = 0;
            long b_l = lw;
            for (long l = lw - 3; l <= lw + 48; l++) {
                if ((long)n0 + l < 0 || n0 + l + WN > nrx) continue;
                const float *y = rx + 2 * (n0 + l);
                float sxr = 0, sxi = 0, syy = 0;
                for (size_t i = 0; i < WN; i++) {
                    const float yr = y[2 * i], yi = y[2 * i + 1], tr = tw[2 * i], ti = tw[2 * i + 1];
                    sxr += yr * tr + yi * ti;
                    sxi += yi * tr - yr * ti;
                    syy += yr * yr + yi * yi;
                }
                const double sig = sxx > 0 ? ((double)sxr * sxr + (double)sxi * sxi) / sxx : 0;
                const double c = syy > 0 ? sig / syy : 0;
                if (c > best) { best = c; b_sig = sig; b_syy = syy; b_r = sxr; b_i = sxi; b_l = l; }
            }
            if (b_l != lw && best > 0.5) { slips++; slip_pairs += b_l - lw; lw = b_l; }
            const double err = b_syy - b_sig;
            snr[w] = (float)(10 * log10((b_sig + 1e-12) / (err > 1e-12 ? err : 1e-12)));
            ph[w] = atan2f(b_i, b_r);
        }
        if (pass == 1) break;
        /* frequency per window step where both windows are clean; a seam shows as a jump */
        size_t nf = 0;
        for (size_t w = 1; w < nw; w++) {
            if (snr[w] < 15 || snr[w - 1] < 15) continue;
            float d = ph[w] - ph[w - 1];
            while (d > (float)M_PI) d -= 2 * (float)M_PI;
            while (d < -(float)M_PI) d += 2 * (float)M_PI;
            fhz[nf] = d * RATE / (2 * (float)M_PI * WN);
            ftm[nf] = w * WN / (float)RATE;
            nf++;
        }
        if (nf < 10) break;
        memcpy(srt, fhz, nf * sizeof(float));
        qsort(srt, nf, sizeof(float), cmp_f);
        const float med = srt[nf / 2];
        double st_ = 0, sf = 0, stt = 0, stf = 0;
        unsigned used = 0;
        for (size_t i = 0; i < nf; i++) {
            if (fabsf(fhz[i] - med) > 20.0f) { seams++; continue; }
            st_ += ftm[i]; sf += fhz[i]; stt += ftm[i] * ftm[i]; stf += ftm[i] * fhz[i];
            used++;
        }
        const double den = used * stt - st_ * st_;
        if (used > 10 && den > 0) { f1 = (used * stf - st_ * sf) / den; f0 = (sf - f1 * st_) / used; }
        else f0 = med;
    }
    memcpy(srt, snr, nw * sizeof(float));
    qsort(srt, nw, sizeof(float), cmp_f);
    unsigned low = 0;
    for (size_t w = 0; w < nw; w++) if (snr[w] < 10) low++;
    const double df0 = dw * RATE / (2 * M_PI) + f0, t_end = nw * WN / (double)RATE;
    printf("lrb xp test: A's copy of B vs B's stream, %.2f s in %u windows of 4.1 ms: SNR median %.1f dB, 10%% %.1f, 90%% %.1f, "
           "under 10 dB %u (%.1f%%)\n",
           t_end, (unsigned)nw, (double)srt[nw / 2], (double)srt[nw / 10], (double)srt[nw * 9 / 10], low, 100.0 * low / nw);
    printf("lrb xp test: B %+.1f Hz from A's view at the start, %+.1f Hz at %.1f s; phase jumps %u; stream slips %u (%+ld pairs, "
           "%.0f us); frequency match r %.3f, lag %ld pairs\n",
           df0, df0 + f1 * t_end, t_end, seams, slips, slip_pairs, slip_pairs * 1e6 / RATE, rho_best, lag);
    free(tw);
    /* the SNR as a bar of 5 dB bins */
    {
        unsigned bins[10] = { 0 };
        for (size_t w = 0; w < nw; w++) { int b = (int)(snr[w] / 5); if (b < 0) b = 0; if (b > 9) b = 9; bins[b]++; }
        printf("lrb xp test: SNR windows by 5 dB:");
        for (int b = 0; b < 10; b++) printf(" %s%d:%u", b == 9 ? ">=" : "", b * 5, bins[b]);
        printf("\n");
    }
    /* the SNR while the beacon keys and after it */
    {
        const size_t wid = id_pairs / WN < nw ? id_pairs / WN : nw;
        if (wid > 10 && nw - wid > 10) {
            memcpy(srt, snr, wid * sizeof(float));
            qsort(srt, wid, sizeof(float), cmp_f);
            const float a1 = srt[wid / 2];
            memcpy(srt, snr + wid, (nw - wid) * sizeof(float));
            qsort(srt, nw - wid, sizeof(float), cmp_f);
            printf("lrb xp test: SNR median while the beacon sends the ID %.1f dB, after it %.1f dB\n", (double)a1,
                   (double)srt[(nw - wid) / 2]);
        }
    }
    /* 7: outside the passband, what B added */
    if (fw) {
        const size_t nn = nw * WN;
        printf("lrb xp test: power 16.6-31 kHz out vs inside +-10.3 kHz: B's stream %.1f dB, B on air (A, no low-pass) %.1f dB\n",
               (double)out_of_band_db(fw, txf, nn), (double)raw_oob);
    }
    /* 8: the beacon's ID, 5 ms frames at +11 kHz plus B's offset */
    {
        const size_t FR = 312, nfr5 = (id_pairs + RATE / 2) / FR;
        float *amp = malloc(nfr5 * sizeof(float));
        uint8_t *key = malloc(nfr5);
        char dec[64] = "";
        if (amp && key && (nfr5 + 1) * FR + lag < nrx) {
            const double om = 2 * M_PI * (BEACON_HZ + df0) / RATE;
            float amax = 0;
            for (size_t f = 0; f < nfr5; f++) {
                float sr = 0, si = 0, c = (float)cos(om * (f * FR)), s = (float)sin(om * (f * FR));
                const float dc = (float)cos(om), ds = (float)sin(om);
                for (size_t n = f * FR; n < (f + 1) * FR; n++) {
                    const float yr = rx[2 * (n + lag)], yi = rx[2 * (n + lag) + 1];
                    sr += yr * c + yi * s;
                    si += yi * c - yr * s;
                    const float t = c * dc - s * ds;
                    s = c * ds + s * dc;
                    c = t;
                }
                amp[f] = sqrtf(sr * sr + si * si);
                if (amp[f] > amax) amax = amp[f];
            }
            for (size_t f = 0; f < nfr5; f++) key[f] = amp[f] > 0.4f * amax;
            lrb_cw_decode(key, nfr5, dec, sizeof(dec));
            printf("lrb xp test: beacon ID read by A: \"%s\" (%s)\n", dec, strcmp(dec, call) ? "differs" : "match");
        }
        free(amp); free(key);
    }
    if (dump && fw) {
        const size_t nn = nw * WN;
        dump_wf("tx", fw, txf, nn);
        dump_wf("rx", fw, rx + 2 * lag, nn);
    }
    rc = 0;
out:
    rawq_free(r);
    free(fe); free(a); free(fw); free(rec); free(txf); free(rx); free(ft); free(fr);
    free(snr); free(ph); free(srt); free(fhz); free(ftm); free(txq);
    return rc;
}

/* ---- command ------------------------------------------------------------------------------ */

int lrb_xp_command(int argc, char **argv)
{
    const char *op = argc > 2 ? argv[2] : "";
    const bool test = !strcmp(op, "test");
    uint32_t in_hz = 162550000u, out_hz = 910000000u;
    float secs = test ? 3 : 30, sq = 0;
    int dbm = 0, nf = 0;
    bool inv = false, keyed = false, dry = false, dump = false;
    for (int i = test ? 3 : 2; i < argc; i++) {
        if (!strcmp(argv[i], "secs") && i + 1 < argc) secs = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "dbm") && i + 1 < argc) dbm = atoi(argv[++i]);
        else if (!strcmp(argv[i], "sq") && i + 1 < argc) { sq = strtof(argv[++i], NULL); keyed = true; }
        else if (!strcmp(argv[i], "inv")) inv = true;
        else if (!strcmp(argv[i], "dry")) dry = true;
        else if (!strcmp(argv[i], "dump")) dump = true;
        else if (!strcmp(argv[i], "synth") && i + 1 < argc) s_synth = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "real")) s_synth = 0;
        else if (!strcmp(argv[i], "tones") && i + 1 < argc) s_tones = atoi(argv[++i]);
        else if (!strcmp(argv[i], "lim") && i + 1 < argc) s_lim = strtof(argv[++i], NULL) * (float)M_PI / 180.0f;
        else if (!strcmp(argv[i], "rmin") && i + 1 < argc) s_rmin = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "rate") && i + 1 < argc) s_rate = atoi(argv[++i]) == A_RATE ? A_RATE : 62500;
        else if (argv[i][0] >= '0' && argv[i][0] <= '9' && strchr(argv[i], '.')) {
            const uint32_t hz = (uint32_t)lround(strtod(argv[i], NULL) * 1e6);
            if (nf++ == 0) in_hz = hz; else out_hz = hz;
        } else {
            printf("lrb xp [in MHz] [out MHz] [secs N] [dbm N] [inv] [sq dB] [dry] | test [in MHz] [out MHz] [secs N] [dbm N] [inv] [dump]\n");
            return 1;
        }
    }
    if (secs < 1) secs = 1;
    if (test && secs > 4) secs = 4;
    if (dbm > 0) dbm = 0;   /* bench rule: 0 dBm at most */
    return test ? xp_test(in_hz, out_hz, secs, dbm, inv, dump) : xp_run(in_hz, out_hz, secs, dbm, inv, keyed, sq, dry);
}
