/* FT8 and FT4 on the dual-LR Nano: radio B transmits, radio A receives.

   B sends the GFSK frequency path of an FT8/FT4 frame, built with
   LakeShark's DIGI encoder (text -> 77 bits -> CRC + LDPC -> Gray tones).
   The path is sampled at 25 kHz and played as synthesizer-word offsets by
   B's own CPU on its 32 MHz count (lrb fmtx engine cpu), so the symbol clock
   is B's crystal. The word is in 0.95 Hz units, but B's synthesizer only
   moves in 122 Hz steps (it ignores the low 7 bits), so the FM path flicks
   between neighbouring steps and each tone averages out exact (a
   1..120 Hz staircase landed within 0.6 Hz). B's warm-up drift is taken off
   by lrb fmtx from the shared heat model (`lrb heat`; `dfix` overrides it),
   and both radios' crystals from `lrb gps cal`, when measured.

   `send` waits for the next slot on the system clock (set by `lrb gps`)
   and starts the frame 0.5 s in, as WSJT-X does; `even`/`odd` picks the
   slot. Test options: dfix off | dfix A1 T1 A2 T2, nocal, txoff PPM, cw,
   steps, pat, xs N, verbose, dump.

   A demodulates USB from its narrow I/Q into DIGI's FT8/FT4 decoder. Its LO
   sits 10 kHz under the dial, so its own DC leak stays out of the band. The
   chain: mix the band centre (dial + 1500 Hz) to 0, average 5 (125k -> 25k),
   a 63-tap low-pass at 1.6 kHz (-> 12.5k), mix back up by 1500 Hz, take the
   real part, then interpolate to the decoder's 12 kHz.

     lrb ft8 send <MHz> [ft4] [at Hz] [dbm N] [pa N] [even|odd] <text...>
     lrb ft8 test [MHz] [ft4] [at Hz] [dbm N] [pa N] [text...]
     lrb ft8 listen <MHz> [ft4] [slots N]

   <MHz> is the dial (USB suppressed carrier), as WSJT-X shows it; `at` is
   the audio frequency of tone 0 (default 1500). Text is a standard message
   ("CQ K1ABC FN42") or up to 13 characters of free text. */
#include "lrb.h"
#include "lr_wf_session.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "../../apps/digi/digi_ftx.h"
#include "ls_task_reap.h"

int lrb_fmtx_open(uint32_t hz, int dbm, uint32_t dev_hz, uint32_t ctcss_tenths);
uint32_t lrb_fmtx_base(void);
size_t lrb_fmtx_write(const int16_t *pcm, size_t n);
unsigned lrb_fmtx_queued(void);
unsigned lrb_fmtx_underruns(void);
void lrb_fmtx_close(void);
void lrb_fmtx_set_slices(int slices);
bool ls_mesh_radio_hold_bg(bool hold);
void lrb_b64_line(unsigned idx, const uint8_t *p, size_t n);

#define TX_RATE    25000
#define TX_DEV_HZ  125u             /* int16 full scale; FT8 spans 43.75 Hz, FT4 62.5 */
#define TX_RING    16384u           /* lrb_fmtx's ring */
#define A_OFF_HZ   10000            /* A's LO under the dial */
#define MID_HZ     1500.0f          /* audio band centre */
#define IN_RATE    125000.0f
#define LP_N       63
static unsigned s_xs = 1;           /* `xs N`: tone spacing x N, to see small steps vs large (a test) */
static bool s_verbose;              /* `verbose` (defined with the commands below) */
/* `steps` (a test, with `test`): B sends no frame but a staircase, 2 s at
   tone 0, then 0.3 s at 0 and 0.3 s at each offset below, so A can measure
   how far B's carrier really moves for a small change of the word. */
static bool s_steps;
static const uint8_t STEP_HZ[17] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32, 48, 64, 96, 120 };
/* `pat` (a test, with `test`): the same timing as `steps`, but exact words
   on B's 128-word grid: 0.3 s on the grid line under the carrier (L0), then
   0.3 s of: L1 held, square waves L0/L1 of period 2, 4 .. 4096 samples,
   then 1 high in 4, 16 in 64, 3 in 4, 48 in 64. */
static bool s_pat;
static bool s_cw;                   /* `cw` (a test): tone 0 held for the frame's length, to watch B drift (raw with `dfix off`) */
/* B's carrier climbs after key-up (at 915 MHz, as A hears it: 39 Hz
   over a frame, 25 Hz of it in the first 1.5 s; three runs agreed within
   0.5 Hz, and PA slices 1 drifted the same as the default, so it is not PA
   heat). The fit A1 (1 - e^-t/T1) + A2 (1 - e^-t/T2), t from key-up, left
   0.37 Hz rms. It now lives in lrb_heat.c as B's heat model, shared with
   every B transmitter, which also knows when B sent last (HackRF: a
   key-up 2 s after a frame starts ~ +18 Hz, a minute after ~ +1 Hz):
   lrb_fmtx takes it off the carrier by default.
   `dfix off`, or `dfix A1 T1 A2 T2` in Hz (a cold-start fix from key-up,
   rendered here; the shared one is off for that run). */
static float s_dfix[4];
static int s_dfix_mode;             /* 0 default (lrb heat), 1 off, 2 given in Hz */
static bool s_nocal;                /* `nocal`: no GPS crystal correction */
/* Each radio's crystal, from the last `lrb gps cal` (0 = not measured). A
   radio's real frequency is its set frequency x (1 + ppm 1e-6), so asking
   for f / (1 + ppm 1e-6) lands on f. */
extern float lrb_gps_ppm[2];
/* A transmitter does not sit on its crystal. A HackRF referenced to an
   LTE tower at 903 MHz: B's receive (tower) and `lrb gps cal` both read B at
   -0.048 ppm, but B's transmit lands only 3 Hz low uncorrected, so it runs
   about +0.044 ppm over the crystal. Correcting B's transmit by the crystal
   alone left it 40 Hz high. `txoff <ppm>` overrides it for one run. */
#define B_TXOFF_PPM 0.044f
static float s_txoff = B_TXOFF_PPM;
static uint32_t cal_hz(uint32_t hz, int radio)
{
    const float p = s_nocal ? 0.0f : lrb_gps_ppm[radio];
    return p == 0.0f ? hz : (uint32_t)llround((double)hz / (1.0 + (double)p * 1e-6));
}
/* B's transmit: the crystal plus its transmit offset, only once a crystal
   value exists (uncorrected it is already within a few Hz). */
static float tx_ppm(void)
{
    const float p = s_nocal ? 0.0f : lrb_gps_ppm[1];
    return p == 0.0f ? 0.0f : p + s_txoff;
}
static uint32_t cal_tx_hz(uint32_t hz)
{
    const float p = tx_ppm();
    return p == 0.0f ? hz : (uint32_t)llround((double)hz / (1.0 + (double)p * 1e-6));
}
/* `dfix A1 T1 A2 T2`: e^-s/T for each term, stepped by one multiply a
   sample and re-anchored with expf once a render call (512 samples), not
   two expf a sample. */
typedef struct { float dy[2], dr[2]; } dfix_rec_t;
static void dfix_anchor(dfix_rec_t *r, long t)
{
    const float s = (float)t / (float)TX_RATE;
    for (int i = 0; i < 2; i++) {
        const float tau = s_dfix[2 * i + 1];
        r->dy[i] = tau > 0 ? expf(-s / tau) : 1.0f;
        r->dr[i] = tau > 0 ? expf(-1.0f / ((float)TX_RATE * tau)) : 1.0f;
    }
}
static float dfix_next(dfix_rec_t *r)
{
    const float d = s_dfix[0] * (1.0f - r->dy[0]) + s_dfix[2] * (1.0f - r->dy[1]);
    r->dy[0] *= r->dr[0]; r->dy[1] *= r->dr[1];
    return d;
}
static uint32_t s_pat_b;            /* the carrier word's low 7 bits */
static int16_t pat_word(long t)
{
    const int16_t l0 = (int16_t)-(int32_t)s_pat_b, l1 = (int16_t)(128 - (int32_t)s_pat_b);
    const long warm = 2L * TX_RATE, half = 3L * TX_RATE / 10;
    if (t < warm) return l0;
    const long k = (t - warm) / half;
    if (k >= 34 || !(k & 1)) return l0;
    const int p = (int)(k >> 1);
    const long u = t - warm - k * half;            /* sample within the segment */
    if (p == 0) return l1;
    if (p <= 12) { const long per = 1L << p; return (u % per) < per / 2 ? l1 : l0; }
    static const uint8_t hi[4] = { 1, 16, 3, 48 }, per[4] = { 4, 64, 4, 64 };
    return (u % per[p - 13]) < hi[p - 13] ? l1 : l0;
}

static void *ps_alloc(size_t n) { return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

/* ---- B: the frame as word offsets ---------------------------------------- */

typedef struct {
    const digi_ftx_spec_t *spec;
    uint8_t tones[105];
    int nn, sps;                    /* samples a symbol at 25 kHz */
    float *pulse;                   /* 3 * sps */
    long t, total;                  /* samples since key-up; pad + frame */
    long pad;                       /* tone 0 before the frame, so it starts on its mark */
} ftx_tx_t;

static bool tx_init(ftx_tx_t *x, digi_ftx_mode_t m, const uint8_t payload[10])
{
    memset(x, 0, sizeof(*x));
    x->spec = digi_ftx_spec(m);
    x->nn = digi_ftx_tones(m, payload, x->tones);
    x->sps = x->spec->sym * TX_RATE / DIGI_FTX_RATE;           /* 4000 FT8, 1200 FT4 */
    x->total = (long)x->nn * x->sps;
    x->pulse = heap_caps_malloc(sizeof(float) * 3 * (size_t)x->sps, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!x->pulse) return false;
    /* GFSK pulse (as digi_ftx's synthesizer), over three symbols */
    const float c = 3.14159265f * sqrtf(2.0f / logf(2.0f)) * x->spec->bt;
    for (int k = 0; k < 3 * x->sps; k++) {
        const float t = ((float)k - 1.5f * (float)x->sps) / (float)x->sps;
        x->pulse[k] = 0.5f * (erff(c * (t + 0.5f)) - erff(c * (t - 0.5f)));
    }
    return true;
}

/* Next n offsets (int16, TX_DEV_HZ full scale); returns how many. */
static size_t tx_render(ftx_tx_t *x, int16_t *out, size_t n)
{
    size_t w = 0;
    const bool manual = s_dfix_mode == 2;
    dfix_rec_t rec = { { 1.0f, 1.0f }, { 1.0f, 1.0f } };
    if (manual) dfix_anchor(&rec, x->t);
    const float per_hz = 32767.0f / (float)(TX_DEV_HZ * s_xs);
    for (; w < n && x->t < x->total; w++, x->t++) {
        const long t = x->t - x->pad;              /* frame sample; the drift runs from key-up */
        if (s_pat) { out[w] = pat_word(t < 0 ? 0 : t); continue; }
        const float fix = manual ? -dfix_next(&rec) * per_hz : 0.0f;
        if (s_cw || t < 0) { out[w] = (int16_t)lrintf(fix); continue; }
        if (s_steps) {
            const long warm = 2L * TX_RATE, half = 3L * TX_RATE / 10;
            float hz = 0;
            if (t >= warm) { const long k = (t - warm) / half; if (k < 34 && (k & 1)) hz = STEP_HZ[k >> 1]; }
            out[w] = (int16_t)lrintf(hz * 32767.0f / (float)(TX_DEV_HZ * s_xs));
            continue;
        }
        const int k0 = (int)(t / x->sps);
        float dev = 0;
        for (int k = k0 - 1; k <= k0 + 1; k++) {
            const int kk = k < 0 ? 0 : k >= x->nn ? x->nn - 1 : k;
            const long idx = t - ((long)k * x->sps - x->sps);
            if (idx >= 0 && idx < 3L * x->sps) dev += (float)x->tones[kk] * x->pulse[idx];
        }
        const float o = x->spec->tone_hz * dev * 32767.0f / (float)TX_DEV_HZ + fix;   /* xs widens the tones only */
        out[w] = (int16_t)lrintf(o > 32767.0f ? 32767.0f : o < -32767.0f ? -32767.0f : o);
    }
    return w;
}

/* B keys at dial + at and sends the frame; blocks for its length. With
   `mark_us` (esp_timer time, 0 = none) the frame starts then: B holds
   tone 0 from key-up until the mark. *t_key gets the key-up time. */
static int tx_run(uint32_t dial, float at, int dbm, int slices, digi_ftx_mode_t m, const uint8_t payload[10],
                  int64_t mark_us, int64_t *t_key)
{
    ftx_tx_t x;
    if (!tx_init(&x, m, payload)) { printf("lrb ft8: out of memory\n"); return -1; }
    lrb_fmtx_set_slices(slices);
    const uint32_t hz = cal_tx_hz(dial + (uint32_t)lrintf(at));
    if (s_dfix_mode == 1) memset(s_dfix, 0, sizeof s_dfix);
    lrb_fmtx_set_heatfix(s_dfix_mode == 0);
    if (s_verbose) {
        printf("    B at %.6f MHz (crystal %+.3f ppm, transmit %+.3f ppm%s), ", hz / 1e6,
               (double)(s_nocal ? 0.0f : lrb_gps_ppm[1]), (double)tx_ppm(),
               lrb_gps_ppm[1] == 0.0f ? ", not measured" : "");
        if (s_dfix_mode == 0) {
            lrb_heat_info_t hi;
            lrb_heat_get(1, hz, &hi);
            printf("drift fix: lrb heat (%s), a key-up now starts at %+.1f Hz\n", hi.on ? "on" : "off", (double)hi.hz);
        } else
            printf("drift fix %.1f Hz / %.2f s + %.1f Hz / %.2f s\n", (double)s_dfix[0], (double)s_dfix[1], (double)s_dfix[2],
                   (double)s_dfix[3]);
    }
    /* B's word is Hz x 2^20 / 1e6, the fraction dropped; `pat` needs its low 7 bits before the first sample */
    s_pat_b = (uint32_t)((double)hz * 1.048576) & 127u;
    void lrb_fmtx_set_raw(bool on);
    lrb_fmtx_set_raw(s_pat);
    int rc = lrb_fmtx_open(hz, dbm, TX_DEV_HZ * s_xs, 0);   /* xs: tone spacing x N (a test) */
    if (!rc && s_pat && (lrb_fmtx_base() & 127u) != s_pat_b) {
        printf("lrb ft8: carrier word 0x%08lX, expected low bits 0x%02lX\n", (unsigned long)lrb_fmtx_base(), (unsigned long)s_pat_b);
        s_pat_b = lrb_fmtx_base() & 127u;
    }
    const int64_t keyed = esp_timer_get_time();
    if (t_key) *t_key = keyed;
    if (rc) { printf("lrb ft8: B did not key (%d)\n", rc); goto out; }
    if (mark_us > keyed) { x.pad = (long)((mark_us - keyed) * TX_RATE / 1000000); x.total += x.pad; }
    int16_t blk[512];
    for (;;) {
        bool done = false;
        while (lrb_fmtx_queued() + 512 < TX_RING) {
            const size_t w = tx_render(&x, blk, 512);
            if (!w) { done = true; break; }
            (void)lrb_fmtx_write(blk, w);
        }
        if (done) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    while (lrb_fmtx_queued()) vTaskDelay(pdMS_TO_TICKS(5));
    lrb_fmtx_close();
out:
    lrb_fmtx_set_raw(false);
    lrb_fmtx_set_heatfix(true);
    lrb_fmtx_set_slices(0);
    heap_caps_free(x.pulse);
    return rc;
}

/* ---- A: USB audio at 12 kHz ---------------------------------------------- */

typedef struct {
    /* mixer to the band centre, at 125k */
    float cr, ci, dr, di;
    unsigned nmix;
    /* average of 5 */
    float ar, ai;
    int na;
    /* low-pass at 25k, every other output */
    float lp[LP_N];
    float hr[2 * LP_N], hi[2 * LP_N];
    int hp, odd;
    /* back up by MID_HZ at 12.5k */
    float ur, ui, udr, udi;
    unsigned nup;
    /* 12.5k -> 12k */
    float prev, pos;
    /* out: one slot at a time, double buffered */
    float *buf[2];
    unsigned cap;
    atomic_uint n[2];
    atomic_int cur;              /* -1: not collecting */
    atomic_uint resets, blocks;
} ftx_rx_t;

static void rx_reset(ftx_rx_t *r)
{
    float w = -2.0f * (float)M_PI * ((float)A_OFF_HZ + MID_HZ) / IN_RATE;
    r->cr = 1; r->ci = 0; r->dr = cosf(w); r->di = sinf(w); r->nmix = 0;
    r->ar = r->ai = 0; r->na = 0;
    memset(r->hr, 0, sizeof r->hr); memset(r->hi, 0, sizeof r->hi); r->hp = 0; r->odd = 0;
    w = 2.0f * (float)M_PI * MID_HZ / 12500.0f;
    r->ur = 1; r->ui = 0; r->udr = cosf(w); r->udi = sinf(w); r->nup = 0;
    r->prev = 0; r->pos = 0;
}

static ftx_rx_t *rx_new(unsigned cap)
{
    ftx_rx_t *r = ps_alloc(sizeof(*r));
    if (!r) return NULL;
    r->buf[0] = heap_caps_malloc(sizeof(float) * cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    r->buf[1] = heap_caps_malloc(sizeof(float) * cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r->buf[0] || !r->buf[1]) { heap_caps_free(r->buf[0]); heap_caps_free(r->buf[1]); heap_caps_free(r); return NULL; }
    r->cap = cap;
    float sum = 0;
    const float fc = 1600.0f / 25000.0f;
    for (int n = 0; n < LP_N; n++) {
        const float t = (float)(n - LP_N / 2);
        r->lp[n] = (0.54f - 0.46f * cosf(2.0f * (float)M_PI * (float)n / (LP_N - 1))) *
                   (t == 0 ? 2.0f * fc : sinf(2.0f * (float)M_PI * fc * t) / ((float)M_PI * t));
        sum += r->lp[n];
    }
    for (int n = 0; n < LP_N; n++) r->lp[n] /= sum;
    atomic_store(&r->cur, -1);
    rx_reset(r);
    return r;
}

static void rx_free(ftx_rx_t *r)
{
    if (!r) return;
    heap_caps_free(r->buf[0]); heap_caps_free(r->buf[1]); heap_caps_free(r);
}

static inline void rx_out(ftx_rx_t *r, float a)
{
    const int c = atomic_load_explicit(&r->cur, memory_order_acquire);
    if (c < 0) return;
    const unsigned n = atomic_load_explicit(&r->n[c], memory_order_relaxed);
    if (n >= r->cap) return;
    r->buf[c][n] = a;
    atomic_store_explicit(&r->n[c], n + 1, memory_order_release);
}

/* One 12.5k complex sample: up by MID_HZ, real part, on to 12k. */
static inline void rx_audio(ftx_rx_t *r, float zr, float zi)
{
    const float a = zr * r->ur - zi * r->ui;
    const float t = r->ur * r->udr - r->ui * r->udi;
    r->ui = r->ur * r->udi + r->ui * r->udr; r->ur = t;
    if (++r->nup == 1024) { r->nup = 0; const float k = 1.0f / sqrtf(r->ur * r->ur + r->ui * r->ui); r->ur *= k; r->ui *= k; }
    /* outputs at input positions pos, pos + 1.041667, ... between prev and a */
    while (r->pos < 1.0f) {
        rx_out(r, r->prev + (a - r->prev) * r->pos);
        r->pos += 12500.0f / 12000.0f;
    }
    r->pos -= 1.0f;
    r->prev = a;
}

static void rx_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    ftx_rx_t *r = ctx;
    if (!data) { atomic_fetch_add(&r->resets, 1); rx_reset(r); return; }
    atomic_fetch_add(&r->blocks, 1);
    const int16_t *iq = (const int16_t *)data;
    const size_t pairs = bytes / 4;
    for (size_t i = 0; i < pairs; i++) {
        const float x = iq[2 * i], y = iq[2 * i + 1];
        r->ar += x * r->cr - y * r->ci;
        r->ai += x * r->ci + y * r->cr;
        const float t = r->cr * r->dr - r->ci * r->di;
        r->ci = r->cr * r->di + r->ci * r->dr; r->cr = t;
        if (++r->nmix == 1024) { r->nmix = 0; const float k = 1.0f / sqrtf(r->cr * r->cr + r->ci * r->ci); r->cr *= k; r->ci *= k; }
        if (++r->na < 5) continue;
        r->na = 0;
        /* 25k: into the low-pass history (twice, so the taps read straight) */
        const float sr = r->ar * (1.0f / (5.0f * 32768.0f)), si = r->ai * (1.0f / (5.0f * 32768.0f));
        r->ar = r->ai = 0;
        r->hr[r->hp] = r->hr[r->hp + LP_N] = sr;
        r->hi[r->hp] = r->hi[r->hp + LP_N] = si;
        if (++r->hp == LP_N) r->hp = 0;
        if ((r->odd ^= 1) == 0) continue;
        float zr = 0, zi = 0;
        const float *hr = &r->hr[r->hp], *hi = &r->hi[r->hp];
        for (int n = 0; n < LP_N; n++) { zr += r->lp[n] * hr[n]; zi += r->lp[n] * hi[n]; }
        rx_audio(r, zr, zi);
    }
}

/* Start collecting slot buffer b from empty. */
static void rx_collect(ftx_rx_t *r, int b)
{
    atomic_store(&r->n[b], 0);
    atomic_store_explicit(&r->cur, b, memory_order_release);
}

static bool hold_radio_a(void)
{
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) ls_mesh_radio_hold_bg(false);
    return held;
}

/* ---- decode -------------------------------------------------------------- */

static bool s_verbose;   /* `verbose`: audio and decoder figures */
static bool s_dump;      /* `dump`: the test slot's audio as B64 lines */
static float s_snr = -10; /* `snr N`: synth's noise, dB in 2500 Hz */

/* Where the audio's power is: rms, and the strongest 1 Hz step from 100 to
   3000 Hz over one second starting at `from` (a check, `verbose`). */
static void audio_report(const float *x, unsigned n, unsigned from)
{
    double e = 0;
    for (unsigned i = 0; i < n; i++) e += (double)x[i] * x[i];
    float best = 0, best_hz = 0;
    if (from + DIGI_FTX_RATE <= n) {
        for (int f = 100; f <= 3000; f++) {
            const float w = 2.0f * (float)M_PI * (float)f / DIGI_FTX_RATE;
            float s1 = 0, s2 = 0;
            const float c = 2.0f * cosf(w);
            for (unsigned i = from; i < from + DIGI_FTX_RATE; i++) { const float s0 = x[i] + c * s1 - s2; s2 = s1; s1 = s0; }
            const float p = s1 * s1 + s2 * s2 - c * s1 * s2;
            if (p > best) { best = p; best_hz = (float)f; }
        }
    }
    printf("    audio: rms %.4f, strongest %.0f Hz (%.1f dB re rms) in %.1f..%.1f s\n", sqrt(e / (n ? n : 1)),
           (double)best_hz, 10 * log10(best / (DIGI_FTX_RATE * DIGI_FTX_RATE / 4.0 * (e / (n ? n : 1)) + 1e-30)),
           from / (double)DIGI_FTX_RATE, (from + DIGI_FTX_RATE) / (double)DIGI_FTX_RATE);
}

/* The decoder's waterfall holds 0.5 dB codes, 48 dB under its reference to
   79.5 dB over, and takes the reference from the first frame it sees: the
   noise ahead of the signal. With B centimetres from A, B's signal is
   far more than 80 dB over A's noise, so every tone and its leakage pinned at
   code 255 and nothing decoded (200 candidates, 231 LDPC tries, 0).
   Re-feed with the reference raised until almost nothing is pinned. */
static int decode_now(digi_ftx_mode_t m, const float *x, unsigned n, digi_ftx_result_t *res, int max, uint32_t *us)
{
    digi_ftx_dec_t *d = ps_alloc(sizeof(*d));
    if (!d || !digi_ftx_dec_init(d, m, 100.0f, 3000.0f)) { heap_caps_free(d); return -1; }
    const int64_t t0 = esp_timer_get_time();
    unsigned sat = 0, tot = 0;
    float raised = 0;
    for (int pass = 0; pass < 8; pass++) {
        for (unsigned k = 0; k < n; k += 4096) digi_ftx_dec_feed(d, x + k, n - k < 4096 ? (int)(n - k) : 4096);
        sat = tot = 0;
        for (int t = 0; t < d->frames; t++)
            for (int b = d->bin_lo; b < d->bin_hi; b++, tot++) sat += d->wf[(size_t)t * d->bins + b] >= 254;
        if (sat * 5000u <= tot) break;
        /* again from the start, 20 dB higher (dec_reset would re-centre on the noise) */
        d->ref_db += 20.0f; raised += 20.0f;
        d->frames = 0; d->nbuf = 0; d->samples = 0;
    }
    const int got = digi_ftx_dec_run(d, res, max, NULL);
    if (s_verbose)
        printf("    decoder: %d frames, %d candidates, %d LDPC tries, %d decodes, ref %.1f dB (raised %.0f), "
               "%u of %u cells pinned\n", d->frames, d->last_candidates, d->last_ldpc, d->last_decodes,
               (double)d->ref_db, (double)raised, sat, tot);
    if (us) *us = (uint32_t)(esp_timer_get_time() - t0);
    digi_ftx_dec_free(d);
    heap_caps_free(d);
    return got;
}

/* The decoder's search and LDPC need more stack than the console's 6 KB
   (`lrb ft8 synth` died with a stack fault): run it on a 16 KB PSRAM-stack
   task and wait. */
typedef struct {
    digi_ftx_mode_t m; const float *x; unsigned n; digi_ftx_result_t *res; int max;
    uint32_t us; int got; TaskHandle_t waiter;
} dec_job_t;

static void dec_task(void *arg)
{
    dec_job_t *j = arg;
    j->got = decode_now(j->m, j->x, j->n, j->res, j->max, &j->us);
    xTaskNotifyGive(j->waiter);
    ls_task_retire_self();
}

static int decode(digi_ftx_mode_t m, const float *x, unsigned n, digi_ftx_result_t *res, int max, uint32_t *us)
{
    dec_job_t j = { m, x, n, res, max, 0, -1, xTaskGetCurrentTaskHandle() };
    (void)ulTaskNotifyTake(pdTRUE, 0);
    if (xTaskCreatePinnedToCoreWithCaps(dec_task, "ft8_dec", 16384, &j, 3, NULL, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return -1;
    (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);   /* j lives on this stack: wait it out */
    if (us) *us = j.us;
    return j.got;
}

static void print_result(const char *tag, const digi_ftx_result_t *r)
{
    printf("%s %+5.1f dB  DT %+.2f s  %6.1f Hz  \"%s\"\n", tag, (double)r->snr_db, (double)r->dt_s, (double)r->freq_hz, r->text);
}

/* ---- commands ------------------------------------------------------------ */

static const char *mode_name(digi_ftx_mode_t m) { return m == DIGI_FT4 ? "FT4" : "FT8"; }

/* tx_run starts this long before the frame's mark. Loading B's program and
   keying took 0.14..0.27 s; B holds tone 0 for the rest, so the
   frame itself starts on the mark. */
#define KEY_LEAD_MS 400

static int64_t unix_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}
static bool clock_set(void) { return unix_ms() > 1735689600000LL; }   /* after 2025-01-01: SNTP or `lrb gps` set it */

/* Sleeps until `ms_into` ms into the next slot that can still be met (of
   parity 0 even / 1 odd, -1 any) and returns that slot's start, unix ms. */
static int64_t wait_slot(const digi_ftx_spec_t *s, int parity, int ms_into)
{
    const int64_t now = unix_ms(), len = s->slot_ms;
    int64_t start = now / len * len;
    if (now > start + ms_into - 20) start += len;
    if (parity >= 0)
        while (((start / len) & 1) != parity) start += len;
    for (;;) {
        const int64_t d = start + ms_into - unix_ms();
        if (d <= 0) break;
        vTaskDelay(d > 30 ? pdMS_TO_TICKS(d - 20) : 1);
    }
    return start;
}

static int cmd_send(uint32_t dial, digi_ftx_mode_t m, float at, int dbm, int slices, const char *text, int parity)
{
    uint8_t payload[10];
    if (!digi_msg_pack(text, payload, NULL)) { printf("lrb ft8: \"%s\" has no %s form\n", text, mode_name(m)); return 1; }
    char back[DIGI_TEXT_MAX];
    digi_msg_unpack(payload, back, sizeof back, NULL, NULL);
    const digi_ftx_spec_t *s = digi_ftx_spec(m);
    printf("lrb ft8 send: %s \"%s\", dial %.6f MHz, tone 0 at %.1f Hz, %d symbols, %.2f s, %d dBm%s\n", mode_name(m), back,
           dial / 1e6, (double)at, s->nn, s->nn * s->sym / (double)DIGI_FTX_RATE, dbm, slices ? " (PA slices set)" : "");
    int64_t slot = 0, mark = 0, t_key = 0;
    if (clock_set()) {
        slot = wait_slot(s, parity, 500 - KEY_LEAD_MS);       /* frames start 0.5 s into the slot */
        mark = esp_timer_get_time() + (slot + 500 - unix_ms()) * 1000;
    } else printf("lrb ft8 send: the clock is not set (run `lrb gps`), so this goes now, not on a slot\n");
    const int rc = tx_run(dial, at, dbm, slices, m, payload, mark, &t_key);
    if (slot && !rc) {
        const long sod = (long)(slot / 1000 % 86400);
        const double early = (mark - t_key) / 1e6;
        printf("lrb ft8 send: slot %02ld:%02ld:%02ld.%01ld UTC (%s); B keyed %.3f s %s the 0.5 s mark%s\n", sod / 3600,
               sod / 60 % 60, sod % 60, (long)(slot % 1000 / 100), (slot / s->slot_ms) & 1 ? "odd" : "even", fabs(early),
               early >= 0 ? "before" : "AFTER", early >= 0 ? ", frame on the mark" : ", frame late by that much");
    }
    printf("lrb ft8 send: %s, B underruns %u\n", rc ? "failed" : "sent", lrb_fmtx_underruns());
    return rc ? 1 : 0;
}

static int cmd_test(uint32_t dial, digi_ftx_mode_t m, float at, int dbm, int slices, const char *text)
{
    uint8_t payload[10];
    if (!digi_msg_pack(text, payload, NULL)) { printf("lrb ft8 test: \"%s\" has no %s form\n", text, mode_name(m)); return 1; }
    char sent[DIGI_TEXT_MAX];
    digi_msg_unpack(payload, sent, sizeof sent, NULL, NULL);
    const digi_ftx_spec_t *s = digi_ftx_spec(m);
    const unsigned slot = (unsigned)(s->slot_ms * (DIGI_FTX_RATE / 1000));
    ftx_rx_t *r = rx_new(slot);
    if (!r) { printf("lrb ft8 test: out of memory\n"); return 1; }
    if (!hold_radio_a()) { rx_free(r); printf("lrb ft8 test: mesh holds radio A\n"); return 1; }
    int rc = 1;
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    printf("lrb ft8 test: B sends %s \"%s\" at dial %.6f MHz + %.0f Hz (%d dBm), A demodulates USB (LO %.4f MHz)\n",
           mode_name(m), sent, dial / 1e6, (double)at, dbm, (dial - A_OFF_HZ) / 1e6);
    if (s_verbose)
        printf("    A's LO %.6f MHz (crystal %+.3f ppm%s)\n", cal_hz(dial - A_OFF_HZ, 0) / 1e6,
               (double)(s_nocal ? 0.0f : lrb_gps_ppm[0]), lrb_gps_ppm[0] == 0.0f ? ", not measured" : "");
    if (lr_wf_start_consumer(cal_hz(dial - A_OFF_HZ, 0), rx_consume, r) != ESP_OK) { printf("lrb ft8 test: radio A did not start\n"); goto out; }
    vTaskDelay(pdMS_TO_TICKS(300));
    const unsigned r0 = atomic_load(&r->resets);
    rx_collect(r, 0);                                   /* the slot starts */
    const int64_t t_slot = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(500 - KEY_LEAD_MS));       /* frames start 0.5 s in; B keys within KEY_LEAD_MS */
    int64_t t_key = 0;
    const int txe = tx_run(dial, at, dbm, slices, m, payload, t_slot + 500000, &t_key);
    const unsigned under = lrb_fmtx_underruns();
    const int64_t end = t_slot + (int64_t)s->slot_ms * 1000 + 2000000;
    while (atomic_load(&r->n[0]) < slot && esp_timer_get_time() < end) vTaskDelay(pdMS_TO_TICKS(20));
    atomic_store(&r->cur, -1);
    lr_wf_stats st;
    lr_wf_stop_if_stats(rx_consume, r, &st);
    const unsigned n = atomic_load(&r->n[0]);
    printf("lrb ft8 test: B keyed %.3f s into the slot (%s, underruns %u); A gave %.2f s of audio, stream restarts %u, "
           "lost pairs %lu\n", (t_key - t_slot) / 1e6, txe ? "failed" : "frame sent", under, n / (double)DIGI_FTX_RATE,
           atomic_load(&r->resets) - r0, (unsigned long)st.lost_pairs);
    if (n < slot / 2) {
        lr_wf_wide_status ws;
        lr_wf_wide_get(&ws);
        printf("    A's stream: %u blocks, %s, %s, gaps %lu; queue drops %lu, FIFO full %lu / overflows %lu, rate %lu\n",
               atomic_load(&r->blocks), st.done ? "ended" : "running", esp_err_to_name(st.error), (unsigned long)st.gaps,
               (unsigned long)ws.queue_drops, (unsigned long)ws.fifo_full, (unsigned long)ws.fifo_overflows,
               (unsigned long)ws.rate_hz);
    }
    if (s_verbose) {
        audio_report(r->buf[0], n, DIGI_FTX_RATE * 2); audio_report(r->buf[0], n, DIGI_FTX_RATE * 14);
        uint8_t tones[105];
        const int nn = digi_ftx_tones(m, payload, tones);
        printf("    tones sent (%d): ", nn);
        for (int i = 0; i < nn; i++) printf("%u", tones[i]);
        printf("\n    B keyed at %.6f s of A's audio (slot start = sample 0)\n", (t_key - t_slot) / 1e6);
        printf("    B's carrier word 0x%08lX (low 8 bits 0x%02lX)%s\n", (unsigned long)lrb_fmtx_base(),
               (unsigned long)(lrb_fmtx_base() & 0xFF), s_steps ? ", staircase sent" : "");
    }
    if (s_dump) {
        /* the slot's audio as int16 at 12 kHz, B64 lines, for a PC decoder */
        printf("FT8AU begin %u %u\n", n, DIGI_FTX_RATE);
        int16_t blk[28];
        for (unsigned k = 0, idx = 0; k < n; k += 28, idx++) {
            const unsigned c = n - k < 28 ? n - k : 28;
            for (unsigned j = 0; j < c; j++) {
                const float v = r->buf[0][k + j] * 32767.0f * 4.0f;
                blk[j] = (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : lrintf(v));
            }
            lrb_b64_line(idx, (const uint8_t *)blk, c * 2);
            if ((idx & 63) == 63) vTaskDelay(1);
        }
        printf("FT8AU end\n");
    }
    digi_ftx_result_t *res = ps_alloc(sizeof(digi_ftx_result_t) * 8);
    uint32_t us = 0;
    const int got = res ? decode(m, r->buf[0], n, res, 8, &us) : -1;
    if (got < 0) { printf("lrb ft8 test: decoder out of memory\n"); heap_caps_free(res); goto out; }
    int match = 0;
    for (int i = 0; i < got; i++) {
        print_result("  A decoded", &res[i]);
        if (!strcmp(res[i].text, sent)) match++;
    }
    printf("lrb ft8 test: %d decode%s in %.2f s, %s\n", got, got == 1 ? "" : "s", us / 1e6,
           match ? "the sent message is among them" : "the sent message was NOT decoded");
    heap_caps_free(res);
    rc = match ? 0 : 1;
out:
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
    rx_free(r);
    return rc;
}

/* A alone: slots on the system clock (UTC when SNTP or GPS set it). */
static int cmd_listen(uint32_t dial, digi_ftx_mode_t m, unsigned slots)
{
    const digi_ftx_spec_t *s = digi_ftx_spec(m);
    const unsigned slot = (unsigned)(s->slot_ms * (DIGI_FTX_RATE / 1000));
    ftx_rx_t *r = rx_new(slot);
    digi_ftx_result_t *res = ps_alloc(sizeof(digi_ftx_result_t) * 24);
    if (!r || !res) { rx_free(r); heap_caps_free(res); printf("lrb ft8 listen: out of memory\n"); return 1; }
    if (!hold_radio_a()) { rx_free(r); heap_caps_free(res); printf("lrb ft8 listen: mesh holds radio A\n"); return 1; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    struct timeval tv;
    gettimeofday(&tv, NULL);
    printf("lrb ft8 listen: %s at dial %.6f MHz, %u slots of %.1f s on the %s clock (a key stops)\n", mode_name(m),
           dial / 1e6, slots, s->slot_ms / 1000.0, tv.tv_sec > 1735689600 ? "system" : "UNSET system");
    int rc = 1;
    if (lr_wf_start_consumer(cal_hz(dial - A_OFF_HZ, 0), rx_consume, r) != ESP_OK) { printf("lrb ft8 listen: radio A did not start\n"); goto out; }
    int b = 0;
    for (unsigned k = 0; k <= slots; k++) {
        /* wait for the next slot boundary */
        gettimeofday(&tv, NULL);
        const int64_t now_ms = (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
        const int64_t wait = s->slot_ms - now_ms % s->slot_ms;
        vTaskDelay(pdMS_TO_TICKS(wait) ? pdMS_TO_TICKS(wait) : 1);
        const int prev = atomic_load(&r->cur);
        if (k < slots) rx_collect(r, b);
        else atomic_store(&r->cur, -1);
        if (prev >= 0) {
            const unsigned n = atomic_load(&r->n[prev]);
            uint32_t us = 0;
            const int got = decode(m, r->buf[prev], n, res, 24, &us);
            gettimeofday(&tv, NULL);
            const long sod = (long)((tv.tv_sec - s->slot_ms / 1000) % 86400);
            printf("%02ld%02ld%02ld %s: %d decode%s (%.1f s audio, %.2f s to decode, A restarts %u)\n", sod / 3600,
                   sod / 60 % 60, sod % 60, mode_name(m), got, got == 1 ? "" : "s", n / (double)DIGI_FTX_RATE, us / 1e6,
                   atomic_load(&r->resets));
            for (int i = 0; i < got; i++) print_result(" ", &res[i]);
        }
        b ^= 1;
    }
    lr_wf_stop_if(rx_consume, r);
    rc = 0;
out:
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
    rx_free(r);
    heap_caps_free(res);
    return rc;
}

/* White noise at `snr_db` in 2500 Hz for a signal of amplitude `amp` (as
   WSJT-X counts SNR), added to x. A fixed generator, so runs repeat. */
static void add_noise(float *x, unsigned n, float amp, float snr_db)
{
    const float sig = 0.5f * amp * amp;
    const float sigma = sqrtf(sig / powf(10.0f, snr_db / 10.0f) * (DIGI_FTX_RATE / 2.0f) / 2500.0f);
    uint32_t s = 0x12345678u;
    for (unsigned i = 0; i < n; i++) {
        float g = 0;
        for (int k = 0; k < 4; k++) { s = s * 1664525u + 1013904223u; g += (float)(s >> 8) / 16777216.0f - 0.5f; }
        x[i] += sigma * g * 1.7320508f;   /* four uniforms: variance 1/3, scaled to 1 */
    }
}

/* No radios: the library's own 12 kHz synthesis, then B's 25 kHz word path
   (with the word's 0.95 Hz steps and error feedback) through ideal FM, each
   0.5 s into a slot of silence, into the decoder. */
static int cmd_synth(digi_ftx_mode_t m, float at, const char *text)
{
    uint8_t payload[10];
    if (!digi_msg_pack(text, payload, NULL)) { printf("lrb ft8 synth: \"%s\" has no form\n", text); return 1; }
    const digi_ftx_spec_t *s = digi_ftx_spec(m);
    const unsigned slot = (unsigned)(s->slot_ms * (DIGI_FTX_RATE / 1000));
    float *x = ps_alloc(sizeof(float) * slot);
    digi_ftx_result_t *res = ps_alloc(sizeof(digi_ftx_result_t) * 8);
    ftx_tx_t tx;
    if (!x || !res || !tx_init(&tx, m, payload)) { heap_caps_free(x); heap_caps_free(res); printf("lrb ft8 synth: out of memory\n"); return 1; }
    uint8_t tones[105];
    digi_ftx_tones(m, payload, tones);
    digi_ftx_synth(m, tones, at, 0.3f, x, (int)slot, DIGI_FTX_RATE / 2);
    add_noise(x, slot, 0.3f, s_snr);
    uint32_t us;
    int got = decode(m, x, slot, res, 8, &us);
    printf("lrb ft8 synth: library 12 kHz synthesis at %+.0f dB SNR: %d decodes\n", (double)s_snr, got);
    for (int i = 0; i < got; i++) print_result("  ", &res[i]);
    /* B's path: 25 kHz offsets -> word steps -> phase -> 12 kHz by interpolation */
    memset(x, 0, sizeof(float) * slot);
    const int32_t dev_lsb = (int32_t)lrintf((float)TX_DEV_HZ * 1.048576f);
    int32_t sd = 0;
    double ph = 0, pos = 0;
    float prev = 0;
    unsigned o = DIGI_FTX_RATE / 2;
    int16_t blk[256];
    size_t w;
    while ((w = tx_render(&tx, blk, 256)) > 0) {
        for (size_t i = 0; i < w; i++) {
            const int32_t q = blk[i] * dev_lsb + sd;
            const int32_t v = q >> 15;
            sd = q - v * 32768;
            ph += 2.0 * M_PI * ((double)at + v / 1.048576) / TX_RATE;
            const float a = 0.3f * (float)cos(ph);
            while (pos < 1.0 && o < slot) { x[o++] = prev + (a - prev) * (float)pos; pos += (double)TX_RATE / DIGI_FTX_RATE; }
            pos -= 1.0;
            prev = a;
        }
    }
    add_noise(x, slot, 0.3f, s_snr);
    got = decode(m, x, slot, res, 8, &us);
    printf("lrb ft8 synth: B's word path (%ld LSB full scale) at %+.0f dB SNR: %d decodes\n", (long)dev_lsb,
           (double)s_snr, got);
    for (int i = 0; i < got; i++) print_result("  ", &res[i]);
    heap_caps_free(tx.pulse);
    heap_caps_free(x);
    heap_caps_free(res);
    return 0;
}

static uint32_t mhz_arg(const char *a) { return (uint32_t)llround(atof(a) * 1e6); }

int lrb_ft8_command(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "";
    digi_ftx_mode_t m = DIGI_FT8;
    float at = 1500;
    int dbm = -9, slices = 0;
    unsigned slots = 4;
    uint32_t dial = 0;
    char text[64] = "";
    s_verbose = s_dump = false;
    s_snr = -10; s_xs = 1; s_steps = s_pat = s_cw = false;
    memset(s_dfix, 0, sizeof s_dfix);
    s_dfix_mode = 0; s_nocal = false; s_txoff = B_TXOFF_PPM;
    int parity = -1;                 /* send: -1 next slot, 0 even, 1 odd */
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "verbose")) { s_verbose = true; continue; }
        if (!strcmp(argv[i], "steps")) { s_steps = true; continue; }
        if (!strcmp(argv[i], "pat")) { s_pat = true; continue; }
        if (!strcmp(argv[i], "cw")) { s_cw = true; continue; }
        if (!strcmp(argv[i], "dfix") && i + 1 < argc && !strcmp(argv[i + 1], "off")) { s_dfix_mode = 1; i++; continue; }
        if (!strcmp(argv[i], "dfix") && i + 4 < argc) {
            for (int j = 0; j < 4; j++) s_dfix[j] = (float)atof(argv[++i]);
            s_dfix_mode = 2;
            continue;
        }
        if (!strcmp(argv[i], "nocal")) { s_nocal = true; continue; }
        if (!strcmp(argv[i], "txoff") && i + 1 < argc) { s_txoff = (float)atof(argv[++i]); continue; }
        if (!strcmp(argv[i], "even")) { parity = 0; continue; }
        if (!strcmp(argv[i], "odd")) { parity = 1; continue; }
        if (!strcmp(argv[i], "dump")) { s_dump = true; continue; }
        if (!strcmp(argv[i], "ft4")) { m = DIGI_FT4; continue; }
        if (!strcmp(argv[i], "ft8")) { m = DIGI_FT8; continue; }
        if (!strcmp(argv[i], "at") && i + 1 < argc) { at = (float)atof(argv[++i]); continue; }
        if (!strcmp(argv[i], "dbm") && i + 1 < argc) { dbm = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "pa") && i + 1 < argc) { slices = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "slots") && i + 1 < argc) { slots = (unsigned)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "snr") && i + 1 < argc) { s_snr = (float)atof(argv[++i]); continue; }
        if (!strcmp(argv[i], "xs") && i + 1 < argc) { s_xs = (unsigned)atoi(argv[++i]); if (s_xs < 1 || s_xs > 32) s_xs = 1; continue; }
        if (!dial && strchr(argv[i], '.') && atof(argv[i]) >= 100) { dial = mhz_arg(argv[i]); continue; }
        /* the rest is the message */
        for (; i < argc; i++) {
            if (strlen(text) + strlen(argv[i]) + 2 > sizeof text) break;
            if (*text) strcat(text, " ");
            strcat(text, argv[i]);
        }
    }
    for (char *p = text; *p; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    if (at < 100 || at > 2900) { printf("lrb ft8: at 100..2900 Hz\n"); return 1; }
    if (dbm < -9 || dbm > 22) { printf("lrb ft8: dbm -9..22\n"); return 1; }
    if (!strcmp(sub, "send")) {
        if (!dial || !*text) { printf("lrb ft8 send <MHz> [ft4] [at Hz] [dbm N] [pa N] <text...>\n"); return 1; }
        return cmd_send(dial, m, at, dbm, slices, text, parity);
    }
    if (!strcmp(sub, "test")) {
        if (!dial) dial = 915000000u;
        return cmd_test(dial, m, at, dbm, slices, *text ? text : "LAKESHARK B");
    }
    if (!strcmp(sub, "synth")) return cmd_synth(m, at, *text ? text : "LAKESHARK B");
    if (!strcmp(sub, "listen")) {
        if (!dial) { printf("lrb ft8 listen <MHz> [ft4] [slots N]\n"); return 1; }
        if (slots < 1) slots = 1;
        if (slots > 240) slots = 240;
        return cmd_listen(dial, m, slots);
    }
    printf("lrb ft8 send <MHz> [ft4] [at Hz] [dbm N] [pa N] <text...>   B sends one FT8/FT4 frame from its own CPU\n"
           "lrb ft8 test [MHz] [ft4] [at Hz] [dbm N] [pa N] [text...]   B sends, A demodulates USB and decodes it\n"
           "lrb ft8 listen <MHz> [ft4] [slots N]                         A decodes FT8/FT4 at a dial frequency\n"
           "  (MHz is the USB dial; text: \"CQ K1ABC FN42\" or up to 13 characters of free text)\n");
    return 1;
}
