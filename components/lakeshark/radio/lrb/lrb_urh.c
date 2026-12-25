/* Pocket URH on radio B (`lrb urh`): catch one burst and work out what it is.

   Radio B streams IQ8 at 250 kS/s through a 192 kHz filter into a PSRAM
   ring. The stream sink watches block power against a running floor; a
   block 6 dB over it triggers, and the capture ends once the signal has
   been gone for 12 ms (or after 300 ms). The burst is then measured:

   - OOK or FSK: gaps inside the burst where the envelope drops to a tenth
     of its peak make it OOK; otherwise the instantaneous frequency is split
     into two clusters (2-means), giving the carrier offset and deviation.
   - Baud: run lengths of the sliced signal, fitted to a whole number of
     symbols each, over symbol periods near the shortest common run.
   - Bits: each run becomes round(run / T) symbols; the leading 1010...
     preamble is counted, the 16 and 32 bits after it are reported as the
     sync word, and the rest as hex and text.

   `lrb urh test` makes it a two-radio check: radio A (LakeShark's main
   LR2021) sends one known FSK packet at 915 MHz, -9 dBm, while B listens,
   and the measured values are compared with what was sent. */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lora.h"

bool ls_mesh_radio_hold_bg(bool hold);

#define URH_FS     250000u
#define URH_CODE   26              /* 192 kHz filter */
/* Source 1 (`s1`): the converter input before the FSK chain, code 27 =
   8 MHz / 32 = 250000 pairs/s, the same rate as source 0 here. */
#define URH_CODE_S1 27
static bool s_src1;
#define URH_RING   (200u * 1024u)  /* bytes: 400 ms of IQ8 */
#define URH_PRE    2048u           /* bytes kept ahead of the trigger */
#define URH_POST   (150000u)       /* bytes after the trigger at most: 300 ms */
#define URH_MAXB   1024            /* bits decoded at most */

typedef struct {
    int8_t *ring;
    size_t pos;                /* total bytes written */
    float floor;
    unsigned blocks;
    bool trig;
    size_t trig_pos, end_pos;
    unsigned quiet;
    float peak_block, max_block, dc_i, dc_q;
    unsigned restarts;
    volatile bool armed;       /* false: track the floor only (A has not sent yet) */
} urh_cap_t;
static urh_cap_t s_c;
static bool s_dbg;

static bool sink(void *ctx, const uint8_t *d, size_t n, uint64_t first)
{
    (void)ctx; (void)first;
    urh_cap_t *c = &s_c;
    /* Power about the block mean: the LR's IQ carries a DC offset that
       would otherwise swamp everything but the strongest signals. */
    /* Integer sums only: the P4 has no double FPU, and soft-float per sample
       here starved the FIFO service loop into overflows. */
    /* Power is judged per 1 ms sub-block (256 pairs) as well, so a burst
       shorter than the 4 ms block is not diluted below the trigger. */
    int32_t acc = 0, si = 0, sq = 0, sub = 0, sub_max = 0;
    const int8_t *v = (const int8_t *)d;
    for (size_t i = 0; i + 1 < n; i += 2) {
        const int32_t e2 = v[i] * v[i] + v[i + 1] * v[i + 1];
        acc += e2; sub += e2;
        si += v[i]; sq += v[i + 1];
        if ((i & 511) == 510) { if (sub > sub_max) sub_max = sub; sub = 0; }
    }
    if (sub > sub_max && n % 512 == 0) sub_max = sub;
    const size_t off = c->pos % URH_RING, first_part = n < URH_RING - off ? n : URH_RING - off;
    memcpy(c->ring + off, d, first_part);
    if (first_part < n) memcpy(c->ring, d + first_part, n - first_part);
    const size_t at = c->pos;
    c->pos += n;
    const float np = n / 2 ? (float)(n / 2) : 1.0f, mi = (float)si / np, mq = (float)sq / np;
    c->dc_i = mi; c->dc_q = mq;
    const float dc2 = mi * mi + mq * mq;
    const float avg = (float)acc / np - dc2;
    const float p = n >= 512 ? (float)sub_max / 256.0f - dc2 : avg;
    c->blocks++;
    if (p > c->max_block) c->max_block = p;
    /* Let IDLE1 run once every 64 blocks (256 ms): the task watchdog bit on
       a 20 s listen otherwise. One tick is 500 bytes, half the FIFO. */
    if ((c->blocks & 63) == 0) { vTaskDelay(1); esp_task_wdt_reset(); }
    if (c->blocks < 6) { c->floor = avg; return true; }      /* AGC settles */
    if (!c->trig) {
        if (c->armed && p > c->floor * 4.0f && p > 4.0f) {
            c->trig = true;
            c->trig_pos = at;
            c->peak_block = p;
            return true;
        }
        c->floor = avg < c->floor ? 0.7f * c->floor + 0.3f * avg : 0.98f * c->floor + 0.02f * avg;
        return true;
    }
    if (p > c->peak_block) c->peak_block = p;
    c->quiet = p < c->floor * 2.0f ? c->quiet + 1 : 0;
    if (c->quiet >= 3 || c->pos - c->trig_pos > URH_POST) { c->end_pos = c->pos; return false; }
    return true;
}

static int listen(uint32_t hz, int gain, unsigned ms)
{
    lr2021_iq_rx rx = lrb_dev()->rx;
    rx.frequency_hz = hz;
    rx.route = s_src1 ? LR2021_IQ_ROUTE_SOURCE1 : LR2021_IQ_ROUTE_SOURCE0;
    rx.input_code = s_src1 ? URH_CODE_S1 : URH_CODE;
    rx.rate_hz = URH_FS;
    rx.gain_step = (uint8_t)gain;
    int e = lrb_configure(&rx);
    if (e) return e;
    static uint8_t stage[3072];
    lr2021_iq_session s = { 0 };
    s.duration_ms = ms;
    s.fifo_capacity = 1024;
    s.max_read = 1020;
    s.check_bytes = 2040;
    s.buffer = stage;
    s.buffer_size = sizeof(stage);
    lr2021_iq_result res;
    /* A FIFO overflow before anything triggered costs nothing: start again
       with the time that is left (the floor and the ring carry over). */
    const int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    do {
        const int64_t left = (end - esp_timer_get_time()) / 1000;
        if (left < 20) break;
        s.duration_ms = (unsigned)left;
        e = lr2021_iq_stream_session(lrb_hal(), &s, sink, NULL, &res);
        /* A restart that overflows before its first block never reaches the
           sink's yield: give IDLE1 its tick here or the watchdog bites. */
        if (e == LR2021_IQ_DATA && !s_c.trig) { s_c.restarts++; vTaskDelay(1); }
    } while (e == LR2021_IQ_DATA && !s_c.trig);
    if (s_c.trig && !s_c.end_pos) s_c.end_pos = s_c.pos;   /* ran out of time mid-burst */
    return s_c.trig ? 0 : (e ? e : 1);
}

/* The stream runs in its own task on core 1 at high priority, away from the
   console, BLE and mesh work that made it overflow within 150 ms. */
typedef struct { uint32_t hz; int gain; unsigned ms; volatile int done; int err; } urh_job_t;
static void rx_task(void *arg)
{
    urh_job_t *j = arg;
    /* The capture owns core 1 and yields one tick per 64 blocks, which other
       ready tasks there can take before IDLE1 does: long LoRa listens bit the
       idle watchdog. For the capture, the watchdog watches this task instead
       (reset from the sink) and IDLE1 drops out; both go back afterwards. */
    esp_task_wdt_config_t wc = { .timeout_ms = CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000,
                                 .idle_core_mask = BIT(0), .trigger_panic = false };
    const bool swapped = esp_task_wdt_reconfigure(&wc) == ESP_OK && esp_task_wdt_add(NULL) == ESP_OK;
    j->err = listen(j->hz, j->gain, j->ms);
    if (swapped) {
        esp_task_wdt_delete(NULL);
        wc.idle_core_mask = BIT(0) | BIT(1);
        esp_task_wdt_reconfigure(&wc);
    }
    j->done = 1;
    vTaskDelete(NULL);
}
static int listen_hi(uint32_t hz, int gain, unsigned ms)
{
    static urh_job_t j;
    j = (urh_job_t){ .hz = hz, .gain = gain, .ms = ms };
    if (xTaskCreatePinnedToCore(rx_task, "urh_rx", 12288, &j, configMAX_PRIORITIES - 4, NULL, 1) != pdPASS) return -12;
    while (!j.done) vTaskDelay(pdMS_TO_TICKS(10));
    return j.err;
}

/* ---- analysis -------------------------------------------------------------- */

typedef struct {
    bool ook, fsk, clipped, chirp, chirp_up;
    float chirp_bw, chirp_sf;
    float offset_hz, dev_hz, baud, snr_db, ms;
    int nbits, preamble, pre_start, pre_len, smooth;
    uint8_t bits[URH_MAXB];
} urh_res_t;

static int cmpf(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static float pct(float *v, int n, float q, float *tmp)
{
    if (n <= 0) return 0;
    memcpy(tmp, v, (size_t)n * sizeof(float));
    qsort(tmp, (size_t)n, sizeof(float), cmpf);
    int i = (int)(q * (n - 1));
    return tmp[i];
}

/* Runs of the sliced signal, shared by the slicing helpers (16 KB, static:
   off the console stack). */
static int s_runs[1024], s_vals[1024], s_starts[1024];
static float s_rf[1024];

/* Slice into runs: OOK on the envelope `env` (relative to the burst start),
   FSK on a running mean of the last L frequencies about `c`. */
static float s_ook_thr;   /* OOK slicing level, set by analyze() */
static int slice_runs(bool ook, int L, const float *fq, const float *env, float peak, int m, float c)
{
    int nr = 0, cur = -1, len = 0, na = 0;
    double acc = 0;
    for (int i = 0; i < m && nr < 1024; i++) {
        int b;
        if (ook) b = env[i] > s_ook_thr;
        else {
            if (!isnan(fq[i])) { acc += fq[i]; na++; }
            if (i >= L && !isnan(fq[i - L])) { acc -= fq[i - L]; na--; }
            if (na < (L + 1) / 2) continue;
            b = (float)(acc / na) > c;
        }
        if (b == cur) len++;
        else {
            if (cur >= 0) { s_runs[nr] = len; s_vals[nr] = cur; nr++; if (nr >= 1024) break; }
            cur = b; len = 1; s_starts[nr] = i - L / 2;
        }
    }
    if (cur >= 0 && nr < 1024) { s_runs[nr] = len; s_vals[nr] = cur; nr++; }
    return nr;
}

/* Symbol period in samples: the period near the shortest common run (10th
   percentile, inner runs only) that fits every run to a whole number of
   symbols best. */
static float fit_t(int nr, float *tmp)
{
    for (int i = 1; i + 1 < nr; i++) s_rf[i - 1] = (float)s_runs[i];
    /* The 10th percentile of runs at least a quarter of the median: one- and
       two-sample glitches at noisy crossings would otherwise set it. */
    const float mdn = pct(s_rf, nr - 2, 0.5f, tmp);
    int k = 0;
    for (int i = 0; i < nr - 2; i++) if (s_rf[i] >= 0.25f * mdn) s_rf[k++] = s_rf[i];
    const float minrun = pct(s_rf, k, 0.1f, tmp);
    float best_t = minrun, best_err = 1e30f;
    for (float t = minrun * 0.7f; t <= minrun * 1.3f; t += 0.02f) {
        if (t < 1.5f) continue;
        float err = 0;
        for (int i = 1; i + 1 < nr; i++) {
            const float x = s_runs[i] / t, d = x - roundf(x);
            err += d * d;
        }
        if (err < best_err) { best_err = err; best_t = t; }
    }
    return best_t;
}

/* Frequency at FS/D from the burst's IQ (interleaved floats, burst from
   sample s, m samples) boxcar-averaged over D: one value per D samples. */
static int decim_fq(const float *iq, int s, int m, int D, float off_hz, float *out)
{
    const int md = m / D;
    float pi_ = 0, pq_ = 0;
    /* Mixed down by the carrier offset first: the boxcar is a low-pass at DC. */
    const float w = -2.0f * (float)M_PI * off_hz / (float)URH_FS;
    for (int k = 0; k < md; k++) {
        float zi = 0, zq = 0;
        for (int j = 0; j < D; j++) {
            const int n = k * D + j;
            const float cs = cosf(w * n), sn = sinf(w * n), xi = iq[2 * (s + n)], xq = iq[2 * (s + n) + 1];
            zi += xi * cs - xq * sn; zq += xi * sn + xq * cs;
        }
        out[k] = k ? atan2f(zq * pi_ - zi * pq_, zi * pi_ + zq * pq_) * (float)URH_FS / ((float)D * 2.0f * (float)M_PI) : NAN;
        pi_ = zi; pq_ = zq;
    }
    return md;
}

static int analyze(urh_res_t *r)
{
    memset(r, 0, sizeof(*r));
    const size_t from = s_c.trig_pos > URH_PRE ? s_c.trig_pos - URH_PRE : 0;
    size_t bytes = s_c.end_pos - from;
    if (bytes > URH_RING - 4096) bytes = URH_RING - 4096;
    const int n = (int)(bytes / 2);
    if (n < 256) return -1;
    float *pw = ls_mem_plain(heap_caps_malloc((size_t)n * sizeof(float) * 3, MALLOC_CAP_SPIRAM));
    if (!pw) return -2;
    float *fq = pw + n, *tmp = fq + n;
    float *iq = ls_mem_plain(heap_caps_malloc((size_t)n * 2 * sizeof(float), MALLOC_CAP_SPIRAM));
    if (!iq) { heap_caps_free(pw); return -2; }
    double mi = 0, mq = 0;
    for (int i = 0; i < 2 * n; i++) {
        iq[i] = s_c.ring[(from + (size_t)i) % URH_RING];
        if (i & 1) mq += iq[i]; else mi += iq[i];
    }
    for (int i = 0; i < n; i++) { iq[2 * i] -= (float)(mi / n); iq[2 * i + 1] -= (float)(mq / n); }   /* DC */

    /* Envelope power, smoothed over 8 samples. */
    float run = 0;
    for (int i = 0; i < n; i++) {
        const float p = (float)(iq[2 * i] * iq[2 * i] + iq[2 * i + 1] * iq[2 * i + 1]);
        run += p;
        if (i >= 8) run -= (float)(iq[2 * (i - 8)] * iq[2 * (i - 8)] + iq[2 * (i - 8) + 1] * iq[2 * (i - 8) + 1]);
        pw[i] = run / 8.0f;
    }
    const int pre = (int)(URH_PRE / 2) - 64;
    float noise = pct(pw, pre > 64 ? pre : 64, 0.5f, tmp);
    if (noise < 0.5f) noise = 0.5f;
    const float thr = noise * 4.0f;
    int s = 0, e = n - 1;
    while (s < n && pw[s] < thr) s++;
    while (e > s && pw[e] < thr) e--;
    if (e - s < 64) { heap_caps_free(pw); heap_caps_free(iq); return -3; }
    const int m = e - s + 1;
    const float peak = pct(pw + s, m, 0.9f, tmp);
    r->snr_db = 10.0f * log10f(peak / noise);
    r->ms = m * 1000.0f / URH_FS;
    /* OOK or not: 2-means on the envelope in dB inside the burst. B's IQ
       comes out level-normalised (every burst reads about 9 dB over the
       floor, whatever the gain or signal), so a carrier switching off shows
       as a drop of several dB that the normaliser then fills with noise, not
       a fall to the floor. Two clusters 6 dB or more apart, with 2% of
       the burst in the low one, is keying; an FSK envelope splits by 2-3 dB
       at most. The older test (a seventh of the burst under the floor-peak
       midpoint) stays as a second way in. */
    float gap_thr = sqrtf(noise * peak);
    if (gap_thr > peak * 0.3f) gap_thr = peak * 0.3f;
    int gaps = 0;
    for (int i = s; i <= e; i++) if (pw[i] < gap_thr) gaps++;
    float elo = 10.0f * log10f(noise), ehi = 10.0f * log10f(peak);
    int nlow = 0;
    for (int i = 0; i < m; i++) tmp[i] = 10.0f * log10f(pw[s + i] > 1e-3f ? pw[s + i] : 1e-3f);
    for (int it = 0; it < 10; it++) {
        const float c = (elo + ehi) / 2;
        float sl = 0, sh = 0; int nl = 0, nh = 0;
        for (int i = 0; i < m; i++) {
            if (tmp[i] < c) { sl += tmp[i]; nl++; } else { sh += tmp[i]; nh++; }
        }
        if (nl) elo = sl / nl;
        if (nh) ehi = sh / nh;
        nlow = nl;
    }
    r->ook = gaps > m / 7 || (ehi - elo >= 6.0f && nlow > m / 50);
    if (s_dbg) printf("urh: envelope peak %.1f floor %.1f, %d of %d under %.1f; levels %.1f / %.1f dB, %d low -> %s\n",
                      (double)peak, (double)noise, gaps, m, (double)gap_thr, (double)elo, (double)ehi, nlow, r->ook ? "OOK" : "not OOK");

    /* Instantaneous frequency where the signal is up, smoothed over 3. */
    int nf = 0;
    for (int i = s + 1; i <= e; i++) {
        if (pw[i] < peak * 0.1f) { fq[i - s] = NAN; continue; }
        const float i0 = iq[2 * (i - 1)], q0 = iq[2 * (i - 1) + 1], i1 = iq[2 * i], q1 = iq[2 * i + 1];
        fq[i - s] = atan2f(q1 * i0 - i1 * q0, i1 * i0 + q1 * q0) * (float)URH_FS / (2.0f * (float)M_PI);
        nf++;
    }
    fq[0] = NAN;
    /* OOK is sliced on edges, not on a power level. B's IQ is level-
       normalised: when the carrier drops, the gain climbs back within about
       90 us and the off chip reads nearly as loud as an on chip, so any
       fixed level shows each off chip as a short dip ("1010" read as
       "1101"). The edges stay sharp: carrier off is a fast fall in dB,
       carrier on a fast rise. The level holds between edges. tmp still has
       the burst in dB from the 2-means above; the 0/1 level takes the
       envelope's place in pw for slice_runs. */
    s_ook_thr = peak * 0.3f;
    if (r->ook) {
        const int SM = 8, LAG = 8;
        const float step = fmaxf(5.0f, 0.5f * (ehi - elo));
        /* Running mean of dB over SM samples, in place. */
        float acc = 0, ring[8] = { 0 };
        for (int i = 0; i < m; i++) {
            const float v = tmp[i];
            acc += v - ring[i % SM];
            ring[i % SM] = v;
            tmp[i] = acc / (i + 1 < SM ? i + 1 : SM);
        }
        int level = 1, hold = 0, edges = 0;
        for (int i = 0; i < m; i++) {
            const float d = i >= LAG ? tmp[i] - tmp[i - LAG] : 0;
            if (hold > 0) hold--;
            else if (level && d < -step) { level = 0; hold = LAG; edges++; }
            else if (!level && d > step) { level = 1; hold = LAG; edges++; }
            /* The edge shows LAG/2 samples after it happened. */
            const int at = i - LAG / 2;
            if (at >= 0) pw[s + at] = (float)level;
        }
        for (int i = m - LAG / 2; i < m; i++) if (i >= 0) pw[s + i] = (float)level;
        s_ook_thr = 0.5f;
        if (s_dbg) printf("urh: OOK edges %d at a %.1f dB step\n", edges, (double)step);
    }
    float *f2 = tmp;   /* compact copy for clustering */
    int k = 0;
    for (int i = 1; i + 1 < m; i++) {
        if (isnan(fq[i - 1]) || isnan(fq[i]) || isnan(fq[i + 1])) continue;
        f2[k++] = (fq[i - 1] + fq[i] + fq[i + 1]) / 3.0f;
    }
    float lo = 0, hi = 0;
    if (k > 16) {
        float mn = 1e9f, mx = -1e9f;
        for (int i = 0; i < k; i++) { if (f2[i] < mn) mn = f2[i]; if (f2[i] > mx) mx = f2[i]; }
        lo = mn + (mx - mn) * 0.25f; hi = mn + (mx - mn) * 0.75f;
        for (int it = 0; it < 8; it++) {
            const float c = (lo + hi) / 2;
            double sl = 0, sh = 0; int nl = 0, nh = 0;
            for (int i = 0; i < k; i++) { if (f2[i] < c) { sl += f2[i]; nl++; } else { sh += f2[i]; nh++; } }
            if (nl) lo = (float)(sl / nl);
            if (nh) hi = (float)(sh / nh);
        }
    }
    r->offset_hz = (lo + hi) / 2;
    r->dev_hz = (hi - lo) / 2;
    r->fsk = !r->ook && r->dev_hz > 1500.0f;
    vTaskDelay(1);
    /* LoRa test: chirps sweep the band linearly, so the frequency slope over
       short spans has one sign most of the time and a steady size, slope =
       BW^2 / 2^SF. BW is the swept span (2nd to 98th percentile of the
       smoothed frequency), SF follows from the median slope. */
    if (!r->ook && m > 4096) {
        const int W = 16;
        int np = 0, nn = 0, k2 = 0;
        float *sl = tmp;
        for (int i = W; i + W < m; i += 4) {
            float a = 0, b = 0; int na = 0, nb = 0;
            for (int j = -W; j < 0; j++) if (!isnan(fq[i + j])) { a += fq[i + j]; na++; }
            for (int j = 0; j < W; j++) if (!isnan(fq[i + j])) { b += fq[i + j]; nb++; }
            if (na < W / 2 || nb < W / 2) continue;
            const float d = (b / nb - a / na) / ((float)W / URH_FS);   /* Hz per second */
            if (d > 0) np++; else nn++;
            if (k2 < m / 4) sl[k2++] = d;
        }
        float *f3 = pw;   /* envelope no longer needed for FSK */
        int k3 = 0;
        for (int i = 1; i + 1 < m; i++)
            if (!isnan(fq[i - 1]) && !isnan(fq[i]) && !isnan(fq[i + 1])) f3[k3++] = (fq[i - 1] + fq[i] + fq[i + 1]) / 3.0f;
        float *t3 = ls_mem_plain(heap_caps_malloc((size_t)m * sizeof(float), MALLOC_CAP_SPIRAM));
        if (t3 && k2 > 64 && k3 > 64) {
            const bool up = np > 3 * nn, down = nn > 3 * np;
            float med = pct(sl, k2, up ? 0.6f : 0.4f, t3);
            vTaskDelay(1);
            const float p98 = pct(f3, k3, 0.98f, t3);
            vTaskDelay(1);
            const float bw = p98 - pct(f3, k3, 0.02f, t3);
            if ((up || down) && bw > 5000.0f && fabsf(med) > 1e6f) {
                r->chirp = true;
                r->chirp_bw = bw;
                r->chirp_sf = log2f(bw * bw / fabsf(med));
                r->chirp_up = up;
            }
        }
        if (t3) heap_caps_free(t3);
    }

    /* Slice and measure runs. */
    const float c = r->offset_hz;
    int clip = 0;
    for (int i = s; i <= e; i++)
        if (fabsf(iq[2 * i]) >= 126.0f || fabsf(iq[2 * i + 1]) >= 126.0f) clip++;
    r->clipped = clip > m / 100;
    /* Averaging grid. FSK: decimate the complex IQ by D (pre-detection
       filtering: at 9 dB SNR the discriminator noise over the full 250 kHz
       swamps a 3 kHz deviation, which averaging frequencies cannot undo),
       then slice a running mean over L of the frequency at FS/D. A pair
       counts when the symbol it finds is at least 2 L D samples; the most
       averaging (L D) wins. Short averaging lets noise chop slow symbols
       into glitches; long averaging smears fast ones. OOK slices the
       envelope as it is. */
    static const int LADDER[] = { 3, 5, 9, 15, 25, 41 };
    static const int DECIM[] = { 1, 4, 16 };
    int nr = 0, bestL = 3, bestD = 1;
    float best_t = 0;
    float *fqd = r->ook ? NULL : ls_mem_plain(heap_caps_malloc((size_t)(m / 4 + 2) * sizeof(float), MALLOC_CAP_SPIRAM));
    for (unsigned di = 0; di < (r->ook || !fqd ? 1u : sizeof(DECIM) / sizeof(DECIM[0])); di++) {
        const int D = DECIM[di];
        const float *src = fq;
        int ms = m;
        if (D > 1) { ms = decim_fq(iq, s, m, D, c, fqd); src = fqd; }
        vTaskDelay(1);   /* long bursts take seconds here: let IDLE feed the watchdog */
        if (s_dbg) printf("urh grid: D %d, %d samples, burst %d..%d\n", D, ms, s, e);
        for (unsigned li = 0; li < sizeof(LADDER) / sizeof(LADDER[0]); li++) {
            const int L = LADDER[li];
            if (D > 1 && L * 4 > ms) break;
            const int n2 = slice_runs(r->ook, L, src, pw + s, peak, ms, D > 1 ? 0.0f : c);
            if (n2 < 6) { if (s_dbg) printf("urh grid: D %2d L %2d runs %d\n", D, L, n2); continue; }
            const float t2 = fit_t(n2, tmp) * D;
            vTaskDelay(1);
            if (s_dbg) printf("urh grid: D %2d L %2d runs %4d T %.1f\n", D, L, n2, (double)t2);
            if (best_t == 0 || (t2 >= 2.0f * L * D && L * D > bestL * bestD)) { bestL = L; bestD = D; best_t = t2; }
            if (r->ook) break;
        }
    }
    if (bestD > 1) {
        const int md = decim_fq(iq, s, m, bestD, c, fqd);
        nr = slice_runs(false, bestL, fqd, NULL, peak, md, 0.0f);
        for (int i = 0; i < nr; i++) { s_runs[i] *= bestD; s_starts[i] = s_starts[i] * bestD + bestD / 2; }
    } else nr = slice_runs(r->ook, bestL, fq, pw + s, peak, m, c);
    if (fqd) heap_caps_free(fqd);
    bestL *= bestD;   /* reported as samples of averaging */
    if (nr >= 6 && best_t > 0) {
        /* Glitches at slow transitions (runs under 0.4 symbol) fold into the
           run before; same-valued neighbours then join. Each glitch would
           otherwise count as a whole symbol and pull the baud up. */
        int w = 0;
        for (int i = 0; i < nr; i++) {
            if (w > 0 && s_runs[i] < 0.4f * best_t) { s_runs[w - 1] += s_runs[i]; continue; }
            if (w > 0 && s_vals[i] == s_vals[w - 1]) { s_runs[w - 1] += s_runs[i]; continue; }
            s_runs[w] = s_runs[i]; s_vals[w] = s_vals[i]; s_starts[w] = s_starts[i]; w++;
        }
        nr = w;
        double num = 0, den = 0;
        for (int i = 1; i + 1 < nr; i++) { num += s_runs[i]; den += fmaxf(1.0f, roundf(s_runs[i] / best_t)); }
        const float t = den > 0 ? (float)(num / den) : best_t;
        r->baud = URH_FS / t;
        /* Deviation from the middle half of each run, clear of the
           transitions that the cluster means average in. */
        if (!r->ook) {
            double sum[2] = { 0, 0 }; int cnt[2] = { 0, 0 };
            for (int i = 1; i + 1 < nr; i++) {
                const int a0 = s_starts[i] + s_runs[i] / 4, a1 = s_starts[i] + 3 * s_runs[i] / 4;
                for (int k2 = a0 < 0 ? 0 : a0; k2 < a1 && k2 < m; k2++)
                    if (!isnan(fq[k2])) { sum[s_vals[i]] += fq[k2]; cnt[s_vals[i]]++; }
            }
            if (cnt[0] > 8 && cnt[1] > 8) {
                const float f0 = (float)(sum[0] / cnt[0]), f1 = (float)(sum[1] / cnt[1]);
                r->offset_hz = (f0 + f1) / 2;
                r->dev_hz = (f1 - f0) / 2;
            }
        }
        for (int i = 0; i < nr && r->nbits < URH_MAXB; i++) {
            int kk = (int)fmaxf(1.0f, roundf(s_runs[i] / t));
            if (i == 0 && kk > 64) kk = 1;   /* leading carrier before the preamble */
            while (kk-- && r->nbits < URH_MAXB) r->bits[r->nbits++] = (uint8_t)s_vals[i];
        }
        /* Preamble: the longest 1010... run that starts in the first 64 bits;
           a burst's first bits are often lost while the slicer settles. */
        int best_s = 0, best_len = 0;
        for (int st = 0; st < 64 && st < r->nbits; st++) {
            int l = 1;
            while (st + l < r->nbits && r->bits[st + l] != r->bits[st + l - 1]) l++;
            if (l > best_len) { best_len = l; best_s = st; }
            st += l - 1;
        }
        r->pre_start = best_s;
        r->pre_len = best_len;
        r->preamble = best_s + best_len;   /* index of the first bit after it */
        r->smooth = bestL;
    }
    heap_caps_free(pw);
    heap_caps_free(iq);
    return 0;
}

static uint32_t take(const urh_res_t *r, int at, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v = (v << 1) | (at + i < r->nbits ? r->bits[at + i] : 0);
    return v;
}

static void report(const urh_res_t *r, uint32_t hz, int shift)
{
    printf("urh: burst %.1f ms, SNR %.0f dB, %s", (double)r->ms, (double)r->snr_db,
           r->ook ? "OOK/ASK" : r->chirp ? "LoRa chirps (CSS)" : r->fsk ? "2-FSK" : "carrier or PSK (no frequency split)");
    if (r->chirp) printf(", centre %.3f MHz (offset %+.1f kHz)", (hz + r->offset_hz) / 1e6, (double)(r->offset_hz / 1000.0f));
    else if (!r->ook) printf(", centre %.3f MHz (offset %+.1f kHz), deviation +/-%.1f kHz",
                        (hz + r->offset_hz) / 1e6, (double)(r->offset_hz / 1000.0f), (double)(r->dev_hz / 1000.0f));
    if (!r->chirp) printf("\nurh: %.0f baud, %d bits, preamble %d bits from bit %d (slicer mean over %d samples)\n",
           (double)r->baud, r->nbits, r->pre_len, r->pre_start, r->smooth);
    if (r->clipped) printf("urh: IQ clipped (over 1%% of samples at full scale): lower the gain step (gN)\n");
    if (r->chirp) {
        /* Name the nearest LoRa bandwidth and the SF it implies. */
        static const float BWS[] = { 7810, 10420, 15630, 20830, 31250, 41670, 62500, 125000 };
        float nb = BWS[0];
        for (unsigned i = 0; i < sizeof(BWS) / sizeof(BWS[0]); i++) if (fabsf(BWS[i] - r->chirp_bw) < fabsf(nb - r->chirp_bw)) nb = BWS[i];
        printf("\nurh: LoRa-like %s-chirps: swept %.1f kHz (nearest BW %.2f kHz), slope gives SF %.1f -> SF%d BW%.0f?\n",
               r->chirp_up ? "up" : "down", (double)(r->chirp_bw / 1000.0f), (double)(nb / 1000.0f), (double)r->chirp_sf,
               (int)lroundf(r->chirp_sf + 2.0f * log2f(nb / r->chirp_bw)), (double)(nb / 1000.0f));
        return;   /* FSK slicing of a chirp is noise: no bits to show */
    }
    const int at = r->preamble + shift;
    if (r->nbits > at + 16) printf("urh: after preamble: sync16 %04lX  sync32 %08lX\n",
                                   (unsigned long)take(r, at, 16), (unsigned long)take(r, at, 32));
    printf("urh: bits ");
    for (int i = 0; i < r->nbits && i < 256; i++) putchar('0' + r->bits[i]);
    printf("%s\nurh: hex from preamble end ", r->nbits > 256 ? "..." : "");
    char txt[80]; int nt = 0;
    for (int i = at; i + 8 <= r->nbits && nt < 79; i += 8) {
        const unsigned b = (unsigned)take(r, i, 8);
        printf("%02X", b);
        txt[nt++] = b >= 32 && b < 127 ? (char)b : '.';
    }
    txt[nt] = 0;
    printf("\nurh: text %s\n", txt);
}

/* ---- two-radio test: A sends a known packet -------------------------------- */

#define T_HZ    915000000u
#define T_SYNC  0x2DD40000u
static const char T_MSG[] = "LakeShark URH test";
/* What radio A sends: FSK (the session emits preamble and sync, `data` is
   what follows) or OOK (`data` is every chip, MSB first, preamble and sync
   included, `nchips` of them). */
#define TX_MAX 160
typedef struct {
    uint32_t hz, baud, dev, sync;
    uint16_t pre_bits;
    bool ook;
    uint8_t data[TX_MAX];
    size_t len, nchips;
    volatile int state;
    const char *why;
} urh_tx_t;
static urh_tx_t s_tx;

static void put_bits(uint8_t *buf, size_t *n, uint32_t v, int bits)
{
    for (int i = bits - 1; i >= 0; i--, (*n)++) {
        if ((v >> i) & 1) buf[*n / 8] |= (uint8_t)(0x80 >> (*n % 8));
        else buf[*n / 8] &= (uint8_t)~(0x80 >> (*n % 8));
    }
}

static void urh_tx_task(void *arg)
{
    urh_tx_t *t = arg;
    vTaskDelay(pdMS_TO_TICKS(250));            /* B is streaming and its floor has settled */
    bool held = ls_mesh_radio_hold_bg(true);
    const int64_t dl = esp_timer_get_time() + 1000000;
    while (!held && esp_timer_get_time() < dl) { vTaskDelay(1); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { t->why = "mesh holds radio A"; ls_mesh_radio_hold_bg(false); t->state = -1; vTaskDelete(NULL); return; }
    /* OOK rides an FSK session, which only sets the frequency and power. */
    const uint32_t dev = t->ook ? 5000u : t->dev;
    const ls_fsk_cfg_t cfg = {
        .freq_hz = t->hz, .bitrate = t->baud, .deviation_hz = dev,
        .bandwidth_hz = ls_lora_fsk_bw_snap(t->baud + 2 * dev + 20000), .sync_word = t->sync, .sync_bits = 16,
        .payload_bytes = (uint8_t)(t->ook ? 8 : t->len), .preamble_bits = t->pre_bits, .power_dbm = -9,
    };
    esp_err_t e = ls_lora_fsk_begin(&cfg);
    /* OOK takes whole bytes of chips; the zero chips that pad the last byte
       are carrier off. */
    /* B triggers only from here on: a neighbour's burst just before ours
       was caught instead and became the frame to replay. */
    s_c.armed = true;
    if (e == ESP_OK) e = t->ook ? ls_lora_ook_send(t->data, (t->nchips + 7) / 8, t->baud) : ls_lora_fsk_send(t->data, t->len);
    const int64_t end = esp_timer_get_time() + 200000 + (int64_t)(t->ook ? t->nchips : t->len * 8 + t->pre_bits + 16) * 1000000 / t->baud;
    while (e == ESP_OK && !ls_lora_send_done() && esp_timer_get_time() < end) vTaskDelay(1);
    (void)ls_lora_fsk_end();
    ls_mesh_radio_hold_bg(false);
    if (e != ESP_OK) t->why = esp_err_to_name(e);
    t->state = e == ESP_OK ? 1 : -1;
    vTaskDelete(NULL);
}

/* The last burst caught by `lrb urh <MHz>` or a test: what `lrb urh
   replay` sends again. A replay does not replace it, so edits can be
   tried one after another on the same original. */
static urh_res_t s_last;
static uint32_t s_last_hz;
static int s_last_shift;
static bool s_last_src1;
static bool s_have_last;

/* A frame from a result: the 16 bits after the preamble are the sync word,
   whole bytes after that the payload. OOK keeps every chip from the start
   of the preamble, so the burst goes out as it came in. */
static int frame_from(const urh_res_t *r, int shift, uint32_t hz, urh_tx_t *t)
{
    const int at = r->preamble + shift;
    if (at < 0 || r->nbits < at + 16 + 8) return -1;
    if (r->baud < 300.0f || r->baud > URH_FS / 2.5f) return -2;   /* not a symbol rate this capture can hold */
    memset(t, 0, sizeof(*t));
    t->hz = (uint32_t)((int32_t)hz + (int32_t)lroundf(r->offset_hz));
    t->baud = (uint32_t)lroundf(r->baud);
    t->dev = (uint32_t)lroundf(fabsf(r->dev_hz));
    t->ook = r->ook;
    t->sync = take(r, at, 16) << 16;
    int pre = r->pre_len < 16 ? 16 : (r->pre_len + 7) & ~7;
    t->pre_bits = (uint16_t)(pre > 64 ? 64 : pre);
    int nb = (r->nbits - at - 16) / 8;
    if (nb > (t->ook ? TX_MAX - 16 : TX_MAX)) nb = t->ook ? TX_MAX - 16 : TX_MAX;
    for (int i = 0; i < nb; i++) t->data[i] = (uint8_t)take(r, at + 16 + 8 * i, 8);
    t->len = (size_t)nb;
    return 0;
}

/* OOK: lay the chips out, preamble part as captured, then sync and the
   (possibly edited) payload. */
static void ook_chips(const urh_res_t *r, int shift, urh_tx_t *t)
{
    static uint8_t pay[TX_MAX];
    memcpy(pay, t->data, t->len);
    size_t n = 0;
    const int at = r->preamble + shift;
    memset(t->data, 0, sizeof(t->data));
    for (int i = r->pre_start; i < at; i++) put_bits(t->data, &n, r->bits[i], 1);
    put_bits(t->data, &n, t->sync >> 16, 16);
    for (size_t i = 0; i < t->len && n + 8 <= TX_MAX * 8; i++) put_bits(t->data, &n, pay[i], 8);
    t->nchips = n;
}

/* Where the sync word sits in a result (behind the preamble found, or
   anywhere in the first 128 bits), as a shift from r->preamble. */
static bool find_sync(const urh_res_t *r, uint32_t sync16, int *shift)
{
    for (int s = -2; s <= 2; s++)
        if (r->preamble + s >= 0 && take(r, r->preamble + s, 16) == sync16) { *shift = s; return true; }
    for (int at = 0; at < 128 && at + 16 <= r->nbits; at++)
        if (take(r, at, 16) == sync16) { *shift = at - r->preamble; return true; }
    *shift = 0;
    return false;
}

/* Payload bytes of `r` (behind the sync) that equal what `t` sent. */
static int match_bytes(const urh_res_t *r, int shift, const uint8_t *want, size_t n, int *first_bad)
{
    int ok = 0;
    *first_bad = -1;
    for (size_t i = 0; i < n; i++) {
        if (take(r, r->preamble + shift + 16 + 8 * (int)i, 8) == want[i]) ok++;
        else if (*first_bad < 0) *first_bad = (int)i;
    }
    return ok;
}

static int hexv(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* `@N=HEX` writes bytes into the payload from byte N; `@N="text"` (or
   @N=text with no quote needed) writes characters when HEX does not parse. */
static int apply_edit(urh_tx_t *t, const char *arg)
{
    char *eq = strchr(arg, '=');
    if (arg[0] != '@' || !eq) return -1;
    const int at = atoi(arg + 1);
    const char *v = eq + 1;
    if (at < 0 || at >= TX_MAX) return -1;
    const size_t vl = strlen(v);
    bool hex = vl >= 2 && vl % 2 == 0;
    for (size_t i = 0; hex && i < vl; i++) hex = hexv(v[i]) >= 0;
    size_t n = 0;
    if (hex) for (size_t i = 0; i + 1 < vl && at + n < TX_MAX; i += 2) t->data[at + n++] = (uint8_t)(hexv(v[i]) << 4 | hexv(v[i + 1]));
    else for (size_t i = 0; i < vl && at + n < TX_MAX; i++) if (v[i] != '"') t->data[at + n++] = (uint8_t)v[i];
    if ((size_t)at + n > t->len) t->len = (size_t)at + n;
    return (int)n;
}

static void ring_reset(void)
{
    int8_t *ring = s_c.ring;
    memset(&s_c, 0, sizeof(s_c));
    s_c.ring = ring;
}

/* Radio A sends `t` while radio B listens at `hz`; the burst B caught is
   left in `r`. */
static int send_and_catch(urh_tx_t *t, uint32_t hz, int gain, urh_res_t *r)
{
    ring_reset();
    const lr2021_iq_rx saved = lrb_dev()->rx;
    t->state = 0;
    t->why = NULL;
    if (xTaskCreatePinnedToCore(urh_tx_task, "urh_tx", 4096, t, 5, NULL, 0) != pdPASS) { printf("lrb urh: no task\n"); return -1; }
    int e = listen_hi(hz, gain, 2000u);
    (void)lrb_hal()->standby(lrb_hal()->context);
    (void)lrb_configure(&saved);
    for (int i = 0; i < 100 && !t->state; i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (t->state < 0) { printf("lrb urh: radio A did not send (%s)\n", t->why ? t->why : "?"); return -1; }
    if (e) { printf("lrb urh: B caught nothing (%d), floor %.1f, strongest block %.1f\n", e, (double)s_c.floor, (double)s_c.max_block); return -1; }
    const int a = analyze(r);
    if (a) { printf("lrb urh: analysis failed %d\n", a); return -1; }
    return 0;
}

/* lrb urh <MHz> [secs] [gN] | lrb urh test [ook] [baud] [dev] [gN] | lrb urh replay [@N=HEX|@N=text ...] [gN] */
int lrb_urh_command(int argc, char **argv)
{
    if (argc < 3) {
        printf("usage: lrb urh <MHz> [secs] [gN]          catch one burst on B and take it apart\n"
               "       lrb urh test [ook] [baud] [dev] [gN] A sends a known packet, B measures it\n"
               "       lrb urh replay [@N=HEX|@N=text] [gN]  A sends the last burst again (edited), B checks it\n");
        return 1;
    }
    if (!lrb_ready()) { printf("lrb urh: radio B %s\n", lrb_status()); return 1; }
    if (lrb_uat_running()) { printf("lrb urh: radio B is receiving UAT for AIR; leave AIR first\n"); return 1; }
    const bool test = !strcmp(argv[2], "test"), replay = !strcmp(argv[2], "replay");
    s_dbg = false;
    s_src1 = false;
    /* A fixed gain step: the AGC (g0) holds the IQ level steady, so a burst
       never stands out from the floor. */
    int gain = 8;
    if (!s_c.ring) s_c.ring = heap_caps_malloc(URH_RING, MALLOC_CAP_SPIRAM);
    if (!s_c.ring) { printf("lrb urh: no PSRAM for the capture ring\n"); return 1; }
    static urh_res_t r;

    if (test || replay) {
        bool ook = false;
        uint32_t baud = 0, dev = 20000;
        int pos = 0;
        urh_tx_t *t = &s_tx;
        if (replay) {
            if (!s_have_last) { printf("lrb urh replay: no burst yet; catch one with lrb urh <MHz> or a test\n"); return 1; }
            if (s_last.chirp) { printf("lrb urh replay: the last burst was LoRa; A sends FSK and OOK only\n"); return 1; }
            const int fe = frame_from(&s_last, s_last_shift, s_last_hz, t);
            if (fe == -2) { printf("lrb urh replay: the last burst measured %.0f baud, not a rate to send again; catch it again\n", (double)s_last.baud); return 1; }
            if (fe) { printf("lrb urh replay: the last burst has no frame (%d bits)\n", s_last.nbits); return 1; }
        }
        for (int i = 3; i < argc; i++) {
            if (argv[i][0] == 'g' && argv[i][1] >= '0' && argv[i][1] <= '9') gain = atoi(argv[i] + 1);
            else if (!strcmp(argv[i], "dbg")) s_dbg = true;
            else if (!strcmp(argv[i], "s1")) s_src1 = true;
            else if (test && !strcmp(argv[i], "ook")) ook = true;
            else if (replay && argv[i][0] == '@') {
                if (apply_edit(t, argv[i]) <= 0) { printf("lrb urh replay: bad edit %s (use @N=HEX or @N=text)\n", argv[i]); return 1; }
            } else if (test && pos++ == 0) baud = (uint32_t)atoi(argv[i]);
            else if (test) dev = (uint32_t)atoi(argv[i]);
        }
        /* OOK needs the true envelope: source 0 comes out of the FSK chain
           level-normalised (an off chip refills within ~90 us), source 1
           is the converter input and keeps it. OOK tests and OOK replays
           listen on source 1 at g8 unless told otherwise. */
        bool gain_set = false;
        for (int i = 3; i < argc; i++) if (argv[i][0] == 'g' && argv[i][1] >= '0' && argv[i][1] <= '9') gain_set = true;
        if ((test && ook) || (replay && t->ook)) { s_src1 = true; if (!gain_set) gain = 8; }
        if (replay && s_last_src1) s_src1 = true;
        uint32_t listen_hz;
        if (test) {
            if (!baud) baud = ook ? 4800 : 38400;
            if (baud < 1200 || baud > 100000 || (!ook && (dev < 2000 || dev > 60000))) {
                printf("lrb urh test: baud 1200..100000, dev 2000..60000\n");
                return 1;
            }
            memset(t, 0, sizeof(*t));
            t->hz = T_HZ; t->baud = baud; t->dev = dev; t->sync = T_SYNC; t->pre_bits = 32; t->ook = ook;
            memcpy(t->data, T_MSG, sizeof(T_MSG) - 1);
            t->len = sizeof(T_MSG) - 1;
            if (ook) {
                size_t n = 0;
                memset(t->data, 0, sizeof(t->data));
                put_bits(t->data, &n, 0xAAAAAAAAu, 32);
                put_bits(t->data, &n, T_SYNC >> 16, 16);
                for (size_t i = 0; i < sizeof(T_MSG) - 1; i++) put_bits(t->data, &n, (uint8_t)T_MSG[i], 8);
                t->nchips = n;
            }
            listen_hz = T_HZ - (s_src1 ? 20000u : 50000u);    /* keep the packet off the IQ centre */
            printf("lrb urh test: radio A sends \"%s\" at 915.000 MHz, %s %lu baud", T_MSG, ook ? "OOK" : "FSK", (unsigned long)baud);
            if (!ook) printf(", +/-%lu Hz", (unsigned long)dev);
            printf(", -9 dBm; radio B listens\n");
        } else {
            if (t->baud < 600 || t->baud > 300000) { printf("lrb urh replay: %lu baud is out of A's range\n", (unsigned long)t->baud); return 1; }
            if (!t->ook && (t->dev < 600 || t->dev > 100000)) { printf("lrb urh replay: deviation %lu Hz is out of range\n", (unsigned long)t->dev); return 1; }
            listen_hz = s_last_hz;
            printf("lrb urh replay: radio A sends %s at %.4f MHz, %lu baud", t->ook ? "OOK" : "FSK", t->hz / 1e6, (unsigned long)t->baud);
            if (!t->ook) printf(", +/-%lu Hz, %u-bit preamble", (unsigned long)t->dev, t->pre_bits);
            printf(", sync %04lX, %u payload bytes, -9 dBm; radio B checks\nlrb urh replay: payload ",
                   (unsigned long)(t->sync >> 16), (unsigned)t->len);
            for (size_t i = 0; i < t->len; i++) printf("%02X", t->data[i]);
            printf("\n");
            if (t->ook) ook_chips(&s_last, s_last_shift, t);   /* after the print: data becomes chips */
        }
        /* The bytes to look for afterwards (an OOK frame's data holds chips). */
        static uint8_t want[TX_MAX];
        size_t nwant = t->len;
        if (test) memcpy(want, T_MSG, nwant);
        else if (t->ook) { urh_tx_t tmp; frame_from(&s_last, s_last_shift, s_last_hz, &tmp); for (int i = 3; i < argc; i++) if (argv[i][0] == '@') apply_edit(&tmp, argv[i]); memcpy(want, tmp.data, tmp.len); nwant = tmp.len; }
        else memcpy(want, t->data, nwant);
        const uint32_t want_sync = t->sync >> 16, sent_baud = t->baud, sent_dev = t->dev;
        if (send_and_catch(t, listen_hz, gain, &r)) return 1;
        int shift = 0;
        const bool sync = find_sync(&r, want_sync, &shift);
        report(&r, listen_hz, shift);
        int bad = -1;
        const int ok = sync ? match_bytes(&r, shift, want, nwant, &bad) : 0;
        const float be = fabsf(r.baud - sent_baud) / sent_baud, de = ook || t->ook ? 0 : fabsf(r.dev_hz - sent_dev) / sent_dev;
        const bool mod_ok = r.ook == t->ook;
        const bool pass = mod_ok && be < 0.02f && de < 0.2f && sync && ok == (int)nwant;
        printf("lrb urh %s: %s %s, baud %s (%.1f%%)", test ? "test" : "replay check", t->ook ? "OOK" : "FSK", mod_ok ? "seen" : "NOT seen",
               be < 0.02f ? "ok" : "off", (double)(be * 100));
        if (!t->ook) printf(", deviation %s (%.0f%%)", de < 0.2f ? "ok" : "off", (double)(de * 100));
        printf(", sync %04lX %s, payload %d/%u bytes", (unsigned long)want_sync, sync ? "found" : "not found", ok, (unsigned)nwant);
        if (bad >= 0) printf(" (first difference at byte %d)", bad);
        printf("  -> %s\n", pass ? "PASS" : "FAIL");
        if (test) { s_last = r; s_last_hz = listen_hz; s_last_shift = shift; s_last_src1 = s_src1; s_have_last = true; }
        return pass ? 0 : 1;
    }

    const uint32_t hz = (uint32_t)(atof(argv[2]) * 1e6);
    unsigned secs = 10;
    for (int i = 3; i < argc; i++) {
        if (argv[i][0] == 'g') gain = atoi(argv[i] + 1);
        else if (!strcmp(argv[i], "dbg")) s_dbg = true;
        else if (!strcmp(argv[i], "s1")) s_src1 = true;
        else if (atoi(argv[i]) > 0) secs = (unsigned)atoi(argv[i]);
    }
    if (secs > 60) secs = 60;
    if (hz < 150000000u) { printf("lrb urh: give a frequency in MHz\n"); return 1; }
    ring_reset();
    s_c.armed = true;
    const lr2021_iq_rx saved = lrb_dev()->rx;
    printf("lrb urh: radio B waits up to %u s for a burst at %.3f MHz\n", secs, hz / 1e6);
    int e = listen_hi(hz, gain, secs * 1000u);
    (void)lrb_hal()->standby(lrb_hal()->context);
    (void)lrb_configure(&saved);
    if (e) { printf("lrb urh: no burst (%d), floor %.1f, strongest block %.1f, %u blocks, dc %.1f/%.1f, restarts %u\n", e,
                  (double)s_c.floor, (double)s_c.max_block, s_c.blocks, (double)s_c.dc_i, (double)s_c.dc_q, s_c.restarts); return 1; }
    const int a = analyze(&r);
    if (a) { printf("lrb urh: analysis failed %d\n", a); return 1; }
    report(&r, hz, 0);
    s_last = r; s_last_hz = hz; s_last_shift = 0; s_last_src1 = s_src1; s_have_last = true;
    if (r.ook && !s_src1) printf("lrb urh: OOK on source 0 reads off chips short; add s1 for the true envelope\n");
    if (!r.chirp && r.nbits > r.preamble + 24) printf("lrb urh: lrb urh replay sends it again from radio A (@N=HEX edits the payload)\n");
    return 0;
}
