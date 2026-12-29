#ifdef __riscv
#pragma GCC optimize("O2")                  /* a module is built for size; this is all inner loops */
#endif
#include "nvoice.h"
#include "nv_dot.h"
#include "nv_math.h"

#include <math.h>
#include <string.h>

/* ---- the file ------------------------------------------------------------

   "LSNV", version, 16 numbers, then the arrays in the order nv_init() reads
   them, each at a multiple of 16 bytes. A matrix is int8 [rows][taps][in],
   in padded to 16, then a float scale and a float bias for every row. */

enum { H_MAGIC, H_VERSION, H_BYTES, H_LOCAL, H_VOCAB, H_DH, H_DK, H_DN, H_DTOK, H_DMAX, H_AH, H_AK, H_ATN, H_AFN, H_C, H_BLOCKS, H_COUNT = 20 };
#define MAGIC   0x564E534Cu
#define VERSION 1
#define MELS    100
#define FR      8                       /* frames in one step */
#define KMAX    7
#define STACK   6
#define DEC     4

typedef struct { const int8_t *w; const float *scale, *bias; int out, in, pad, taps; } mat_t;
typedef struct { mat_t c0, c1; const float *gain; } res_t;
typedef struct { const float *dw_w, *dw_b, *n_w, *n_b, *gamma; mat_t p1, p2; } dec_t;

/* Frames [base, have) of one layer's output. */
typedef struct { float *x; nv_act_t *q; float *s; int w, pad, cap, base, have; } buf_t;

/* One conv: next is the frame it makes next. */
typedef struct { int next; } at_t;

#define NFFT  512
#define NBINS (NFFT / 2 + 1)
#define TABLE 1024
#define HARM  80
#define HB    40
#define NB    24
#define HB_PAD ((HB + 15) & ~15)
#define MPB   513
#define CURVE 1024                      /* steps of an activation's table from -CURVE_TO to CURVE_TO */
#define CURVE_TO 12.0f
#define MIDDLE 190.0f                   /* Hz, where the voices speak */
#define NOISE 2048                      /* random numbers kept, in pairs */

#ifndef nv_unit
int nv_unit;
#endif
int nv_unit_of_chip(void)
{
#if defined(NV_HAS_R1) || defined(NV_HAS_R3)
    /* The chip's own fuses, EFUSE_RD_MAC_SYS_2_REG: the same place in both.
       A revision nobody knows yet gets plain C. */
    const uint32_t r = *(const volatile uint32_t *)0x5012D04Cu, major = (r >> 4 & 3) | (r >> 21 & 4);
#ifdef NV_HAS_R1
    if (major == 1) return 1;
#endif
#ifdef NV_HAS_R3
    if (major == 3) return 3;
#endif
#endif
    return 0;
}
int nv_unit_test(int unit, int cases, int16_t *room, int spoil)
{
    int16_t *a = room, *b = room + 272;
    uint32_t r = 7;
    int wrong = 0;
    if (!unit || unit != nv_unit_of_chip()) return -1;
    for (int k = 0; k < cases; k++) {
        const int n = 16 + (k & 15) * 16;
        for (int i = 0; i < 272; i++) {
            r = r * 1664525u + 1013904223u;
            a[i] = k < 64 ? (int16_t)(k & 16 ? 0x7F7F : 0x8181) : (int16_t)(r >> 16);
            b[i] = k < 64 ? (int16_t)(k & 32 ? 32767 : -32767) : (int16_t)(r >> 8);
        }
        const int32_t s = nv_dot_by(unit, (const int8_t *)a, b, n) + (spoil ? 1 : 0);
        const float f = nv_dot16_by(unit, a, b, n) + (spoil ? 32768.0f : 0.0f);
        wrong += s != nv_dot_c((const int8_t *)a, b, n) || f != nv_dot16_c(a, b, n);
    }
    return wrong;
}
int nv_spoil;                           /* for tests: the check in nv_init() has to fail */
#ifdef NV_PROF
uint32_t nv_prof[16];
static inline uint32_t nv_cycles(void) { uint32_t c = 0;
#ifdef __riscv
    __asm__ volatile("csrr %0, cycle" : "=r"(c));
#endif
    return c; }
#define PROF_START uint32_t prof_ = nv_cycles()
#define PROF(i) do { const uint32_t now_ = nv_cycles(); nv_prof[i] += now_ - prof_; prof_ = now_; } while (0)
#else
#define PROF_START
#define PROF(i)
#endif

struct nv {
    const uint32_t *h;
    const float *d_emb, *a_emb, *theta, *n_w, *n_b;
    mat_t d_proj, d_out, a_proj, f_proj, a_out, d_in, head;
    res_t d_res[STACK], t_res[STACK], f_res[STACK];
    dec_t dec[DEC];
    int8_t *hot;
    size_t hot_len;

    /* sounds */
    uint8_t ids[NV_IDS_MAX];
    int16_t dur[NV_IDS_MAX];
    int n, T, phase, layer, half, at, q_done;
    float top;
    nv_style_t how;
    bool styled;
    float slower;
    float *tx, *tm, *tf;                /* [n][H], and the frame projection of the sound in work */
    nv_act_t *tq, *pq;
    float *ts;
    int f_tok, f_in;                    /* sound and frame within it that the next frame belongs to */

    /* frames */
    buf_t fx[STACK + 1], fm[STACK], mel, dy[DEC + 1], ctl;
    at_t src, c0[STACK], c1[STACK], out, din, db[DEC], hd;
    float *row;                         /* FR rows of scratch */
    float *t1, *t2;
    nv_act_t *tq1;

    /* waveform */
    int t;
    float *fft, *tab, *acc, *win, *evened, *hpos, *npos, *turns;
    int16_t *phase_of;                  /* [bin][band]: the phase one band alone gives there */
    float phase_scale;
    float *silu_of, *gelu_of;           /* [CURVE + 2] */
    int16_t *noise;                     /* [NOISE][2], times 5000 */
    float f0[2], amp[HARM], th[HARM], mel_scale;
    uint64_t turn;
    uint32_t rnd;

    nv_pcm_fn pcm;
    void *ctx;
    void (*tap)(int, const float *, void *);
    void *tap_ctx;
    nv_stats_t st;
    uint32_t macs;
};

typedef struct { const uint8_t *p, *end; bool bad; } rd_t;
static const void *take(rd_t *r, size_t n)
{
    const uint8_t *p = r->p;
    n = (n + 15) & ~(size_t)15;
    if (r->bad || (size_t)(r->end - p) < n) { r->bad = true; return NULL; }
    r->p += n;
    return p;
}
static const float *take_f(rd_t *r, int n) { return take(r, (size_t)n * 4); }
static mat_t take_m(rd_t *r, int out, int in, int taps)
{
    mat_t m = { .out = out, .in = in, .pad = (in + 15) & ~15, .taps = taps };
    m.w = take(r, (size_t)out * (size_t)(m.pad * taps));
    m.scale = take_f(r, out);
    m.bias = take_f(r, out);
    return m;
}
static void take_res(rd_t *r, res_t *b, int n, int h, int k)
{
    for (int i = 0; i < n; i++) {
        b[i].c0 = take_m(r, h, h, k);
        b[i].c1 = take_m(r, h, h, k);
        b[i].gain = take_f(r, 1);
    }
}

static bool head_ok(const uint32_t *h, size_t len)
{
    return len >= H_COUNT * 4 && !((uintptr_t)h & 15) && h[H_MAGIC] == MAGIC && h[H_VERSION] == VERSION && h[H_BYTES] == len &&
           h[H_LOCAL] < 2 && h[H_VOCAB] && h[H_VOCAB] < 256 && h[H_DH] && h[H_DH] <= 256 && h[H_AH] && h[H_AH] <= 256 &&
           (h[H_DK] & 1) && h[H_DK] <= KMAX && (h[H_AK] & 1) && h[H_AK] <= KMAX && h[H_DN] <= STACK && h[H_ATN] <= STACK &&
           h[H_AFN] <= STACK && h[H_C] && h[H_C] <= 256 && h[H_BLOCKS] <= DEC && h[H_DTOK] && h[H_DMAX] && h[H_DMAX] < 1000;
}

typedef struct { uint8_t *p, *end; bool dry, bad; size_t used; } al_t;
static void *cut(al_t *a, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    a->used += n;
    if (a->dry) return NULL;
    if (a->bad || (size_t)(a->end - a->p) < n) { a->bad = true; return NULL; }
    void *p = a->p;
    a->p += n;
    memset(p, 0, n);
    return p;
}
static void cut_buf(al_t *a, buf_t *b, int w, bool q)
{
    const int pad = (w + 15) & ~15, cap = 2 * FR + 2 * KMAX;
    buf_t n = { .w = w, .pad = pad, .cap = cap };
    n.x = cut(a, (size_t)cap * (size_t)w * 4);
    n.q = q ? cut(a, (size_t)cap * (size_t)pad * sizeof(nv_act_t)) : NULL;
    n.s = q ? cut(a, (size_t)cap * 4) : NULL;
    if (b) *b = n;
}
/* v NULL: only count. */
#define CUT(field, n) do { void *p_ = cut(a, n); if (v) v->field = p_; } while (0)
static void cut_all(nv_t *v, const uint32_t *h, al_t *a)
{
    const int dh = (int)h[H_DH], ah = (int)h[H_AH], c = (int)h[H_C], m = dh > ah ? dh : ah;
    CUT(tx, (size_t)NV_IDS_MAX * (size_t)m * 4);
    CUT(tm, (size_t)NV_IDS_MAX * (size_t)m * 4);
    CUT(tq, (size_t)NV_IDS_MAX * (size_t)((m + 15) & ~15) * sizeof(nv_act_t));
    CUT(ts, NV_IDS_MAX * 4);
    CUT(pq, (size_t)FR * (size_t)((m + 3 + 15) & ~15) * sizeof(nv_act_t));
    CUT(tf, (size_t)ah * 4);
    for (unsigned i = 0; i <= h[H_AFN]; i++) cut_buf(a, v ? &v->fx[i] : NULL, ah, true);
    for (unsigned i = 0; i < h[H_AFN]; i++) cut_buf(a, v ? &v->fm[i] : NULL, ah, true);
    cut_buf(a, v ? &v->mel : NULL, MELS, true);
    for (unsigned i = 0; i <= h[H_BLOCKS]; i++) cut_buf(a, v ? &v->dy[i] : NULL, c, false);
    cut_buf(a, v ? &v->ctl : NULL, NV_CTL, false);
    CUT(row, (size_t)FR * 4 * (size_t)(2 * c > 256 ? 2 * c : 256));
    CUT(t1, (size_t)FR * 4 * (size_t)(2 * c));
    CUT(t2, (size_t)FR * 4);
    CUT(tq1, (size_t)FR * (size_t)((2 * c + 15) & ~15) * sizeof(nv_act_t));
    CUT(fft, TABLE * 4);
    CUT(tab, 2 * (TABLE + 3) * 4);
    CUT(acc, NFFT * 4);
    CUT(win, NFFT * 4);
    CUT(hpos, MPB * 4);
    CUT(npos, NBINS * 4);
    CUT(evened, NV_HOP * 4);
    CUT(turns, TABLE * 4);
    CUT(phase_of, MPB * HB_PAD * sizeof(int16_t));
    CUT(silu_of, (CURVE + 2) * 4);
    CUT(gelu_of, (CURVE + 2) * 4);
    CUT(noise, NOISE * 2 * sizeof(int16_t));
#undef CUT
}

size_t nv_mem(const void *voice, size_t len)
{
    const uint32_t *h = voice;
    if (!head_ok(h, len)) return 0;
    al_t a = { .dry = true };
    cut_all(NULL, h, &a);
    return a.used + ((sizeof(nv_t) + 15) & ~(size_t)15);
}

static float mel_of(float f) { return nv_log(1.0f + f / 700.0f); }
static void band_places(float *pos, int bins, float nfft, int bands)
{
    const float top = mel_of(NV_RATE / 2.0f);
    for (int i = 0; i < bins; i++) {
        const float p = mel_of((float)i * NV_RATE / nfft) / top * (float)(bands - 1);
        pos[i] = p > (float)(bands - 1) ? (float)(bands - 1) : p;
    }
}

static void phases_of_bands(nv_t *v);
static void white(uint32_t frame, uint32_t bin, float *re, float *im);

nv_t *nv_init(const void *voice, size_t len, void *mem, size_t mem_len, void *hot, size_t hot_len)
{
    const uint32_t *h = voice;
    if (!head_ok(h, len) || !mem || ((uintptr_t)mem & 15) || mem_len < nv_mem(voice, len)) return NULL;
    al_t a = { .p = mem, .end = (uint8_t *)mem + mem_len };
    nv_t *v = cut(&a, sizeof(nv_t));
    cut_all(v, h, &a);
    if (a.bad) return NULL;
    v->h = h;
    nv_hot(v, hot, hot_len);
#ifndef nv_unit
    /* The vector unit speaks only after it has done the sums of plain C. */
    nv_unit = nv_unit_test(nv_unit_of_chip(), 128, (int16_t *)v->acc, nv_spoil) == 0 ? nv_unit_of_chip() : 0;
#endif

    rd_t r = { (const uint8_t *)voice + H_COUNT * 4, (const uint8_t *)voice + len, false };
    const int voc = (int)h[H_VOCAB], dh = (int)h[H_DH], ah = (int)h[H_AH], c = (int)h[H_C];
    v->d_emb = take_f(&r, voc * dh);
    v->d_proj = take_m(&r, dh, dh + 3, 1);
    take_res(&r, v->d_res, (int)h[H_DN], dh, (int)h[H_DK]);
    v->d_out = take_m(&r, 1, dh, 1);
    v->a_emb = take_f(&r, voc * ah);
    v->a_proj = take_m(&r, ah, ah + 2, 1);
    take_res(&r, v->t_res, (int)h[H_ATN], ah, (int)h[H_AK]);
    v->f_proj = take_m(&r, ah, ah + 3, 1);
    take_res(&r, v->f_res, (int)h[H_AFN], ah, (int)h[H_AK]);
    v->a_out = take_m(&r, MELS, ah, 1);
    v->d_in = take_m(&r, c, MELS, 3);
    for (unsigned i = 0; i < h[H_BLOCKS]; i++) {
        dec_t *b = &v->dec[i];
        b->dw_w = take_f(&r, 5 * c);    /* [tap][channel] */
        b->dw_b = take_f(&r, c);
        b->n_w = take_f(&r, c);
        b->n_b = take_f(&r, c);
        b->p1 = take_m(&r, 2 * c, c, 1);
        b->p2 = take_m(&r, c, 2 * c, 1);
        b->gamma = take_f(&r, c);
    }
    v->n_w = take_f(&r, c);
    v->n_b = take_f(&r, c);
    v->head = take_m(&r, NV_CTL, c, 1);
    v->theta = take_f(&r, HARM);
    if (r.bad || r.p != r.end) return NULL;

    for (int i = 0; i < TABLE / 2; i++) nv_turn((float)i / TABLE, &v->turns[2 * i + 1], &v->turns[2 * i]);
    for (int i = 0; i < NFFT; i++) { float s_, c_; nv_turn((float)i / NFFT, &s_, &c_); v->win[i] = 0.5f - 0.5f * c_; }
    for (int i = 0; i < NV_HOP; i++) v->evened[i] = 1.0f / (v->win[i] * v->win[i] + v->win[i + NV_HOP] * v->win[i + NV_HOP]);
    band_places(v->hpos, MPB, TABLE, HB);
    nv_style(v, NULL);
    v->mel_scale = (float)(HB - 1) / mel_of(NV_RATE / 2.0f);
    phases_of_bands(v);
    for (int i = 0; i < CURVE + 2; i++) {
        const float x = ((float)i - CURVE / 2) * (2 * CURVE_TO / CURVE);
        v->silu_of[i] = x / (1.0f + nv_exp(-x));
        v->gelu_of[i] = nv_gelu(x);
    }
    for (int i = 0; i < NOISE; i++) {
        float re, im;
        white(7, (uint32_t)i, &re, &im);
        v->noise[2 * i] = (int16_t)nv_lrint(re * 5000.0f);      /* the largest of these is below 6.5 */
        v->noise[2 * i + 1] = (int16_t)nv_lrint(im * 5000.0f);
    }
    v->phase = -1;
    return v;
}

/* ---- layers -------------------------------------------------------------- */

/* x to whole numbers with one scale; returns it. Four at a time: the result of
   a float instruction comes a few cycles later. */
static float quant(const float *x, nv_act_t *q, int n)
{
    float m0 = 1e-9f, m1 = m0, m2 = m0, m3 = m0;
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        m0 = nv_max(m0, fabsf(x[i])); m1 = nv_max(m1, fabsf(x[i + 1]));
        m2 = nv_max(m2, fabsf(x[i + 2])); m3 = nv_max(m3, fabsf(x[i + 3]));
    }
    for (; i < n; i++) m0 = nv_max(m0, fabsf(x[i]));
    const float top = nv_max(nv_max(m0, m1), nv_max(m2, m3)), k = NV_ACT_MAX / top;
    for (i = 0; i + 4 <= n; i += 4) {
        const float a = x[i] * k, b = x[i + 1] * k, c = x[i + 2] * k, d = x[i + 3] * k;
        const int32_t ai = nv_lrint(a), bi = nv_lrint(b), ci = nv_lrint(c), di = nv_lrint(d);
        q[i] = (nv_act_t)ai; q[i + 1] = (nv_act_t)bi; q[i + 2] = (nv_act_t)ci; q[i + 3] = (nv_act_t)di;
    }
    for (; i < n; i++) q[i] = (nv_act_t)nv_lrint(x[i] * k);
    return top * (1.0f / NV_ACT_MAX);
}

#ifdef NV_ACT8
static float quant16(const float *x, int16_t *q, int n)
{
    float top = 1e-9f;
    for (int i = 0; i < n; i++) top = nv_max(top, fabsf(x[i]));
    for (int i = 0; i < n; i++) q[i] = (int16_t)nv_lrint(x[i] * (32767.0f / top));
    return top / 32767.0f;
}
#else
#define quant16 quant
#endif

/* n frames at once, so that weights are fetched once for all of them. in[f][k]
   may be NULL: a frame of zeros. */
static void mul(nv_t *v, const mat_t *m, const nv_act_t *const in[FR][KMAX], const float s[FR][KMAX], int n, float *out, int stride)
{
    const int line = m->pad * m->taps;
    int tile = v->hot_len ? (int)(v->hot_len / (size_t)line) : m->out;
    if (tile < 1) tile = m->out;
    for (int r0 = 0; r0 < m->out; r0 += tile) {
        const int r1 = r0 + tile < m->out ? r0 + tile : m->out;
        const int8_t *w = m->w + (size_t)r0 * (size_t)line;
        if (v->hot && v->hot_len >= (size_t)line) { memcpy(v->hot, w, (size_t)(r1 - r0) * (size_t)line); w = v->hot; }
        for (int f = 0; f < n; f++)
            for (int r = r0; r < r1; r++) {
                const int8_t *wr = w + (r - r0) * line;
                float a = 0;
                for (int k = 0; k < m->taps; k++)
                    if (in[f][k]) a += s[f][k] * (float)nv_dot(wr + k * m->pad, in[f][k], m->pad);
                out[f * stride + r] = m->bias[r] + m->scale[r] * a;
            }
    }
    v->macs += (uint32_t)(n * m->out * m->in * m->taps);
}

/* A single line in float, for what runs once per sound. */
static void mul_f(const mat_t *m, const float *x, const float *more, int n_more, float *out)
{
    for (int r = 0; r < m->out; r++) {
        const int8_t *w = m->w + (size_t)r * (size_t)m->pad;
        const int n = m->in - n_more;
        float a = 0;
        for (int i = 0; i < n; i++) a += x[i] * (float)w[i];
        for (int i = 0; i < n_more; i++) a += more[i] * (float)w[n + i];
        out[r] = m->bias[r] + m->scale[r] * a;
    }
}

/* Straight lines between the points of a table, off by less than 4e-5. */
static void curve(const float *of, float *x, int n)
{
    for (int i = 0; i < n; i++) {
        const float p = (x[i] + CURVE_TO) * (CURVE / (2 * CURVE_TO));
        if (p >= CURVE) continue;                       /* there it is x itself */
        const int k = p > 0 ? (int)p : 0;
        const float a = of[k], f = p > 0 ? p - (float)k : 0;
        x[i] = a + (of[k + 1] - a) * f;
    }
}
static void norm(float *y, const float *w, const float *b, int n)
{
    float mu = 0, var = 0;
    for (int i = 0; i < n; i++) mu += y[i];
    mu /= (float)n;
    for (int i = 0; i < n; i++) var += (y[i] - mu) * (y[i] - mu);
    const float k = 1.0f / sqrtf(var / (float)n + 1e-5f);
    for (int i = 0; i < n; i++) y[i] = (y[i] - mu) * k * w[i] + b[i];
}

/* ---- sounds: durations, and what each sound contributes to its frames ---- */

static int sounds_width(const nv_t *v) { return (int)(v->phase == 0 ? v->h[H_DH] : v->h[H_AH]); }

static void sounds_start(nv_t *v)
{
    v->top = (float)v->h[H_DMAX];
    if (v->phase == 1 && !v->h[H_LOCAL]) { v->top = 1; for (int i = 0; i < v->n; i++) if (v->dur[i] > v->top) v->top = v->dur[i]; }
    v->layer = -1;
    v->half = v->at = v->q_done = 0;
}

/* Every sound's own row, with where it is and how long the text is, or it. */
static void sounds_first(nv_t *v)
{
    const bool local = v->h[H_LOCAL];
    const int w = sounds_width(v), n = v->n, m = n - v->at < FR ? n - v->at : FR, extra = v->phase ? 2 : 3, pad = (w + extra + 15) & ~15;
    const nv_act_t *in[FR][KMAX];
    float s[FR][KMAX], *row = v->row;
    for (int f = 0; f < m; f++) {
        const int i = v->at + f;
        const float place = local || n < 2 ? 0 : (float)i / (float)(n - 1);
        memcpy(row, (v->phase ? v->a_emb : v->d_emb) + v->ids[i] * w, (size_t)w * 4);
        row[w] = place;
        row[w + 1] = v->phase ? nv_log1p((float)v->dur[i]) / nv_log1p(v->top) : local ? 0 : nv_log1p((float)n) / nv_log1p((float)v->h[H_DTOK]);
        if (extra > 2) row[w + 2] = 1;
        s[f][0] = quant(row, v->pq + f * pad, w + extra);
        in[f][0] = v->pq + f * pad;
    }
    mul(v, v->phase ? &v->a_proj : &v->d_proj, in, s, m, v->tx + v->at * w, w);
    if ((v->at += m) == n) v->layer = v->at = 0;
}

static void sounds_done(nv_t *v)
{
    const int w = sounds_width(v);
    if (v->phase == 0) {
        v->T = 0;
        for (int i = 0; i < v->n; i++) {
            float d;
            mul_f(&v->d_out, v->tx + i * w, NULL, 0, &d);
            d = nv_exp(d);
            if (v->styled && v->how.even > 0) d = nv_exp(nv_log(d < 1 ? 1 : d) * (1 - v->how.even) + 1.7f * v->how.even);
            d = nv_round((d < 1 ? 1 : d) * v->slower);
            v->dur[i] = (int16_t)(d < 1 ? 1 : d > (float)v->h[H_DMAX] ? (float)v->h[H_DMAX] : d);
            v->T += v->dur[i];
        }
        v->st.frames = v->T;
        v->phase = 1;
        sounds_start(v);
    } else {
        v->phase = 2;
        v->f_tok = v->f_in = 0;
        mul_f(&v->f_proj, v->tx, (float[3]){ 0, 0, 0 }, 3, v->tf);
    }
}

static void sounds_step(nv_t *v)
{
    const int w = sounds_width(v), pad = (w + 15) & ~15, n = v->n;
    const int layers = (int)(v->phase ? v->h[H_ATN] : v->h[H_DN]), k = (int)(v->phase ? v->h[H_AK] : v->h[H_DK]);
    if (v->layer < 0) { sounds_first(v); return; }
    if (v->layer == layers) { sounds_done(v); return; }
    const res_t *b = (v->phase ? v->t_res : v->d_res) + v->layer;
    const float *src = v->half ? v->tm : v->tx;
    for (; v->q_done < n && v->q_done < v->at + FR + k / 2; v->q_done++)
        v->ts[v->q_done] = quant(src + v->q_done * w, v->tq + v->q_done * pad, w);
    const nv_act_t *in[FR][KMAX];
    float s[FR][KMAX];
    const int m = n - v->at < FR ? n - v->at : FR;
    for (int f = 0; f < m; f++)
        for (int j = 0; j < k; j++) {
            const int i = v->at + f + j - k / 2;
            in[f][j] = i < 0 || i >= n ? NULL : v->tq + i * pad;
            s[f][j] = i < 0 || i >= n ? 0 : v->ts[i];
        }
    if (!v->half) {
        float *o = v->tm + v->at * w;
        mul(v, &b->c0, in, s, m, o, w);
        curve(v->silu_of, o, m * w);
    } else {
        mul(v, &b->c1, in, s, m, v->row, w);
        for (int i = 0; i < m * w; i++) v->tx[v->at * w + i] += b->gain[0] * v->row[i];
    }
    if ((v->at += m) == n) {
        v->at = v->q_done = 0;
        if (v->half) v->layer++;
        v->half ^= 1;
    }
}

/* ---- frames: a chain of layers, each with the few frames it needs -------- */

static float *fr(const buf_t *b, int t) { return b->x + (t - b->base) * b->w; }
static nv_act_t *frq(const buf_t *b, int t) { return b->q + (t - b->base) * b->pad; }

/* How many frames a layer can make now: its input must reach `right` further,
   its output must have room once frames before `keep` are gone. */
static int can(const nv_t *v, const buf_t *in, int right, int next, const buf_t *out, int keep)
{
    int n = (in->have == v->T ? v->T : in->have - right) - next;
    if (n > FR) n = FR;
    if (out) {
        const int gone = keep > out->base ? (keep < out->have ? keep : out->have) : out->base;
        const int room = out->cap - (out->have - gone);
        if (n > room) n = room;
    }
    return n;
}
static void drop(buf_t *b, int keep)
{
    if (keep > b->have) keep = b->have;
    const int d = keep - b->base, left = b->have - keep;
    if (d <= 0) return;
    memmove(b->x, b->x + d * b->w, (size_t)(left * b->w) * 4);
    if (b->q) { memmove(b->q, b->q + d * b->pad, (size_t)(left * b->pad) * sizeof(nv_act_t)); memmove(b->s, b->s + d, (size_t)left * 4); }
    b->base = keep;
}
static void added(buf_t *b, int n)
{
    if (b->q) for (int t = b->have; t < b->have + n; t++) b->s[t - b->base] = quant(fr(b, t), frq(b, t), b->w);
    b->have += n;
}
static void taps(const nv_t *v, const buf_t *b, int t, int k, int n, bool edge, const nv_act_t *in[FR][KMAX], float s[FR][KMAX])
{
    for (int f = 0; f < n; f++)
        for (int j = 0; j < k; j++) {
            int i = t + f + j - k / 2;
            if (edge) i = i < 0 ? 0 : i >= v->T ? v->T - 1 : i;     /* the decoder repeats the end, the front has silence there */
            in[f][j] = i < 0 || i >= v->T ? NULL : frq(b, i);
            s[f][j] = i < 0 || i >= v->T ? 0 : b->s[i - b->base];
        }
}
static int imin(int a, int b) { return a < b ? a : b; }

static void make_source(nv_t *v, buf_t *o, int n)
{
    const mat_t *p = &v->f_proj;
    const bool local = v->h[H_LOCAL];
    for (int f = 0; f < n; f++, v->src.next++) {
        const int d = v->dur[v->f_tok];
        const float more[3] = {
            local || v->T < 2 ? 0 : (float)v->src.next / (float)(v->T - 1),
            local || v->n < 2 ? 0 : (float)v->f_tok / (float)(v->n - 1),
            d < 2 ? 0 : (float)v->f_in / (float)(d - 1),
        };
        float *x = o->x + (o->have + f - o->base) * o->w;
        for (int r = 0; r < p->out; r++) {
            const int8_t *w = p->w + r * p->pad + p->in - 3;
            x[r] = v->tf[r] + p->scale[r] * (more[0] * w[0] + more[1] * w[1] + more[2] * w[2]);
        }
        if (++v->f_in == d && ++v->f_tok < v->n) {
            v->f_in = 0;
            mul_f(p, v->tx + v->f_tok * p->out, (float[3]){ 0, 0, 0 }, 3, v->tf);
        }
    }
    added(o, n);
}

static void make_decoder(nv_t *v, int i, int n)
{
    const dec_t *b = &v->dec[i];
    const buf_t *x = &v->dy[i];
    buf_t *o = &v->dy[i + 1];
    const int c = x->w, t0 = v->db[i].next;
    const nv_act_t *in[FR][KMAX];
    float s[FR][KMAX];
    for (int f = 0; f < n; f++) {
        float *y = v->row + f * c;
        const float *a[5], *w = b->dw_w;
        for (int k = 0; k < 5; k++) {
            const int i_ = t0 + f + k - 3;
            a[k] = fr(x, i_ < 0 ? 0 : i_ >= v->T ? v->T - 1 : i_);
        }
        for (int j = 0; j < c; j++)
            y[j] = b->dw_b[j] + a[0][j] * w[j] + a[1][j] * w[c + j] + (a[2][j] * w[2 * c + j] + a[3][j] * w[3 * c + j]) + a[4][j] * w[4 * c + j];
        norm(y, b->n_w, b->n_b, c);
        in[f][0] = v->tq1 + f * b->p1.pad;
        s[f][0] = quant(y, v->tq1 + f * b->p1.pad, c);
    }
    mul(v, &b->p1, in, s, n, v->t1, 2 * c);
    curve(v->gelu_of, v->t1, n * 2 * c);
    memset(v->tq1, 0, (size_t)(n * b->p2.pad) * sizeof(nv_act_t));
    for (int f = 0; f < n; f++) {
        in[f][0] = v->tq1 + f * b->p2.pad;
        s[f][0] = quant(v->t1 + f * 2 * c, v->tq1 + f * b->p2.pad, 2 * c);
    }
    mul(v, &b->p2, in, s, n, v->row, c);
    memset(v->tq1, 0, (size_t)(n * b->p2.pad) * sizeof(nv_act_t));
    for (int f = 0; f < n; f++) {
        const float *a = fr(x, t0 + f);
        float *y = o->x + (o->have + f - o->base) * c;
        for (int j = 0; j < c; j++) y[j] = a[j] + b->gamma[j] * v->row[f * c + j];
    }
    v->db[i].next += n;
    added(o, n);
}

static bool wave_step(nv_t *v);

/* The layer nearest the output that has a full step of work goes first; at the
   ends, and when the beginning is stuck, whatever there is. */
static int frames_step(nv_t *v)
{
    const int k = (int)v->h[H_AK], half = k / 2, fn = (int)v->h[H_AFN], dn = (int)v->h[H_BLOCKS];
    const nv_act_t *in[FR][KMAX];
    float s[FR][KMAX];
    for (int any = 0; any < 2; any++) {
#define READY(from) (n > 0 && (any || n == FR || (from)->have == v->T))
        int n;
        if (v->ctl.have > v->t) { v->st.part = 3; if (!wave_step(v)) return NV_E_STOPPED; return v->t == v->T ? NV_DONE : NV_MORE; }

        v->st.part = 2;
        n = can(v, &v->dy[dn], 0, v->hd.next, &v->ctl, v->t);
        if (READY(&v->dy[dn])) {
            buf_t *x = &v->dy[dn];
            drop(&v->ctl, v->t);
            for (int f = 0; f < n; f++) {
                float *y = v->row + f * x->w;
                memcpy(y, fr(x, v->hd.next + f), (size_t)x->w * 4);
                norm(y, v->n_w, v->n_b, x->w);
                mul_f(&v->head, y, NULL, 0, v->ctl.x + (v->ctl.have + f - v->ctl.base) * NV_CTL);
            }
            v->hd.next += n;
            added(&v->ctl, n);
            return NV_MORE;
        }
        for (int i = dn - 1; i >= 0; i--) {
            const int keep = i + 1 < dn ? v->db[i + 1].next - 3 : v->hd.next;
            n = can(v, &v->dy[i], 1, v->db[i].next, &v->dy[i + 1], keep);
            if (READY(&v->dy[i])) { drop(&v->dy[i + 1], keep); make_decoder(v, i, n); return NV_MORE; }
        }
        {
            const int keep = dn ? v->db[0].next - 3 : v->hd.next;
            n = can(v, &v->mel, 1, v->din.next, &v->dy[0], keep);
            if (READY(&v->mel)) {
                buf_t *o = &v->dy[0];
                drop(o, keep);
                taps(v, &v->mel, v->din.next, 3, n, true, in, s);
                mul(v, &v->d_in, in, s, n, o->x + (o->have - o->base) * o->w, o->w);
                v->din.next += n;
                added(o, n);
                return NV_MORE;
            }
        }

        v->st.part = 1;
        n = can(v, &v->fx[fn], 0, v->out.next, &v->mel, v->din.next - 1);
        if (READY(&v->fx[fn])) {
            buf_t *o = &v->mel;
            drop(o, v->din.next - 1);
            taps(v, &v->fx[fn], v->out.next, 1, n, false, in, s);
            float *y = o->x + (o->have - o->base) * MELS;
            mul(v, &v->a_out, in, s, n, y, MELS);
            for (int i = 0; i < n * MELS; i++) y[i] = (y[i] + 4.0f) * 0.25f;
            v->out.next += n;
            added(o, n);
            return NV_MORE;
        }
        for (int i = fn - 1; i >= 0; i--) {
            const int keep = i + 1 < fn ? imin(v->c0[i + 1].next - half, v->c1[i + 1].next) : v->out.next;
            n = can(v, &v->fm[i], half, v->c1[i].next, &v->fx[i + 1], keep);
            if (READY(&v->fm[i])) {
                buf_t *o = &v->fx[i + 1];
                drop(o, keep);
                taps(v, &v->fm[i], v->c1[i].next, k, n, false, in, s);
                mul(v, &v->f_res[i].c1, in, s, n, v->row, o->w);
                for (int f = 0; f < n; f++) {
                    const float *a = fr(&v->fx[i], v->c1[i].next + f);
                    float *y = o->x + (o->have + f - o->base) * o->w;
                    for (int j = 0; j < o->w; j++) y[j] = a[j] + v->f_res[i].gain[0] * v->row[f * o->w + j];
                }
                v->c1[i].next += n;
                added(o, n);
                return NV_MORE;
            }
            n = can(v, &v->fx[i], half, v->c0[i].next, &v->fm[i], v->c1[i].next - half);
            if (READY(&v->fx[i])) {
                buf_t *o = &v->fm[i];
                drop(o, v->c1[i].next - half);
                taps(v, &v->fx[i], v->c0[i].next, k, n, false, in, s);
                float *y = o->x + (o->have - o->base) * o->w;
                mul(v, &v->f_res[i].c0, in, s, n, y, o->w);
                curve(v->silu_of, y, n * o->w);
                v->c0[i].next += n;
                added(o, n);
                return NV_MORE;
            }
        }
        {
            buf_t *o = &v->fx[0];
            const int keep = fn ? imin(v->c0[0].next - half, v->c1[0].next) : v->out.next;
            drop(o, keep);
            n = imin(imin(FR, v->T - v->src.next), o->cap - (o->have - o->base));
            if (n > 0) { make_source(v, o, n); return NV_MORE; }
        }
#undef READY
    }
    return NV_E_FILE;                   /* cannot happen: nothing ready and not at the end */
}

/* ---- waveform: 80 harmonics of the pitch, and shaped noise --------------- */

/* z[M] complex, M = 256 or 512: one pass of two if needed, then passes of four. */
static inline void cfft_(const float *turns, float *z, unsigned M, const float back)
{
    for (unsigned i = 1, j = 0; i < M; i++) {
        unsigned bit = M >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            const float a = z[2 * i], b = z[2 * i + 1];
            z[2 * i] = z[2 * j]; z[2 * i + 1] = z[2 * j + 1];
            z[2 * j] = a; z[2 * j + 1] = b;
        }
    }
    unsigned L = 1;
    if (M == 512) {
        for (float *a = z, *end = z + 2 * M; a < end; a += 4) {
            const float r = a[2], i = a[3];
            a[2] = a[0] - r; a[3] = a[1] - i;
            a[0] += r; a[1] += i;
        }
        L = 2;
    }
    for (; L < M; L *= 4) {
        const unsigned step = TABLE / 4 / L;
        for (unsigned k = 0; k < L; k++) {
            const float *w = turns + 2 * k * step, *ww = turns + 4 * k * step;
            const float c1 = w[0], s1 = back * w[1], c2 = ww[0], s2 = back * ww[1];
            for (float *a = z + 2 * k, *end = z + 2 * M; a < end; a += 8 * L) {
                float *b = a + 2 * L, *c = b + 2 * L, *d = c + 2 * L;
                const float br = c2 * b[0] - s2 * b[1], bi = c2 * b[1] + s2 * b[0];
                const float dr = c2 * d[0] - s2 * d[1], di = c2 * d[1] + s2 * d[0];
                const float p0 = a[0] + br, p1 = a[1] + bi, q0 = a[0] - br, q1 = a[1] - bi;
                const float er = c[0] + dr, ei = c[1] + di, fr_ = c[0] - dr, fi = c[1] - di;
                const float gr = c1 * er - s1 * ei, gi = c1 * ei + s1 * er;
                const float hr = c1 * fr_ - s1 * fi, hi = c1 * fi + s1 * fr_;
                a[0] = p0 + gr; a[1] = p1 + gi;
                c[0] = p0 - gr; c[1] = p1 - gi;
                b[0] = q0 - back * hi; b[1] = q1 + back * hr;
                d[0] = q0 + back * hi; d[1] = q1 - back * hr;
            }
        }
    }
}
static void cfft(const nv_t *v, float *z, unsigned M) { cfft_(v->turns, z, M, -1.0f); }
static void cfft_back(const nv_t *v, float *z, unsigned M) { cfft_(v->turns, z, M, 1.0f); }
/* Real transforms, spectrum packed: x[0] first bin, x[1] last, then pairs. */
static void rfft(const nv_t *v, float *x, unsigned n)
{
    const unsigned M = n / 2, step = 1024u / n;
    cfft(v, x, M);
    const float a0 = x[0], a1 = x[1];
    x[0] = a0 + a1; x[1] = a0 - a1;
    for (unsigned k = 1; k <= M / 2; k++) {
        const unsigned j = M - k;
        const float er = 0.5f * (x[2 * k] + x[2 * j]), ei = 0.5f * (x[2 * k + 1] - x[2 * j + 1]);
        const float dr = 0.5f * (x[2 * k] - x[2 * j]), di = 0.5f * (x[2 * k + 1] + x[2 * j + 1]);
        const float wr = v->turns[2 * k * step], wi = v->turns[2 * k * step + 1];
        const float tr = wr * di - wi * dr, ti = -wr * dr - wi * di;
        x[2 * k] = er + tr; x[2 * k + 1] = ei + ti;
        x[2 * j] = er - tr; x[2 * j + 1] = ti - ei;
    }
}
static void irfft(const nv_t *v, float *x, unsigned n)
{
    const unsigned M = n / 2, step = 1024u / n;
    const float a0 = x[0], a1 = x[1], g = 1.0f / (float)M;
    x[0] = 0.5f * (a0 + a1); x[1] = 0.5f * (a0 - a1);
    for (unsigned k = 1; k <= M / 2; k++) {
        const unsigned j = M - k;
        const float er = 0.5f * (x[2 * k] + x[2 * j]), ei = 0.5f * (x[2 * k + 1] - x[2 * j + 1]);
        const float dr = 0.5f * (x[2 * k] - x[2 * j]), di = 0.5f * (x[2 * k + 1] + x[2 * j + 1]);
        const float wr = v->turns[2 * k * step], wi = v->turns[2 * k * step + 1];
        const float or_ = dr * wr - di * wi, oi = dr * wi + di * wr;
        x[2 * k] = er - oi; x[2 * k + 1] = ei + or_;
        x[2 * j] = er + oi; x[2 * j + 1] = or_ - ei;
    }
    cfft_back(v, x, M);
    for (unsigned i = 0; i < n; i++) x[i] *= g;
}

static float band(const float *b, int n, float pos)
{
    int i = (int)pos;
    if (i > n - 2) i = n - 2;
    const float a = pos - (float)i;
    return b[i] * (1.0f - a) + b[i + 1] * a;
}
static uint64_t mix64(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
static void white(uint32_t frame, uint32_t bin, float *re, float *im)
{
    const uint64_t key = (7ull * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)frame << 20) ^ bin;
    const uint64_t a = mix64(key) >> 11, b = mix64(key ^ 0xD1B54A32D192ED03ull) >> 11;
    const uint64_t rest = (1ull << 53) - a;
    const float u = (float)(uint32_t)(a >> 21) * (1.0f / 4294967296.0f);
    const float r = sqrtf(-2.0f * (a < (1ull << 52) ? nv_log1p(-u) :
                                   nv_log(rest >> 32 ? (float)(uint32_t)(rest >> 21) * (1.0f / 4294967296.0f) : (float)(uint32_t)rest * (1.0f / 9007199254740992.0f))));
    float s, c;
    nv_turn((float)(uint32_t)(b >> 29) * (1.0f / 16777216.0f), &s, &c);
    *re = r * c;
    *im = r * s;
}
static float cubic(const float *row, unsigned i, float f)
{
    const float p0 = row[i], p1 = row[i + 1], p2 = row[i + 2], p3 = row[i + 3];
    return p1 + 0.5f * f * (p2 - p0 + f * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + f * (3.0f * (p1 - p2) + p3 - p0)));
}

static uint64_t turns_of(double x)
{
    const int whole = (int)x;
    x -= whole - (x < whole);
    const double hi = (double)(uint32_t)(x * 4294967296.0), lo = (x * 4294967296.0 - hi) * 4294967296.0;
    return (uint64_t)(uint32_t)hi << 32 | (lo >= 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)lo);
}

/* Samples of block b, between frames b and b + 1. */
static bool give(nv_t *v, int b)
{
    const float *t0 = v->tab + (b & 1) * (TABLE + 3), *t1 = v->tab + (~b & 1) * (TABLE + 3);
    const double f0 = v->f0[b & 1], f1 = v->f0[~b & 1];
    uint64_t inc = turns_of(f0 / NV_RATE);
    const uint64_t more = turns_of((f1 - f0) / ((double)NV_HOP * NV_RATE));
    float *o = v->row;
    for (int j = 0; j < NV_HOP; j++) {
        v->turn += inc;
        inc += more;
        const uint32_t p = (uint32_t)(v->turn >> 32), i = p >> 22;
        const float f = (float)(p & 0x3FFFFFu) * (1.0f / 4194304.0f), a = (float)j * (1.0f / NV_HOP);
        const float lo = cubic(t0, i, f);
        o[j] = lo + (cubic(t1, i, f) - lo) * a + v->acc[j] * v->evened[j];
    }
    return v->pcm(o, NV_HOP, v->ctx);
}

/* The minimum phase of an envelope is linear in its logarithm: what every band
   adds is worked out once, by the two transforms that would else run per frame. */
static void phases_of_bands(nv_t *v)
{
    float *x = v->fft, top = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int j = 0; j < HB; j++) {
            memset(x, 0, TABLE * 4);
            for (int i = 0; i < MPB; i++) {
                const float d = fabsf(v->hpos[i] - (float)j), a = d < 1 ? 1 - d : 0;
                x[i == 0 ? 0 : i == MPB - 1 ? 1 : 2 * i] = a;
            }
            irfft(v, x, TABLE);
            for (int i = 1; i < TABLE / 2; i++) x[i] *= 2;
            memset(x + TABLE / 2 + 1, 0, (TABLE / 2 - 1) * 4);
            rfft(v, x, TABLE);
            for (int i = 1; i < MPB - 1; i++) {
                if (!pass) top = fabsf(x[2 * i + 1]) > top ? fabsf(x[2 * i + 1]) : top;
                else v->phase_of[i * HB_PAD + j] = (int16_t)nv_lrint(x[2 * i + 1] / v->phase_scale);
            }
        }
        if (!pass) v->phase_scale = top / 32767.0f;
    }
}

static bool wave_step(nv_t *v)
{
    const int t = v->t;
    const float *c = fr(&v->ctl, t), *bands = c + 2, *nbands = c + 2 + HB;
    float *x = v->fft, *row = v->tab + (t & 1) * (TABLE + 3);
    PROF_START;
    if (v->tap) v->tap(t, c, v->tap_ctx);
    /* The melody around its middle, then where it lies; size moves the envelope. */
    const float f0 = v->styled ? MIDDLE * v->how.pitch * nv_exp((0.5f * c[0] + 0.0513f) * v->how.melody) : 200.0f * nv_exp(0.5f * c[0]);
    const float size = v->styled ? v->how.size : 1.0f, voiced = 1.0f / (1.0f + nv_exp(-c[1]));
    v->f0[t & 1] = f0;
    for (int k = 0; k < HARM; k++) {
        const float kf = f0 * (float)(k + 1);
        if (kf >= 0.95f * NV_RATE / 2) { v->amp[k] = 0; continue; }
        float pos = nv_log1p(kf * size * (1.0f / 700.0f)) * v->mel_scale;
        if (pos > HB - 1) pos = HB - 1;
        const float la = band(bands, HB, pos);
        float fade = (0.95f * NV_RATE / 2 - kf) * (1.0f / (0.05f * NV_RATE / 2));
        fade = fade < 0 ? 0 : fade > 1 ? 1 : fade;
        v->amp[k] = nv_exp(la < 4 ? la : 4) * fade * voiced;
    }
    PROF(0);
    /* Phases: the minimum phase that belongs to the envelope. The mean of the
       bands adds nothing to it and would only cost bits. */
    int16_t q[HB_PAD] __attribute__((aligned(16))) = { 0 };
    float flat[HB], mean = 0;
    for (int j = 0; j < HB; j++) mean += bands[j];
    mean *= 1.0f / HB;
    for (int j = 0; j < HB; j++) flat[j] = bands[j] - mean;
    const float qs = quant16(flat, q, HB) * v->phase_scale;
    for (int k = 0; k < HARM; k++) {
        if (v->amp[k] == 0) continue;
        float p = f0 * (float)(k + 1) * size * ((float)TABLE / NV_RATE);    /* below the last bin, or it is silent */
        if (p > MPB - 1.01f) p = MPB - 1.01f;
        const int i = (int)p;
        const int16_t *lo = v->phase_of + i * HB_PAD;
        const float a = nv_dot16(lo, q, HB_PAD), b = nv_dot16(lo + HB_PAD, q, HB_PAD);
        v->th[k] = (a + (b - a) * (p - (float)i)) * qs + v->theta[k];
    }
    PROF(1);
    /* One period of all harmonics together. */
    memset(x, 0, TABLE * 4);
    for (int k = 0; k < HARM; k++) {
        const float g = 0.5f * TABLE * v->amp[k];
        if (g == 0) continue;
        float s, c;
        nv_turn(v->th[k] * 0.159154943f, &s, &c);
        x[2 * k + 2] = g * s;
        x[2 * k + 3] = -g * c;
    }
    PROF(2);
    irfft(v, x, TABLE);
    PROF(3);
    row[0] = x[TABLE - 1];
    memcpy(row + 1, x, TABLE * 4);
    row[TABLE + 1] = x[0];
    row[TABLE + 2] = x[1];
    /* Noise: normal random numbers from a table, every frame by another way
       through it. */
#ifndef NV_WHITE_FRESH
    v->rnd = v->rnd * 1664525u + 1013904223u;
    unsigned at = v->rnd >> 21;
    const unsigned way = (v->rnd >> 12 & 126u) | 1u;
#endif
    for (int i = 0; i < NBINS; i++) {
        const float a = band(nbands, NB, v->npos[i]), e = nv_exp(a < 4 ? a : 4);
        float re, im;
#ifdef NV_WHITE_FRESH
        white((uint32_t)t, (uint32_t)i, &re, &im);
        re *= e; im *= e;
#else
        const int16_t *z = v->noise + 2 * at;
        at = (at + way) & (NOISE - 1);
        const float g = e * (1.0f / 5000.0f);
        re = (float)z[0] * g; im = (float)z[1] * g;
#endif
        if (i == 0) x[0] = re;
        else if (i == NBINS - 1) x[1] = re;
        else { x[2 * i] = re; x[2 * i + 1] = im; }
    }
    PROF(4);
    irfft(v, x, NFFT);
    PROF(5);
    memmove(v->acc, v->acc + NV_HOP, NV_HOP * 4);
    memset(v->acc + NV_HOP, 0, NV_HOP * 4);
    for (int i = 0; i < NFFT; i++) v->acc[i] += x[i] * v->win[i];
    v->t++;
    const bool on = t == 0 || give(v, t - 1);
    PROF(6);
    return on;
}

void nv_hot(nv_t *v, void *hot, size_t hot_len) { v->hot = hot; v->hot_len = hot_len; }

/* ---- the whole ----------------------------------------------------------- */

void nv_style(nv_t *v, const nv_style_t *how)
{
    static const nv_style_t plain = { 1, 1, 1, 0 };
    v->how = how ? *how : plain;
    v->styled = memcmp(&v->how, &plain, sizeof(plain)) != 0;
    band_places(v->npos, NBINS, (float)NFFT / v->how.size, NB);
}

int nv_begin(nv_t *v, const uint8_t *ids, int n, float slower, nv_pcm_fn out, void *ctx)
{
    if (!v || !ids || n < 1 || n > NV_IDS_MAX || !out || !(slower > 0.3f && slower < 4.0f)) return NV_E_IDS;
    for (int i = 0; i < n; i++) { if (ids[i] >= v->h[H_VOCAB]) return NV_E_IDS; v->ids[i] = ids[i]; }
    v->n = n;
    v->slower = slower;
    v->pcm = out;
    v->ctx = ctx;
    v->t = v->T = 0;
    v->turn = 0;
    v->rnd = 1;                         /* the same text sounds the same */
    memset(v->acc, 0, NFFT * 4);
    for (int i = 0; i <= STACK; i++) v->fx[i].base = v->fx[i].have = 0;
    for (int i = 0; i < STACK; i++) v->fm[i].base = v->fm[i].have = v->c0[i].next = v->c1[i].next = 0;
    for (int i = 0; i <= DEC; i++) v->dy[i].base = v->dy[i].have = 0;
    for (int i = 0; i < DEC; i++) v->db[i].next = 0;
    v->mel.base = v->mel.have = v->ctl.base = v->ctl.have = 0;
    v->src.next = v->out.next = v->din.next = v->hd.next = 0;
    memset(&v->st, 0, sizeof(v->st));
    v->macs = 0;
    v->phase = 0;
    sounds_start(v);
    return NV_MORE;
}

int nv_step(nv_t *v)
{
    if (v->phase < 0) return NV_E_IDS;
    int r = NV_MORE;
    if (v->phase < 2) { v->st.part = 0; sounds_step(v); }
    else r = frames_step(v);
    v->st.macs += v->macs / 1000;
    v->macs %= 1000;
    if (r != NV_MORE) v->phase = -1;
    return r;
}

void nv_stats(const nv_t *v, nv_stats_t *out) { *out = v->st; }
const int16_t *nv_durations(const nv_t *v) { return v->dur; }
void nv_tap(nv_t *v, void (*fn)(int, const float *, void *), void *ctx) { v->tap = fn; v->tap_ctx = ctx; }
