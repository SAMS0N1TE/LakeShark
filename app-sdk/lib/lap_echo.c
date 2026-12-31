/* SPDX-License-Identifier: GPL-3.0-or-later */
/* See lap_echo.h. The receiver, in the order the samples take:
 *
 *   SEEK   the primary sync signal, every half frame added up      -> where a slot starts
 *   CHECK  the cyclic prefix, then the pilots of the asked cell    -> frequency error, which half frame
 *   TRACK  two symbols a slot carry reference tones: mix, 128 point transform, 16 tones of each of two
 *          antennas, take the known signs off
 *          - the mixer's phase follows the tower with a loop of about 1 Hz. Dividing symbol by symbol
 *            by the direct signal is simpler, but it throws half of every echo away, and with it the
 *            sign of the shift: measured on real towers, 9 dB worse
 *          - what repeats every 10 ms frame is taken off per place in the frame: that is the still
 *            world, and also the neighbour cells, whose pilots draw lines at +-100 Hz otherwise
 *          - a symbol counts as much as it is clean: the neighbours' traffic comes in bursts
 *   LINE   the last quarter second, still part and drift out, a transform: power per shift
 *   WORK   a car on a straight road at steady speed draws one family of curves; the best one is its speed */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2")          /* apps are built for size; this runs a million times a minute */
#endif
#include "lap_echo.h"
#include <math.h>
#include <stdbool.h>
#include <string.h>
#ifdef LAP_ECHO_TALK
#include <stdio.h>
#endif

#define FS 1920000.0
#define PI2 6.283185307179586f
#define NT 16                       /* tones an antenna a symbol: the middle 8 resource blocks */
#define HALF 9600                   /* samples in 5 ms */
#define SEG 20                      /* symbols a step of the phase loop: 5 ms */
#define COMB 10                     /* frames the comb averages */
#define TAU 0.15e-6f                /* the echo's extra path it looks at, s: 150 ft; +-250 ft lose 1.5 dB at most */
#define COPY LAP_ECHO_COPY      /* how alike a symbol's beginning and end must be */
#define SWIN 128
#define SRING 256
#define RING 256
#define WIN 125                     /* 500 values a second, a quarter second */
#define HOP 25
#ifndef NEAR
#define NEAR 2.0f                   /* s: other movers this close to the pass spoil its speed */
#endif
#define FITN 60                     /* lines a speed search looks at, every second one of 6 s */
#define WARM 200                    /* phase steps after a lock before lines count: 1 s */
#define MPH 0.44704f
#ifdef LAP_ECHO_TEST
float lap_echo_tune[4] = { 38, 0.25f, 4.094f, 0 };
#define ALPHA lap_echo_tune[1]
#else
#define ALPHA 0.25f
#endif

typedef struct { float r, i; } cx;
typedef struct { cx z[2]; float w; uint8_t n; } avg_t;
typedef struct { float hi, lo, top; int16_t top_bin; } sum_t;
typedef struct { float v, c, d, t, q; } curve_t;

struct lap_echo {
    int pci, state, tries;
    float lam;
    cx w512[512], w256[256];
    /* the known signs and where the tones are */
    int8_t pil[20][2][NT][2];
    int8_t tone[2][2][NT];          /* antenna, symbol, tone: subcarrier -48..48 */
    uint8_t bin[2][2][NT];
    /* input */
    uint64_t zero, next; int have_zero;
    cx buf[512]; int fill; int64_t buf_at;
    /* seek */
    float acc[HALF]; uint8_t seen[HALF]; cx pss[512]; int seek_blocks, seek_off; uint32_t dice; int peak[3], peaks, peak_at;
    /* mixer: phase in turns at sample mix_at, step in turns a sample */
    double mix, mix_step, cfo; int64_t mix_at;
    /* symbols */
    int64_t t0, sym; int half;      /* sample of slot 0; symbols since */
    cx chk[2], chk2[2], cp, prev[2][2][2][NT]; float chkp, cpp; int chk_n, chk_cp, turn; float turn_good; int turn_best;
    /* track */
    float slope, slope_to, slope_rate, slope_s; cx rot[2][2][NT], steer[2][2][NT];
    cx seg[2][2], ref[2][2], blk; float blkp, q; int seg_n, segs, blks, bad;
    double t0_rate;                 /* samples of drift taken by moving t0 */
    int64_t lock_sym; double late0; int late_n;
    /* SEEK ends before TRACK starts. Reuse the comb storage for its FFT. */
    union { cx comb[40][2][NT]; cx seek_fft[512]; };
    uint8_t comb_n[40];
    float direct[2], noise;
    /* 500 values a second */
    avg_t ring[RING]; int64_t ring_n; float sw; cx sz[2]; int sn;
    float hann[WIN], shann[SWIN];
    avg_t slow[SRING]; int64_t slow_n;
    lap_echo_line_t slow_l[LAP_ECHO_KEEP]; uint32_t slow_lines; float slow_often[LAP_ECHO_BINS], slow_floor, slow_top; int slow_bin, slow_run;
    /* lines */
    lap_echo_line_t line[LAP_ECHO_KEEP]; sum_t sum[LAP_ECHO_KEEP]; uint32_t lines;
    float often[LAP_ECHO_BINS], floor_db; int floor_n;
    uint64_t came; float lost; uint32_t got_1s, all_1s;
    /* speed search */
    uint8_t fit_db[FITN][LAP_ECHO_BINS]; float fit_t[FITN], lut[256]; double fit_mid; float fit_hi, fit_lo;
    int fit_on, fit_stage; uint32_t fit_i, fit_total, fit_next; curve_t best, base; float fit_law; int fit_round;
    lap_echo_pass_t pass[LAP_ECHO_PASSES]; uint32_t passes;
};

static inline cx add(cx a, cx b) { return (cx){ a.r + b.r, a.i + b.i }; }
static inline cx sub(cx a, cx b) { return (cx){ a.r - b.r, a.i - b.i }; }
static inline cx mul(cx a, cx b) { return (cx){ a.r * b.r - a.i * b.i, a.r * b.i + a.i * b.r }; }
static inline cx mulc(cx a, cx b) { return (cx){ a.r * b.r + a.i * b.i, a.i * b.r - a.r * b.i }; }     /* a conj(b) */
/* What is left of a count of turns without the whole ones. */
static double part(double x) { x -= (double)(int64_t)x; return x < 0 ? x + 1 : x; }
static inline float pw(cx a) { return a.r * a.r + a.i * a.i; }
static inline float ang(cx a) { return a.r == 0 && a.i == 0 ? 0 : atan2f(a.i, a.r); }
static inline cx unit(float a) { return (cx){ cosf(a), sinf(a) }; }

/* ---- the transform: radix 4 in place, bins left in the order of fft_at() (as the board's own LTE code) ---- */
static void fft_table(cx *w, int n)
{
    for (int len = n; len >= 4; len /= 4)
        for (int k = 0; k < len / 4; k++)
            for (int m = 1; m < 4; m++) *w++ = unit(-PI2 * (float)(m * k) / (float)len);
}
static void fft(cx *x, int n, const cx *w)
{
    int len = n;
    for (; len >= 4; len /= 4) {
        const int q = len / 4;
        for (cx *a = x, *end = x + n; a < end; a += 3 * q) {
            const cx *t = w;
            for (const cx *stop = a + q; a < stop; a++, t += 3) {
                const cx s0 = add(a[0], a[2 * q]), d0 = sub(a[0], a[2 * q]), s1 = add(a[q], a[3 * q]), d1 = sub(a[q], a[3 * q]);
                a[0] = add(s0, s1);
                a[q] = mul((cx){ d0.r + d1.i, d0.i - d1.r }, t[0]);
                a[2 * q] = mul(sub(s0, s1), t[1]);
                a[3 * q] = mul((cx){ d0.r - d1.i, d0.i + d1.r }, t[2]);
            }
        }
        w += 3 * q;
    }
    if (len == 2) for (cx *a = x, *end = x + n; a < end; a += 2) { const cx s = add(a[0], a[1]); a[1] = sub(a[0], a[1]); a[0] = s; }
}
static int fft_at(int n, int k)
{
    int at = 0;
    for (; n >= 4; n /= 4, k /= 4) at += (k & 3) * (n / 4);
    return at + (n == 2 ? k & 1 : 0);
}
/* Back again from that order: n * the samples. */
static void ifft(cx *x, int n, const cx *w)
{
    int len = 4, skip = 0;
    for (int k = n; k >= 4; k /= 4) skip += 3 * (k / 4);
    w += skip;
    for (int k = n; k > 1; k /= 4) if (k == 2) {
        len = 8;
        for (cx *a = x, *end = x + n; a < end; a += 2) { const cx s = add(a[0], a[1]); a[1] = sub(a[0], a[1]); a[0] = s; }
    }
    for (; len <= n; len *= 4) {
        const int q = len / 4;
        w -= 3 * q;
        for (cx *a = x, *end = x + n; a < end; a += 3 * q) {
            const cx *t = w;
            for (const cx *stop = a + q; a < stop; a++, t += 3) {
                const cx b = mulc(a[q], t[0]), c = mulc(a[2 * q], t[1]), d = mulc(a[3 * q], t[2]);
                const cx s0 = add(a[0], c), d0 = sub(a[0], c), s1 = add(b, d), d1 = sub(b, d);
                a[0] = add(s0, s1);
                a[q] = (cx){ d0.r - d1.i, d0.i + d1.r };
                a[2 * q] = sub(s0, s1);
                a[3 * q] = (cx){ d0.r + d1.i, d0.i - d1.r };
            }
        }
    }
}

/* ---- setting up ---- */

/* 36.211 7.2 and 6.10.1: the signs of the reference tones of one symbol. */
static void pilot(int pci, int slot, int l, int8_t out[NT][2])
{
    const uint32_t init = 1024u * (uint32_t)(7 * (slot + 1) + l + 1) * (uint32_t)(2 * pci + 1) + 2u * (uint32_t)pci + 1u;
    uint32_t a = 1, b = init;
    const int from = 2 * (110 - NT / 2);
    for (int n = 0; n < 1600 + from + 2 * NT; n++) {
        const int bit = (int)((a ^ b) & 1), at = n - 1600 - from;
        if (at >= 0) out[at / 2][at & 1] = bit ? -1 : 1;
        a = a >> 1 | ((a >> 3 ^ a) & 1) << 30;
        b = b >> 1 | ((b >> 3 ^ b >> 2 ^ b >> 1 ^ b) & 1) << 30;
    }
}
static void seek(lap_echo_t *e, int off)
{
    static const int ROOT[3] = { 25, 29, 34 };
    const int u = ROOT[e->pci % 3];
    e->state = LAP_ECHO_SEEKING; e->seek_off = off; e->seek_blocks = 0; e->fill = 0; e->peaks = e->peak_at = 0;
    memset(e->acc, 0, sizeof(e->acc)); memset(e->seen, 0, sizeof(e->seen));
    /* The 128 samples of the sync symbol, off * 3750 Hz up, as a 512 point spectrum. */
    memset(e->pss, 0, sizeof(e->pss));
    for (int n = 0; n < 62; n++) {
        const int m = n < 31 ? n : n + 1, k = n < 31 ? n - 31 : n - 30;
        const cx d = unit(-PI2 / 2 * (float)(u * m * (m + 1) % 126) / 63.0f);
        for (int s = 0; s < 128; s++) e->pss[s] = add(e->pss[s], mul(d, unit(PI2 * (float)((k * s) & 127) / 128.0f)));
    }
    for (int s = 0; s < 128; s++) e->pss[s] = mul(e->pss[s], unit(PI2 * (float)(off * s) / 512.0f));
    fft(e->pss, 512, e->w512);
}
size_t lap_echo_bytes(void) { return sizeof(lap_echo_t); }
int lap_echo_start(lap_echo_t *e, int pci, double hz)
{
    if (!e || pci < 0 || pci > 503 || hz < 1e8 || hz > 6e9) return -1;
    memset(e, 0, sizeof(*e));
    e->pci = pci; e->lam = (float)(299792458.0 / hz); e->floor_db = 0; e->fit_next = 119;
    fft_table(e->w512, 512); fft_table(e->w256, 256);
    for (int s = 0; s < 20; s++) for (int k = 0; k < 2; k++) pilot(pci, s, k ? 4 : 0, e->pil[s][k]);
    for (int p = 0; p < 2; p++) for (int k = 0; k < 2; k++) for (int t = 0; t < NT; t++) {
        const int q = 6 * t + ((p ^ k ? 3 : 0) + pci % 6) % 6 - 3 * NT, at = q >= 0 ? q + 1 : q;
        e->tone[p][k][t] = (int8_t)at;
        e->bin[p][k][t] = (uint8_t)fft_at(128, at & 127);
        e->steer[p][k][t] = unit(PI2 * 15000.0f * TAU * (float)at);
    }
    for (int i = 0; i < SWIN; i++) e->shann[i] = 0.5f - 0.5f * cosf(PI2 * (float)i / (SWIN - 1));
    for (int i = 0; i < WIN; i++) e->hann[i] = 0.5f - 0.5f * cosf(PI2 * (float)i / (WIN - 1));
    /* What a bin adds to a curve: the logarithm of its power, no more than 60 times the floor. */
    for (int i = 0; i < 256; i++) { const float l = (float)i / 4 * 0.2302585f; e->lut[i] = l > 4.094f ? 4.094f : l; }
    seek(e, 0);
    return 0;
}

/* ---- seek ---- */

static int64_t useful(const lap_echo_t *e, int64_t sym) { return e->t0 + 960 * (sym >> 1) + (sym & 1 ? 558 : 10); }

/* Mixer and converter share a crystal: the frequency error says how fast the grid slips; slope per 40 ms. */
static float clock_rate(const lap_echo_t *e) { return (float)(e->cfo * e->lam / 299792458.0 * FS * 0.04) * PI2 / 128; }
static void to_track(lap_echo_t *e)
{
    e->state = LAP_ECHO_SETTLING;
    e->seg_n = e->segs = e->blks = e->bad = 0; e->q = 1; e->blkp = 0; e->blk = (cx){ 0, 0 };
    memset(e->seg, 0, sizeof(e->seg)); memset(e->ref, 0, sizeof(e->ref));
    memset(e->comb, 0, sizeof(e->comb));
    memset(e->comb_n, 0, sizeof(e->comb_n)); memset(e->direct, 0, sizeof(e->direct)); e->noise = 0;
    e->ring_n = e->sym >> 3; memset(e->ring, 0, sizeof(e->ring));
    e->slow_n = e->ring_n / 5; memset(e->slow, 0, sizeof(e->slow));
    e->sw = 0; e->sn = 0; e->sz[0] = e->sz[1] = (cx){ 0, 0 };
    e->slope_rate = clock_rate(e); e->floor_n = 0; e->t0_rate = 0; e->late_n = 0;
}
/* One of the places the sync signal came from: listen there for the cell. */
static void check(lap_echo_t *e, int64_t now)
{
    const int64_t pos = e->peak[e->peak_at] - 832;      /* symbol 6 of slot 0 or 10: 832 samples in */
    int64_t t = pos + (now - pos + 960 + HALF) / HALF * HALF;
    e->t0 = t; e->sym = 0; e->half = 0; e->state = LAP_ECHO_CHECKING; e->fill = 0;
    e->chk_cp = 40; e->chk_n = 80; e->cp = (cx){ 0, 0 }; e->chkp = e->cpp = 0;
    memset(e->chk, 0, sizeof(e->chk)); memset(e->chk2, 0, sizeof(e->chk2));
    static const int8_t TURN[] = { 0, 1, -1, 2, -2 };
    e->cfo = e->seek_off * 3750.0 + TURN[e->turn < 5 ? e->turn : e->turn_best] * 15000.0; e->mix = 0; e->mix_at = now; e->mix_step = e->cfo / FS;
}
static int next_off(int off)
{
    static const int8_t OFFS[] = { 0, 3, -3, 6, -6, 9, -9 };        /* steps of 3750 Hz: a cheap dongle is 20 kHz off */
    int i = 0;
    while (i < 6 && OFFS[i] != off) i++;
    return OFFS[(i + 1) % 7];
}
static void seek_done(lap_echo_t *e, int64_t now)
{
    /* Blocks skipped and samples lost leave some places heard more often than others: go by the average. */
    float sum = 0, sq = 0;
    int deaf = 0;
    for (int i = 0; i < HALF; i++) deaf += e->seen[i] < 3;
    if (deaf > HALF / 100 && e->seek_blocks < 2000) return;     /* not listened everywhere yet */
    for (int i = 0; i < HALF; i++) { const float a = e->seen[i] ? e->acc[i] / e->seen[i] : 0; sum += a; sq += a * a; }
    const float mean = sum / HALF, sd = sqrtf(sq / HALF - mean * mean);
    e->peaks = 0;
    for (int k = 0; k < 3; k++) {
        int at = 0;
        float top = 0;
        for (int i = 0; i < HALF; i++) if (e->seen[i] > 1 && e->acc[i] > top * e->seen[i]) { top = e->acc[i] / e->seen[i]; at = i; }
        if (top < mean + 7 * sd) break;
        e->peak[e->peaks++] = at;
        for (int i = -12; i <= 12; i++) e->seen[(at + i + HALF) % HALF] = 0;
    }
#ifdef LAP_ECHO_TALK
    printf("seek off %d blocks %d mean %g sd %g peaks %d at %d %d %d\n", e->seek_off, e->seek_blocks, mean, sd, e->peaks, e->peak[0], e->peak[1], e->peak[2]);
#endif
    e->peak_at = e->turn = 0; e->turn_good = 0;
    if (e->peaks) { check(e, now); return; }
    if (e->seek_blocks < 1000) return;                  /* 200 ms; a weak one needs longer */
    e->tries++;
    seek(e, next_off(e->seek_off));
}
static void seek_block(lap_echo_t *e)
{
    cx *x = e->seek_fft;
    float p = 0;
    memcpy(x, e->buf, sizeof(e->seek_fft));
    for (int i = 0; i < 512; i++) p += pw(x[i]);
    fft(x, 512, e->w512);
    for (int i = 0; i < 512; i++) x[i] = mulc(x[i], e->pss[i]);
    ifft(x, 512, e->w512);
    const float g = 1.0f / (p + 1e-9f);                 /* a loud moment does not outvote a quiet one */
    int at = (int)(e->buf_at % HALF);
    for (int i = 0; i < 385; i++) { if (e->seen[at] < 255) { e->acc[at] += pw(x[i]) * g; e->seen[at]++; } if (++at == HALF) at = 0; }
    memmove(e->buf, e->buf + 385, 127 * sizeof(cx));
    e->fill = 127; e->buf_at += 385; e->seek_blocks++;
    if (e->seek_blocks % 250 == 0) seek_done(e, e->buf_at + 127);
}

/* ---- the reference tones ---- */

static void known(const lap_echo_t *e, const cx *F, int slot, int k, int p, cx *y)
{
    for (int t = 0; t < NT; t++) {
        const cx f = F[e->bin[p][k][t]];
        const int8_t *s = e->pil[slot][k][t];           /* times the conjugate of (s0 + j s1) */
        y[t] = (cx){ f.r * s[0] + f.i * s[1], f.i * s[0] - f.r * s[1] };
    }
}
static cx beside(const cx *y)                           /* tone against its neighbour, 6 subcarriers on */
{
    cx a = { 0, 0 };
    for (int t = 1; t < NT; t++) if (t != NT / 2) a = add(a, mulc(y[t], y[t - 1]));
    return a;
}
static void mix_to(lap_echo_t *e, int64_t at)
{
    e->mix += e->mix_step * (double)(at - e->mix_at); e->mix = part(e->mix); e->mix_at = at;
}
static void next_place(lap_echo_t *e, int64_t sym)      /* not here */
{
    e->turn = 0; e->turn_good = 0;
    if (++e->peak_at < e->peaks) { check(e, useful(e, sym) + 128); return; }
    e->tries++;
    seek(e, next_off(e->seek_off));
}
static void check_symbol(lap_echo_t *e, int64_t sym)
{
    const int k = (int)(sym & 1);
    if (e->chk_cp > 0) {
        for (int i = 2; i < 9; i++) { e->cp = add(e->cp, mulc(e->buf[i + 128], e->buf[i])); e->cpp += (pw(e->buf[i + 128]) + pw(e->buf[i])) / 2; }
        if (--e->chk_cp == 0) {
            /* Every symbol begins with a copy of its end. With the receiver far off frequency the sync signal
               also answers half a symbol beside: the reference tones leak enough there to pass the check below. */
            const float copy = sqrtf(pw(e->cp)) / (e->cpp + 1e-12f);
#ifdef LAP_ECHO_TALK
            printf("copy %.2f ", copy);
#endif
            if (copy < COPY) { next_place(e, sym); return; }
            const double off = ang(e->cp) / PI2 * 15000.0;
            mix_to(e, useful(e, sym) + 128); e->cfo += off; e->mix_step = e->cfo / FS;
            memset(e->prev, 0, sizeof(e->prev));
        }
        return;
    }
    fft(e->buf + 9, 128, e->w512 + 3 * 128);
    const int slot = (int)((sym >> 1) % 20);
    for (int h = 0; h < 2; h++) for (int p = 0; p < 2; p++) {
        cx y[NT];
        known(e, e->buf + 9, (slot + 10 * h) % 20, k, p, y);
        e->chk[h] = add(e->chk[h], beside(y));
        for (int t = 0; t < NT; t++) { e->chk2[h] = add(e->chk2[h], mulc(y[t], e->prev[h][k][p][t])); if (!h) e->chkp += pw(y[t]); }
        memcpy(e->prev[h][k][p], y, sizeof(y));
    }
    if (--e->chk_n) return;
    const int h = pw(e->chk[1]) > pw(e->chk[0]);
    const float good = sqrtf(pw(e->chk[h])) / (e->chkp * (float)(NT - 2) / NT + 1e-12f);
#ifdef LAP_ECHO_TALK
    printf("check peak %d cfo %.0f good %.3f half %d fine %.0f slope %.2f\n", e->peak[e->peak_at], e->cfo, good, h, ang(e->chk2[h]) / PI2 * 2000.0, ang(e->chk[h]) / 6 * 128 / PI2);
#endif
    /* The copy tells the frequency only up to whole tones, and three tones beside, one antenna's
       tones look like the other's: half as good. So a doubtful one is held against its neighbours. */
    if (e->turn < 5 && good < 0.6f) {
        if (good > e->turn_good) { e->turn_good = good; e->turn_best = e->turn; }
        if (++e->turn == 5 && e->turn_good < 0.22f) next_place(e, sym); else check(e, useful(e, sym) + 128);
        return;
    }
    if (good < 0.22f) { next_place(e, sym); return; }
    mix_to(e, useful(e, sym) + 128);
    e->cfo += ang(e->chk2[h]) / PI2 * 2000.0; e->mix_step = e->cfo / FS;
    /* Slot 0 of the frame is ours; the tones' slope says how far beside the grid we stand. */
    float a = ang(e->chk[h]) / 6;
    const int by = (int)floorf(a * 128 / PI2 + 0.5f);
    e->t0 += 960 * ((sym >> 1) + 1) - by; a -= PI2 * by / 128;
    const int64_t s0 = (sym >> 1) + 1 + 10 * h;
    e->sym = 2 * (s0 % 20); e->t0 -= 960 * (e->sym >> 1);
    e->slope = e->slope_to = e->slope_s = a;
    to_track(e);
    e->lock_sym = e->sym;
}

/* ---- lines ---- */

/* A window of averages, its still part and slow drift taken out: power per shift against the direct signal, dB.
   Returns the per cent of the window that was heard; under 20 there is no spectrum. */
static int spectrum(lap_echo_t *e, const avg_t *ring, int mask, int64_t from, int win, const float *hann, int full, float *db)
{
    cx (*x)[256] = (cx (*)[256])(void *)e->acc;         /* only the search uses it otherwise; too much for an app's stack */
    float s0 = 0, s1 = 0, s2 = 0, tot = 0;
    cx a[2] = { { 0, 0 }, { 0, 0 } }, b[2] = { { 0, 0 }, { 0, 0 } };
    int have = 0;
    for (int i = 0; i < win; i++) {
        const avg_t *r = &ring[(from + i) & mask];
        const float w = r->w * hann[i], t = (float)(i - win / 2);
        have += r->n; tot += w; s0 += w; s1 += w * t; s2 += w * t * t;
        for (int p = 0; p < 2; p++) { a[p].r += w * r->z[p].r; a[p].i += w * r->z[p].i; b[p].r += w * t * r->z[p].r; b[p].i += w * t * r->z[p].i; }
    }
    const int heard = have * 100 / (full * win);
    const float det = s0 * s2 - s1 * s1;
    if (heard < 20) return heard;
    if (det <= 0 || e->direct[0] + e->direct[1] <= 0) return 0;
    for (int p = 0; p < 2; p++) {
        const cx m = { (a[p].r * s2 - b[p].r * s1) / det, (a[p].i * s2 - b[p].i * s1) / det };
        const cx g = { (b[p].r * s0 - a[p].r * s1) / det, (b[p].i * s0 - a[p].i * s1) / det };
        memset(x[p], 0, sizeof(x[p]));
        for (int i = 0; i < win; i++) {
            const avg_t *r = &ring[(from + i) & mask];
            const float w = r->w * hann[i], t = (float)(i - win / 2);
            x[p][i] = (cx){ w * (r->z[p].r - m.r - g.r * t), w * (r->z[p].i - m.i - g.i * t) };
        }
        fft(x[p], 256, e->w256);
    }
    const float ref = 1.0f / (tot * tot * NT * (e->direct[0] + e->direct[1]));     /* direct[]: power summed over NT tones */
    for (int i = 0; i < LAP_ECHO_BINS; i++) {
        const int k = fft_at(256, (i - LAP_ECHO_STILL) & 255);
        db[i] = 4.3429448f * logf((pw(x[0][k]) + pw(x[1][k])) * ref + 1e-15f);
    }
    return heard;
}
/* The floor is the line's own median: a mover fills few bins, a burst of traffic fills all. */
static float median(const float *db)
{
    float s[LAP_ECHO_BINS];
    int n = 0;
    for (int i = 0; i < LAP_ECHO_BINS; i++) if (i < LAP_ECHO_STILL - 10 || i > LAP_ECHO_STILL + 10) s[n++] = db[i];
    for (int i = 1; i < n; i++) { const float v = s[i]; int j = i; while (j > 0 && s[j - 1] > v) { s[j] = s[j - 1]; j--; } s[j] = v; }
    return s[n / 2];
}
/* What a bin carries three quarters of the time is not news: oscillator noise near the middle, a
   neighbour's line. Noise alone has its lower quarter 2.4 dB under its median. */
static float fresh(float *often, float v, float up, float most)
{
    *often += v > *often ? up : -3 * up;
    if (*often > most) *often = most;
    const float seen = *often + 2.4f;
    return v - (seen > 4 ? seen : seen > 2 ? 2 * (seen - 2) : 0);
}
static uint8_t quarter(float o) { const int q = (int)(o * 4 + 0.5f); return (uint8_t)(o <= 0 ? 0 : q > 255 ? 255 : q); }
static void line(lap_echo_t *e)
{
    float db[LAP_ECHO_BINS];
    const int64_t from = e->ring_n - WIN;
    lap_echo_line_t *l = &e->line[e->lines % LAP_ECHO_KEEP];
    sum_t *u = &e->sum[e->lines % LAP_ECHO_KEEP];
    memset(l->db4, 0, sizeof(l->db4)); *u = (sum_t){ 0 };
    l->t = (double)(useful(e, 8 * (from + WIN / 2)) + 1024 - (int64_t)e->zero) / FS;
    e->lines++;
    l->heard = (uint8_t)spectrum(e, e->ring, RING - 1, from, WIN, e->hann, 8, db);
    if (l->heard < 20) return;
    const float mid = median(db), up = e->floor_n < 60 ? 0.2f : 0.02f;
    e->floor_db = e->floor_n ? e->floor_db + 0.05f * (mid - e->floor_db) : mid;
    if (e->floor_n < 1000) e->floor_n++;
    float top = 0;
    for (int i = 0; i < LAP_ECHO_BINS; i++) {
        const float o = fresh(&e->often[i], db[i] - mid, up, 8);
        const int f = i < LAP_ECHO_STILL ? LAP_ECHO_STILL - i : i - LAP_ECHO_STILL;
        l->db4[i] = quarter(o);
        if (o > 6 && f >= 3) { const float g = powf(10, o / 10) - 4; if (f >= 12) u->hi += g; else u->lo += g; }
        if (f >= 2 && o > top) { top = o; u->top_bin = (int16_t)(i - LAP_ECHO_STILL); }
    }
    u->top = top;
}
/* The same for what walks: 1.3 s at a time, so five times finer and 7 dB quieter, ten times a second. */
static void slow_line(lap_echo_t *e)
{
    float db[LAP_ECHO_BINS];
    const int64_t from = e->slow_n - SWIN;
    lap_echo_line_t *l = &e->slow_l[e->slow_lines % LAP_ECHO_KEEP];
    memset(l->db4, 0, sizeof(l->db4));
    l->t = (double)(useful(e, 40 * (from + SWIN / 2)) + 1024 - (int64_t)e->zero) / FS;
    e->slow_lines++;
    e->slow_top = 0;
    l->heard = (uint8_t)spectrum(e, e->slow, SRING - 1, from, SWIN, e->shann, 40, db);
    if (l->heard < 20) return;
    const float mid = median(db), up = 0.02f;         /* a fan is learned in a minute, a walker is not */
    e->slow_floor = mid;
    for (int i = 0; i < LAP_ECHO_BINS; i++) db[i] = fresh(&e->slow_often[i], db[i] - mid, up, 20);
    for (int i = 0; i < LAP_ECHO_BINS; i++) {
        /* A trembling oscillator is as bright above the middle as below it; a mover is on one side. */
        const int f = i < LAP_ECHO_STILL ? LAP_ECHO_STILL - i : i - LAP_ECHO_STILL;
        float o = db[i];
        if (f <= 20) { const float twin = db[2 * LAP_ECHO_STILL - i] - 3; if (twin > 0) o -= twin; }
        l->db4[i] = quarter(o);
        if (f >= 4 && o > e->slow_top) { e->slow_top = o; e->slow_bin = i - LAP_ECHO_STILL; }
    }
    e->slow_run = e->slow_top >= 13 ? e->slow_run < 100 ? e->slow_run + 1 : 100 : 0;
}
static void flush(lap_echo_t *e)                        /* eight symbols: one of 500 values a second */
{
    avg_t *r = &e->ring[e->ring_n & (RING - 1)];
    r->n = (uint8_t)e->sn; r->w = e->sw;
    for (int p = 0; p < 2; p++) r->z[p] = e->sw > 0 ? (cx){ e->sz[p].r / e->sw, e->sz[p].i / e->sw } : (cx){ 0, 0 };
    e->sw = 0; e->sn = 0; e->sz[0] = e->sz[1] = (cx){ 0, 0 };
    e->ring_n++;
    if (e->state == LAP_ECHO_WATCHING && e->ring_n % HOP == 0) line(e);
    avg_t *o = &e->slow[e->slow_n & (SRING - 1)];       /* five of them: one of 100 values a second */
    if (e->ring_n % 5 == 1) memset(o, 0, sizeof(*o));
    o->n = (uint8_t)(o->n + r->n); o->w += r->w;
    for (int p = 0; p < 2; p++) { o->z[p].r += r->w * r->z[p].r; o->z[p].i += r->w * r->z[p].i; }
    if (e->ring_n % 5) return;
    if (o->w > 0) for (int p = 0; p < 2; p++) { o->z[p].r /= o->w; o->z[p].i /= o->w; }
    e->slow_n++;
    if (e->state == LAP_ECHO_WATCHING && e->slow_n >= SWIN && e->slow_n % 10 == 0) slow_line(e);
}

/* ---- track ---- */

static void turn_tones(lap_echo_t *e)
{
    const float a = -e->slope - PI2 * -2 / 128;         /* the transform starts 2 samples early */
    for (int p = 0; p < 2; p++) for (int k = 0; k < 2; k++) for (int t = 0; t < NT; t++) e->rot[p][k][t] = unit(a * e->tone[p][k][t]);
}
static void slope_step(lap_echo_t *e)                   /* every 40 ms */
{
    const float q = sqrtf(pw(e->blk)) / (e->blkp * (float)(NT - 2) / NT + 1e-12f);
    if (e->blkp > 0) {
        e->q += 0.1f * (q - e->q);
        /* The tones were already turned by slope: what is left is the error. */
        const float err = ang(e->blk) / 6, g = e->blks < 10 ? 0.4f : 0.10f, h = e->blks < 10 ? 0.05f : 0.004f;
        e->slope_s = e->slope + e->slope_rate + g * err; e->slope_rate += h * err;
        const float drift = clock_rate(e);
        if (e->slope_rate > drift + 0.01f) e->slope_rate = drift + 0.01f;
        if (e->slope_rate < drift - 0.01f) e->slope_rate = drift - 0.01f;
        e->slope_to = e->slope_s;
        if (e->blks < 1000000) e->blks++;
    } else { e->slope_to = e->slope + e->slope_rate; }
    e->blk = (cx){ 0, 0 }; e->blkp = 0;
    e->bad = q < 0.10f && e->blkp == 0 ? e->bad + 1 : 0;
}
static void phase_step(lap_echo_t *e, int64_t at)       /* every 5 ms */
{
    e->segs++;
    if (e->seg_n >= 5) {
        const int fresh = pw(e->ref[0][0]) + pw(e->ref[1][0]) + pw(e->ref[0][1]) + pw(e->ref[1][1]) <= 0;
        cx s = { 0, 0 };
        for (int p = 0; p < 2; p++) for (int k = 0; k < 2; k++) s = add(s, mulc(e->seg[p][k], e->ref[p][k]));
        const float err = fresh ? 0 : ang(s), kp = e->segs < 60 ? 0.3f : 0.03f, ki = e->segs < 60 ? 0.02f : 0.0006f;
        mix_to(e, at);
        e->cfo += ki * err / PI2 * 200.0;
        e->mix_step = (e->cfo + kp * err / PI2 * 200.0) / FS;
        const cx back = unit(-err);
        const float g = fresh ? 1 : e->segs < 60 ? 0.1f : 0.01f;
        for (int p = 0; p < 2; p++) for (int k = 0; k < 2; k++) {
            const cx v = mul(e->seg[p][k], back);
            e->ref[p][k].r += g * (v.r - e->ref[p][k].r); e->ref[p][k].i += g * (v.i - e->ref[p][k].i);
        }
    } else { mix_to(e, at); e->mix_step = e->cfo / FS; }
    memset(e->seg, 0, sizeof(e->seg)); e->seg_n = 0;
    e->slope += (e->slope_to - e->slope) * (1.0f / (float)(8 - (e->segs - 1) % 8));
    if (e->segs % 8 == 0) slope_step(e);
    if (e->slope > PI2 * 0.7f / 128 || e->slope < -PI2 * 0.7f / 128) {      /* a whole sample beside: move the grid, turn the rest back */
        const int by = e->slope > 0 ? 1 : -1;
        const float d = PI2 * by / 128;
        e->t0 -= by; e->slope -= d; e->slope_to -= d; e->t0_rate -= by;
    }
    turn_tones(e);
    if (e->segs == WARM && e->state == LAP_ECHO_SETTLING) { e->state = LAP_ECHO_WATCHING; e->tries = 0; e->late0 = e->slope * 128 / PI2; e->t0_rate = 0; e->lock_sym = e->sym; }
}
static void track_symbol(lap_echo_t *e, int64_t sym)
{
    const int k = (int)(sym & 1), slot = (int)((sym >> 1) % 20), place = 2 * slot + k;
    fft(e->buf, 128, e->w512 + 3 * 128);
    cx y[2][NT], z[2] = { { 0, 0 }, { 0, 0 } };
    float noise = 0, dir[2] = { 0, 0 };
    const int n = e->comb_n[place];
    const float g = e->segs < 40 ? 1 : 1.0f / (float)(n < COMB ? n + 1 : COMB);
    for (int p = 0; p < 2; p++) {
        known(e, e->buf, slot, k, p, y[p]);
        const cx *rot = e->rot[p][k], *st = e->steer[p][k];
        cx *c = e->comb[place][p], h = { 0, 0 };
        for (int t = 0; t < NT; t++) {
            const cx v = mul(y[p][t], rot[t]), d = sub(v, c[t]);
            y[p][t] = v; h = add(h, v); dir[p] += pw(c[t]); noise += pw(d); z[p] = add(z[p], mul(d, st[t]));
            c[t].r += g * d.r; c[t].i += g * d.i;
        }
        e->seg[p][k] = add(e->seg[p][k], h);
        e->blk = add(e->blk, beside(y[p]));
        for (int t = 0; t < NT; t++) e->blkp += pw(y[p][t]);
    }
    e->seg_n++;
    if (e->segs < 40) return;
    if (n < COMB) { e->comb_n[place]++; if (n < 2) return; }
    const float a = e->noise == 0 ? 1 : 0.002f;
    for (int p = 0; p < 2; p++) e->direct[p] += a * (dir[p] - e->direct[p]);
    e->noise += a * (noise - e->noise);
    const float w = 1.0f / (noise + 0.05f * e->noise + 1e-20f);
    e->sw += w; e->sn++;
    for (int p = 0; p < 2; p++) { e->sz[p].r += w * z[p].r; e->sz[p].i += w * z[p].i; }
}

/* ---- in ---- */

static void past(lap_echo_t *e, int64_t sym)            /* symbol sym is behind us, heard or not */
{
    e->sym = sym + 1;
    if (e->state < LAP_ECHO_SETTLING) return;
    if ((e->sym & 7) == 0) flush(e);
    if (e->sym % SEG == 0) {
        phase_step(e, useful(e, e->sym) - 9);
        if (e->bad >= 25) { e->tries++; seek(e, e->seek_off); }        /* a second without the cell */
    }
}
int lap_echo_feed(lap_echo_t *e, const int16_t *iq, int pairs, uint64_t first)
{
    if (!e || !iq || pairs <= 0) return 0;
    const uint32_t lines = e->lines;
    if (!e->have_zero) { e->have_zero = 1; e->zero = first; e->next = first; }
    if (first < e->next) seek(e, e->seek_off);          /* the stream began again */
    e->got_1s += (uint32_t)pairs; e->all_1s += (uint32_t)(first + (uint64_t)pairs - (first < e->next ? first : e->next));
    if (e->all_1s >= LAP_ECHO_RATE) { e->lost = 1.0f - (float)e->got_1s / (float)e->all_1s; e->got_1s = e->all_1s = 0; }
    e->next = first + (uint64_t)pairs;
    const int64_t a = (int64_t)first, end = a + pairs;
    int64_t at = a;                                     /* the next pair to use */
    while (at < end) {
        const int16_t *in = iq + 2 * (at - a);
        if (e->state == LAP_ECHO_SEEKING) {
            /* It does not need every sample: half of them, by chance, as losses often come in a rhythm. */
            if (at == a && pairs >= 1024 && ((e->dice = e->dice * 1103515245u + 12345u) >> 16 & 1)) { e->fill = 0; return (int)(e->lines - lines); }
            if (e->fill && e->buf_at + e->fill != at) e->fill = 0;
            if (!e->fill) e->buf_at = at;
            while (at < end && e->fill < 512) { e->buf[e->fill++] = (cx){ in[0] / 32768.0f, in[1] / 32768.0f }; in += 2; at++; }
            if (e->fill == 512) seek_block(e);
            continue;
        }
        const int early = e->state == LAP_ECHO_CHECKING ? 9 : 2, need = early + (e->state == LAP_ECHO_CHECKING ? 128 : 126);
        const int64_t start = useful(e, e->sym) - early, want = start + e->fill;
        if (at > want) { e->fill = 0; past(e, e->sym); continue; }      /* its samples were lost */
        if (end <= want) break;
        at = want; in = iq + 2 * (at - a);
        int n = need - e->fill;
        if (n > end - at) n = (int)(end - at);
        double ph = e->mix + e->mix_step * (double)(at - e->mix_at);
        ph = part(ph);
        cx r = unit(-PI2 * (float)ph);
        const cx s = unit(-PI2 * (float)e->mix_step);
        cx *out = e->buf + e->fill;
        for (int i = 0; i < n; i++, in += 2) {
            const cx x = { in[0] / 32768.0f, in[1] / 32768.0f };
            out[i] = mul(x, r); r = mul(r, s);
        }
        e->fill += n; at += n;
        if (e->fill < need) break;
        e->fill = 0;
        const int64_t sym = e->sym;
        if (e->state == LAP_ECHO_CHECKING) { e->sym++; check_symbol(e, sym); }
        else { track_symbol(e, sym); past(e, sym); }
    }
    return (int)(e->lines - lines);
}

/* ---- the speed of a car ---- */

/* On a straight road at speed v, beside us at time t at distance d, the path tower - car - us changes by
   v (c - s / sqrt(s^2 + d^2)), s = v (time - t), c the tower's side: a curve that always falls, by 2 v from
   end to end wherever the tower is. A curve is good when it is bright all along and bright like 1/distance. */
static float score(const lap_echo_t *e, const float *shift, const float *law, float up)
{
    float sum = 0, m1 = 0, m2 = 0;
    int n = 0;
    for (int i = 0; i < FITN; i++) {
        const int j = (int)(up - shift[i]);             /* up holds + 76.5 */
        if ((unsigned)j >= LAP_ECHO_BINS || (j > LAP_ECHO_STILL - 5 && j < LAP_ECHO_STILL + 5)) continue;
        const uint8_t q = e->fit_db[i][j];
        sum += e->lut[q];
        const float r = (q > 24 ? q * 0.25f : 6.0f) - law[i];
        m1 += r; m2 += r * r; n++;
    }
    if (!n) return -9;
    m1 /= (float)n;
    const float var = m2 / (float)n - m1 * m1;
    return sum / FITN - ALPHA * sqrtf(var > 0 ? var : 0);
}
static void bend(const lap_echo_t *e, float v, float d, float t, float *shift, float *law)
{
    const float g = v / e->lam / LAP_ECHO_STEP_HZ;
    for (int i = 0; i < FITN; i++) {
        const float s = v * (e->fit_t[i] - t), rr = s * s + d * d, l = e->fit_law - 4.3429448f * logf(rr);
        shift[i] = g * s / sqrtf(rr); law[i] = l > 6 ? l : 6;
    }
}
/* How much of what is bright (12 dB and more) lies along the curve, how strong the echo got, and whether the
   echo has a hole where it should be strongest: two cars that meet can look like one fast one that way. */
static float along(const lap_echo_t *e, const curve_t *b, float *peak, float *hole)
{
    float shift[FITN], law[FITN], on = 0, all = 0, mid = 0, side = 0;
    int nm = 0, ns = 0;
    const float up = b->v / e->lam / LAP_ECHO_STEP_HZ * b->c + LAP_ECHO_STILL + 0.5f;
    bend(e, b->v, b->d, b->t, shift, law);
    *peak = 0;
    for (int i = 0; i < FITN; i++) {
        const int c = (int)floorf(up - shift[i]);
        const bool near = fabsf(e->fit_t[i] - b->t) < NEAR;     /* the next car's tail is not this car's fault */
        int top = 0;
        for (int j = 0; j < LAP_ECHO_BINS; j++) {
            const uint8_t q = e->fit_db[i][j];
            if (j >= c - 3 && j <= c + 3 && q > top) top = q;
            if (!near || q <= 48 || (j > LAP_ECHO_STILL - 5 && j < LAP_ECHO_STILL + 5)) continue;
            all += q;
            if (j >= c - 8 && j <= c + 8) on += q;
        }
        if (top * 0.25f > *peak) *peak = top * 0.25f;
        const float dt = fabsf(e->fit_t[i] - b->t), s = b->v * dt;
        if (dt > 1.5f || (c > LAP_ECHO_STILL - 5 && c < LAP_ECHO_STILL + 5)) continue;
        const float y = top * 0.25f + 4.3429448f * logf((s * s + b->d * b->d) / (b->d * b->d));   /* distance taken out */
        if (dt <= 0.5f) { mid += y; nm++; } else if (dt > 0.6f) { side += y; ns++; }
    }
    *hole = nm && ns ? side / (float)ns - mid / (float)nm : 0;
    return all > 0 ? on / all : 0;
}
static void fit_begin(lap_echo_t *e, uint32_t last)
{
    e->fit_hi = e->fit_lo = 0;
    for (int i = 0; i < 2 * FITN; i++) { const sum_t *u = &e->sum[(last - (uint32_t)i) % LAP_ECHO_KEEP]; e->fit_hi += u->hi; e->fit_lo += u->lo; }
    if (e->fit_hi < 500) return;                        /* nothing fast went by */
    const lap_echo_line_t *m = &e->line[(last - FITN) % LAP_ECHO_KEEP];
    e->fit_mid = m->t;
    for (int i = 0; i < FITN; i++) {
        const lap_echo_line_t *l = &e->line[(last - 2 * FITN + 1 + 2 * (uint32_t)i) % LAP_ECHO_KEEP];
        memcpy(e->fit_db[i], l->db4, LAP_ECHO_BINS); e->fit_t[i] = (float)(l->t - e->fit_mid);
    }
    e->fit_law = 38; e->fit_on = 1; e->fit_stage = 0; e->fit_i = 0; e->fit_round = 0; e->best.q = -9;
}
#define NV 45
#define NC 17
#define ND 4
#define NT0 21
static const float DIST[ND] = { 5, 9, 15, 24 };
static const float DGRID[5] = { 0.7f, 0.85f, 1, 1.2f, 1.4f };

/* A group of curves that differ only in c: they share the bend. Returns how many it tried. */
static int fit_group(lap_echo_t *e)
{
    float shift[FITN], law[FITN], v, d, t, c0, dc;
    int nc;
    uint32_t i = e->fit_i++;
    if (e->fit_stage == 0) {
        v = (8 + 1.5f * (float)(i % NV)) * MPH; i /= NV; d = DIST[i % ND]; i /= ND; t = -1.5f + 0.15f * (float)i;
        c0 = -1; dc = 2.0f / (NC - 1); nc = NC;
    } else {
        const float q = e->fit_stage == 1 ? 1 : 0.4f;
        v = e->base.v + (-1.5f + 0.375f * (float)(i % 9)) * q * MPH; i /= 9; d = e->base.d * DGRID[i % 5]; i /= 5;
        t = e->base.t + (-0.12f + 0.04f * (float)i) * q; c0 = e->base.c - 0.12f * q; dc = 0.04f * q; nc = 7;
        if (v < 3 * MPH) v = 3 * MPH;
    }
    bend(e, v, d, t, shift, law);
    const float g = v / e->lam / LAP_ECHO_STEP_HZ;
    for (int k = 0; k < nc; k++) {
        float c = c0 + dc * (float)k;
        c = c > 1 ? 1 : c < -1 ? -1 : c;
        const float q = score(e, shift, law, g * c + LAP_ECHO_STILL + 0.5f);
        if (q > e->best.q) e->best = (curve_t){ v, c, d, t, q };
    }
    return nc;
}
static int fit_end(lap_echo_t *e)
{
    const curve_t b = e->best;
    float shift[FITN], law[FITN], sum = 0;
    const float up = b.v / e->lam / LAP_ECHO_STEP_HZ * b.c + LAP_ECHO_STILL + 0.5f;
    bend(e, b.v, b.d, b.t, shift, law);
    for (int i = 0; i < FITN; i++) {
        const int j = (int)(up - shift[i]);
        if ((unsigned)j < LAP_ECHO_BINS && (j <= LAP_ECHO_STILL - 5 || j >= LAP_ECHO_STILL + 5)) sum += e->lut[e->fit_db[i][j]];
    }
    sum /= FITN;
    e->fit_on = 0;
    lap_echo_pass_t p = { .t = e->fit_mid + b.t, .mph = b.v / MPH, .score = b.q, .v = b.v, .c = b.c, .d = b.d };
    e->base = b;                                        /* kept for tests */
#ifdef LAP_ECHO_TALK
    printf("fit %.1f mph c %.2f d %.0f t %+.2f mid %.1f q %.2f bright %.2f fast %.0f slow %.0f\n", b.v / MPH, b.c, b.d, b.t, e->fit_mid, b.q, sum, e->fit_hi, e->fit_lo);
#endif
    if (b.q < 0.7f || sum < 1.2f || e->fit_hi < 0.05f * e->fit_lo || b.t > 1 || b.t < -1) return 0;
    float peak, hole;
    p.explained = along(e, &b, &peak, &hole);
    p.peak_db = e->floor_db + peak;
#ifdef LAP_ECHO_TALK
    printf("  PASS %.2f s %.1f mph c %.2f d %.0f explained %.2f hole %.2f q %.2f\n", p.t, p.mph, b.c, b.d, p.explained, hole, b.q); fflush(stdout);
#endif
    p.several = p.explained < 0.7f || (b.d >= 20 && b.c > -0.35f && b.c < 0.35f && (hole > 1.7f || p.explained < 0.85f));
    if (e->passes) {
        lap_echo_pass_t *o = &e->pass[(e->passes - 1) % LAP_ECHO_PASSES];
        const double dt = p.t - o->t;
        if (dt < 1.0 && dt > -1.0) {                    /* the same car, seen a second later */
            if (p.score <= o->score) return 0;
            p.number = o->number; *o = p;
            return 1;
        }
    }
    p.number = ++e->passes;
    e->pass[(e->passes - 1) % LAP_ECHO_PASSES] = p;
    return 1;
}
int lap_echo_work(lap_echo_t *e, int curves)
{
    if (!e) return 0;
    if (!e->fit_on) {
        if (e->lines <= e->fit_next || e->lines < 2 * FITN) return 0;
        const uint32_t last = e->lines - 1;
        e->fit_next = last + LAP_ECHO_LINES_S - 1 < e->fit_next + 2 * LAP_ECHO_LINES_S ? e->fit_next + LAP_ECHO_LINES_S : last + LAP_ECHO_LINES_S - 1;
        fit_begin(e, last);
        if (!e->fit_on) return 0;
    }
    while (curves > 0) {
        curves -= fit_group(e);
        const uint32_t all = e->fit_stage == 0 ? NV * ND * NT0 : 9 * 5 * 7;
        if (e->fit_i < all) continue;
        e->fit_i = 0; e->base = e->best;
        if (++e->fit_stage == 3) return fit_end(e);
    }
    return 0;
}

int lap_echo_fitting(const lap_echo_t *e) { return e && e->fit_on; }

/* ---- out ---- */

void lap_echo_status(const lap_echo_t *e, lap_echo_status_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!e) return;
    o->state = e->state; o->tries = e->tries; o->offset_hz = (float)e->cfo; o->lost = e->lost;
    o->lines = e->lines; o->passes = e->passes;
    o->fitting = !e->fit_on ? -1 : e->fit_stage ? 95 : (int)(e->fit_i * 95 / (NV * ND * NT0));
    if (e->state < LAP_ECHO_SETTLING) return;
    const float d = e->direct[0] + e->direct[1];
    if (d > 0 && e->noise > 0) o->quality_db = 4.3429448f * logf(d / e->noise);
    if (e->state != LAP_ECHO_WATCHING) return;
    o->floor_db = e->floor_db; o->slow_lines = e->slow_lines; o->slow_floor_db = e->slow_floor;
    if (e->slow_run >= 4) { o->slow_db = e->slow_top; o->slow_hz = e->slow_bin * LAP_ECHO_SLOW_HZ; }
    const double s = (double)(e->sym - e->lock_sym) / 4000.0;
    if (s > 2) o->drift_ppm = (float)((e->t0_rate - e->slope * 128 / PI2 + e->late0) / (s * FS) * 1e6);
    int n = 0;
    for (uint32_t i = 0; i < 2 * LAP_ECHO_LINES_S && i < e->lines; i++) {
        const sum_t *u = &e->sum[(e->lines - 1 - i) % LAP_ECHO_KEEP];
        o->weight[0] += u->lo; o->weight[1] += u->hi;
        if (i < 10 && u->top >= 12) { n++; if (u->top > o->moving_db) { o->moving_db = u->top; o->moving_hz = u->top_bin * LAP_ECHO_STEP_HZ; } }
    }
    if (n < 3) o->moving_db = o->moving_hz = 0;
}
int lap_echo_line(const lap_echo_t *e, uint32_t number, lap_echo_line_t *out)
{
    if (!e || !out || number >= e->lines || e->lines - number > LAP_ECHO_KEEP) return 0;
    *out = e->line[number % LAP_ECHO_KEEP];
    return 1;
}
int lap_echo_slow(const lap_echo_t *e, uint32_t number, lap_echo_line_t *out)
{
    if (!e || !out || number >= e->slow_lines || e->slow_lines - number > LAP_ECHO_KEEP) return 0;
    *out = e->slow_l[number % LAP_ECHO_KEEP];
    return 1;
}
int lap_echo_pass(const lap_echo_t *e, int back, lap_echo_pass_t *out)
{
    if (!e || !out || back < 0 || back >= LAP_ECHO_PASSES || (uint32_t)back >= e->passes) return 0;
    *out = e->pass[(e->passes - 1 - (uint32_t)back) % LAP_ECHO_PASSES];
    return 1;
}
float lap_echo_curve(const lap_echo_t *e, const lap_echo_pass_t *p, double t)
{
    const float s = p->v * (float)(t - p->t);
    return p->v / e->lam * (p->c - s / sqrtf(s * s + p->d * p->d));
}

#ifdef LAP_ECHO_TEST
/* The search alone, on 120 lines: v mph, c, d, t, objective, brightness, on the curve, fast, slow, hole. */
void lap_echo_test_fit(lap_echo_t *e, const uint8_t *db, const double *t, float *out)
{
    e->lines = 2 * FITN;
    for (int i = 0; i < 2 * FITN; i++) {
        lap_echo_line_t *l = &e->line[i];
        l->t = t[i]; memcpy(l->db4, db + i * LAP_ECHO_BINS, LAP_ECHO_BINS); e->sum[i] = (sum_t){ 0 };
        for (int j = 0; j < LAP_ECHO_BINS; j++) {
            const int f = j < LAP_ECHO_STILL ? LAP_ECHO_STILL - j : j - LAP_ECHO_STILL;
            if (l->db4[j] > 24 && f >= 3) { const float g = powf(10, l->db4[j] * 0.025f) - 4; if (f >= 12) e->sum[i].hi += g; else e->sum[i].lo += g; }
        }
    }
    for (int i = 0; i < 256; i++) { const float l = (float)i / 4 * 0.2302585f; e->lut[i] = l > lap_echo_tune[2] ? lap_echo_tune[2] : l; }
    e->fit_hi = 0;
    memset(out, 0, 10 * sizeof(float));
    fit_begin(e, 2 * FITN - 1);
    out[7] = e->fit_hi; out[8] = e->fit_lo;
    if (!e->fit_on) return;
    e->fit_law = lap_echo_tune[0];
    const uint32_t had = e->passes;
    e->fit_next = 1u << 30;
    while (e->fit_on) lap_echo_work(e, 100000);
    const curve_t b = e->base;
    float shift[FITN], law[FITN], sum = 0;
    const float up = b.v / e->lam / LAP_ECHO_STEP_HZ * b.c + LAP_ECHO_STILL + 0.5f;
    bend(e, b.v, b.d, b.t, shift, law);
    for (int i = 0; i < FITN; i++) { const int j = (int)(up - shift[i]); if ((unsigned)j < LAP_ECHO_BINS && (j <= LAP_ECHO_STILL - 5 || j >= LAP_ECHO_STILL + 5)) sum += e->lut[e->fit_db[i][j]]; }
    out[0] = b.v / MPH; out[1] = b.c; out[2] = b.d; out[3] = b.t; out[4] = b.q; out[5] = sum / FITN; float peak, hole; out[6] = along(e, &b, &peak, &hole); out[9] = hole;
    e->passes = had;
}
#endif

/* ---- how clean the channel is ---- */

int lap_echo_air(lap_echo_air_t *a, const int16_t *iq, int pairs, uint64_t first)
{
    const int n = (pairs - 128) / 960 * 960;
    if (n < 960 || a->block++ & 3) return 0;
    float mr = 0, mi = 0;                               /* the receiver's own line in the middle is no signal */
    for (int i = 0; i < pairs; i++) { mr += iq[2 * i]; mi += iq[2 * i + 1]; }
    mr /= (float)pairs; mi /= (float)pairs;
    int s = (int)(first % 960);                         /* symbols come back at the same places every half millisecond */
    for (int i = 0; i < n; i++) {
        const float r = iq[2 * i] - mr, j = iq[2 * i + 1] - mi, u = iq[2 * i + 256] - mr, v = iq[2 * i + 257] - mi;
        a->re[s] += r * u + j * v; a->im[s] += j * u - r * v; a->pw[s] += (r * r + j * j + u * u + v * v) / 2;
        if (++s == 960) s = 0;
    }
    a->slots += n / 960;
    if (a->slots < 120) return 0;
    float tr = 0, ti = 0, best = 0;                     /* a steady tone is alike everywhere: taken out */
    for (int i = 0; i < 960; i++) { tr += a->re[i]; ti += a->im[i]; }
    tr *= 49.0f / 960; ti *= 49.0f / 960;
    for (int o = 0; o < 960; o++) {
        float r = -tr, j = -ti, p = 0;
        for (int k = 0; k < 7; k++) {
            int at = o + (k ? 140 + 137 * (k - 1) : 3);
            for (int i = 0; i < 7; i++, at++) { const int q = at % 960; r += a->re[q]; j += a->im[q]; p += a->pw[q]; }
        }
        const float c = (r * r + j * j) / (p * p + 1e-9f);
        if (c > best) best = c;
    }
    best = sqrtf(best) * 960 / (960 - 49);
    memset(a->re, 0, sizeof(a->re)); memset(a->im, 0, sizeof(a->im)); memset(a->pw, 0, sizeof(a->pw));
    a->slots = 0; a->copy = best > 1 ? 1 : best; a->readings++;
    return 1;
}
