/* PSK31 on the dual LR2021 (`lrb psk`).

   B sends BPSK31 (G3PLX: varicode, 31.25 baud, a phase reversal for 0, the
   amplitude cosine-shaped through zero at each reversal) through the I/Q
   streaming path of lrb_ssb.c (seam fade and crystal drift correction
   included), its LO on the carrier, `audio` Hz above the dial, where an SSB
   rig tuned to the dial in USB hears it. 40 reversals lead in, 32 symbols of
   carrier end it.

   A decodes, live: its I/Q (125 kS/s, 10 kHz under the dial) is turned to
   the tone, averaged 125 at a time to 1 kS/s, through a 64-tap Hann matched
   filter; the symbol clock is steered slowly toward the circular mean of the
   envelope over the 32 sample phases; bits by differential detection; AFC
   from the squared symbol-to-symbol rotation; varicode. Before it locks it
   looks for the tone within +-240 Hz (a line at twice the offset in the
   squared signal), over the last second, every 0.256 s.

   Bench, 12-03 (B and A 915.010 MHz, the bench antennas): 3 of 3 loops
   decoded the 54-character test message exactly; A found B 199..216 Hz high.

     lrb psk tx [MHz] [audio Hz] [dbm N] <text...>
     lrb psk rx [MHz] [audio Hz] [secs N] [off Hz] [v]
     lrb psk loop [MHz] [v] <text...>  (A decodes while B sends, then compares)
     lrb psk stop
   v prints A's looks, its lines, and after a run each decision, the samples
   between decisions and the quality. */
#include "lrb.h"
#include "lr_wf_session.h"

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
void lrb_iqs_coh(bool on, bool keep);
void lrb_coh_feed(const int16_t *iq, size_t pairs, float hz);
void lrb_coh_print(const char *tag);
int lrb_iqs_awake_pct(void);
unsigned long long lrb_iqs_zero_pairs(void);
bool ls_cpu_busy(int *core0_pct, int *core1_pct);

/* 2000 pairs/s, 64 a symbol: B's stream pauses at a run seam every 32767
   pairs and its carrier comes back at a random phase (about half of them
   flip a bit), so the slower the stream the fewer seams: one per 16.4 s
   here, one per second at 32000. */
#define TX_RATE   2000u
#define SPS_TX    64u                /* 32 ms */
#define RUN_PAIRS 32767u             /* one I/Q run */
#define FAST_RATE 64000u             /* `fast` / `coh`: a seam every 0.51 s, 16 symbols */
static unsigned s_rate = TX_RATE;
static bool s_coh_on;
#define PEAK      50.0f
#define A_RATE    125000
#define OFF_HZ    10000
#define DEC       125                /* -> 1000 S/s */
#define D_RATE    1000
#define SPS       32
#define NH        64                 /* matched filter taps */
#define ACQ_N     1024               /* 1 s looked at ... */
#define ACQ_HOP   256                /* ... every 0.256 s */
#define NSPEC     1924
#define RING      (A_RATE / 2)       /* pairs: 0.5 s */

/* G3PLX varicode, ASCII 0..127 (checked against the published table) */
static const char *const VARI[128] = {
    "1010101011", "1011011011", "1011101101", "1101110111", "1011101011", "1101011111", "1011101111", "1011111101",
    "1011111111", "11101111",   "11101",      "1101101111", "1011011101", "11111",      "1101110101", "1110101011",
    "1011110111", "1011110101", "1110101101", "1110101111", "1101011011", "1101101011", "1101101101", "1101010111",
    "1101111011", "1101111101", "1110110111", "1101010101", "1101011101", "1110111011", "1011111011", "1101111111",
    "1",          "111111111",  "101011111",  "111110101",  "111011011",  "1011010101", "1010111011", "101111111",
    "11111011",   "11110111",   "101101111",  "111011111",  "1110101",    "110101",     "1010111",    "110101111",
    "10110111",   "10111101",   "11101101",   "11111111",   "101110111",  "101011011",  "101101011",  "110101101",
    "110101011",  "110110111",  "11110101",   "110111101",  "111101101",  "1010101",    "111010111",  "1010101111",
    "1010111101", "1111101",    "11101011",   "10101101",   "10110101",   "1110111",    "11011011",   "11111101",
    "101010101",  "1111111",    "111111101",  "101111101",  "11010111",   "10111011",   "11011101",   "10101011",
    "11010101",   "111011101",  "10101111",   "1101111",    "1101101",    "101010111",  "110110101",  "101011101",
    "101110101",  "101111011",  "1010101101", "111110111",  "111101111",  "111111011",  "1010111111", "101101101",
    "1011011111", "1011",       "1011111",    "101111",     "101101",     "11",         "111101",     "1011011",
    "101011",     "1101",       "111101011",  "10111111",   "11011",      "111011",     "1111",       "111",
    "111111",     "110111111",  "10101",      "10111",      "101",        "110111",     "1111011",    "1101011",
    "11011111",   "1011101",    "111010101",  "1010110111", "110111011",  "1010110101", "1011010111", "1110110101",
};
/* code (leading 1, up to 10 bits) -> char + 1; 0 = none. In PSRAM, like every
   buffer here: internal RAM is kept for radio A's FIFO reader. */
static uint8_t *s_dec;

static bool vari_init(void)
{
    if (s_dec) return true;
    s_dec = heap_caps_calloc(1024, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_dec) return false;
    for (int c = 0; c < 128; c++) {
        unsigned v = 0;
        for (const char *p = VARI[c]; *p; p++) v = v << 1 | (unsigned)(*p - '0');
        if (v < 1024) s_dec[v] = (uint8_t)(c + 1);
    }
    return true;
}

/* ---- B: the transmitter ---------------------------------------------------- */

typedef struct { uint8_t *bits; size_t nbits; uint32_t hz; float fa; int dbm; unsigned rate; bool coh; } ptx_t;
/* Both tasks run on PSRAM stacks (no SPI or flash in them; internal RAM is
   kept for B's streaming task and A's reader): each ends by suspending
   itself and is deleted from outside before the next start. */
static TaskHandle_t s_tx_task, s_rx_task;
static void reap(TaskHandle_t *h)
{
    if (!*h) return;
    for (int i = 0; i < 400 && eTaskGetState(*h) != eSuspended; i++) vTaskDelay(pdMS_TO_TICKS(5));
    if (eTaskGetState(*h) == eSuspended) { vTaskDeleteWithCaps(*h); *h = NULL; }
}
static atomic_bool s_tx_busy, s_tx_stop;
static atomic_int s_tx_err;

static size_t put_char(uint8_t *bits, size_t n, unsigned ch)
{
    for (const char *p = VARI[ch & 127]; *p; p++) bits[n++] = (uint8_t)(*p - '0');
    bits[n++] = 0; bits[n++] = 0;
    return n;
}

static void ptx_task(void *arg)
{
    ptx_t *p = arg;
    /* A run is RUN_PAIRS pairs; symbols of RUN_PAIRS / m pairs (63 or 64 at
       2000/s, 2047 or 2048 at 64000/s) put every seam at the same place in a
       symbol. */
    const unsigned rate = p->rate, sps = rate * 32u / 1000u, m = (RUN_PAIRS + sps / 2) / sps;
    int8_t *buf = heap_caps_malloc(2 * (sps + 1), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* the four shapes once (reversal, steady, key up, key down): at 64000/s a
       cosf a pair kept this task from filling B's ring in time */
    int8_t *shape = heap_caps_malloc(4 * (size_t)sps, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (shape) for (unsigned t = 0; t < sps; t++) {
        const float u = (t + 0.5f) / sps;
        shape[t] = (int8_t)lrintf(PEAK * cosf((float)M_PI * u));
        shape[sps + t] = (int8_t)lrintf(PEAK);
        shape[2 * sps + t] = (int8_t)lrintf(PEAK * sinf(0.5f * (float)M_PI * u));
        shape[3 * sps + t] = (int8_t)lrintf(PEAK * cosf(0.5f * (float)M_PI * u));
    }
    if (!shape) { free(buf); buf = NULL; }
    if (p->coh) lrb_iqs_coh(true, true);
    /* B's LO sits on the PSK carrier and the I/Q is the bare BPSK amplitude
       at 0 Hz. The stream pauses 240..480 us at each run seam (every 32767
       pairs) and the LO keeps turning: an audio tone in the I/Q would come
       back rotated by 2 pi fa x the pause (86..173 deg at 1 kHz, a bit flip
       a second), a 0 Hz one comes back where it was, 1.5% of a symbol late. */
    int err = buf ? lrb_iqs_open(p->hz + (uint32_t)lrintf(p->fa), rate, p->dbm) : -4;
    if (!err) {
        float sgn = 1;
        if (rate != TX_RATE) {
            /* silence first, so each seam lands 5 ms before a symbol's middle:
               well clear of the decisions (at symbol edges) and of a reversal's
               zero (the middle), which radio A would take for a seam */
            const unsigned s0 = (sps / 2 + rate / 200) % sps;
            memset(buf, 0, 2 * s0);
            size_t sent = 0;
            while (sent < s0 && !lrb_iqs_done()) { sent += lrb_iqs_push(buf + 2 * sent, s0 - sent); if (sent < s0) vTaskDelay(pdMS_TO_TICKS(10)); }
        }
        /* symbol -2: ramp up, -1 .. nbits-1: the bits, nbits: ramp down */
        for (long s = -1; s <= (long)p->nbits && !atomic_load(&s_tx_stop); s++) {
            const int kind = s < 0 ? 2 : s == (long)p->nbits ? 3 : p->bits[s];
            const uint64_t j = (uint64_t)(s + 1);
            const unsigned len = (unsigned)((j + 1) * RUN_PAIRS / m - j * RUN_PAIRS / m);
            /* 0 Hz: all on I. A symbol one pair short of sps ends a pair early. */
            const int8_t *sh = shape + (size_t)kind * sps;
            for (unsigned t = 0; t < len; t++) { buf[2 * t] = sgn > 0 ? sh[t] : (int8_t)-sh[t]; buf[2 * t + 1] = 0; }
            if (kind == 0) sgn = -sgn;
            size_t sent = 0;
            while (sent < len && !lrb_iqs_done()) {
                sent += lrb_iqs_push(buf + 2 * sent, len - sent);
                if (sent < len) vTaskDelay(pdMS_TO_TICKS(10));
            }
            if (lrb_iqs_done()) break;
        }
        err = lrb_iqs_close();
    }
    if (p->coh) { lrb_coh_print("lrb psk"); lrb_iqs_coh(false, false); }
    atomic_store(&s_tx_err, err);
    free(buf);
    free(shape);
    free(p->bits);
    free(p);
    atomic_store(&s_tx_busy, false);
    vTaskSuspend(NULL);
}

static int psk_tx_start(uint32_t hz, float fa, int dbm, const char *text)
{
    if (atomic_exchange(&s_tx_busy, true)) { printf("lrb psk: B is already sending\n"); return 1; }
    if (!vari_init()) { atomic_store(&s_tx_busy, false); return 1; }
    const size_t len = strlen(text);
    ptx_t *p = calloc(1, sizeof(*p));
    if (p) p->bits = heap_caps_malloc(40 + 32 + 12 * (len + 2), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p || !p->bits) { free(p); atomic_store(&s_tx_busy, false); return 1; }
    size_t n = 0;
    for (int i = 0; i < 40; i++) p->bits[n++] = 0;                        /* 1.28 s of reversals */
    for (size_t i = 0; i < len; i++) n = put_char(p->bits, n, (unsigned char)text[i]);
    n = put_char(p->bits, n, '\n');
    for (int i = 0; i < 32; i++) p->bits[n++] = 1;                        /* 1 s of carrier */
    p->nbits = n; p->hz = hz; p->fa = fa; p->dbm = dbm; p->rate = s_rate; p->coh = s_coh_on;
    atomic_store(&s_tx_stop, false);
    atomic_store(&s_tx_err, 0);
    reap(&s_tx_task);
    if (xTaskCreatePinnedToCoreWithCaps(ptx_task, "psktx", 4096, p, 9, &s_tx_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        free(p->bits); free(p); atomic_store(&s_tx_busy, false); return 1;
    }
    printf("lrb psk: B sends %u symbols (%.1f s) at %.4f MHz + %.0f Hz, %u pairs/s%s\n", (unsigned)(n + 2), (n + 2) * 0.032, hz / 1e6,
           (double)fa, s_rate, s_coh_on ? ", seams set right by A (coh)" : "");
    return 0;
}

/* ---- A: the receiver ------------------------------------------------------- */

typedef struct {
    int16_t *ring;
    atomic_uint wr, rd, drops;
    atomic_bool quit, done;
    uint32_t hz;
    float fa, f_mix, secs;
    /* decimator */
    float nr, ni, sr, si, ar, ai;
    int cnt, renorm;
    /* acquisition */
    float *acq;
    int na, nfill, hop;
    bool locked, cand;
    float spec[NSPEC];
    float cand_p, cand_f, cand_db;
    /* matched filter, clock, detector */
    float h[NH], hr[NH], hi[NH];
    int hk;
    float E[SPS], cs[SPS], sn[SPS];
    float at;                         /* the sampling phase, tracked slowly */
    int ph, since, since_last;
    float pr, pi, qr, qi, lvl;
    unsigned shreg;
    int bad;
    /* bit sense: a lock more than ~8 Hz off lets the AFC settle half a baud
       away, where every bit reads inverted (the lead-in reversals come out as
       ones). Varicode cannot tell: nearly every string a flipped stream breaks
       into is a valid character. Runs can: right-way text never has 3..7 zeros
       in a row (no 00 inside a code, exactly 00 between), a flipped one has
       them at every o, n, s; 12+ in a row is idle on the right side. */
    unsigned run_bit, run_len;
    float bad_raw, bad_flip;
    bool inv;
    unsigned inv_flips, inv_syms;
    char out[1024];
    unsigned nout, syms, syms0;
    float afc_total, acq_e;
    unsigned acqs, pairs;
    unsigned drop_ev, batch_max, sleeps;
    int64_t proc_us, acq_us;
    int64_t t0, drop_first_us;
    int busy_n, busy0[40], busy1[40];
    bool verbose;
    char bits[1100];                  /* verbose: each decision, and the samples since the last */
    uint8_t iv[1100];
    float qs[1100];
} prx_t;

static prx_t *s_rx;
static bool s_verbose;
static float s_skew;

static void prx_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    prx_t *r = ctx;
    if (!data) return;
    const int16_t *s = (const int16_t *)data;
    size_t pairs = bytes / 4;
    if (s_coh_on) lrb_coh_feed(s, pairs, OFF_HZ + r->fa);
    unsigned w = atomic_load_explicit(&r->wr, memory_order_relaxed);
    const unsigned rd = atomic_load_explicit(&r->rd, memory_order_acquire);
    if (pairs > RING - (w - rd)) {
        atomic_fetch_add(&r->drops, (unsigned)(pairs - (RING - (w - rd)))); pairs = RING - (w - rd);
        if (!r->drop_ev++) r->drop_first_us = esp_timer_get_time() - r->t0;
    }
    for (size_t i = 0; i < pairs; i++, w++) {
        r->ring[2 * (w % RING)] = s[2 * i];
        r->ring[2 * (w % RING) + 1] = s[2 * i + 1];
    }
    atomic_store_explicit(&r->wr, w, memory_order_release);
}

static void set_mix(prx_t *r)
{
    const float w = -2 * (float)M_PI * r->f_mix / A_RATE;
    r->sr = cosf(w); r->si = sinf(w);
}

static void emit(prx_t *r, char c)
{
    if (r->nout < sizeof(r->out) - 1) r->out[r->nout++] = c;
    putchar(c);
    if (c == '\n') printf("psk> ");
    fflush(stdout);
}

/* the tone within +-240 Hz: a line at twice its offset in y^2 */
static void acquire(prx_t *r)
{
    float best = 0, fbest = 0;
    double mean = 0;
    int nm = 0;
    for (float f2 = -480; f2 <= 480; f2 += 0.5f) {
        const float w = -2 * (float)M_PI * f2 / D_RATE, dr = cosf(w), di = sinf(w);
        float cr = 1, ci = 0, sr = 0, si = 0;
        for (int i = 0, k = r->na; i < ACQ_N; i++, k = (k + 1) % ACQ_N) {   /* oldest first */
            const float a = r->acq[2 * k], b = r->acq[2 * k + 1];
            const float yr = a * a - b * b, yi = 2 * a * b;
            sr += yr * cr - yi * ci; si += yr * ci + yi * cr;
            const float t = cr * dr - ci * di; ci = cr * di + ci * dr; cr = t;
        }
        const float p = sr * sr + si * si;
        if (nm < NSPEC) r->spec[nm] = p;
        mean += p; nm++;
        if (p > best) { best = p; fbest = f2; }
    }
    mean /= nm;
    if (r->verbose && best > 20 * mean) {   /* the strongest lines, as offsets from the best (tone domain) */
        printf("lrb psk: lines");
        for (int k = 2; k < nm - 2 && k < NSPEC - 2; k++) {
            const float p = r->spec[k];
            if (p > 0.03f * best && p >= r->spec[k - 1] && p >= r->spec[k + 1] && p >= r->spec[k - 2] && p >= r->spec[k + 2])
                printf(" %+.1f:%.0f", (double)((-480 + 0.5f * k - fbest) / 2), 10 * log10((double)(p / best)));
        }
        printf("\n");
    }
    r->acqs++;
    if (r->verbose) printf("lrb psk: look %u: line %.1f dB over the mean at %+.1f Hz (y rms %.3g, %u pairs in)\n", r->acqs,
                           10 * log10(best / mean + 1e-20), (double)fbest / 2, (double)sqrtf(r->acq_e / ACQ_N), r->pairs);
    /* Noise alone tops out near 9 dB over the mean. A window only partly
       filled by the signal places it coarsely, and a tone 8 Hz off already
       turns 90 deg a symbol, where the squared-rotation AFC can settle on the
       wrong side (reversals then read as steady): lock on the look where the
       line stops growing, the one with the most signal in it. */
    const bool line = best > 20 * mean;
    if (line && (!r->cand || best >= r->cand_p)) { r->cand = true; r->cand_p = best; r->cand_f = fbest; r->cand_db = 10 * log10f(best / (float)mean); return; }
    if (r->cand) {
        fbest = r->cand_f;
        r->cand = false;
        r->f_mix += fbest / 2 + s_skew;   /* `skew HZ`: a lock error on purpose (15.6: half a baud) */
        r->afc_total += fbest / 2 + s_skew;
        set_mix(r);
        r->locked = true;
        memset(r->hr, 0, sizeof(r->hr)); memset(r->hi, 0, sizeof(r->hi)); memset(r->E, 0, sizeof(r->E));
        r->pr = r->pi = 0; r->qr = r->qi = 0; r->shreg = 0; r->bad = 0; r->since = 0; r->lvl = 0; r->at = 0; r->syms0 = r->syms;
        r->run_bit = 0; r->run_len = 0; r->bad_raw = r->bad_flip = 0; r->inv = false;
        printf("\nlrb psk: A locked, tone %+.1f Hz from where it was looked for (line %.0f dB over the mean)\npsk> ",
               (double)r->afc_total, (double)r->cand_db);
        fflush(stdout);
    }
}

/* One raw decision into the run tracker; flips the sense when the runs say so. */
static void sense_track(prx_t *r, unsigned raw, bool good)
{
    if (!good) { r->run_bit = raw; r->run_len = 0; return; }   /* a weak decision breaks the run uncounted */
    if (raw == r->run_bit) { r->run_len++; return; }
    const unsigned b = r->run_bit, len = r->run_len;
    r->run_bit = raw; r->run_len = 1;
    r->bad_raw *= 0.97f; r->bad_flip *= 0.97f;
    if (b == 0) { if (len >= 3 && len <= 7) r->bad_raw += 1; else if (len >= 12) r->bad_flip += 1; }
    else        { if (len >= 3 && len <= 7) r->bad_flip += 1; else if (len >= 12) r->bad_raw += 1; }
    const float cur = r->inv ? r->bad_flip : r->bad_raw, other = r->inv ? r->bad_raw : r->bad_flip;
    if (cur >= 3 && cur > other + 2) {
        r->inv = !r->inv; r->inv_flips++; r->shreg = 0;
        printf("\nlrb psk: A %s the bits (the runs: %.1f against the old sense, %.1f against the new)\npsk> ",
               r->inv ? "inverts" : "un-inverts", (double)cur, (double)other);
        fflush(stdout);
    }
}

static void on_symbol(prx_t *r, float sr, float si)
{
    const float dr = sr * r->pr + si * r->pi, di = si * r->pr - sr * r->pi;   /* s conj(prev) */
    r->pr = sr; r->pi = si;
    r->syms++;
    const float p = sr * sr + si * si;
    r->lvl = r->lvl ? 0.95f * r->lvl + 0.05f * p : p;
    const unsigned raw = dr > 0;
    /* squared rotation: 0 for clean BPSK, otherwise twice the drift a symbol */
    const float d2r = dr * dr - di * di, d2i = 2 * dr * di, m = sqrtf(d2r * d2r + d2i * d2i) + 1e-20f;
    r->qr = 0.9f * r->qr + 0.1f * d2r / m; r->qi = 0.9f * r->qi + 0.1f * d2i / m;
    const float q = sqrtf(r->qr * r->qr + r->qi * r->qi);
    sense_track(r, raw, q > 0.4f && p > 0.3f * r->lvl);   /* runs counted only on a good signal (not the noise after it) */
    if (r->inv) r->inv_syms++;
    const unsigned bit = raw ^ (unsigned)r->inv;
    if (q > 0.3f && p > 0.2f * r->lvl) {
        const float e = 0.5f * atan2f(d2i, d2r);                 /* 2 pi f T */
        const float df = 0.1f * e / (2 * (float)M_PI * SPS / D_RATE);
        r->f_mix += df; r->afc_total += df;
        set_mix(r);
    }
    r->bad = q < 0.15f ? r->bad + 1 : 0;
    if (r->bad > 100) { r->locked = false; r->na = 0; printf("\nlrb psk: A lost the signal\n"); return; }
    if (r->syms - 1 < sizeof(r->bits) - 1) { r->bits[r->syms - 1] = (char)('0' + bit); r->iv[r->syms - 1] = (uint8_t)r->since_last; r->qs[r->syms - 1] = q; }
    r->shreg = r->shreg << 1 | bit;
    if ((r->shreg & 3) == 0) {
        const unsigned code = r->shreg >> 2;
        if (code && code < 1024 && s_dec[code] && q > 0.4f) emit(r, (char)(s_dec[code] - 1));
        r->shreg = 0;
    }
}

static void on_y(prx_t *r, float yr, float yi)
{
    if (!r->locked) {
        r->acq[2 * r->na] = yr; r->acq[2 * r->na + 1] = yi;
        r->na = (r->na + 1) % ACQ_N;
        if (r->nfill < ACQ_N) r->nfill++;
        if (++r->hop >= ACQ_HOP && r->nfill == ACQ_N) {
            r->hop = 0;
            r->acq_e = 0;
            for (int i = 0; i < 2 * ACQ_N; i++) r->acq_e += r->acq[i] * r->acq[i];
            const int64_t a0 = esp_timer_get_time();
            acquire(r);
            r->acq_us += esp_timer_get_time() - a0;
        }
        return;
    }
    r->hr[r->hk] = yr; r->hi[r->hk] = yi;
    r->hk = (r->hk + 1) % NH;
    float fr = 0, fi = 0;
    for (int k = 0, j = r->hk; k < NH; k++, j = (j + 1) % NH) { fr += r->h[k] * r->hr[j]; fi += r->h[k] * r->hi[j]; }
    /* The clock: the envelope by sample phase peaks mid-symbol (reversals dip
       to zero between symbols). Its circular mean is where to sample, but it
       is only steered toward it a little each symbol: B's stream pauses at
       each run seam, a dip that alone would drag a jumping clock a few
       samples off and cost a bit, while the pauses' real effect, the stream
       falling ~0.4 ms behind each second, is slow. */
    r->E[r->ph] = 0.9f * r->E[r->ph] + 0.1f * (fr * fr + fi * fi);
    int at = (int)lrintf(r->at) % SPS;
    if (at < 0) at += SPS;
    r->since++;
    if ((r->ph == at && r->since >= SPS / 2) || r->since >= SPS + SPS / 2) {
        float cx = 0, cy = 0;
        for (int k = 0; k < SPS; k++) { cx += r->E[k] * r->cs[k]; cy += r->E[k] * r->sn[k]; }
        float err = atan2f(cy, cx) * SPS / (2 * (float)M_PI) - r->at;
        while (err >= SPS / 2) err -= SPS;
        while (err < -SPS / 2) err += SPS;
        const float g = r->syms - r->syms0 < 24 ? 0.5f : 0.06f, step = g * err;
        r->at += step > 2 ? 2 : step < -2 ? -2 : step;
        while (r->at >= SPS) r->at -= SPS;
        while (r->at < 0) r->at += SPS;
        r->since_last = r->since; r->since = 0;
        on_symbol(r, fr, fi);
    }
    r->ph = (r->ph + 1) % SPS;
}

static void prx_task(void *arg)
{
    prx_t *r = arg;
    const int64_t until = esp_timer_get_time() + (int64_t)(r->secs * 1e6f);
    while (!atomic_load(&r->quit) && esp_timer_get_time() < until) {
        unsigned rd = atomic_load_explicit(&r->rd, memory_order_relaxed);
        const unsigned wr = atomic_load_explicit(&r->wr, memory_order_acquire);
        if (esp_timer_get_time() - r->t0 >= (int64_t)(r->busy_n + 1) * 1000000 && r->busy_n < 40) {
            int c0 = -1, c1 = -1;
            if (ls_cpu_busy(&c0, &c1)) { r->busy0[r->busy_n] = c0; r->busy1[r->busy_n] = c1; }
            r->busy_n++;
        }
        if (rd == wr) { r->sleeps++; vTaskDelay(pdMS_TO_TICKS(5)); continue; }
        r->pairs += wr - rd;
        if (wr - rd > r->batch_max) r->batch_max = wr - rd;
        const int64_t p0 = esp_timer_get_time();
        for (; rd != wr; rd++) {
            const float x = r->ring[2 * (rd % RING)], y = r->ring[2 * (rd % RING) + 1];
            r->ar += x * r->nr - y * r->ni;    /* x times the mixer, which turns by -f_mix */
            r->ai += x * r->ni + y * r->nr;
            const float t = r->nr * r->sr - r->ni * r->si; r->ni = r->nr * r->si + r->ni * r->sr; r->nr = t;
            if (++r->renorm == 4096) { r->renorm = 0; const float k = 1.0f / sqrtf(r->nr * r->nr + r->ni * r->ni); r->nr *= k; r->ni *= k; }
            if (++r->cnt == DEC) { on_y(r, r->ar / (DEC * 1024.0f), r->ai / (DEC * 1024.0f)); r->ar = r->ai = 0; r->cnt = 0; }
        }
        atomic_store_explicit(&r->rd, rd, memory_order_release);
        r->proc_us += esp_timer_get_time() - p0;
    }
    lr_wf_stats st;
    lr_wf_stop_if_stats(prx_consume, r, &st);
    ls_mesh_radio_hold_bg(false);
    if (r->verbose) {
        lr_wf_wide_status w;
        lr_wf_wide_get(&w);
        printf("lrb psk: A run: %u FIFO full, %u overflows; worst at %u us: drain gap %u, wake late %u, drain %u, peak FIFO %u, "
               "level %u, read %u, publish %u, agc %u, busy %u us\n", (unsigned)w.fifo_full, (unsigned)w.fifo_overflows,
               (unsigned)w.bad_at_us, (unsigned)w.bad_drain_gap_us, (unsigned)w.bad_wake_late_us, (unsigned)w.bad_drain_us,
               (unsigned)w.bad_peak_fifo, (unsigned)w.bad_level_us, (unsigned)w.bad_read_us, (unsigned)w.bad_publish_us,
               (unsigned)w.bad_agc_us, (unsigned)w.bad_busy_us);
        const unsigned n = r->syms < sizeof(r->bits) - 1 ? r->syms : sizeof(r->bits) - 1;
        r->bits[n] = 0;
        printf("lrb psk: bits %s\nlrb psk: iv", r->bits);
        for (unsigned k = 0; k < n; k++) printf(" %u", r->iv[k]);
        printf("\nlrb psk: q");
        for (unsigned k = 0; k < n; k++) printf(" %.2f", (double)r->qs[k]);
        printf("\n");
    }
    printf("\nlrb psk: cores busy %% by second (0/1):");
    for (int k = 1; k < r->busy_n; k++) printf(" %d/%d", r->busy0[k], r->busy1[k]);
    printf("; ring drops %u times, first at %.2f s; B's streamer awake %d%%\n", r->drop_ev, r->drop_first_us / 1e6, lrb_iqs_awake_pct());
    printf("lrb psk: decoder busy %.2f s (looks %u, %.2f s of it), %u sleeps, biggest batch %u pairs; B fed %llu pairs of silence (ring dry)\n", r->proc_us / 1e6, r->acqs, r->acq_us / 1e6, r->sleeps, r->batch_max, lrb_iqs_zero_pairs());
    printf("\nlrb psk: A stopped after %u symbols, AFC moved %+.1f Hz, %u pairs in, %u dropped (session %s, %u lost, %u gaps)\n",
           r->syms, (double)r->afc_total, r->pairs, atomic_load(&r->drops), esp_err_to_name(st.error), (unsigned)st.lost_pairs,
           (unsigned)st.gaps);
    printf("lrb psk: bit sense flipped %u time(s), %u symbols read inverted\n", r->inv_flips, r->inv_syms);
    atomic_store(&r->done, true);
    vTaskSuspend(NULL);
}

static void psk_rx_free(void)
{
    if (!s_rx) return;
    free(s_rx->ring); free(s_rx->acq); free(s_rx);
    s_rx = NULL;
}

static int psk_rx_start(uint32_t hz, float fa, float off, float secs)
{
    if (s_rx && !atomic_load(&s_rx->done)) { printf("lrb psk: A is already listening\n"); return 1; }
    psk_rx_free();
    if (!vari_init()) return 1;
    prx_t *r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r) return 1;
    r->ring = heap_caps_malloc((size_t)RING * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    r->acq = heap_caps_malloc(ACQ_N * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r->ring || !r->acq) { free(r->ring); free(r->acq); free(r); return 1; }
    s_rx = r;
    r->hz = hz; r->fa = fa; r->secs = secs; r->verbose = s_verbose;
    r->t0 = esp_timer_get_time();
    { int c0, c1; (void)ls_cpu_busy(&c0, &c1); }
    r->f_mix = OFF_HZ + fa + off;
    r->nr = 1;
    set_mix(r);
    float sum = 0;
    for (int k = 0; k < NH; k++) { r->h[k] = 0.5f - 0.5f * cosf(2 * (float)M_PI * (k + 0.5f) / NH); sum += r->h[k]; }
    for (int k = 0; k < NH; k++) r->h[k] /= sum;
    for (int k = 0; k < SPS; k++) { r->cs[k] = cosf(2 * (float)M_PI * k / SPS); r->sn[k] = sinf(2 * (float)M_PI * k / SPS); }
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb psk: mesh holds radio A\n"); psk_rx_free(); return 1; }
    lr_wf_set_wide_chip(false);
    const esp_err_t se = lr_wf_start_consumer(hz - OFF_HZ, prx_consume, r);
    if (se != ESP_OK) {
        ls_mesh_radio_hold_bg(false); printf("lrb psk: radio A did not start (%s)\n", esp_err_to_name(se)); psk_rx_free(); return 1;
    }
    reap(&s_rx_task);
    if (xTaskCreatePinnedToCoreWithCaps(prx_task, "pskrx", 6144, r, 8, &s_rx_task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        lr_wf_stats st; lr_wf_stop_if_stats(prx_consume, r, &st); ls_mesh_radio_hold_bg(false); psk_rx_free(); return 1;
    }
    printf("lrb psk: A listens at %.4f MHz + %.0f Hz (+-240 Hz) for %.0f s\n", hz / 1e6, (double)(fa + off), (double)secs);
    return 0;
}

int lrb_psk_command(int argc, char **argv)
{
    const char *op = argc >= 3 ? argv[2] : "";
    uint32_t hz = 915010000u;
    float fa = 1000, off = 0, secs = 60;
    int dbm = 0, i = 3, rep = 1;
    if (strcmp(op, "stop")) { s_rate = TX_RATE; s_coh_on = false; s_skew = 0; }
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "fast")) { s_rate = FAST_RATE; continue; }
        if (!strcmp(argv[i], "skew") && i + 1 < argc) { s_skew = strtof(argv[++i], NULL); continue; }
        if (!strcmp(argv[i], "coh")) { s_rate = FAST_RATE; s_coh_on = true; continue; }
        if (!strcmp(argv[i], "rep") && i + 1 < argc) { rep = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "audio") && i + 1 < argc) fa = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "off") && i + 1 < argc) off = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "secs") && i + 1 < argc) secs = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "dbm") && i + 1 < argc) dbm = atoi(argv[++i]);
        else if (!strcmp(argv[i], "v")) s_verbose = true;
        else if (!strcmp(argv[i], "q")) s_verbose = false;
        else if (argv[i][0] >= '0' && argv[i][0] <= '9' && strchr(argv[i], '.')) hz = (uint32_t)lround(strtod(argv[i], NULL) * 1e6);
        else break;
    }
    char text[256] = "";
    for (size_t n = 0; i < argc; i++) n += (size_t)snprintf(text + n, sizeof(text) - n, n ? " %s" : "%s", argv[i]);
    if (!strcmp(op, "tx")) return psk_tx_start(hz, fa, dbm, *text ? text : "CQ CQ de LakeShark");
    if (!strcmp(op, "rx")) return psk_rx_start(hz, fa, off, secs);
    if (!strcmp(op, "stop")) {
        atomic_store(&s_tx_stop, true);
        if (s_rx) atomic_store(&s_rx->quit, true);
        return 0;
    }
    if (!strcmp(op, "loop")) {
        const char *base = *text ? text : "the quick brown fox jumps over the lazy dog 0123456789";
        if (rep < 1) rep = 1;
        const size_t bl = strlen(base);
        if ((bl + 1) * (size_t)rep > 900) rep = (int)(900 / (bl + 1));
        char *big = heap_caps_malloc((bl + 1) * (size_t)rep + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!big) return 1;
        size_t bn = 0;
        for (int k = 0; k < rep; k++) bn += (size_t)sprintf(big + bn, k ? " %s" : "%s", base);
        const char *msg = big;
        const float tx_s = (40 + 32 + 12.0f * (strlen(msg) + 1)) * 0.032f + 0.2f;
        if (psk_rx_start(hz, fa, off, tx_s + 6)) { free(big); return 1; }
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (psk_tx_start(hz, fa, dbm, msg)) { atomic_store(&s_rx->quit, true); free(big); return 1; }
        while (atomic_load(&s_tx_busy)) vTaskDelay(pdMS_TO_TICKS(50));
        vTaskDelay(pdMS_TO_TICKS(1500));
        atomic_store(&s_rx->quit, true);
        while (!atomic_load(&s_rx->done)) vTaskDelay(pdMS_TO_TICKS(20));
        /* the decoded text against what was sent */
        prx_t *r = s_rx;
        r->out[r->nout] = 0;
        const char *got = strstr(r->out, msg);
        const size_t ml = strlen(msg);
        /* edits (missed, extra or wrong characters) between the message and
           the closest stretch of what A printed */
        unsigned *d0 = malloc((r->nout + 1) * sizeof(unsigned)), *d1 = malloc((r->nout + 1) * sizeof(unsigned));
        unsigned edits = (unsigned)ml;
        if (d0 && d1) {
            for (unsigned j = 0; j <= r->nout; j++) d0[j] = 0;
            for (size_t i = 1; i <= ml; i++) {
                d1[0] = (unsigned)i;
                for (unsigned j = 1; j <= r->nout; j++) {
                    unsigned v = d0[j - 1] + (msg[i - 1] != r->out[j - 1]);
                    if (d0[j] + 1 < v) v = d0[j] + 1;
                    if (d1[j - 1] + 1 < v) v = d1[j - 1] + 1;
                    d1[j] = v;
                }
                unsigned *t = d0; d0 = d1; d1 = t;
            }
            for (unsigned j = 0; j <= r->nout; j++) if (d0[j] < edits) edits = d0[j];
        }
        free(d0); free(d1);
        printf("lrb psk: B error %d; A decoded %u characters, %s\n", atomic_load(&s_tx_err), r->nout,
               got ? "the message exactly" : "");
        if (!got) printf("lrb psk: %u edits from the %u-character message (%.0f%% right)\n", edits, (unsigned)ml,
                         100.0 * (ml - (edits < ml ? edits : ml)) / ml);
        free(big);
        return 0;
    }
    printf("lrb psk tx [MHz] [audio Hz] [dbm N] <text> | rx [MHz] [audio Hz] [secs N] [off Hz] | loop [MHz] [rep N] <text> | stop;  fast: 64000 pairs/s, coh: that and A sets each seam right\n");
    return 1;
}
