/* A BAND FROM THE LR2021'S OWN FFT, several looks side by side.
 *
 * The chip's program (lr2021_pram_image.h, entry 9) turns 256 samples into 256
 * half-dB bytes, Hann window included. The capture's rate and receive filter
 * are free, so the rate is chosen here for the picture: as many true points as
 * the plot has columns, or a whole number of them under each column where the
 * band is too wide for that. Only the middle 190 points of a look are used,
 * inside the filter, so nothing folds in; every look is tuned so that its
 * points fall on one grid across the band and the looks join without a seam.
 *
 * A look takes about 2.2 ms besides its own 256 samples. What the receiver
 * adds to every look at the same place (the filter's slope, its own carrier
 * leaking in, the converter's zero) is learned across the looks and taken off:
 * a signal stands still on the air, that stands still in the look.
 *
 * Pure arithmetic: no I/O, no ESP-IDF. */
#ifndef LR_WIDE_H
#define LR_WIDE_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define LR_WIDE_COLS      640          /* columns at most */
#define LR_WIDE_USED      190          /* points used of a look's 256 */
#define LR_WIDE_RATE_MAX  3455000u     /* widest filter, 3.08 MHz, times 1.12 */
#define LR_WIDE_POINTS    8192         /* rows kept whole between passes, up to here */
#define LR_WIDE_ONE_CAL   88000000u    /* 2.4 GHz whole on one front-end calibration */
#define LR_WIDE_CAL_HZ    40000000u    /* wider bands: calibrated this often */

typedef struct {
    uint32_t lo, hi, rate;
    int cols, per, looks;              /* per: points under a column */
    uint8_t code;                      /* receive filter, the FSK bandwidth codes */
} lr_wide_plan_t;

/* A filter whose width the rate exceeds by 0 to 20 %: 40 MHz / (D M 2^E). */
static inline bool lr_wide_filter(uint32_t rate, uint8_t *code)
{
    static const uint32_t fam[4] = { 3076923, 2857143, 2666667, 2222222 };
    float best = 1;
    for (unsigned e = 0; e < 8; e++) for (unsigned d = 1; d <= 5; d++) for (unsigned f = 0; f < 4; f++) {
        if (e && d <= 2) continue;                /* the same width has a smaller E */
        const float r = (float)rate * (float)(d << e) / (float)fam[f], off = fabsf(r - 1.12f);
        if (r < 1.0f || r > 1.2f || off >= best) continue;
        best = off;
        *code = (uint8_t)(f << 6 | (d - 1) << 3 | e);
    }
    return best < 1;
}

static inline bool lr_wide_plan(lr_wide_plan_t *p, uint32_t lo, uint32_t hi, int cols)
{
    if (hi <= lo || cols < 64 || cols > LR_WIDE_COLS) return false;
    const uint64_t span = hi - lo, full = span * 256u;
    int m = (int)((full + (uint64_t)cols * LR_WIDE_RATE_MAX - 1) / ((uint64_t)cols * LR_WIDE_RATE_MAX));
    for (const int end = m + 16 + m / 4; m < end; m++) {
        const uint64_t n = (uint64_t)cols * (unsigned)m;
        const uint32_t rate = (uint32_t)((full + n / 2) / n);
        if (!lr_wide_filter(rate, &p->code)) continue;
        p->lo = lo; p->hi = hi; p->rate = rate; p->cols = cols; p->per = m;
        p->looks = (int)((n + LR_WIDE_USED - 1) / LR_WIDE_USED);
        if (p->looks < 3) p->looks = 3;          /* the receiver's own shape needs three */
        return true;
    }
    return false;
}
static inline int lr_wide_points(const lr_wide_plan_t *p) { return p->cols * p->per; }
/* First point of look k; look k ends where k + 1 begins. */
static inline int lr_wide_first(const lr_wide_plan_t *p, int k)
{ return (int)((int64_t)lr_wide_points(p) * k / p->looks); }
/* The point look k is tuned to. */
static inline int lr_wide_mid(const lr_wide_plan_t *p, int k)
{ return (int)((int64_t)lr_wide_points(p) * (2 * k + 1) / (2 * p->looks)); }
static inline uint32_t lr_wide_look_hz(const lr_wide_plan_t *p, int k)
{ return p->lo + (uint32_t)((uint64_t)(p->hi - p->lo) * (2u * (unsigned)lr_wide_mid(p, k) + 1u) / (2u * (unsigned)lr_wide_points(p))); }
/* Whether every point of a row is kept between passes, or each look goes
   straight into its columns (very wide bands: one pass a row). */
static inline bool lr_wide_whole(const lr_wide_plan_t *p) { return lr_wide_points(p) <= LR_WIDE_POINTS; }

/* One look's 256 half-dB bytes (FFT order: 0 the middle, 128.. below it)
   added in power to its points: acc[0] is the look's first point. */
static inline void lr_wide_add(const lr_wide_plan_t *p, int k, const uint8_t *half_db, const float *power, float *acc)
{
    const int a = lr_wide_first(p, k), n = lr_wide_first(p, k + 1) - a, off = a - lr_wide_mid(p, k);
    for (int i = 0; i < n; i++) acc[i] += power[half_db[(off + i) & 255]];
}

/* What stands at each place of a look whatever it is tuned to, in dB. */
typedef struct {
    float db[256], gain[256];          /* by FFT place; gain takes it off */
    float low[256];                    /* the quietest look of the first row */
    uint8_t in[256];                   /* looks of a row that have this place */
    uint32_t seen;                     /* looks learned from */
} lr_wide_shape_t;
static inline void lr_wide_shape_reset(lr_wide_shape_t *s)
{
    memset(s, 0, sizeof(*s));
    for (int i = 0; i < 256; i++) { s->gain[i] = 1; s->low[i] = 1e9f; }
}

static inline float lr_wide_rank(const float *v, int n, int stride, int rank_pct)
{
    float t[96];                       /* small and sorted: a look, or a block of columns */
    int m = 0;
    if (n / stride > 96) stride = (n + 95) / 96;
    for (int i = 0; i < n && m < 96; i += stride) {
        const float x = v[i];
        int j = m++;
        while (j && t[j - 1] > x) { t[j] = t[j - 1]; j--; }
        t[j] = x;
    }
    return m ? t[(m - 1) * rank_pct / 100] : 0;
}

/* Learn from a finished look: a quantile of each place across the looks,
   kept by small steps, so a carrier in one look out of three moves nothing. */
static inline void lr_wide_learn(const lr_wide_plan_t *p, int k, const float *acc, lr_wide_shape_t *s)
{
    const int a = lr_wide_first(p, k), n = lr_wide_first(p, k + 1) - a, off = a - lr_wide_mid(p, k);
    const float mid = lr_wide_rank(acc, n, 2, 50);
    if (mid <= 0) return;
    const float step = 0.03f + 5.0f / (float)(10 + s->seen);
    const bool first = (int)s->seen < p->looks;
    for (int i = 0; i < n; i++) {
        const int at = (off + i) & 255;
        const float over = acc[i] / mid;
        if (first && over < s->low[at]) s->low[at] = over;
        if (first && s->in[at] < 3) s->in[at]++;
        if (over * s->gain[at] > 1) s->db[at] += step * 0.35f; else s->db[at] -= step * 0.65f;
    }
    s->seen++;
}
/* After a row: the gains for the next look at each place. The first row says
   at once what stands far out of every look. A place at the very end of a
   look, that fewer than three have, takes its neighbour's. */
static inline void lr_wide_shape_use(const lr_wide_plan_t *p, lr_wide_shape_t *s)
{
    float used[LR_WIDE_USED + 4];
    int n = 0;
    const bool first = (int)s->seen <= p->looks;
    for (int o = -LR_WIDE_USED / 2 - 1; o <= LR_WIDE_USED / 2 + 1; o++) {
        const int at = o & 255;
        if (s->in[at] < 3) continue;
        if (first && s->low[at] > 2.5f) s->db[at] = 10 * log10f(s->low[at]);
        if (s->db[at] < -8) s->db[at] = -8;
        if (s->db[at] > 32) s->db[at] = 32;
        used[n++] = s->db[at];
    }
    if (!n) return;
    const float mid = lr_wide_rank(used, n, 2, 50);
    for (int o = 0; o < 128; o++) for (int side = 0; side < 2; side++) {
        const int at = (side ? -1 - o : o) & 255, in = (side ? at + 1 : at - 1) & 255;
        if (s->in[at] >= 3) s->db[at] -= mid; else s->db[at] = s->db[in];
        s->gain[at] = powf(10, -s->db[at] / 10);
    }
}

/* A look's points into the columns they stand under, the strongest of each:
   col[] is power and starts a row at zero. heard[] is the same as the receiver
   had it: where a look is tuned its own spike is taken off, 28 dB, and a
   carrier standing there with it, so what is `loud` there is kept whole. */
static inline void lr_wide_cols(const lr_wide_plan_t *p, int k, const float *acc, const lr_wide_shape_t *s, float *col, float *heard, float loud)
{
    const int a = lr_wide_first(p, k), n = lr_wide_first(p, k + 1) - a, off = a - lr_wide_mid(p, k);
    for (int i = 0; i < n; i++) {
        const float v = acc[i] * s->gain[(off + i) & 255];
        const int c = (a + i) / p->per;
        const float whole = v > loud ? acc[i] : v;
        if (v > col[c]) col[c] = v;
        if (whole > heard[c]) heard[c] = whole;
    }
}

/* Rows from looks: the band's plan, and what has been heard of the row. */
typedef struct {
    lr_wide_plan_t p;
    int at, passes;                    /* the next look of the row; whole passes in it */
    lr_wide_shape_t shape;
    float power[256], acc[LR_WIDE_POINTS + 2], col[LR_WIDE_COLS];
    float heard[LR_WIDE_COLS], was[LR_WIDE_COLS];   /* this row's and the last's, for lr_wide_folded */
    float quiet;                       /* the noise in one pass; 0 before the first row */
} lr_wide_run_t;
static inline void lr_wide_start(lr_wide_run_t *r)
{
    r->at = r->passes = 0;
    memset(r->was, 0, sizeof(r->was));
    r->quiet = 0;
    for (int i = 0; i < 256; i++) r->power[i] = powf(10.0f, (float)i / 20.0f);
    lr_wide_shape_reset(&r->shape);
}
static inline int lr_wide_look(const lr_wide_run_t *r) { return r->at % r->p.looks; }
/* The columns of a row still being heard that hold something. Several passes
   to a row fill them only at its end: counted before that, they went out
   empty, -208 dB, and took the picture's floor down with them. */
static inline int lr_wide_ready(const lr_wide_run_t *r)
{ return lr_wide_whole(&r->p) ? 0 : lr_wide_first(&r->p, r->at) / r->p.per; }
/* The chip brings every look to the same strength, so a strong signal in one
   pulls its noise down, and it stood as a dark stripe between its neighbours.
   A look whose quiet end is over 2 dB under that of the looks round it is
   brought up to them. */
static inline void lr_wide_even(const lr_wide_plan_t *p, float *acc)
{
    float low[64], was;
    const int n = p->looks < 64 ? p->looks : 64;
    if (n < 3) return;
    for (int k = 0; k < n; k++) low[k] = lr_wide_rank(acc + lr_wide_first(p, k), lr_wide_first(p, k + 1) - lr_wide_first(p, k), 1, 20);
    for (int k = 0; k < n; k++) {
        const int w = n < 5 ? 3 : 5;
        int a = k - w / 2;
        a = a < 0 ? 0 : a > n - w ? n - w : a;
        was = lr_wide_rank(low + a, w, 1, 50);
        if (low[k] <= 0 || low[k] > 0.63f * was) continue;
        for (int i = lr_wide_first(p, k); i < lr_wide_first(p, k + 1); i++) acc[i] *= was / low[k];
    }
}
/* The bytes of the look just taken. `late`: the row has had its time and ends
   with this pass. True when it is a row; the next look starts another. */
static inline bool lr_wide_feed(lr_wide_run_t *r, const uint8_t *half_db, bool late)
{
    const lr_wide_plan_t *p = &r->p;
    const int k = lr_wide_look(r), looks = p->looks;
    const bool whole = lr_wide_whole(p);
    if (!r->at) {
        if (whole) memset(r->acc, 0, (size_t)lr_wide_points(p) * sizeof(float));
        if (r->passes) memcpy(r->was, r->heard, sizeof(r->was));
        memset(r->col, 0, sizeof(r->col)); memset(r->heard, 0, sizeof(r->heard));
        r->passes = 0;
    }
    float *acc = r->acc + (whole ? lr_wide_first(p, k) : 0);
    if (!whole) memset(acc, 0, (LR_WIDE_USED + 2) * sizeof(float));
    lr_wide_add(p, k, half_db, r->power, acc);
    if (!whole) {
        lr_wide_learn(p, k, acc, &r->shape);
        lr_wide_cols(p, k, acc, &r->shape, r->col, r->heard, r->quiet > 0 ? 8 * r->quiet : 1e30f);
    }
    r->at++;
    if (k < looks - 1) return false;
    r->passes++;
    if (whole && !late) return false;
    if (whole) lr_wide_even(p, r->acc);
    for (int i = 0; whole && i < looks; i++) lr_wide_learn(p, i, r->acc + lr_wide_first(p, i), &r->shape);
    lr_wide_shape_use(p, &r->shape);
    for (int i = 0; whole && i < looks; i++) lr_wide_cols(p, i, r->acc + lr_wide_first(p, i), &r->shape, r->col, r->heard, r->quiet > 0 ? 8 * r->quiet * (float)r->passes : 1e30f);
    r->quiet = lr_wide_rank(r->col, p->cols, 1, 35) / (float)r->passes;
    r->at = 0;
    return true;
}
/* The filter's width over the rate, from its code: 40 MHz / (D M 2^E). */
static inline float lr_wide_filter_hz(uint8_t code)
{
    static const float fam[4] = { 3076923, 2857143, 2666667, 2222222 };
    return fam[code >> 6] / (float)((((code >> 3) & 7) + 1) << (code & 7));
}
/* A strong carrier just past a look's own points is not stopped by the filter:
   at -12 to -20 dB it folds in exactly one rate away, 256 points, and stood
   there as a second signal that is not on the air. The look next door has
   measured the carrier itself, so what column `i` of look `k` owes to it is
   known: this is that part of its power. */
static inline float lr_wide_folded(const lr_wide_run_t *r, int k, int i)
{
    const lr_wide_plan_t *p = &r->p;
    const float o = ((float)i + 0.5f) * (float)p->per - 0.5f - (float)lr_wide_mid(p, k);
    const float half = lr_wide_filter_hz(p->code) * 1.03f * 128.0f / (float)p->rate;   /* in points */
    float owed = 0;
    for (int side = -256; side <= 256; side += 512) {   /* near the middle it can be either */
        const float at = (float)i + (float)side / (float)p->per;
        int a = (int)floorf(at), b = (int)ceilf(at);
        if (b < 0 || a >= p->cols) continue;
        if (a < 0) a = 0;
        if (b >= p->cols) b = p->cols - 1;
        const float one = r->heard[a] > 0 ? r->heard[a] : r->was[a], two = r->heard[b] > 0 ? r->heard[b] : r->was[b];
        /* The slope as measured: 3 dB at 1.03 of its width, then the ninth power. */
        const float x = fabsf(o + (float)side) / half, x3 = x * x * x;
        owed += (one > two ? one : two) / (1 + x3 * x3 * x3);
    }
    return owed;
}
/* The columns in dBm for a carrier: `scale` is what half-dB zero stands for.
   One no look has reached yet in this row keeps what it had. */
static inline void lr_wide_dbm(const lr_wide_run_t *r, float scale, float *dbm)
{
    const float n = r->passes ? (float)r->passes : 1;
    const float quiet = r->quiet * n;
    for (int i = 0, k = 0; i < r->p.cols; i++) {
        float v = r->col[i];
        if (v <= 0) continue;
        while (k < r->p.looks - 1 && lr_wide_first(&r->p, k + 1) <= i * r->p.per + r->p.per / 2) k++;
        const float ghost = quiet > 0 ? lr_wide_folded(r, k, i) : 0;
        /* Twice, for a filter and a moment that are not quite the same. */
        if (ghost > quiet && v < 4 * ghost) v = v - 2 * ghost > quiet ? v - 2 * ghost : quiet;
        dbm[i] = 10.0f * log10f(v / n) + scale;
    }
}

/* The floor made level across a wide band: the front end is not as sensitive
   at one end as at the other, and stretches are calibrated apart. Blocks of
   columns, a low level of each, quick down and slow up, never more than 5 dB
   over the quiet ones, so a wide signal is not taken for the floor. */
#define LR_WIDE_BLOCKS 8
typedef struct { float f[LR_WIDE_BLOCKS]; bool on; } lr_wide_floor_t;
static inline void lr_wide_level(lr_wide_floor_t *s, float *db, int n)
{
    float f[LR_WIDE_BLOCKS];
    for (int b = 0; b < LR_WIDE_BLOCKS; b++) {
        const int a = b * n / LR_WIDE_BLOCKS, e = (b + 1) * n / LR_WIDE_BLOCKS;
        const float q = lr_wide_rank(db + a, e - a, 1, 35);
        s->f[b] = s->on ? s->f[b] + (q - s->f[b]) * (q < s->f[b] ? 0.25f : 0.04f) : q;
    }
    s->on = true;
    const float low = lr_wide_rank(s->f, LR_WIDE_BLOCKS, 1, 25), top = low + 5;
    for (int b = 0; b < LR_WIDE_BLOCKS; b++) f[b] = s->f[b] > top ? top : s->f[b];
    for (int i = 0; i < n; i++) {
        const float x = ((float)i + 0.5f) * LR_WIDE_BLOCKS / (float)n - 0.5f;
        const int b = x < 0 ? 0 : x >= LR_WIDE_BLOCKS - 1 ? LR_WIDE_BLOCKS - 2 : (int)x;
        float w = x - (float)b;
        w = w < 0 ? 0 : w > 1 ? 1 : w;
        db[i] -= f[b] + (f[b + 1] - f[b]) * w - low;
    }
}
#endif
