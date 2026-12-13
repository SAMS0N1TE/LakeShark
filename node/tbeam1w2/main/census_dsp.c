/* Census burst detector and measurement (see census_dsp.h).
 *
 * Detector: energy of 64-pair blocks with the DC offset removed, against a
 * floor that follows the quiet blocks. A burst starts at thr over the floor
 * and ends after 5 ms under half of that.
 *
 * Measurement of each burst (no libm call per pair; 16384-point work with
 * cosf/log10f/atan2f per pair took 240..275 ms on the S3, past the ring):
 *   - 4096-point FFT from its middle: strongest line, second line, -10 dB
 *     width, and the occupied band (6 dB over the expected noise per bin,
 *     within 15 dB of the peak).
 *   - Mixed to the band centre and boxcar-decimated to about 4x its width,
 *     so a narrow sender gains up to 18 dB before the discriminator.
 *   - Discriminator split into two tone clusters. Two tight clusters = 2-FSK:
 *     carrier = centre between them, deviation = half the spacing (taking the
 *     strongest line picked whichever tone the data favoured). Test senders
 *     were 2-FSK 1.6 kHz apart, 5..10 dB over the floor.
 *   - Symbol rate from run lengths: tone runs for FSK, on/off runs of the
 *     envelope for OOK (gate midway in amplitude; 0 if it never keys).
 * Lines: XT (+ mod= dev= baud=), XE envelope, FP new. */
#include "census_dsp.h"
#include "node.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

cen_t CEN;

#define ENV_MAX (CEN_CAP / CEN_BLK + 4)
#define RUNS_MAX 512u

static struct {
    bool in, capped, cand;
    unsigned quiet, hang, rise_blk, blk_n, b_rise, n, env_n, pre_n, xt_sec, xt_in_sec;
    uint64_t blk_e, pairs_seen, t_us;
    float peak_e, pre_e, cand_e;
    int32_t dci, dcq;           /* DC estimate, Q8; frozen inside a burst */
    int16_t pre[2 * CEN_BLK], cblk[2 * CEN_BLK];
    float env[ENV_MAX];
} S;
static int16_t blkbuf[2 * CEN_BLK];
static float runs[RUNS_MAX];

const char *cen_mod_name(unsigned m) { return m == MOD_FSK ? "fsk" : m == MOD_WIDE ? "wide" : m == MOD_CW ? "cw" : "ook"; }

void dsp_fft(float *re, float *im, unsigned n)
{
    for(unsigned i = 1, j = 0; i < n; i++) {
        unsigned bit = n >> 1;
        for(; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if(i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for(unsigned len = 2; len <= n; len <<= 1) {
        const float a = -2.0f * (float)M_PI / (float)len;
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

static bool fp_tail;
static uint32_t signal_id;

void cen_start(void)
{
    memset(&S, 0, sizeof(S));
    V.sig_gen++;
    CEN.bursts = CEN.analysed = CEN.xt_dropped = CEN.nfp = CEN.an_max_us = 0;
    CEN.floor_e = CEN.max_e = 0;
    memset(CEN.fp, 0, sizeof(CEN.fp));
    S.xt_sec = ~0u;
    /* A burst ends after 5 ms under half the threshold: OOK remotes leave
     * gaps of a few symbols between pulses (1.2 ms for a 400 us unit). */
    /* A PWM preamble often spaces its frames by 10-15 ms. Keep that
       silence inside a recorded burst, without transmitting detector hang. */
    S.hang = CEN.edges ? CEN.rate * 18u / (1000u * CEN_BLK) : CEN.rate / (200u * CEN_BLK);
    if(S.hang < 4) S.hang = 4;
}

/* ---- symbol rate from run lengths ------------------------------------- */
static unsigned nruns;
static void run_add(float r) { if(nruns < RUNS_MAX) runs[nruns++] = r; }

/* The shortest run length that a good share of runs sit on is one symbol;
 * every run near a whole number of it then refines the estimate. Returns
 * samples per symbol, 0 if the runs do not agree. slack: the timing error
 * of one run in samples (1 for whole-sample runs, less for interpolated). */
static float run_unit(float minlen, float slack)
{
    if(nruns < 6) return 0;
    float sorted[RUNS_MAX];
    unsigned m = 0;
    for(unsigned i = 0; i < nruns; i++) if(runs[i] >= minlen) sorted[m++] = runs[i];
    if(m < 6) return 0;
    for(unsigned i = 1; i < m; i++) {
        const float v = sorted[i];
        unsigned j = i;
        for(; j && sorted[j - 1] > v; j--) sorted[j] = sorted[j - 1];
        sorted[j] = v;
    }
    const unsigned need = m / 8 > 3 ? m / 8 : 3;
    float unit = 0;
    for(unsigned k = 0; k < m && !unit; k++) {
        const float l0 = sorted[k];
        unsigned c = 0;
        for(unsigned i = k; i < m && sorted[i] <= 1.25f * l0 + slack; i++) c++;
        if(c >= need) {
            /* the seed is the middle of that one-symbol cluster, not its low
             * edge: noisy edges spread it, and an edge seed misses 2 and 3 */
            unsigned e = k;
            while(e < m && sorted[e] <= 1.5f * l0 + slack) e++;
            unit = sorted[k + (e - k) / 2];
        }
    }
    if(!unit) return 0;
    unsigned fit = 0;
    for(int pass = 0; pass < 6; pass++) {   /* the first guess is one short run: let it settle */
        float sr = 0, sn = 0;
        for(unsigned i = 0; i < m; i++) {
            const float k = floorf(sorted[i] / unit + 0.5f);
            if(k >= 1 && k <= 12 && fabsf(sorted[i] - k * unit) < fmaxf(0.25f * unit, slack)) { sr += sorted[i]; sn += k; }
        }
        if(sn < 4) return 0;
        const float nu = sr / sn;
        const bool still = fabsf(nu - unit) < 0.001f * unit;
        unit = nu;
        if(still) break;
    }
    for(unsigned i = 0; i < m; i++) {
        const float k = floorf(sorted[i] / unit + 0.5f);
        if(k >= 1 && k <= 12 && fabsf(sorted[i] - k * unit) < fmaxf(0.25f * unit, slack)) fit++;
    }
    /* Most runs must be whole symbols; otherwise noise set the runs and the
     * rate is reported as unknown (0) rather than wrong. */
    return fit * 10 >= m * 7 ? unit : 0;
}

/* ---- fingerprints -------------------------------------------------------- */
static int fingerprint(double hz, float dev, float baud, unsigned mod, float dur, bool capped, float t)
{
    int best = -1; double bd = 1e18;
    fp_tail = false;
    /* A tail: a short burst within 300 ms of a known sender's long one, at
     * its carrier or as a broadband click. Some 433.96 MHz remotes
     * give one 181.9 ms after the start of every 122 ms frame, whatever
     * the node does meanwhile. It belongs to that sender and leaves its
     * fingerprint alone (one ID per transmitter). */
    if(dur < 15.0f && !capped) {
        int tail = -1; float tl = 0.3f;
        for(unsigned i = 0; i < CEN.nfp; i++) {
            const cen_fp_t *f = &CEN.fp[i];
            const float dt = t - f->last_t;
            /* under 3 ms the spectrum of a click says little: any mod, any place */
            const bool near = mod == MOD_WIDE || dur < 3.0f || fabs(f->hz - hz) < CEN.fp_hz;
            if(f->last_dur > 30.0f && dt > 0 && dt < tl && near) { tl = dt; tail = (int)i; }
        }
        if(tail >= 0) { fp_tail = true; return tail; }
    }
    if(mod == MOD_WIDE) { hz = CEN.center_hz; dev = 0; }
    for(unsigned i = 0; i < CEN.nfp; i++) {
        cen_fp_t *f = &CEN.fp[i];
        if(f->mod != mod) continue;
        const double d = fabs(f->hz - hz);
        if(mod != MOD_WIDE && d > CEN.fp_hz) continue;
        if(mod == MOD_FSK && fabsf(f->dev - dev) > fmaxf(1500.0f, 0.1f * dev)) continue;
        const bool rates = baud > 0 && f->baud > 0;
        if(rates && fabsf(f->baud - baud) > 0.15f * f->baud) continue;
        /* Length only separates what nothing else does: frames merge into
         * one burst when their gaps are short, so it varies for a remote. */
        if((mod == MOD_WIDE || !rates) && !capped && f->dur > 0 && (dur > f->dur * 2.5f || dur < f->dur * 0.4f)) continue;
        if(d < bd) { bd = d; best = (int)i; }
    }
    if(best >= 0) {
        cen_fp_t *f = &CEN.fp[best];
        f->hz = f->hz * 0.8 + hz * 0.2;   /* follow the crystal's drift */
        if(mod == MOD_FSK) f->dev = f->dev * 0.8f + dev * 0.2f;
        if(baud > 0) f->baud = f->baud > 0 ? f->baud * 0.8f + baud * 0.2f : baud;
        if(!capped) f->dur = f->dur > 0 ? f->dur * 0.8f + dur * 0.2f : dur;
        f->n++; f->last_t = t; f->last_dur = dur;
        return best;
    }
    unsigned slot = CEN.nfp < CEN_FP_MAX ? CEN.nfp++ : 0;
    if(CEN.nfp == CEN_FP_MAX)   /* full: reuse the least recently seen */
        for(unsigned i = 1; i < CEN_FP_MAX; i++) if(CEN.fp[i].last_t < CEN.fp[slot].last_t) slot = i;
    CEN.fp[slot] = (cen_fp_t){.hz = hz, .dev = dev, .baud = baud, .dur = capped ? 0 : dur, .n = 1,
                              .first_t = t, .last_t = t, .last_dur = dur, .mod = (uint8_t)mod};
    if(mod == MOD_WIDE) node_emit("FP %u new %.1f wide %.2f", slot, hz, dur);
    else if(mod == MOD_FSK) node_emit("FP %u new %.1f %.0f %.2f baud=%.0f", slot, hz, dev, dur, baud);
    else if(mod == MOD_CW) node_emit("FP %u new %.1f cw %.2f", slot, hz, dur);
    else node_emit("FP %u new %.1f ook %.2f baud=%.0f", slot, hz, dur, baud);
    return (int)slot;
}

static void sig_note(int id, float pdb, float snr, uint64_t t_us, const sub_signal_t *raw)
{
    if(V.sig_clear) { V.sig_n = 0; V.sig_clear = 0; }
    if(fp_tail || id < 0 || id >= CEN_FP_MAX) return;
    const cen_fp_t *f = &CEN.fp[id];
    const uint8_t gen = (uint8_t)V.sig_gen;
    const uint32_t ms = (uint32_t)(t_us / 1000u);
    int k = -1;
    for(unsigned i = 0; i < V.sig_n && k < 0; i++)
        if(V.sig[i].raw.key == raw->key && V.sig[i].gen == gen && V.sig[i].fp == id) k = (int)i;
    for(unsigned i = 0; i < V.sig_n && k < 0; i++) {
        if(V.sig[i].raw.key != raw->key || V.sig[i].mod != f->mod ||
           fabs((double)V.sig[i].hz - f->hz) >= CEN.fp_hz) continue;
        k = (int)i;
    }
    if(k < 0) {
        if(V.sig_n < SIG_MAX) k = (int)V.sig_n++;
        else {
            for(unsigned i = 0; i < SIG_MAX; i++) {
                if(!raw->key && V.sig[i].raw.key) continue;
                if(k < 0 || (V.sig[k].raw.key && !V.sig[i].raw.key) ||
                   (!!V.sig[i].raw.key == !!V.sig[k].raw.key && V.sig[i].last_ms < V.sig[k].last_ms))
                    k = (int)i;
            }
            if(k < 0) return;
        }
        memset(&V.sig[k], 0, sizeof(V.sig[0]));
        V.sig[k].first_ms = ms;
        V.sig[k].id = ++signal_id;
    }
    V.sig[k].gen = gen;
    V.sig[k].fp = (uint8_t)id;
    V.sig[k].hz = (uint32_t)(f->hz + 0.5);
    V.sig[k].mod = f->mod;
    V.sig[k].dev = (uint16_t)(f->dev > 65000 ? 65000 : f->dev);
    V.sig[k].baud = (uint16_t)(f->baud > 65000 ? 65000 : f->baud);
    V.sig[k].dur_ms = (uint16_t)(f->dur > 65000 ? 65000 : f->dur);
    V.sig[k].db = (int8_t)(pdb < -127 ? -127 : pdb > 0 ? 0 : pdb);
    V.sig[k].snr = (int8_t)(snr < 0 ? 0 : snr > 99 ? 99 : snr);
    if(V.sig[k].n < 65535) V.sig[k].n++;
    const bool announce = !V.sig[k].raw.n || ms - V.sig[k].last_ms >= 1000 ||
                          (raw->key && strcmp(raw->value, V.sig[k].raw.value));
    if(raw->n && CEN.record) {
        CEN.record((unsigned)k, V.sig[k].id, raw, CEN.edges, announce);
        V.sig[k].raw = *raw;
    }
    V.sig[k].last_ms = ms;
    if(V.sig[k].lv_n < SIG_LV) V.sig[k].lv_n++;
    else memmove(V.sig[k].lv, V.sig[k].lv + 1, SIG_LV - 1);
    V.sig[k].lv[V.sig[k].lv_n - 1] = V.sig[k].snr;
    if(V.gps_fix) { V.sig[k].lat = (int32_t)(V.lat * 1e6); V.sig[k].lon = (int32_t)(V.lon * 1e6); }
}

/* ---- one burst --------------------------------------------------------- */
#define FFT_N_MAX 4096u         /* 122 Hz bins at 500 kS/s; 16384 cost 240 ms on the S3 */
#define DEC_MAX 8192u           /* decimated pairs analysed */
#define MIN_OCC_HZ 2500.0f      /* narrowest band decimated to (2-FSK 1.6 kHz apart fits) */

/* atan2 to about 0.0015 rad: the S3 has no fast libm atan2f. */
static inline float fast_atan2(float y, float x)
{
    const float ax = fabsf(x), ay = fabsf(y);
    if(ax == 0 && ay == 0) return 0;
    const float a = ax > ay ? ay / ax : ax / ay, q = a * a;
    float r = ((-0.0464964749f * q + 0.15931422f) * q - 0.327622764f) * q * a + a;
    if(ay > ax) r = 1.57079637f - r;
    if(x < 0) r = 3.14159274f - r;
    return y < 0 ? -r : r;
}

/* Two clusters of the discriminator fq[0..m) (NAN = no signal). Returns
 * true for two tight, well filled clusters c0 < c1. */
static bool two_tones(const float *fq, unsigned m, float *c0, float *c1)
{
    /* The samples used to locate the clusters need not all be used to
     * time the transitions. Bound this fit for a busy band on the S3. */
    const unsigned stride = m > 2048 ? (m + 2047) / 2048 : 1;
    float sum = 0, sum2 = 0;
    unsigned cnt = 0;
    for(unsigned i = 0; i < m; i += stride) if(!isnan(fq[i])) {
        sum += fq[i]; sum2 += fq[i] * fq[i]; cnt++;
    }
    if(cnt < 32) return false;
    const float mean = sum / cnt, sd = sqrtf(fmaxf(sum2 / cnt - mean * mean, 1.0f));
    float a = mean - sd, b = mean + sd;
    unsigned ka = 0, kb = 0;
    for(int it = 0; it < 12; it++) {
        float sa = 0, sb = 0; ka = kb = 0;
        const float mid = 0.5f * (a + b);
        for(unsigned i = 0; i < m; i += stride) {
            if(isnan(fq[i])) continue;
            if(fq[i] < mid) { sa += fq[i]; ka++; } else { sb += fq[i]; kb++; }
        }
        if(!ka || !kb) return false;
        const float na = sa / ka, nb = sb / kb;
        const bool converged = fabsf(na - a) < 1.0f && fabsf(nb - b) < 1.0f;
        a = na; b = nb;
        if(converged) break;
    }
    /* Spread, then means trimmed to 1.5 standard deviations so pairs at
     * transitions do not pull the tones together. */
    float sda = 0, sdb = 0;
    for(int pass = 0; pass < 2; pass++) {
        float va = 0, vb = 0, sa = 0, sb = 0;
        unsigned na = 0, nb = 0;
        const float mid = 0.5f * (a + b);
        for(unsigned i = 0; i < m; i += stride) {
            const float f = fq[i];
            if(isnan(f)) continue;
            if(f < mid) {
                const float d = f - a;
                if(!pass || fabsf(d) <= 1.5f * sda) { va += d*d; sa += d; na++; }
            } else {
                const float d = f - b;
                if(!pass || fabsf(d) <= 1.5f * sdb) { vb += d*d; sb += d; nb++; }
            }
        }
        if(!na || !nb) return false;
        if(!pass) { sda = sqrtf(va / na); sdb = sqrtf(vb / nb); }
        else { a += sa / na; b += sb / nb; }
    }
    *c0 = a; *c1 = b;
    const float sep = b - a;
    return ka > cnt / 10 && kb > cnt / 10 && sep > 200.0f && sep > 1.5f * (sda + sdb);
}

/* Convert absolute sample positions before subtracting them, so rounding
 * does not accumulate across the edges of a frame. */
static bool take_edge(sub_signal_t *raw, bool high, float a, float b, float us)
{
    const int32_t d = (int32_t)lrintf(b * us) - (int32_t)lrintf(a * us);
    if(d <= 0) return true;
    if(raw->n == SUB_EDGES) return false;
    const int32_t value = high ? d : -d;
    if(raw->n && (CEN.edges[raw->n - 1] > 0) == high) CEN.edges[raw->n - 1] += value;
    else CEN.edges[raw->n++] = value;
    return true;
}

static void ook_edges(sub_signal_t *raw, const float *env, unsigned n,
                      float on, float off, float us)
{
    bool high = false, started = false;
    unsigned from = 0;
    for(unsigned i = 0; i < n; i++) {
        if(high ? env[i] >= off : env[i] <= on) continue;
        if(started && !take_edge(raw, high, (float)from, (float)i, us)) return;
        from = i;
        started = true;
        high = !high;
    }
    if(started && !high)
        take_edge(raw, false, (float)from, fminf((float)n, from + 2000.0f/us), us);
}

/* As on the P4, flatten short OOK glitches into the surrounding level.
 * The surviving edges stay alternating and their elapsed time is conserved. */
static void clean_ook(sub_signal_t *raw)
{
    unsigned kept = 0;
    for(unsigned i = 0; i < raw->n; i++) {
        const int32_t d = CEN.edges[i];
        if(abs(d) >= 12) {
            if(kept && (CEN.edges[kept - 1] > 0) == (d > 0)) CEN.edges[kept - 1] += d;
            else if(kept || d > 0) CEN.edges[kept++] = d;
        } else if(kept) {
            CEN.edges[kept - 1] += CEN.edges[kept - 1] > 0 ? abs(d) : -abs(d);
        }
    }
    raw->n = kept;
}

static void fsk_edges(sub_signal_t *raw, const float *fq, unsigned n,
                      float lo, float hi, float us)
{
    /* Silence between packets isn't a third tone. Use the longest active
       segment, allowing short discriminator holes within that segment. */
    unsigned begin = 0, end = 0, start = 0, last = 0;
    bool seen = false;
    for(unsigned i = 0; i < n; i++) {
        if(isnan(fq[i])) continue;
        if(!seen || i - last > 3) start = i;
        last = i;
        seen = true;
        if(i + 1 - start > end - begin) { begin = start; end = i + 1; }
    }
    if(begin == end) return;
    const float mid = 0.5f * (lo + hi), hy = 0.1f * (hi - lo);
    bool high = fq[begin] >= mid;
    float from = (float)begin;
    for(unsigned i = begin + 1; i < end; i++) {
        if(isnan(fq[i]) || (high ? fq[i] >= mid - hy : fq[i] <= mid + hy)) continue;
        float x = (float)i;
        if(!isnan(fq[i - 1]) && (fq[i - 1] >= mid) != (fq[i] >= mid))
            x = (float)(i - 1) + (mid - fq[i - 1]) / (fq[i] - fq[i - 1]);
        if(!take_edge(raw, high, from, x, us)) return;
        from = x;
        high = !high;
    }
    take_edge(raw, high, from, (float)end, us);
}

static void analyse(bool capped)
{
    const unsigned n0 = S.n;
    const float fs = (float)CEN.rate;
    if(n0 < 256) return;
    const unsigned skip = n0 / 10, use = n0 - 2 * skip;
    const int16_t *u = CEN.biq + 2 * skip;
    sub_signal_t raw = {0};
    float *re = CEN.re, *im = CEN.im, *fq = CEN.fq;
    int64_t si = 0, sq = 0;
    for(unsigned i = 0; i < use; i++) { si += u[2 * i]; sq += u[2 * i + 1]; }
    const float mi = (float)si / (float)use, mq = (float)sq / (float)use;

    /* 1. Spectrum of the middle (Hann by a rotating phasor, powers linear). */
    unsigned N = 256;
    while(N * 2 <= use && N * 2 <= FFT_N_MAX) N *= 2;
    const int16_t *s = u + 2 * ((use - N) / 2);
    double pw = 0;
    {
        const float ang = 2.0f * (float)M_PI / (float)(N - 1), rc = cosf(ang), rs = sinf(ang);
        float wr = 1, wi = 0;
        for(unsigned i = 0; i < N; i++) {
            const float w = 0.5f - 0.5f * wr;
            const float I = (float)s[2 * i] - mi, Q = (float)s[2 * i + 1] - mq;
            pw += (double)I * I + (double)Q * Q;
            re[i] = I * w; im[i] = Q * w;
            const float t = wr * rc - wi * rs; wi = wr * rs + wi * rc; wr = t;
        }
    }
    dsp_fft(re, im, N);
    float mx = 0; unsigned k1 = 3;
    for(unsigned i = 0; i < N; i++) {
        const float p = (i < 3 || i > N - 3) ? 0 : re[i] * re[i] + im[i] * im[i];
        re[i] = p;
        if(p > mx) { mx = p; k1 = i; }
    }
    const float bin = fs / (float)N;
    float d1 = 0;
    {
        const float a = 10.0f * log10f(re[(k1 + N - 1) % N] + 1e-9f), b = 10.0f * log10f(mx + 1e-9f),
                    c = 10.0f * log10f(re[(k1 + 1) % N] + 1e-9f), den = a - 2 * b + c;
        if(den < 0) d1 = 0.5f * (a - c) / den;
    }
    float m2 = 0; unsigned k2 = 0, wide = 0;
    for(unsigned i = 0; i < N; i++) {
        const int dk = (int)i - (int)k1, dd = abs(dk) < (int)N / 2 ? abs(dk) : (int)N - abs(dk);
        if(dd >= 8 && re[i] > m2) { m2 = re[i]; k2 = i; }
        if(re[i] > 0.1f * mx) wide++;
    }
    float f1 = ((float)k1 + d1) * bin; if(f1 >= fs / 2) f1 -= fs;
    float f2 = (float)k2 * bin; if(f2 >= fs / 2) f2 -= fs;
    const double pdb = 10.0 * log10(pw / N / (32767.0 * 32767.0) + 1e-20);
    const float p2db = 10.0f * log10f((m2 + 1e-9f) / (mx + 1e-9f));

    /* 2. Occupied band: 3-bin averages 6 dB over the expected noise per bin
     * (floor x sum of Hann squared) and within 15 dB of the peak. */
    float lo = f1, hi = f1;
    {
        const float nb = (float)(CEN.floor_e * N * 0.375), lim = fmaxf(4.0f * nb, mx / 31.6f);
        for(unsigned i = 1; i + 1 < N; i++) {
            if((re[i - 1] + re[i] + re[i + 1]) / 3.0f <= lim) continue;
            float f = (float)i * bin; if(f >= fs / 2) f -= fs;
            if(f < lo) lo = f;
            if(f > hi) hi = f;
        }
    }
    const float fc = 0.5f * (lo + hi), occ = fmaxf(hi - lo + 2 * bin, MIN_OCC_HZ);

    /* 3. Mix fc to 0 Hz and boxcar-decimate to about 4x the occupied width:
     * up to 18 dB less noise for a narrow sender before the discriminator,
     * and still several pairs per symbol for the run lengths. */
    unsigned D = (unsigned)(fs / (4.0f * occ));
    D = D < 1 ? 1 : D > 64 ? 64 : D;
    const float fsd = fs / (float)D;
    /* The envelope for OOK timing runs 3x faster: an OOK sender keeps most
     * of its power in the carrier line, so the occupied band reads about
     * 1 kHz even when it is keyed at 4.9 kBd (a 433.9617 MHz
     * sender), which left 2 pairs a symbol at fsd. Its powers sit in the
     * upper half of fq, which the discriminator (M <= DEC_MAX) never uses. */
    const unsigned D2 = D / 3 ? D / 3 : 1;
    const float fsd2 = fs / (float)D2;
    float *const env = fq + DEC_MAX;
    unsigned M = 0, E = 0;
    {
        const float st = -2.0f * (float)M_PI * fc / fs, rc = cosf(st), rs = sinf(st);
        float pr = 1, pi = 0, ar = 0, ai = 0, br = 0, bi = 0;
        unsigned k = 0, ke = 0;
        const int16_t *input = CEN.edges ? CEN.biq : u;
        const unsigned quiet = S.quiet * CEN_BLK, tail = CEN.rate / 500u + CEN_BLK;
        const unsigned count = CEN.edges ? n0 + (quiet < tail ? quiet : tail) : use;
        for(unsigned i = 0; i < count && i < CEN_CAP && (M < DEC_MAX || E < DEC_MAX); i++) {
            const float I = (float)input[2 * i] - mi, Q = (float)input[2 * i + 1] - mq;
            const float xr = I * pr - Q * pi, xi = I * pi + Q * pr;
            ar += xr; ai += xi; br += xr; bi += xi;
            const float t = pr * rc - pi * rs; pi = pr * rs + pi * rc; pr = t;
            if((i & 1023) == 1023) { const float g = 1.0f / sqrtf(pr * pr + pi * pi); pr *= g; pi *= g; }
            if(++k == D) { if(M < DEC_MAX) { re[M] = ar; im[M] = ai; M++; } ar = ai = 0; k = 0; }
            if(++ke == D2) { if(E < DEC_MAX) env[E++] = br * br + bi * bi; br = bi = 0; ke = 0; }
        }
    }
    /* Envelope gates: on above a quarter of the mean power, off under an
     * eighth. A constant envelope (FSK, CW) almost never goes off. */
    double pm = 0;
    for(unsigned i = 0; i < M; i++) pm += (double)re[i] * re[i] + (double)im[i] * im[i];
    pm /= M ? M : 1;
    const float on_p = (float)(0.25 * pm);

    /* 4. Discriminator at the low rate, then the two tone clusters. */
    {
        bool pon = false;
        for(unsigned i = 0; i < M; i++) {
            const float p = re[i] * re[i] + im[i] * im[i];
            const bool on = p > on_p;
            fq[i] = NAN;
            if(i && on && pon) {
                const float pr = re[i] * re[i - 1] + im[i] * im[i - 1], pq = im[i] * re[i - 1] - re[i] * im[i - 1];
                fq[i] = fc + fast_atan2(pq, pr) * fsd / (2.0f * (float)M_PI);
            }
            pon = on;
        }
    }
    float c0 = 0, c1 = 0, fsk_unit = 0;
    const bool fsk = two_tones(fq, M, &c0, &c1);
    if(fsk) {
        /* Tone changes (hysteresis 10% of the spacing either side of the
         * middle), each timed where the discriminator crosses the middle,
         * interpolated: a fast narrow sender has only 2..3 decimated pairs
         * per symbol, so whole-pair runs could not tell 1 symbol from 2. */
        nruns = 0;
        const float mid = 0.5f * (c0 + c1), hy = 0.1f * (c1 - c0);
        int cur = -1; float last_x = -1;
        for(unsigned i = 0; i < M; i++) {
            if(isnan(fq[i])) { cur = -1; last_x = -1; continue; }
            if(cur < 0) { cur = fq[i] < mid ? 0 : 1; continue; }
            if(!((cur == 0 && fq[i] > mid + hy) || (cur == 1 && fq[i] < mid - hy))) continue;
            unsigned j = i - 1;
            while(j > 0 && !isnan(fq[j]) && (cur == 0 ? fq[j] > mid : fq[j] < mid)) j--;
            float x = (float)(j + 1);
            if(!isnan(fq[j]) && fq[j + 1] != fq[j]) x = (float)j + (mid - fq[j]) / (fq[j + 1] - fq[j]);
            if(last_x >= 0) run_add(x - last_x);
            last_x = x; cur ^= 1;
        }
        fsk_unit = run_unit(1.0f, 0.4f);
    }
    /* 5. OOK: on/off runs of the decimated envelope. The gate sits midway
     * in amplitude between the on and off levels (a power gate below the
     * middle stretches every pulse and shrinks every gap). */
    float ook_unit = 0, g_on = 0, g_off = 0;
    bool keyed = true;
    if(!fsk) {
        /* 3-tap smoothing: a symbol spans 4+ samples here, noise flicker
         * of one sample does not. */
        if(E >= 3) {
            float a = env[0], b = env[1];
            for(unsigned i = 1; i + 1 < E; i++) { const float c = env[i + 1]; env[i] = (a + b + c) * (1.0f / 3.0f); a = b; b = c; }
        }
        double em = 0;
        for(unsigned i = 0; i < E; i++) em += env[i];
        em /= E ? E : 1;
        double son = 0, soff = 0; unsigned non = 0, noff = 0, offs = 0, offs_mid = 0;
        for(unsigned i = 0; i < E; i++) {
            const double p = env[i];
            if(p > em) { son += p; non++; } else if(p < 0.25 * em) { soff += p; noff++; }
        }
        const float lon = non ? (float)(son / non) : (float)em, loff = noff ? (float)(soff / noff) : 0;
        const float amid = 0.5f * (sqrtf(lon) + sqrtf(loff));
        g_on = 1.2f * amid * amid; g_off = 0.8f * amid * amid;
        nruns = 0;
        int cur = -1; unsigned run = 0; bool first = true;
        for(unsigned i = 0; i < E; i++) {
            const float p = env[i];
            if(p < 0.125f * lon) { offs++; if(i >= E / 10 && i < E - E / 10) offs_mid++; }
            int a = cur;
            if(cur != 1 && p > g_on) a = 1;
            else if(cur != 0 && p < g_off) a = 0;
            if(a < 0) continue;
            if(a == cur) run++;
            else {
                if(cur >= 0 && !first) run_add((float)run);
                if(cur >= 0) first = false;
                cur = a; run = 1;
            }
        }
        /* Keyed only if it goes off inside the burst: the edges hold the
         * rise and the detector's 5 ms hang, so the middle 80% decides. */
        keyed = offs_mid * 50 > E - 2 * (E / 10);
        if(keyed && offs * 50 > E) ook_unit = run_unit(3.0f, 1.01f);
        /* A real on/off symbol spans several envelope samples; a 1..2
         * sample "unit" is noise chatter on the gate (275000 Bd off a spur
         * when the envelope ran undecimated). */
        if(ook_unit < 3.0f) ook_unit = 0;
    }

    unsigned mod; float off, dev = 0, baud = 0;
    if(fsk) { mod = MOD_FSK; off = 0.5f * (c0 + c1); dev = 0.5f * (c1 - c0); baud = fsk_unit > 0 ? fsd / fsk_unit : 0; }
    else if((float)wide * bin >= 0.4f * CEN.bw_hz) { mod = MOD_WIDE; off = 0; }
    else if(!keyed) { mod = MOD_CW; off = f1; }
    else {
        mod = MOD_OOK;
        off = f1;
        baud = ook_unit > 0 ? fsd2 / ook_unit : 0;
        if(CEN.edges && baud > 83000.0f) baud = 0;
    }

    const float t = (float)(S.t_us - CEN.t0_us) / 1e6f, dur = (float)n0 * 1000.0f / fs;
    const int id = fingerprint((double)CEN.center_hz + off, dev, baud, mod, dur, capped, t);
    CEN.analysed++;
    const unsigned h = V.xt_head % XT_KEEP;
    V.xt[h].t = t; V.xt[h].off = off; V.xt[h].dur = dur; V.xt[h].db = (float)pdb;
    const float floor_db = (float)(10.0 * log10(CEN.floor_e / (32767.0 * 32767.0) + 1e-20));
    const float over_floor = (float)pdb - floor_db;
    V.xt[h].over_floor = over_floor;
    V.xt_head++;
    V.xt_ids = CEN.nfp;
    if(CEN.edges && !fp_tail && (mod == MOD_OOK || mod == MOD_FSK)) {
        if(mod == MOD_FSK) fsk_edges(&raw, fq, M, c0, c1, 1e6f / fsd);
        else {
            ook_edges(&raw, env, E, g_on, g_off, 1e6f / fsd2);
            clean_ook(&raw);
        }
        if(raw.n >= 6) {
            raw.hz = (uint32_t)((double)CEN.center_hz + off + 0.5);
            raw.dev = (uint32_t)lrintf(dev);
            raw.baud = (uint32_t)lrintf(baud);
            raw.min_us = (uint32_t)abs(CEN.edges[0]);
            for(unsigned i = 1; i < raw.n; i++) {
                const uint32_t us = (uint32_t)abs(CEN.edges[i]);
                if(us < raw.min_us) raw.min_us = us;
            }
            if(CEN.describe) CEN.describe(CEN.edges, &raw);
        } else raw.n = 0;
    }
    sig_note(id, (float)pdb, over_floor, S.t_us, &raw);
    /* At most 10 bursts a second go out: a busy band must not swamp BLE. */
    const unsigned sec = (unsigned)t;
    if(sec != S.xt_sec) { S.xt_sec = sec; S.xt_in_sec = 0; }
    if(++S.xt_in_sec > 10) { CEN.xt_dropped++; return; }
    node_emit("XT %.4f %.1f %+.1f %+.1f %.1f %.0f %.2f %u %.1f %u fp=%d mod=%s dev=%.0f baud=%.0f",
              t, (double)CEN.center_hz + off, off, f2, p2db, (float)wide * bin, dur,
              (unsigned)((float)S.b_rise * CEN_BLK * 1e6f / fs), pdb, N, id, cen_mod_name(mod), dev, baud);
    /* Envelope: block energies in CEN_ENV slices (the maximum of each), dB
     * over the floor. */
    if(S.env_n) {
        char hex[2 * CEN_ENV + 1];
        for(unsigned k = 0; k < CEN_ENV; k++) {
            unsigned a = k * S.env_n / CEN_ENV, b = (k + 1) * S.env_n / CEN_ENV;
            if(b <= a) b = a + 1;
            float e = 0;
            for(unsigned i = a; i < b && i < S.env_n; i++) if(S.env[i] > e) e = S.env[i];
            int d = (int)lrintf(10.0f * log10f(e / (float)CEN.floor_e + 1e-12f));
            d = d < 0 ? 0 : d > 255 ? 255 : d;
            snprintf(hex + 2 * k, 3, "%02x", d);
        }
        node_emit("XE %d %s", id, hex);
    }
}

static inline void push(int16_t i, int16_t q)
{
    if(S.n < CEN_CAP) { CEN.biq[2 * S.n] = i; CEN.biq[2 * S.n + 1] = q; S.n++; }
}
static inline void env_add(float e) { if(S.env_n < ENV_MAX) S.env[S.env_n++] = e; }

static void end_burst(bool capped)
{
    const unsigned trim = capped ? 0 : S.quiet;
    S.n = S.n > trim * CEN_BLK ? S.n - trim * CEN_BLK : 0;
    S.env_n = S.env_n > trim ? S.env_n - trim : 0;
    S.in = false;
    S.pre_n = 0;   /* the block before this burst is stale now */
    const uint64_t t0 = CEN.now_us ? CEN.now_us() : 0;
    analyse(capped);
    if(CEN.now_us) { const unsigned us = (unsigned)(CEN.now_us() - t0); if(us > CEN.an_max_us) CEN.an_max_us = us; }
}

static void block_done(const int16_t *blk)
{
    const double e = (double)S.blk_e / CEN_BLK;
    if(CEN.floor_e <= 0) CEN.floor_e = e;
    if(e > CEN.max_e) CEN.max_e = e;
    if(!S.in) {
        /* Two hot blocks in a row start a burst: at a 5 dB threshold a lone
         * block of noise (or a click) gets over now and then; two in a row
         * practically never. */
        const bool hot = e > CEN.floor_e * CEN.thr;
        if(hot && !S.cand) { S.cand = true; memcpy(S.cblk, blk, sizeof(S.cblk)); S.cand_e = (float)e; return; }
        if(hot) {
            S.cand = false;
            S.in = true; S.quiet = 0; S.rise_blk = 0; S.peak_e = fmaxf(S.cand_e, (float)e);
            S.n = 0; S.b_rise = 0; S.env_n = 0;
            S.t_us = CEN.t0_us + (uint64_t)((double)(S.pairs_seen - 2 * CEN_BLK - S.pre_n) * 1e6 / CEN.rate);
            for(unsigned k = 0; k < S.pre_n; k++) push(S.pre[2 * k], S.pre[2 * k + 1]);
            if(S.pre_n) env_add(S.pre_e);
            for(unsigned k = 0; k < CEN_BLK; k++) push(S.cblk[2 * k], S.cblk[2 * k + 1]);
            env_add(S.cand_e);
            for(unsigned k = 0; k < CEN_BLK; k++) push(blk[2 * k], blk[2 * k + 1]);
            env_add((float)e);
            CEN.bursts++; V.xt_bursts = CEN.bursts;
        } else {
            S.cand = false;   /* a lone hot block is neither a burst nor floor */
            CEN.floor_e = CEN.floor_e * 0.995 + e * 0.005;
            memcpy(S.pre, blk, sizeof(S.pre)); S.pre_n = CEN_BLK; S.pre_e = (float)e;
        }
        return;
    }
    env_add((float)e);
    if(e > S.peak_e) { S.peak_e = (float)e; S.b_rise = S.rise_blk; }
    S.rise_blk++;
    if(e < CEN.floor_e * CEN.thr * 0.5) S.quiet++; else S.quiet = 0;
    if(S.quiet >= S.hang) end_burst(false);
    else if(S.n >= CEN_CAP) end_burst(true);
}

void cen_feed(const uint8_t *p, size_t n)
{
    const unsigned pb = CEN.pair_bytes, pairs = (unsigned)(n / pb);
    for(unsigned k = 0; k < pairs; k++, p += pb) {
        int16_t i, q;
        if(pb == 4) { i = (int16_t)(p[0] | (p[1] << 8)); q = (int16_t)(p[2] | (p[3] << 8)); }
        else { i = (int16_t)((int8_t)p[0] * 256); q = (int16_t)((int8_t)p[1] * 256); }
        blkbuf[2 * S.blk_n] = i; blkbuf[2 * S.blk_n + 1] = q;
        /* DC removed from the energy only; the estimate holds still in a
         * burst so a carrier that lands on 0 Hz is not taken for offset. */
        if(!S.in) { S.dci += ((int32_t)i * 256 - S.dci) / 1024; S.dcq += ((int32_t)q * 256 - S.dcq) / 1024; }
        const int32_t ai = i - S.dci / 256, aq = q - S.dcq / 256;
        S.blk_e += (uint64_t)((int64_t)ai * ai + (int64_t)aq * aq);
        if(S.in) push(i, q);
        S.pairs_seen++;
        if(++S.blk_n == CEN_BLK) { block_done(blkbuf); S.blk_n = 0; S.blk_e = 0; }
    }
}

void cen_flush(void) { if(S.in) end_burst(false); }
