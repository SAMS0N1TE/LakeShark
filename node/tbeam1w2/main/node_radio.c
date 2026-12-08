/* LR2021 jobs. One runs at a time on core 1 (the FIFO loop busy-polls).
 *
 *   watch <MHz>[,<MHz>...] [thr=8] [bw=12.5] [g=10] [b=4]
 *       Channel activity on up to six frequencies (the P25 helper: the P4
 *       stays on the control channel, the node watches voice channels or a
 *       neighbour site). Each pass tunes every frequency, takes 16 ms of I/Q
 *       at 125 kS/s, and measures the power inside +-bw/2 with an FFT, so a
 *       neighbour channel does not count. Fixed gain: AGC would flatten the
 *       very level change this looks for.
 *         CA <hz> on <dB_over_floor> <dBFS>
 *         CA <hz> off <ms> <peak_dB_over_floor>
 *   survey <lo_MHz> <hi_MHz> [g=10] [b=4]
 *       Peak-hold spectrum of the span in 128 columns; 500 kS/s captures,
 *       the middle 400 kHz of each used. One pass emits
 *         SV <lo_hz> <hi_hz> <first_col> <hex dB+160 per column, 64 columns>
 *         SP <hz> <dBFS>         strongest column of the pass
 *   census <MHz> [ksps=500] [thr=10] [fp=500] [g=10] [b=4]
 *       Burst carrier census (each burst's carrier to ~0.01 ppm, FSK second
 *       tone, width, duration, rise time):
 *         XT t_s abs_hz off_hz p2_off_hz p2_db width_hz dur_ms rise_us pwr_db n
 */
#include "node.h"
#include "radio.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define SFFT 512u
static volatile bool stop_req;
static volatile job_kind current = JOB_IDLE;
static QueueHandle_t jobq;
static uint8_t sbuf[4096];

typedef struct {
    job_kind kind;
    uint32_t hz[WATCH_MAX]; unsigned n;
    float thr_db, bw_hz;
    uint8_t gain, boost;
    uint32_t lo, hi;
    unsigned ksps;
} job_t;

job_kind job_current(void) { return current; }
const char *job_name(job_kind k)
{
    static const char *const n[] = {"idle", "watch", "survey", "census"};
    return k <= JOB_CENSUS ? n[k] : "?";
}
void job_stop(void) { stop_req = true; }

/* ------------------------------------------------------------ FFT */
static void fft(float *re, float *im, unsigned n)
{
    for(unsigned i = 1, j = 0; i < n; i++) {
        unsigned bit = n >> 1;
        for(; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if(i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for(unsigned len = 2; len <= n; len <<= 1) {
        const float a = -2.0f * (float)M_PI / len;
        const float wr = cosf(a), wi = sinf(a);
        for(unsigned i = 0; i < n; i += len) {
            float cr = 1, ci = 0;
            for(unsigned k = 0; k < len / 2; k++) {
                const unsigned p = i + k, q = p + len / 2;
                const float tr = re[q] * cr - im[q] * ci, ti = re[q] * ci + im[q] * cr;
                re[q] = re[p] - tr; im[q] = im[p] - ti; re[p] += tr; im[p] += ti;
                const float nr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = nr;
            }
        }
    }
}
static float hann[SFFT];
static float fre[SFFT], fim[SFFT], pwr[SFFT];

/* ------------------------------------------------------------ capture */
typedef struct { int16_t *iq; unsigned want, got, skip, pb; } cap_t;
static bool cap_sink(void *c, const uint8_t *p, size_t n, uint64_t first)
{
    (void)first;
    cap_t *k = c;
    const unsigned pairs = n / k->pb;
    for(unsigned i = 0; i < pairs && k->got < k->want; i++, p += k->pb) {
        if(k->skip) { k->skip--; continue; }
        int16_t I, Q;
        if(k->pb == 4) { I = (int16_t)(p[0] | (p[1] << 8)); Q = (int16_t)(p[2] | (p[3] << 8)); }
        else { I = (int16_t)((int8_t)p[0] * 256); Q = (int16_t)((int8_t)p[1] * 256); }
        k->iq[2 * k->got] = I; k->iq[2 * k->got + 1] = Q;
        k->got++;
    }
    return k->got < k->want && !stop_req;
}

static int16_t capbuf[2 * SFFT * 4];
static unsigned rate_now;

static int tune(uint32_t hz, uint32_t bw, uint8_t gain, uint8_t boost)
{
    lr2021_iq_rx rx = radio_dev_n(0)->rx;
    rx.frequency_hz = hz; rx.route = 0; rx.bandwidth_hz = bw; rx.gain_step = gain; rx.boost = boost;
    uint16_t errs = 0;
    int e = radio_apply_n(0, &rx, &errs);
    rate_now = lr2021_iq_rx_rate(&radio_dev_n(0)->rx);
    return e;
}

/* Averaged power spectrum of capbuf (nseg x SFFT pairs) into pwr[], linear,
 * DC removed; full scale sine = 0 dB. */
static void spectrum(unsigned nseg)
{
    for(unsigned i = 0; i < SFFT; i++) pwr[i] = 0;
    for(unsigned s = 0; s < nseg; s++) {
        const int16_t *x = capbuf + 2 * s * SFFT;
        float mi = 0, mq = 0;
        for(unsigned i = 0; i < SFFT; i++) { mi += x[2 * i]; mq += x[2 * i + 1]; }
        mi /= SFFT; mq /= SFFT;
        for(unsigned i = 0; i < SFFT; i++) { fre[i] = (x[2 * i] - mi) * hann[i]; fim[i] = (x[2 * i + 1] - mq) * hann[i]; }
        fft(fre, fim, SFFT);
        for(unsigned i = 0; i < SFFT; i++) pwr[i] += fre[i] * fre[i] + fim[i] * fim[i];
    }
    const float norm = 1.0f / (nseg * (32767.0f * SFFT * 0.5f) * (32767.0f * SFFT * 0.5f));
    for(unsigned i = 0; i < SFFT; i++) pwr[i] *= norm;
}
static float bin_hz(unsigned i) { const float b = (float)rate_now / SFFT; return (i < SFFT / 2 ? (float)i : (float)i - SFFT) * b; }
static float db(float x) { return 10.0f * log10f(x + 1e-15f); }

/* ------------------------------------------------------------ hop engine
 * One FIFO session for a whole plan of frequencies: the library retunes
 * inside the session (lr2021_iq_session.hop), so a dwell costs the retune
 * plus the samples, not a chip reset and full configuration each time.
 * dwell() runs between dwells with capbuf full; the radio idles meanwhile. */
typedef struct {
    const uint32_t *hz; unsigned n, idx;
    unsigned want, settle;
    cap_t k;
    void (*dwell)(unsigned idx);
    int32_t ppb;
    unsigned dwells, sessions, fails;
} hop_t;
static hop_t HP;

static uint32_t hop_next(void *ctx)
{
    (void)ctx;
    if(HP.k.got >= HP.want) { HP.dwells++; HP.dwell(HP.idx); }
    if(stop_req) return 0;
    HP.idx = (HP.idx + 1) % HP.n;
    HP.k.got = 0; HP.k.skip = HP.settle;
    return lr2021_iq_correct_hz(HP.hz[HP.idx], HP.ppb);
}

static int hop_run(uint32_t bw, uint8_t gain, uint8_t boost)
{
    HP.idx = 0; HP.dwells = HP.sessions = HP.fails = 0;
    HP.ppb = radio_dev_n(0)->board.freq_ppb;
    while(!stop_req && HP.fails < 8) {
        /* Full configuration at the current frequency (front-end calibration
         * there), then hop from it. */
        if(tune(HP.hz[HP.idx], bw, gain, boost)) { HP.fails++; vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        HP.k = (cap_t){.iq = capbuf, .want = HP.want, .skip = HP.settle, .pb = lr2021_iq_rx_pair_bytes(&radio_dev_n(0)->rx)};
        lr2021_iq_session s = {0};
        s.duration_ms = 0; s.fifo_capacity = 1024; s.max_read = 1020; s.check_bytes = 2040;
        s.buffer = sbuf; s.buffer_size = sizeof(sbuf);
        s.hop = hop_next;
        lr2021_iq_result r = {0};
        int e = lr2021_iq_stream_session(radio_hal_n(0), &s, cap_sink, &HP.k, &r);
        HP.sessions++;
        if(e && !stop_req) {
            HP.fails++;
            node_emit("ER hop session %d flags %02X hops %u recovery %d", e, r.fifo_flags, r.hops, r.recovery_error);
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    return HP.fails >= 8 ? -1 : 0;
}

/* ------------------------------------------------------------ watch */
static struct { float floor_lin, peak_db; bool on, init; uint64_t on_us; unsigned seen; } wst[WATCH_MAX];
static const job_t *wjob;
static uint64_t last_ws;
static unsigned ws_cycles, ws_dwells;

static void watch_dwell(unsigned i)
{
    const job_t *j = wjob;
    spectrum(2);
    const float half = j->bw_hz / 2;
    float p = 0;
    for(unsigned b = 2; b < SFFT - 1; b++) if(fabsf(bin_hz(b)) <= half) p += pwr[b];
    const float pdb = db(p);
    if(!wst[i].init) { wst[i].floor_lin = p; wst[i].init = true; }
    const float over = pdb - db(wst[i].floor_lin);
    if(!wst[i].on && wst[i].seen > 8 && over > j->thr_db) {
        wst[i].on = true; wst[i].on_us = esp_timer_get_time(); wst[i].peak_db = over;
        V.w[i].keyups++;
        node_emit("CA %lu on %.1f %.1f %lu", (unsigned long)j->hz[i], over, pdb, (unsigned long)(esp_timer_get_time() / 1000));
    } else if(wst[i].on) {
        if(over > wst[i].peak_db) wst[i].peak_db = over;
        if(over < j->thr_db - 3) {
            wst[i].on = false;
            const unsigned ms = (unsigned)((esp_timer_get_time() - wst[i].on_us) / 1000);
            V.w[i].on_ms += ms;
            node_emit("CA %lu off %u %.1f %lu", (unsigned long)j->hz[i], ms, wst[i].peak_db, (unsigned long)(esp_timer_get_time() / 1000));
        }
    }
    /* Floor: fast down, slow up, frozen while keyed. */
    if(!wst[i].on) wst[i].floor_lin = p < wst[i].floor_lin ? 0.7f * wst[i].floor_lin + 0.3f * p
                                                            : 0.995f * wst[i].floor_lin + 0.005f * p;
    wst[i].seen++;
    V.w[i].db = pdb; V.w[i].floor_db = db(wst[i].floor_lin); V.w[i].on = wst[i].on;
    /* History: one column per 8 passes, keeping the pass maximum. */
    int lvl = (int)(over / 3.0f);
    lvl = lvl < 0 ? 0 : lvl > 15 ? 15 : lvl;
    if(V.w_cycles % 8 == 0 && i == 0) for(unsigned k = 0; k < j->n; k++) { memmove(V.w[k].hist, V.w[k].hist + 1, HIST - 1); V.w[k].hist[HIST - 1] = 0; }
    if(lvl > V.w[i].hist[HIST - 1]) V.w[i].hist[HIST - 1] = (uint8_t)lvl;
    if(i == j->n - 1) {
        V.w_cycles++;
        const uint64_t now = esp_timer_get_time();
        if(now - last_ws >= 10000000u) {
            char b[NODE_LINE_MAX]; int n = 0;
            const unsigned cyc = V.w_cycles - ws_cycles;
            n += snprintf(b + n, sizeof(b) - n, "WS %u %.1fms/pass %.2fms/dwell", V.w_cycles,
                          (now - last_ws) / 1000.0 / (cyc ? cyc : 1), (now - last_ws) / 1000.0 / ((HP.dwells - ws_dwells) ? (HP.dwells - ws_dwells) : 1));
            for(unsigned k = 0; k < j->n && n < (int)sizeof(b) - 28; k++)
                n += snprintf(b + n, sizeof(b) - n, " %lu:%.1f:%.1f", (unsigned long)j->hz[k], V.w[k].db - V.w[k].floor_db, V.w[k].floor_db);
            node_emit("%s", b);
            last_ws = now; ws_cycles = V.w_cycles; ws_dwells = HP.dwells;
        }
    }
}

static void run_watch(const job_t *j)
{
    const unsigned path = lr2021_iq_path(j->hz[0], LR2021_IQ_PATH_AUTO);
    for(unsigned i = 1; i < j->n; i++)
        if(lr2021_iq_path(j->hz[i], LR2021_IQ_PATH_AUTO) != path) { node_emit("ER watch frequencies span both RX paths"); return; }
    memset(wst, 0, sizeof(wst));
    wjob = j;
    V.w_n = j->n; V.w_cycles = 0;
    for(unsigned i = 0; i < j->n; i++) { memset(&V.w[i], 0, sizeof(V.w[i])); V.w[i].hz = j->hz[i]; }
    last_ws = esp_timer_get_time(); ws_cycles = 0; ws_dwells = 0;
    HP.hz = j->hz; HP.n = j->n; HP.want = SFFT * 2; HP.settle = 64; HP.dwell = watch_dwell;
    hop_run(31250, j->gain, j->boost);
    for(unsigned i = 0; i < j->n; i++)
        if(wst[i].on) node_emit("CA %lu off %u %.1f %lu", (unsigned long)j->hz[i],
                                (unsigned)((esp_timer_get_time() - wst[i].on_us) / 1000), wst[i].peak_db,
                                (unsigned long)(esp_timer_get_time() / 1000));
}

/* ------------------------------------------------------------ survey */
static float SV_USE = 400000.0f;      /* middle 80% of each dwell */
static const job_t *sjob;
static uint32_t *sv_plan;
static unsigned sv_steps;
static float sv_col[SV_BINS];
static uint64_t sv_t0;

static void survey_dwell(unsigned s)
{
    const job_t *j = sjob;
    const uint32_t span = j->hi - j->lo, center = sv_plan[s];
    spectrum(4);
    for(unsigned b = 2; b < SFFT - 1; b++) {
        const float f = bin_hz(b);
        if(fabsf(f) > SV_USE / 2) continue;
        const float abs_hz = center + f;
        if(abs_hz < j->lo || abs_hz >= j->hi) continue;
        const unsigned c = (unsigned)((abs_hz - j->lo) * SV_BINS / span);
        const float d = db(pwr[b]);
        if(c < SV_BINS && d > sv_col[c]) sv_col[c] = d;
    }
    if(s != sv_steps - 1) return;
    unsigned best = 0;
    for(unsigned c = 0; c < SV_BINS; c++) {
        const int d = sv_col[c] < -127 ? -127 : sv_col[c] > 0 ? 0 : (int)sv_col[c];
        V.sv_db[c] = (int8_t)d;
        if(d > V.sv_pk[c]) V.sv_pk[c] = (int8_t)d;
        if(sv_col[c] > sv_col[best]) best = c;
    }
    V.sv_cursor = best; V.sv_pass++;
    for(unsigned half = 0; half < 2; half++) {
        char hex[129];
        for(unsigned c = 0; c < 64; c++) {
            const int v = V.sv_db[half * 64 + c] + 160;
            snprintf(hex + 2 * c, 3, "%02x", v < 0 ? 0 : v > 255 ? 255 : v);
        }
        node_emit("SV %lu %lu %u %s", (unsigned long)j->lo, (unsigned long)j->hi, half * 64, hex);
    }
    const uint64_t now = esp_timer_get_time();
    node_emit("SP %lu %.1f %ums %u", (unsigned long)(j->lo + (uint64_t)span * (2 * best + 1) / (2 * SV_BINS)),
              sv_col[best], (unsigned)((now - sv_t0) / 1000), sv_steps);
    sv_t0 = now;
    for(unsigned c = 0; c < SV_BINS; c++) sv_col[c] = -200;
}

static void run_survey(const job_t *j)
{
    const uint32_t span = j->hi - j->lo;
    SV_USE = j->ksps * 1000.0f * 0.8f;
    sv_steps = span <= SV_USE ? 1 : (unsigned)ceilf(span / SV_USE);
    sv_plan = heap_caps_malloc(sv_steps * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    if(!sv_plan) { node_emit("ER survey memory"); return; }
    for(unsigned s = 0; s < sv_steps; s++)
        sv_plan[s] = sv_steps == 1 ? j->lo + span / 2 : j->lo + (uint32_t)(SV_USE * s + SV_USE / 2);
    if(lr2021_iq_path(j->lo, LR2021_IQ_PATH_AUTO) != lr2021_iq_path(j->hi, LR2021_IQ_PATH_AUTO)) {
        node_emit("ER survey span crosses the RX path split");
        free(sv_plan); sv_plan = NULL;
        return;
    }
    sjob = j;
    V.sv_lo = j->lo; V.sv_hi = j->hi; V.sv_pass = 0;
    for(unsigned c = 0; c < SV_BINS; c++) { V.sv_db[c] = -128; V.sv_pk[c] = -128; sv_col[c] = -200; }
    sv_t0 = esp_timer_get_time();
    HP.hz = sv_plan; HP.n = sv_steps; HP.want = SFFT * 4; HP.settle = 128; HP.dwell = survey_dwell;
    hop_run(j->ksps * 250u, j->gain, j->boost);
    free(sv_plan); sv_plan = NULL;
}

/* ------------------------------------------------------------ census
 * The session sink only copies into a PSRAM ring (the FIFO gives ~0.5 ms of
 * slack at 2 MB/s, less than per-sample work on a burst takes); a DSP task
 * on core 0 runs the burst detector and the FFT measurement from the ring.
 *
 * Fingerprints: each measured burst is matched against the transmitters
 * already seen by carrier (within fp_hz, the slow crystal drift is tracked),
 * second-tone spacing (FSK deviation) and duration. A new one prints
 *   FP <id> new <hz> <dev_hz|ook> <dur_ms>
 * and every XT line ends in its fp=<id>. Cheap 433/315 MHz crystals sit tens
 * of ppm apart, so a remote, a weather station or a tyre sensor keeps the
 * same id each time it comes back. */
#define CAP 65536u
#define BLK 64u
#define FFT_MAX 16384u
#define RB (512u * 1024u)
#define FP_MAX 64
typedef struct { int16_t *iq; unsigned n; uint64_t t_us; unsigned rise_blk; } burst_t;
typedef struct { double hz; float dev, dur; uint32_t n; float first_t, last_t; bool fsk, wide; } fp_t;
static struct {
    burst_t b;
    unsigned rate, pair_bytes; uint32_t center_hz; float thr, fp_hz, bw_hz; unsigned xt_sec, xt_in_sec, xt_dropped;
    double floor_e; uint64_t blk_e; unsigned blk_n; bool in; unsigned quiet, rise_blk; float peak_e; double max_e;
    int16_t pre[2 * BLK]; unsigned pre_n;
    uint64_t t0_us, pairs_seen, sess_t0;
    unsigned bursts, analysed, overruns;
    volatile bool dsp_stop, dsp_done;
    fp_t fp[FP_MAX]; unsigned nfp;
} X;
static float *cre, *cim;
static uint8_t *ring;
static volatile uint32_t rb_head, rb_tail;
static int16_t blkbuf[BLK * 2];

/* wide: the burst fills the filter (e.g. BLE seen through 125 kHz), so its peak
   bin is random; such bursts match on duration only and keep the centre as hz. */
static int fingerprint(double hz, float dev, bool fsk, bool wide, float dur, float t)
{
    int best = -1; double bd = 1e9;
    if(wide) { hz = X.center_hz; dev = 0; fsk = false; }
    for(unsigned i = 0; i < X.nfp; i++) {
        fp_t *f = &X.fp[i];
        const double d = fabs(f->hz - hz);
        if(f->wide != wide) continue;
        if(d > X.fp_hz || f->fsk != fsk) continue;
        if(fsk && fabsf(f->dev - dev) > 1500) continue;
        if(dur > f->dur * 2.5f || dur < f->dur * 0.4f) continue;
        if(d < bd) { bd = d; best = (int)i; }
    }
    if(best >= 0) {
        fp_t *f = &X.fp[best];
        f->hz = f->hz * 0.8 + hz * 0.2;   /* follow the crystal's drift */
        f->dur = f->dur * 0.8f + dur * 0.2f;
        f->n++; f->last_t = t;
        return best;
    }
    unsigned slot = X.nfp < FP_MAX ? X.nfp++ : 0;
    if(X.nfp == FP_MAX) {   /* full: reuse the least recently seen */
        for(unsigned i = 1; i < FP_MAX; i++) if(X.fp[i].last_t < X.fp[slot].last_t) slot = i;
    }
    X.fp[slot] = (fp_t){.hz = hz, .dev = dev, .dur = dur, .n = 1, .first_t = t, .last_t = t, .fsk = fsk, .wide = wide};
    if(wide) node_emit("FP %u new %.1f wide %.2f", slot, hz, dur);
    else if(fsk) node_emit("FP %u new %.1f %.0f %.2f", slot, hz, dev, dur);
    else node_emit("FP %u new %.1f ook %.2f", slot, hz, dur);
    return (int)slot;
}

static void analyse(const burst_t *b)
{
    const unsigned n0 = b->n;
    const float fs = (float)X.rate;
    if(n0 < 256) return;
    unsigned skip = n0 / 10, use = n0 - 2 * skip, N = 256;
    while(N * 2 <= use && N * 2 <= FFT_MAX) N *= 2;
    const int16_t *s = b->iq + 2 * (skip + (use - N) / 2);
    float mi = 0, mq = 0; double pw = 0;
    for(unsigned i = 0; i < N; i++) { mi += s[2 * i]; mq += s[2 * i + 1]; }
    mi /= N; mq /= N;
    for(unsigned i = 0; i < N; i++) {
        const float w = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / (N - 1));
        const float I = (float)s[2 * i] - mi, Q = (float)s[2 * i + 1] - mq;
        pw += I * I + Q * Q;
        cre[i] = I * w; cim[i] = Q * w;
    }
    fft(cre, cim, N);
    float mx = -1e9f; unsigned k1 = 0;
    for(unsigned i = 0; i < N; i++) {
        float m = 10.0f * log10f(cre[i] * cre[i] + cim[i] * cim[i] + 1e-9f);
        if(i < 3 || i > N - 3) m = -1e9f;
        cre[i] = m;
        if(m > mx) { mx = m; k1 = i; }
    }
    float d1 = 0;
    {
        const float a = cre[(k1 + N - 1) % N], c = cre[(k1 + 1) % N], den = a - 2 * mx + c;
        if(den < 0) d1 = 0.5f * (a - c) / den;
    }
    float m2 = -1e9f; unsigned k2 = 0;
    for(unsigned i = 0; i < N; i++) {
        const int dk = (int)i - (int)k1, dd = abs(dk) < (int)N / 2 ? abs(dk) : (int)N - abs(dk);
        if(dd >= 8 && cre[i] > m2) { m2 = cre[i]; k2 = i; }
    }
    unsigned wide = 0;
    for(unsigned i = 0; i < N; i++) if(cre[i] > mx - 10.0f) wide++;
    const float bin = fs / N;
    float f1 = ((float)k1 + d1) * bin; if(f1 >= fs / 2) f1 -= fs;
    float f2 = (float)k2 * bin; if(f2 >= fs / 2) f2 -= fs;
    const double pdb = 10.0 * log10(pw / N / (32767.0 * 32767.0) + 1e-20);
    const float t = (b->t_us - X.t0_us) / 1e6f, dur = n0 * 1000.0f / fs;
    const bool fsk = m2 - mx > -12.0f;
    const bool wd = wide * bin >= 0.4f * X.bw_hz;
    const int id = fingerprint((double)X.center_hz + f1, f2 - f1, fsk, wd, dur, t);
    X.analysed++;
    const unsigned h = V.xt_head % XT_KEEP;
    V.xt[h].t = t; V.xt[h].off = f1; V.xt[h].dur = dur; V.xt[h].db = (float)pdb;
    V.xt_head++;
    V.xt_ids = X.nfp;
    /* At most 10 XT lines a second: a busy band must not swamp the BLE link. */
    const unsigned sec = (unsigned)t;
    if(sec != X.xt_sec) { X.xt_sec = sec; X.xt_in_sec = 0; }
    if(++X.xt_in_sec > 10) { X.xt_dropped++; return; }
    node_emit("XT %.4f %.1f %+.1f %+.1f %.1f %.0f %.2f %u %.1f %u fp=%d", t, (double)X.center_hz + f1, f1, f2, m2 - mx,
              wide * bin, dur, (unsigned)(b->rise_blk * BLK * 1e6 / fs), pdb, N, id);
}

static inline void push(int16_t i, int16_t q)
{
    burst_t *b = &X.b;
    if(b->n < CAP) { b->iq[2 * b->n] = i; b->iq[2 * b->n + 1] = q; b->n++; }
}
static void end_burst(void)
{
    const unsigned trim = X.quiet * BLK;
    X.b.n = X.b.n > trim ? X.b.n - trim : 0;
    X.in = false;
    analyse(&X.b);   /* the ring buffers the stream meanwhile */
}
static void block_done(const int16_t *blk)
{
    const double e = (double)X.blk_e / BLK;
    if(X.floor_e <= 0) X.floor_e = e;
    if(e > X.max_e) X.max_e = e;
    if(!X.in) {
        if(e > X.floor_e * X.thr) {
            X.in = true; X.quiet = 0; X.rise_blk = 0; X.peak_e = (float)e;
            X.b.n = 0; X.b.rise_blk = 0;
            X.b.t_us = X.t0_us + (uint64_t)((X.pairs_seen - BLK) * 1e6 / X.rate);
            for(unsigned k = 0; k < X.pre_n; k++) push(X.pre[2 * k], X.pre[2 * k + 1]);
            for(unsigned k = 0; k < BLK; k++) push(blk[2 * k], blk[2 * k + 1]);
            X.bursts++; V.xt_bursts = X.bursts;
        } else {
            X.floor_e = X.floor_e * 0.995 + e * 0.005;
            memcpy(X.pre, blk, BLK * 2 * sizeof(int16_t)); X.pre_n = BLK;
        }
        return;
    }
    if(e > X.peak_e) { X.peak_e = (float)e; X.b.rise_blk = X.rise_blk; }
    X.rise_blk++;
    if(e < X.floor_e * X.thr * 0.5) X.quiet++; else X.quiet = 0;
    if(X.quiet >= 4 || X.b.n >= CAP) end_burst();
}
static void census_proc(const uint8_t *p, size_t n)
{
    const unsigned pb = X.pair_bytes, pairs = n / pb;
    for(unsigned k = 0; k < pairs; k++, p += pb) {
        int16_t i, q;
        if(pb == 4) { i = (int16_t)(p[0] | (p[1] << 8)); q = (int16_t)(p[2] | (p[3] << 8)); }
        else { i = (int16_t)((int8_t)p[0] * 256); q = (int16_t)((int8_t)p[1] * 256); }
        blkbuf[2 * X.blk_n] = i; blkbuf[2 * X.blk_n + 1] = q;
        X.blk_e += (uint32_t)((int32_t)i * i) + (uint32_t)((int32_t)q * q);
        if(X.in) push(i, q);
        X.pairs_seen++;
        if(++X.blk_n == BLK) { block_done(blkbuf); X.blk_n = 0; X.blk_e = 0; }
    }
}
static void census_dsp(void *arg)
{
    (void)arg;
    for(;;) {
        const uint32_t head = __atomic_load_n(&rb_head, __ATOMIC_ACQUIRE), tail = rb_tail;
        if(head == tail) {
            if(X.dsp_stop) break;
            vTaskDelay(1);
            continue;
        }
        const uint32_t o = tail % RB;
        uint32_t k = head - tail;
        if(k > RB - o) k = RB - o;
        if(k > 8192) k = 8192;
        census_proc(ring + o, k);
        __atomic_store_n(&rb_tail, tail + k, __ATOMIC_RELEASE);
    }
    if(X.in) end_burst();
    X.dsp_done = true;
    vTaskDelete(NULL);
}
static bool census_sink(void *c, const uint8_t *p, size_t n, uint64_t first)
{
    (void)c; (void)first;
    const uint32_t head = rb_head, used = head - __atomic_load_n(&rb_tail, __ATOMIC_ACQUIRE);
    if(RB - used < n) X.overruns++;
    else {
        const uint32_t o = head % RB, k = n < RB - o ? n : RB - o;
        memcpy(ring + o, p, k);
        if(n > k) memcpy(ring, p + k, n - k);
        __atomic_store_n(&rb_head, head + n, __ATOMIC_RELEASE);
    }
    return !stop_req && esp_timer_get_time() - X.sess_t0 < 30000000u;
}

static void run_census(const job_t *j)
{
    lr2021_iq_rx rx = radio_dev_n(0)->rx;
    rx.frequency_hz = j->lo; rx.gain_step = j->gain; rx.boost = j->boost;
    if(j->ksps == 1000) { rx.route = LR2021_IQ_ROUTE_SOURCE1; rx.input_code = 25; rx.bandwidth_hz = 31250; }
    else { rx.route = 0; rx.bandwidth_hz = j->ksps * 250u; }
    uint16_t errs = 0;
    if(radio_apply_n(0, &rx, &errs)) { node_emit("ER census setup %04X", errs); return; }
    static int16_t *burstbuf;
    if(!cre) { cre = heap_caps_malloc(FFT_MAX * sizeof(float), MALLOC_CAP_SPIRAM); cim = heap_caps_malloc(FFT_MAX * sizeof(float), MALLOC_CAP_SPIRAM); }
    if(!ring) ring = heap_caps_malloc(RB, MALLOC_CAP_SPIRAM);
    if(!burstbuf) burstbuf = heap_caps_malloc(CAP * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if(!cre || !cim || !ring || !burstbuf) { node_emit("ER census memory"); return; }
    memset(&X, 0, sizeof(X));
    X.b.iq = burstbuf;
    X.rate = lr2021_iq_rx_rate(&radio_dev_n(0)->rx);
    X.pair_bytes = lr2021_iq_rx_pair_bytes(&radio_dev_n(0)->rx);
    X.bw_hz = rx.bandwidth_hz; X.center_hz = j->lo; X.thr = powf(10.0f, j->thr_db / 10.0f); X.fp_hz = j->bw_hz;
    V.xt_hz = j->lo; V.xt_rate = X.rate; V.xt_bursts = 0; V.xt_head = 0; V.xt_ids = 0;
    rb_head = rb_tail = 0;
    X.t0_us = esp_timer_get_time();
    xTaskCreatePinnedToCore(census_dsp, "node_dsp", 6144, NULL, 3, NULL, 0);
    unsigned fails = 0, sessions = 0;
    while(!stop_req && fails < 6) {
        lr2021_iq_session s = {0};
        s.duration_ms = 0; s.fifo_capacity = 1024; s.max_read = 1020; s.check_bytes = 2040;
        s.buffer = sbuf; s.buffer_size = sizeof(sbuf);
        lr2021_iq_result r = {0};
        X.sess_t0 = esp_timer_get_time();
        int e = lr2021_iq_stream_session(radio_hal_n(0), &s, census_sink, NULL, &r);
        sessions++;
        if(e && !r.stopped_by_sink) {
            fails++;
            node_emit("ER census session %d flags %02X bytes %u gap %lluus", e, r.fifo_flags, (unsigned)r.bytes,
                      (unsigned long long)r.max_service_gap_us);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        V.xt_floor = (float)(10.0 * log10(X.floor_e / (32767.0 * 32767.0) + 1e-20));
        const float pk = (float)(10.0 * log10(X.max_e / (32767.0 * 32767.0) + 1e-20));
        X.max_e = 0;
        if(!stop_req) node_emit("CS %u bursts %u ids %u floor %.1f peak %.1f overruns %u quiet %u", sessions, X.bursts, X.nfp, V.xt_floor, pk, X.overruns, X.xt_dropped);
    }
    X.dsp_stop = true;
    for(int i = 0; i < 300 && !X.dsp_done; i++) vTaskDelay(pdMS_TO_TICKS(10));
    for(unsigned i = 0; i < X.nfp; i++)
        node_emit("FP %u sum %.1f n=%lu %.0fs..%.0fs", i, X.fp[i].hz, (unsigned long)X.fp[i].n, X.fp[i].first_t, X.fp[i].last_t);
}

/* ------------------------------------------------------------ task */
static void radio_task(void *arg)
{
    (void)arg;
    job_t j;
    for(;;) {
        if(xQueueReceive(jobq, &j, portMAX_DELAY) != pdTRUE) continue;
        if(!V.radio_ok) { node_emit("ER %s radio down", job_name(j.kind)); continue; }
        const lr2021_iq_rx saved = radio_dev_n(0)->rx;
        stop_req = false;
        current = j.kind;
        link_adv_status();
        if(j.kind == JOB_WATCH) run_watch(&j);
        else if(j.kind == JOB_SURVEY) run_survey(&j);
        else if(j.kind == JOB_CENSUS) run_census(&j);
        int e = radio_apply_n(0, &saved, NULL);
        if(e) node_emit("ER restore %d", e);
        node_emit("JOB %s done", job_name(j.kind));
        current = JOB_IDLE;
    }
}

/* Stops a running job and queues the next one. */
static int submit(const job_t *j)
{
    if(current != JOB_IDLE) {
        stop_req = true;
        for(int i = 0; i < 300 && current != JOB_IDLE; i++) vTaskDelay(pdMS_TO_TICKS(10));
        if(current != JOB_IDLE) return -16;
    }
    return xQueueSend(jobq, j, 0) == pdTRUE ? 0 : -12;
}

static float opt(int argc, char **argv, const char *key, float def)
{
    const size_t n = strlen(key);
    for(int i = 1; i < argc; i++)
        if(!strncmp(argv[i], key, n) && argv[i][n] == '=') return (float)atof(argv[i] + n + 1);
    return def;
}

int job_watch(int argc, char **argv)
{
    if(argc < 2) { node_emit("ER watch usage: watch <MHz>[,<MHz>...] [thr=8] [bw=12.5] [g=10] [b=4]"); return 0; }
    job_t j = {.kind = JOB_WATCH};
    char list[NODE_LINE_MAX];
    strlcpy(list, argv[1], sizeof(list));
    for(char *t = strtok(list, ","); t && j.n < WATCH_MAX; t = strtok(NULL, ","))
        j.hz[j.n++] = (uint32_t)(atof(t) * 1e6 + 0.5);
    j.thr_db = opt(argc, argv, "thr", 8);
    j.bw_hz = opt(argc, argv, "bw", 12.5f) * 1000;
    j.gain = (uint8_t)opt(argc, argv, "g", 10);
    j.boost = (uint8_t)opt(argc, argv, "b", 4);
    if(!j.n || j.bw_hz < 1000 || j.bw_hz > 100000) { node_emit("ER watch bad arguments"); return 0; }
    int e = submit(&j);
    if(!e) { node_emit("OK watch %u", j.n); oled_screen("watch"); }
    return e;
}

int job_survey(int argc, char **argv)
{
    if(argc < 3) { node_emit("ER survey usage: survey <lo_MHz> <hi_MHz> [g=10] [b=4]"); return 0; }
    job_t j = {.kind = JOB_SURVEY};
    j.lo = (uint32_t)(atof(argv[1]) * 1e6 + 0.5);
    j.hi = (uint32_t)(atof(argv[2]) * 1e6 + 0.5);
    j.gain = (uint8_t)opt(argc, argv, "g", 10);
    j.boost = (uint8_t)opt(argc, argv, "b", 4);
    j.ksps = (unsigned)opt(argc, argv, "k", 500);
    if(j.ksps != 125 && j.ksps != 250 && j.ksps != 500) { node_emit("ER survey k=125|250|500"); return 0; }
    if(j.hi <= j.lo + 10000 || j.hi - j.lo > 200000000u) { node_emit("ER survey bad span"); return 0; }
    int e = submit(&j);
    if(!e) { node_emit("OK survey %lu %lu", (unsigned long)j.lo, (unsigned long)j.hi); oled_screen("survey"); }
    return e;
}

int job_census(int argc, char **argv)
{
    if(argc < 2) { node_emit("ER census usage: census <MHz> [ksps=500] [thr=10] [fp=500] [g=10] [b=4]"); return 0; }
    job_t j = {.kind = JOB_CENSUS};
    j.lo = (uint32_t)(atof(argv[1]) * 1e6 + 0.5);
    j.ksps = (unsigned)opt(argc, argv, "ksps", 500);
    j.thr_db = opt(argc, argv, "thr", 10);
    j.bw_hz = opt(argc, argv, "fp", 500);
    /* Fixed gain: chip AGC holds the floor near full scale and squashes bursts. */
    j.gain = (uint8_t)opt(argc, argv, "g", 10);
    j.boost = (uint8_t)opt(argc, argv, "b", 4);
    if(j.ksps != 125 && j.ksps != 250 && j.ksps != 500 && j.ksps != 1000) { node_emit("ER census ksps"); return 0; }
    int e = submit(&j);
    if(!e) { node_emit("OK census %lu", (unsigned long)j.lo); oled_screen("census"); }
    return e;
}

void radio_jobs_init(void)
{
    for(unsigned i = 0; i < SFFT; i++) hann[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / (SFFT - 1));
    jobq = xQueueCreate(2, sizeof(job_t));
    xTaskCreatePinnedToCore(radio_task, "node_radio", 8192, NULL, 6, NULL, 1);
}
