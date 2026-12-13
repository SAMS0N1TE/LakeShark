/* LR2021 jobs. One runs at a time on core 1 (the FIFO loop busy-polls).
 * Sub-GHz defaults to gain step 12 (no LNA on this board's sub-GHz input),
 * 2.4 GHz to 10. Fixed gain throughout: AGC flattens the level changes
 * these jobs look for.
 *
 *   watch <MHz>[,<MHz>...] [thr=8] [bw=12.5] [g] [b=4]
 *       Channel activity on up to six frequencies (the P25 helper: the P4
 *       stays on the control channel, the node watches voice channels or a
 *       neighbour site). Each pass hops to every frequency and measures the
 *       power inside +-bw/2 with an FFT, so a neighbour channel does not
 *       count. bw defaults to 100 kHz in ISM bands (both 2-FSK tones of a
 *       remote), 12.5 kHz elsewhere; the capture is 31.25, 62.5 or 125 kHz
 *       wide to hold the window.
 *         CA <hz> on <dB_over_floor> <dBFS> <node_ms>
 *         CA <hz> off <ms> <peak_dB_over_floor> <node_ms>
 *   survey <lo_MHz> <hi_MHz> [k=500] [pb=100] [g] [b=4]
 *       Peak-hold spectrum of the span in 128 columns. Each dwell uses pb %
 *       of the filter width (k/4 kHz). One pass emits
 *         SV <lo_hz> <hi_hz> <first_col> <hex dB+160 per column, 64 columns>
 *         SP <hz> <dBFS> <ms> <steps>   strongest column of the pass, steady
 *                                       carriers discounted
 *   census <MHz> [ksps=500] [thr=5] [fp=1500] [g] [b=4]
 *       Burst census, census_dsp.c: XT (carrier, FSK deviation, symbol
 *       rate), XE (power envelope), FP (transmitter fingerprints), CS.
 */
#include "node.h"
#include "node_sound.h"
#include "node_napp.h"
#include "node_receive.h"
#include "radio.h"
#include "census_dsp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define SFFT 512u
static volatile bool stop_req;
static volatile job_kind current = JOB_IDLE;
static QueueHandle_t jobq;
static SemaphoreHandle_t sd_bus;
static uint8_t sbuf[4096];

typedef struct {
    job_kind kind;
    uint32_t hz[PAGER_MAX_CHANNELS > WATCH_MAX ? PAGER_MAX_CHANNELS : WATCH_MAX]; unsigned n;
    float thr_db, bw_hz;
    uint8_t gain, boost;
    uint32_t lo, hi;
    unsigned ksps;
    uint8_t pager_rate, pager_polarity;
    bool pager_scan, pager_counts;
    float pb;              /* survey: share of the filter width used, % */
    ml_lora lora;          /* mesh: the LoRa setup */
} job_t;

job_kind job_current(void) { return current; }
static volatile bool cur_subghz;
bool job_subghz(void) { return current != JOB_IDLE && cur_subghz; }
void job_band(bool subghz) { cur_subghz = subghz; }
static volatile uint32_t win_lo, win_hi;   /* 0: no single window */
static uint32_t watch_cap_bw(float win_hz);

/* The RF the running job listens to: census, the tune +-20% of the sample
 * rate (the IQ route passes about +-16%); watch, every frequency +-the
 * capture filter's half width, as one span if it is under 1 MHz. Survey and
 * wider spans have no window (the OLED holds then). */
bool job_window(uint32_t *lo, uint32_t *hi)
{
    const uint32_t l = win_lo, h = win_hi;
    if(current == JOB_IDLE || !h) return false;
    if(lo) *lo = l;
    if(hi) *hi = h;
    return true;
}
static void set_window(const job_t *j)
{
    win_lo = win_hi = 0;
    if(j->kind == JOB_CENSUS) {
        const uint32_t half = j->ksps * 200u;   /* ksps * 1000 * 0.2 */
        win_lo = j->lo - half; win_hi = j->lo + half;
    } else if(j->kind == JOB_WATCH && j->n) {
        uint32_t mn = j->hz[0], mx = j->hz[0];
        for(unsigned i = 1; i < j->n; i++) { if(j->hz[i] < mn) mn = j->hz[i]; if(j->hz[i] > mx) mx = j->hz[i]; }
        const uint32_t half = watch_cap_bw(j->bw_hz) / 2;
        if(mx - mn < 1000000u) { win_lo = mn - half; win_hi = mx + half; }
    } else if(j->kind == JOB_MESH) {
        win_lo = j->lo - (uint32_t)j->bw_hz / 2; win_hi = j->lo + (uint32_t)j->bw_hz / 2;
    }
}

/* The OLED's held frame (sub-GHz jobs) goes over I2C after the job resets
 * its view; its 400 kHz harmonics then read as a ~31 ms burst at the start
 * of listening (434.000 MHz for a 433.92 census). So the job waits, after
 * the view reset and before the first sample, until the OLED says it has
 * flushed that frame, at most 120 ms (no OLED, panel off: just the wait). */
static SemaphoreHandle_t shown_sem;
void job_view_shown(void) { if(shown_sem) xSemaphoreGive(shown_sem); }
static void wait_view_shown(void)
{
    if(cur_subghz && shown_sem) xSemaphoreTake(shown_sem, pdMS_TO_TICKS(120));
}
/* A sub-GHz job that wants its screen to move (an SD app's): between looks it
 * asks for one held frame and listens again only once that frame's I2C
 * burst is over. The OLED gives shown_sem after every held flush. */
void job_frame(unsigned max_ms)
{
    if(!shown_sem) return;
    xSemaphoreTake(shown_sem, 0);
    V.poke++;
    if(cur_subghz) xSemaphoreTake(shown_sem, pdMS_TO_TICKS(max_ms));
}
const char *job_name(job_kind k)
{
    static const char *const n[] = {"idle", "watch", "survey", "census", "mesh", "app", "replay", "pagers", "meters"};
    return k <= JOB_METERS ? n[k] : "?";
}
void job_stop(void) { stop_req = true; sub_replay_stop(); }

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
        dsp_fft(fre, fim, SFFT);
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
/* Source 2 passes about its LoRa bandwidth (+-BW/2; the -10 dB width of a
 * flat signal measured 130..160 kHz at BW 125 kHz), so the capture has to be
 * at least as wide as the measuring window. A 12.5 kHz window inside a
 * 31.25 kHz capture never saw a 2-FSK remote: its tones sit at +-20..50 kHz. */
static uint32_t watch_cap_bw(float win_hz)
{
    return win_hz <= 31250 ? 31250 : win_hz <= 62500 ? 62500 : 125000;
}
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
    wait_view_shown();
    hop_run(watch_cap_bw(j->bw_hz), j->gain, j->boost);
    for(unsigned i = 0; i < j->n; i++)
        if(wst[i].on) node_emit("CA %lu off %u %.1f %lu", (unsigned long)j->hz[i],
                                (unsigned)((esp_timer_get_time() - wst[i].on_us) / 1000), wst[i].peak_db,
                                (unsigned long)(esp_timer_get_time() / 1000));
}

/* ------------------------------------------------------------ survey */
static float SV_USE = 125000.0f;      /* filter passband of each dwell */
static const job_t *sjob;
static uint32_t *sv_plan;
static unsigned sv_steps;
static float sv_col[SV_BINS], sv_base[SV_BINS];
static uint64_t sv_t0;

static void survey_dwell(unsigned s)
{
    const job_t *j = sjob;
    const uint32_t span = j->hi - j->lo, center = sv_plan[s];
    spectrum(2);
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
    /* SP: the strongest column after discounting what each column always
     * holds. A carrier that is there every pass (a spur, a beacon) learns a
     * high baseline and stops hiding weaker, newer peaks; if it rises it
     * wins again. Baselines fall fast and rise slowly, so a burst is not
     * learned. */
    float med;
    {
        float b[SV_BINS];
        for(unsigned c = 0; c < SV_BINS; c++) {
            if(sv_base[c] < -190) sv_base[c] = sv_col[c];
            else sv_base[c] += (sv_col[c] > sv_base[c] ? 0.05f : 0.3f) * (sv_col[c] - sv_base[c]);
            b[c] = sv_base[c];
        }
        for(unsigned i = 1; i < SV_BINS; i++) { const float v = b[i]; unsigned k = i; for(; k && b[k - 1] > v; k--) b[k] = b[k - 1]; b[k] = v; }
        med = b[SV_BINS / 2];
    }
    unsigned best = 0; float best_score = -1e9f;
    for(unsigned c = 0; c < SV_BINS; c++) {
        const float score = sv_col[c] - (V.sv_pass >= 3 ? fmaxf(0, sv_base[c] - med) : 0);
        if(score > best_score) { best_score = score; best = c; }
        const int d = sv_col[c] < -127 ? -127 : sv_col[c] > 0 ? 0 : (int)sv_col[c];
        V.sv_db[c] = (int8_t)d;
        if(d > V.sv_pk[c]) V.sv_pk[c] = (int8_t)d;
    }
    memcpy(V.sv_wf[V.sv_pass % SV_WF], V.sv_db, SV_BINS);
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
    /* Only the filter's passband counts: using 80% of the sample rate put
     * columns up to 200 kHz off each dwell centre, 10..30 dB down the
     * filter skirt, so a remote between two dwells barely showed. */
    SV_USE = j->ksps * 250.0f * j->pb / 100.0f;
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
    for(unsigned c = 0; c < SV_BINS; c++) { V.sv_db[c] = -128; V.sv_pk[c] = -128; sv_col[c] = -200; sv_base[c] = -200; }
    sv_t0 = esp_timer_get_time();
    HP.hz = sv_plan; HP.n = sv_steps; HP.want = SFFT * 2; HP.settle = 128; HP.dwell = survey_dwell;
    wait_view_shown();
    hop_run(j->ksps * 250u, j->gain, j->boost);
    free(sv_plan); sv_plan = NULL;
}

/* ------------------------------------------------------------ census
 * The session sink only copies into a PSRAM ring (the FIFO gives ~0.5 ms of
 * slack at 2 MB/s, less than per-sample work on a burst takes); a DSP task
 * on core 0 runs census_dsp.c (detector, FSK/OOK measurement, fingerprints)
 * from the ring. */
#define RB (512u * 1024u)
static uint8_t *ring;
static volatile uint32_t rb_head, rb_tail;
static volatile bool dsp_stop, dsp_done;
static unsigned overruns;
static uint64_t sess_t0;

static void census_dsp(void *arg)
{
    (void)arg;
    for(;;) {
        const uint32_t head = __atomic_load_n(&rb_head, __ATOMIC_ACQUIRE), tail = rb_tail;
        if(head == tail) {
            if(dsp_stop) break;
            vTaskDelay(1);
            continue;
        }
        const uint32_t o = tail % RB;
        uint32_t k = head - tail;
        if(k > RB - o) k = RB - o;
        if(k > 8192) k = 8192;
        cen_feed(ring + o, k);
        __atomic_store_n(&rb_tail, tail + k, __ATOMIC_RELEASE);
    }
    cen_flush();
    dsp_done = true;
    vTaskDelete(NULL);
}
static bool census_sink(void *c, const uint8_t *p, size_t n, uint64_t first)
{
    (void)c; (void)first;
    const uint32_t head = rb_head, used = head - __atomic_load_n(&rb_tail, __ATOMIC_ACQUIRE);
    if(RB - used < n) overruns++;
    else {
        const uint32_t o = head % RB, k = n < RB - o ? n : RB - o;
        memcpy(ring + o, p, k);
        if(n > k) memcpy(ring, p + k, n - k);
        __atomic_store_n(&rb_head, head + n, __ATOMIC_RELEASE);
    }
    return !stop_req && esp_timer_get_time() - sess_t0 < 30000000u;
}

static uint64_t census_now(void) { return (uint64_t)esp_timer_get_time(); }

static void run_census(const job_t *j)
{
    lr2021_iq_rx rx = radio_dev_n(0)->rx;
    rx.frequency_hz = j->lo; rx.gain_step = j->gain; rx.boost = j->boost;
    if(j->ksps == 1000) { rx.route = LR2021_IQ_ROUTE_SOURCE1; rx.input_code = 25; rx.bandwidth_hz = 31250; }
    else { rx.route = 0; rx.bandwidth_hz = j->ksps * 250u; }
    uint16_t errs = 0;
    if(radio_apply_n(0, &rx, &errs)) { node_emit("ER census setup %04X", errs); return; }
    static int16_t *burstbuf;
    static float *cre, *cim, *cfq;
    if(!cre) cre = heap_caps_malloc(CEN_FFT_MAX * sizeof(float), MALLOC_CAP_SPIRAM);
    if(!cim) cim = heap_caps_malloc(CEN_FFT_MAX * sizeof(float), MALLOC_CAP_SPIRAM);
    if(!cfq) cfq = heap_caps_malloc(CEN_FFT_MAX * sizeof(float), MALLOC_CAP_SPIRAM);
    if(!ring) ring = heap_caps_malloc(RB, MALLOC_CAP_SPIRAM);
    if(!burstbuf) burstbuf = heap_caps_malloc(CEN_CAP * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if(!cre || !cim || !cfq || !ring || !burstbuf) { node_emit("ER census memory"); return; }
    memset(&CEN, 0, sizeof(CEN));
    CEN.biq = burstbuf; CEN.re = cre; CEN.im = cim; CEN.fq = cfq;
    CEN.rate = lr2021_iq_rx_rate(&radio_dev_n(0)->rx);
    CEN.pair_bytes = lr2021_iq_rx_pair_bytes(&radio_dev_n(0)->rx);
    /* Source 1 code 25 filters at rate / 2.6; source 2 passes about its LoRa BW. */
    CEN.bw_hz = j->ksps == 1000 ? CEN.rate / 2.6f : (float)rx.bandwidth_hz;
    CEN.center_hz = j->lo; CEN.thr = powf(10.0f, j->thr_db / 10.0f); CEN.fp_hz = j->bw_hz;
    CEN.t0_us = esp_timer_get_time();
    CEN.now_us = census_now;
    sub_census_setup();
    cen_start();
    V.xt_hz = j->lo; V.xt_rate = CEN.rate; V.xt_bursts = 0; V.xt_head = 0; V.xt_ids = 0;
    wait_view_shown();
    rb_head = rb_tail = 0; overruns = 0; dsp_stop = false; dsp_done = false;
    if(xTaskCreatePinnedToCore(census_dsp, "node_dsp", 8192, NULL, 3, NULL, 0) != pdPASS) {
        node_emit("ER census DSP task");
        return;
    }
    unsigned fails = 0, sessions = 0;
    while(!stop_req && fails < 6) {
        lr2021_iq_session s = {0};
        s.duration_ms = 0; s.fifo_capacity = 1024; s.max_read = 1020; s.check_bytes = 2040;
        s.buffer = sbuf; s.buffer_size = sizeof(sbuf);
        lr2021_iq_result r = {0};
        sess_t0 = esp_timer_get_time();
        int e = lr2021_iq_stream_session(radio_hal_n(0), &s, census_sink, NULL, &r);
        sessions++;
        if(e && !r.stopped_by_sink) {
            fails++;
            node_emit("ER census session %d flags %02X bytes %u gap %lluus", e, r.fifo_flags, (unsigned)r.bytes,
                      (unsigned long long)r.max_service_gap_us);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        V.xt_floor = (float)(10.0 * log10(CEN.floor_e / (32767.0 * 32767.0) + 1e-20));
        const float pk = (float)(10.0 * log10(CEN.max_e / (32767.0 * 32767.0) + 1e-20));
        CEN.max_e = 0;
        const unsigned an = CEN.an_max_us; CEN.an_max_us = 0;
        if(!stop_req) node_emit("CS %u bursts %u ids %u floor %.1f peak %.1f overruns %u quiet %u dsp %.1fms", sessions, CEN.bursts,
                                CEN.nfp, V.xt_floor, pk, overruns, CEN.xt_dropped, an / 1000.0);
    }
    dsp_stop = true;
    for(int i = 0; i < 300 && !dsp_done; i++) vTaskDelay(pdMS_TO_TICKS(10));
    for(unsigned i = 0; i < CEN.nfp; i++) {
        const cen_fp_t *f = &CEN.fp[i];
        node_emit("FP %u sum %.1f n=%lu %.0fs..%.0fs mod=%s dev=%.0f baud=%.0f", i, f->hz, (unsigned long)f->n,
                  f->first_t, f->last_t, cen_mod_name(f->mod), f->dev, f->baud);
    }
}

/* ------------------------------------------------------------ task */
static void radio_task(void *arg)
{
    (void)arg;
    job_t j;
    for(;;) {
        if(xQueueReceive(jobq, &j, portMAX_DELAY) != pdTRUE) continue;
        if(!V.radio_ok) {
            if(j.kind == JOB_REPLAY) sub_replay_abort("radio down");
            else node_emit("ER %s radio down", job_name(j.kind));
            continue;
        }
        stop_req = false;
        cur_subghz = (j.lo ? j.lo : j.hz[0]) < 1000000000u;
        if(shown_sem) xSemaphoreTake(shown_sem, 0);   /* only a flush of this job's frame counts */
        set_window(&j);
        current = j.kind;
        hw_sound_event(SOUND_START);
        if(sd_bus) xSemaphoreTake(sd_bus, portMAX_DELAY);
        const lr2021_iq_rx saved = radio_dev_n(0)->rx;
        link_adv_status();
        if(j.kind == JOB_WATCH) run_watch(&j);
        else if(j.kind == JOB_SURVEY) run_survey(&j);
        else if(j.kind == JOB_CENSUS) run_census(&j);
        else if(j.kind == JOB_MESH) mesh_run((int)j.n, j.lo, &j.lora, &stop_req);
        else if(j.kind == JOB_APP) napp_run(&stop_req);
        else if(j.kind == JOB_REPLAY) sub_replay_run(&stop_req);
        else if(j.kind == JOB_PAGERS) receive_pagers(j.hz, j.n, j.pager_rate, j.pager_polarity,
                                                    j.pager_scan, j.pager_counts, &stop_req);
        else if(j.kind == JOB_METERS) receive_meters(j.lo, &stop_req);
        int e = radio_apply_n(0, &saved, NULL);
        if(e) node_emit("ER restore %d", e);
        node_emit("JOB %s done", job_name(j.kind));
        current = JOB_IDLE;
        hw_sound_event(SOUND_STOP);
        if(sd_bus) xSemaphoreGive(sd_bus);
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

int job_replay(uint32_t hz)
{
    const job_t j = {.kind = JOB_REPLAY, .lo = hz};
    return submit(&j);
}

bool job_storage_idle(void)
{
    if(current == JOB_CENSUS) {
        stop_req = true;
        for(int i = 0; i < 300 && current == JOB_CENSUS; i++) vTaskDelay(pdMS_TO_TICKS(10));
    }
    return current == JOB_IDLE && uxQueueMessagesWaiting(jobq) == 0;
}

/* Background SD operations and receiver jobs share the physical SPI bus.
 * A pending job wins the next turn while the writer finishes its batch. */
bool job_sd_begin(void)
{
    if(!sd_bus || current != JOB_IDLE || uxQueueMessagesWaiting(jobq)) return false;
    if(xSemaphoreTake(sd_bus, 0) != pdTRUE) return false;
    if(current == JOB_IDLE && !uxQueueMessagesWaiting(jobq)) return true;
    xSemaphoreGive(sd_bus);
    return false;
}
void job_sd_end(void) { xSemaphoreGive(sd_bus); }

static bool receive_hz(const char *s, uint32_t *hz, char **end)
{
    const double mhz = strtod(s, end);
    if(*end == s || !isfinite(mhz) || mhz < 150 || mhz > 960) return false;
    *hz = (uint32_t)(mhz * 1e6 + 0.5);
    return true;
}

int job_receive(job_kind kind, int argc, char **argv)
{
    job_t j = {.kind = kind};
    const char *cmd = job_name(kind);
    const char *arg = argc > 1 ? argv[1] : "scan";
    if(argc == 2 && !strcmp(arg, "stat")) { receive_stats(kind == JOB_METERS); return 0; }
    if(kind == JOB_METERS) {
        if(argc == 2 && !strcmp(arg, "channels")) { receive_meter_channels(); return 0; }
        char *end;
        if(argc > 2 || (strcmp(arg, "scan") &&
           (!receive_hz(arg, &j.lo, &end) || *end || j.lo < 902000000u || j.lo > 928000000u))) {
            node_emit("ER meters usage: meters [902..928 MHz|scan|stat|channels]");
            return 0;
        }
    } else {
        const bool us_with_list = !strncmp(arg, "scan,", 5);
        const bool us = us_with_list || !strcmp(arg, "scan") || !strcmp(arg, "us");
        const bool list = !strncmp(arg, "list:", 5);
        if(us) {
            memcpy(j.hz, pager_us_hz, sizeof(pager_us_hz));
            j.n = PAGER_PLAN_N;
        }
        if(!us || us_with_list) {
            if(us || list) arg += 5;
            char *end;
            unsigned count = 0;
            do {
                uint32_t hz;
                if(++count > PAGER_SCAN_N || !receive_hz(arg, &hz, &end) || !pager_hz_ok(hz)) goto pager_usage;
                unsigned i = 0;
                while(i < j.n && j.hz[i] != hz) i++;
                if(i == j.n) j.hz[j.n++] = hz;
                arg = end + 1;
            } while(*end == ',');
            if(*end) goto pager_usage;
            j.pager_scan = list || count > 1;
        }
        j.pager_scan |= us;
        if(argc == 5 && !strcmp(argv[4], "counts")) j.pager_counts = true;
        else if(argc > 4) goto pager_usage;
        if(argc > 2 && strcmp(argv[2], "auto")) {
            static const char *const rates[] = {"512", "1200", "2400"};
            for(unsigned i = 0; i < 3; i++) if(!strcmp(argv[2], rates[i])) j.pager_rate = i + 1;
            if(!j.pager_rate) goto pager_usage;
        }
        if(argc > 3 && strcmp(argv[3], "auto")) {
            if(!strcmp(argv[3], "normal")) j.pager_polarity = 1;
            else if(!strcmp(argv[3], "invert")) j.pager_polarity = 2;
            else goto pager_usage;
        }
    }
    int e = submit(&j);
    if(!e) node_emit("OK %s start", cmd);
    return e;

pager_usage:
    node_emit("ER pagers usage: pagers [scan[,MHz...]|us|[list:]MHz[,MHz...]] [auto|512|1200|2400] [auto|normal|invert] [counts]");
    return 0;
}

/* Licence-free bands where remotes, sensors and alarms send 2-FSK or OOK. */
static bool ism_hz(uint32_t hz)
{
    return (hz >= 300000000u && hz <= 350000000u) || (hz >= 433050000u && hz <= 434790000u) ||
           (hz >= 863000000u && hz <= 870000000u) || (hz >= 902000000u && hz <= 928000000u);
}
/* The sub-GHz input has no LNA on this board: run the chip's gain higher
 * there. Step 13 clipped on a strong local 154 MHz site. */
static float gain_def(uint32_t hz) { return lr2021_iq_path(hz, LR2021_IQ_PATH_AUTO) ? 10 : 12; }

static float opt(int argc, char **argv, const char *key, float def)
{
    const size_t n = strlen(key);
    for(int i = 1; i < argc; i++)
        if(!strncmp(argv[i], key, n) && argv[i][n] == '=') return (float)atof(argv[i] + n + 1);
    return def;
}

int job_watch(int argc, char **argv)
{
    if(argc < 2) { node_emit("ER watch usage: watch <MHz>[,<MHz>...] [thr=8] [bw=12.5|100 in ISM] [g=12 sub-GHz|10] [b=4]"); return 0; }
    job_t j = {.kind = JOB_WATCH};
    char list[NODE_LINE_MAX];
    strlcpy(list, argv[1], sizeof(list));
    for(char *t = strtok(list, ","); t && j.n < WATCH_MAX; t = strtok(NULL, ","))
        j.hz[j.n++] = (uint32_t)(atof(t) * 1e6 + 0.5);
    bool ism = j.n > 0;
    for(unsigned i = 0; i < j.n; i++) ism = ism && ism_hz(j.hz[i]);
    j.thr_db = opt(argc, argv, "thr", 8);
    /* Remotes in ISM bands: a 100 kHz window holds both 2-FSK tones. */
    j.bw_hz = opt(argc, argv, "bw", ism ? 100.0f : 12.5f) * 1000;
    j.gain = (uint8_t)opt(argc, argv, "g", j.n ? gain_def(j.hz[0]) : 10);
    j.boost = (uint8_t)opt(argc, argv, "b", 4);
    if(!j.n || j.bw_hz < 1000 || j.bw_hz > 125000) { node_emit("ER watch bad arguments"); return 0; }
    int e = submit(&j);
    if(!e) { node_emit("OK watch %u bw=%.1f g=%u", j.n, j.bw_hz / 1000, j.gain); oled_screen("watch"); }
    return e;
}

int job_survey(int argc, char **argv)
{
    if(argc < 3) { node_emit("ER survey usage: survey <lo_MHz> <hi_MHz> [k=500] [pb=100] [g=12 sub-GHz|10] [b=4]"); return 0; }
    job_t j = {.kind = JOB_SURVEY};
    j.lo = (uint32_t)(atof(argv[1]) * 1e6 + 0.5);
    j.hi = (uint32_t)(atof(argv[2]) * 1e6 + 0.5);
    j.gain = (uint8_t)opt(argc, argv, "g", gain_def(j.lo));
    j.boost = (uint8_t)opt(argc, argv, "b", 4);
    j.ksps = (unsigned)opt(argc, argv, "k", 500);
    j.pb = opt(argc, argv, "pb", 100);
    if(j.pb < 25 || j.pb > 320) { node_emit("ER survey pb=25..320"); return 0; }
    if(j.ksps != 125 && j.ksps != 250 && j.ksps != 500) { node_emit("ER survey k=125|250|500"); return 0; }
    if(j.hi <= j.lo + 10000 || j.hi - j.lo > 200000000u) { node_emit("ER survey bad span"); return 0; }
    int e = submit(&j);
    if(!e) { node_emit("OK survey %lu %lu", (unsigned long)j.lo, (unsigned long)j.hi); oled_screen("survey"); }
    return e;
}

int job_census(int argc, char **argv)
{
    if(argc < 2) { node_emit("ER census usage: census <MHz> [ksps=500] [thr=5] [fp=1500] [g=12 sub-GHz|10] [b=4]"); return 0; }
    job_t j = {.kind = JOB_CENSUS};
    j.lo = (uint32_t)(atof(argv[1]) * 1e6 + 0.5);
    j.ksps = (unsigned)opt(argc, argv, "ksps", 500);
    /* 5 dB: test senders sat 6..11 dB over the floor; a 64-pair block of
     * noise alone essentially never reaches 3x the floor. */
    j.thr_db = opt(argc, argv, "thr", 5);
    j.bw_hz = opt(argc, argv, "fp", 1500);
    /* Fixed gain: chip AGC holds the floor near full scale and squashes bursts. */
    j.gain = (uint8_t)opt(argc, argv, "g", gain_def(j.lo));
    j.boost = (uint8_t)opt(argc, argv, "b", 4);
    if(j.ksps != 125 && j.ksps != 250 && j.ksps != 500 && j.ksps != 1000) { node_emit("ER census ksps"); return 0; }
    int e = submit(&j);
    if(!e) { node_emit("OK census %lu ksps=%u g=%u", (unsigned long)j.lo, j.ksps, j.gain); oled_screen("census"); }
    return e;
}

/* mesh [preset] [MHz] [sf= bw= cr= sync= pre=]: preset LF MF SF LS MS SS LM
 * (Meshtastic) or MC (MeshCore); the MHz overrides the preset's US default
 * slot, the options its LoRa setup. mesh arm|disarm|tx: the send gate. */
int job_mesh(int argc, char **argv)
{
    if(argc > 1 && (!strcmp(argv[1], "arm") || !strcmp(argv[1], "disarm") || !strcmp(argv[1], "tx") || !strcmp(argv[1], "stat")))
        return mesh_arm_cmd(argc, argv);
    int p = argc > 1 ? mesh_preset_find(argv[1]) : 0;
    if(p < 0) {
        node_emit("ER mesh usage: mesh [LF|MF|SF|LS|MS|SS|LM|MC|ZW|B37|B38|B39|Z11|Z15|Z20|Z25] [MHz] [sf= bw= cr= sync= pre=]");
        return 0;
    }
    job_t j = {.kind = JOB_MESH, .n = (unsigned)p};
    j.lo = argc > 2 && strchr(argv[2], '=') == NULL ? (uint32_t)(atof(argv[2]) * 1e6 + 0.5) : mesh_preset_hz(p);
    j.bw_hz = mesh_preset_bw(p);
    if(mesh_preset_lora(p, &j.lora)) {
        if(ml_lora_opts(&j.lora, argc, argv)) { node_emit("ER mesh sf=5..12 bw=62.5|125|250|500 cr=5..8 sync=00..FF pre=6..1024"); return 0; }
        j.bw_hz = (float)j.lora.bw_hz;
    }
    if(j.lo < 150000000u || j.lo > 2500000000u) { node_emit("ER mesh frequency"); return 0; }
    int e = submit(&j);
    if(!e) oled_screen("mesh");
    return e;
}

/* An SD app's radio(): it says its band with job_band, from 2.4 GHz (the
 * OLED runs) until it does. */
int job_app(void)
{
    job_t j = {.kind = JOB_APP, .lo = 2400000000u};
    return submit(&j);
}

void radio_jobs_init(void)
{
    for(unsigned i = 0; i < SFFT; i++) hann[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / (SFFT - 1));
    jobq = xQueueCreate(2, sizeof(job_t));
    sd_bus = xSemaphoreCreateMutex();
    shown_sem = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(radio_task, "node_radio", 8192, NULL, 6, NULL, 1);
}
