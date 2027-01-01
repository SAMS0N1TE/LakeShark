/* DISSECT waterfalls: a capture's own waterfall (ds_waterfall) and the
 * listening one (ds_live_*), in pixels or in colour dots. See ds_draw.h.
 */
#include "ds_draw.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The board waterfall's HEAT steps (ls_waterfall.c), dim to hot. */
static const uint8_t HEAT16[16] = {
    LAP_BLACK, LAP_BLUE, LAP_BLUE, LAP_BLUE | LAP_BRIGHT,
    LAP_BLUE | LAP_BRIGHT, LAP_CYAN, LAP_CYAN, LAP_CYAN | LAP_BRIGHT,
    LAP_GREEN | LAP_BRIGHT, LAP_GREEN | LAP_BRIGHT, LAP_YELLOW,
    LAP_YELLOW | LAP_BRIGHT, LAP_YELLOW | LAP_BRIGHT,
    LAP_RED | LAP_BRIGHT, LAP_RED | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT,
};

/* The same ramp for pixels: 64 steps blended between its key colours as
   the board theme draws them (lap_palette), so the picture matches the
   text around it. */
static uint16_t ramp[64];
static bool ramp_ok;

static void ramp_build(void)
{
    static const uint8_t key[] = {
        LAP_BLACK, LAP_BLUE, LAP_BLUE | LAP_BRIGHT, LAP_CYAN, LAP_CYAN | LAP_BRIGHT,
        LAP_GREEN | LAP_BRIGHT, LAP_YELLOW | LAP_BRIGHT, LAP_RED | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT,
    };
    const int nk = (int)sizeof(key);
    for (int i = 0; i < 64; i++) {
        const float t = (float)i * (float)(nk - 1) / 63.0f;
        int k = (int)t;
        if (k > nk - 2) k = nk - 2;
        const float f = t - (float)k;
        const uint16_t a = lap_palette(key[k]), b = lap_palette(key[k + 1]);
        const int r = (int)((float)((a >> 11) & 31) * (1.0f - f) + (float)((b >> 11) & 31) * f + 0.5f);
        const int g = (int)((float)((a >> 5) & 63) * (1.0f - f) + (float)((b >> 5) & 63) * f + 0.5f);
        const int bl = (int)((float)(a & 31) * (1.0f - f) + (float)(b & 31) * f + 0.5f);
        ramp[i] = (uint16_t)((r << 11) | (g << 5) | bl);
    }
    ramp_ok = true;
}

/* A level 0..255 between lo and hi as one of the 16 HEAT steps, ordered
   dithered over a cell's 2 x 3 dots so a smooth rise still reads smooth
   with two colours a cell. 0 is LAP_DOT_CLEAR. */
static uint8_t heat_dot(int level, int lo, int hi, int col, int row)
{
    static const uint8_t dither[6] = { 0, 3, 4, 1, 2, 5 };
    if (level <= lo || hi <= lo) return LAP_DOT_CLEAR;
    int v = (level - lo) * 16 * 6 / (hi - lo) + dither[(row % 3) * 2 + (col & 1)];
    v /= 6;
    if (v > 15) v = 15;
    return v <= 0 ? LAP_DOT_CLEAR : HEAT16[v];
}

/* ---- FFT ---------------------------------------------------------------------- */

#define NFFT_MAX 256
static float f_re[NFFT_MAX], f_im[NFFT_MAX], f_win[NFFT_MAX];
static int f_n;

static void fft_setup(int n)
{
    if (f_n == n) return;
    for (int i = 0; i < n; i++) f_win[i] = 0.5f - 0.5f * cosf(6.2831853f * (float)i / (float)(n - 1));      /* Hann */
    f_n = n;
}

static void fft(int n)
{
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = f_re[i]; f_re[i] = f_re[j]; f_re[j] = t;
            t = f_im[i]; f_im[i] = f_im[j]; f_im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const float a = -6.2831853f / (float)len;
        const float wr = cosf(a), wi = sinf(a);
        for (int i = 0; i < n; i += len) {
            float cr = 1.0f, ci = 0.0f;
            for (int k = 0; k < len / 2; k++) {
                const int p = i + k, q = p + len / 2;
                const float xr = f_re[q] * cr - f_im[q] * ci, xi = f_re[q] * ci + f_im[q] * cr;
                f_re[q] = f_re[p] - xr; f_im[q] = f_im[p] - xi;
                f_re[p] += xr; f_im[p] += xi;
                const float t = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = t;
            }
        }
    }
}

/* 10 log10 of a power; the app API has logf and no log10f. */
static float db_of(float p)
{
    return 4.3429448f * logf(p);
}

/* Level of a power in dB as a byte: half-dB steps from -120 dBFS. */
static uint8_t level_of(float db)
{
    float q = (db + 120.0f) * 2.0f;
    if (!(q > 0.0f)) q = 0.0f;
    if (q > 255.0f) q = 255.0f;
    return (uint8_t)q;
}

/* ---- a capture's waterfall ----------------------------------------------------- */

#define SG_COLS_MAX 480         /* one FFT a pixel column (HQ) or dot column (DOTS) */
#define SG_ROWS_MAX 256
#define SG_SLICE 48             /* FFTs a frame while it builds */

static struct {
    uint32_t id, first, last;
    int cols, rows, nfft, style;
    int len;                    /* samples a column looks at, the rest of its FFT zeros */
    uint8_t ok[SG_COLS_MAX];    /* a column: 0 empty, 1 stands in from the last window, 2 worked out */
    uint8_t *q, *q2;            /* cols x nfft levels, -rate/2 first; q2 to move them */
    uint16_t *pix;              /* rows x cols (HQ) */
    uint8_t *dots;              /* rows x cols (DOTS) */
    uint32_t serial;
    int lo, hi;                 /* the levels the ramp runs over */
    int base_lo, base_hi, base_len;     /* as settled, and the len they were settled at */
    uint32_t range_id;          /* the capture lo..hi were settled on */
} sg;

/* How many samples a column looks at: twelve columns' worth, so an edge stays
   a few pixels wide at any zoom. A fixed 256 smeared five symbols of a
   2,400 baud burst into one column. */
static int sg_len(uint32_t span, int cols, int nfft)
{
    const uint32_t n = span * 12u / (uint32_t)cols;
    return n < 32u ? 32 : n > (uint32_t)nfft ? nfft : (int)n;
}

/* Noise spreads over fewer, wider bins in a short look and stands higher; a
   tone does not. Move the bottom of the ramp with it. */
static void sg_ramp(void)
{
    sg.lo = sg.base_lo + (int)(2.0f * db_of((float)sg.base_len / (float)sg.len));
    sg.hi = sg.base_hi > sg.lo + 40 ? sg.base_hi : sg.lo + 40;
}

static void sg_column(const int8_t *iq, uint32_t pairs, int j)
{
    const int n = sg.nfft;
    const uint64_t span = sg.last - sg.first;
    const int64_t centre = (int64_t)sg.first + (int64_t)(span * (2u * (uint32_t)j + 1u) / (2u * (uint32_t)sg.cols));
    const int len = sg.len;
    int64_t s = centre - len / 2;
    if (s + len > (int64_t)pairs) s = (int64_t)pairs - len;
    if (s < 0) s = 0;
    for (int i = 0; i < n; i++) {
        const int64_t p = s + i;
        if (i < len && p < (int64_t)pairs) {
            f_re[i] = (float)iq[2 * p] * f_win[i] * (1.0f / 128.0f);
            f_im[i] = (float)iq[2 * p + 1] * f_win[i] * (1.0f / 128.0f);
        } else f_re[i] = f_im[i] = 0.0f;
    }
    fft(n);
    /* a full-scale tone reads 0 dB through the Hann window's gain of 1/2 */
    const float norm = -2.0f * db_of((float)len * 0.5f);
    uint8_t *out = sg.q + (size_t)j * (size_t)n;
    for (int k = 0; k < n; k++) {
        const int b = (k + n / 2) & (n - 1);           /* -rate/2 first */
        const float p = f_re[b] * f_re[b] + f_im[b] * f_im[b];
        out[k] = level_of(db_of(p + 1e-12f) + norm);
    }
}

/* The colour range: the floor (the 60th level in a hundred) plus 3 dB up
   to the strongest bin, at least 20 dB wide. Dots start 10 dB over the
   floor: a lit dot is a solid patch, and noise would speckle the lot. */
static void sg_range(int *lo, int *hi)
{
    static uint32_t hist[256];
    memset(hist, 0, sizeof(hist));
    size_t n = 0;
    int top = 0;
    for (int c = 0; c < sg.cols; c++) {
        if (!sg.ok[c]) continue;
        const uint8_t *q = sg.q + (size_t)c * (size_t)sg.nfft;
        for (int i = 0; i < sg.nfft; i++) {
            hist[q[i]]++;
            if (q[i] > top) top = q[i];
        }
        n += (size_t)sg.nfft;
    }
    size_t acc = 0, want = n * 60u / 100u;
    int floor_q = 0;
    for (int v = 0; v < 256; v++) { acc += hist[v]; if (acc >= want) { floor_q = v; break; } }
    *lo = floor_q + (sg.style == DS_WF_DOTS ? 20 : 6);
    *hi = top > *lo + 40 ? top : *lo + 40;
}

/* The strongest level of the bins under picture row r (row 0 the highest
   frequency), so a narrow tone never falls between rows. */
static int sg_level(int col, int r)
{
    const int n = sg.nfft;
    int b0 = (sg.rows - 1 - r) * n / sg.rows, b1 = (sg.rows - r) * n / sg.rows;
    if (b1 <= b0) b1 = b0 + 1;
    const uint8_t *q = sg.q + (size_t)col * (size_t)n;
    int m = 0;
    for (int b = b0; b < b1 && b < n; b++) if (q[b] > m) m = q[b];
    return m;
}

static void sg_paint(int from, int to)
{
    for (int c = from; c < to; c++)
        for (int r = 0; r < sg.rows; r++) {
            const int v = sg_level(c, r);
            if (sg.style == DS_WF_HQ) {
                int t = v <= sg.lo ? 0 : (v - sg.lo) * 63 / (sg.hi - sg.lo);
                if (t > 63) t = 63;
                sg.pix[(size_t)r * (size_t)sg.cols + (size_t)c] = ramp[t];
            } else {
                sg.dots[(size_t)r * (size_t)sg.cols + (size_t)c] = heat_dot(v, sg.lo, sg.hi, c, r);
            }
        }
}

/* The window moved from sg.first..sg.last to first..last: every column that
   was worked out goes where it now belongs. A pan by whole columns keeps
   them as they are, the picture sliding with them; a zoom stretches them
   until the real ones are ready. */
enum { SG_LOST = 0, SG_SLID, SG_STRETCHED };
static int sg_move(uint32_t first, uint32_t last)
{
    if (!sg.q2) sg.q2 = malloc((size_t)SG_COLS_MAX * NFFT_MAX);
    if (!sg.q2) return SG_LOST;
    static uint8_t ok[SG_COLS_MAX];
    const float was = (float)(sg.last - sg.first) / (float)sg.cols, now = (float)(last - first) / (float)sg.cols;
    const float off = ((float)first - (float)sg.first) / was;
    const bool same = fabsf(now - was) * (float)sg.cols < 2.0f && fabsf(off - roundf(off)) < 0.26f;
    const int k = (int)roundf(off);
    int kept = 0;
    for (int j = 0; j < sg.cols; j++) {
        const int o = same ? j + k : (int)floorf(off + ((float)j + 0.5f) * now / was);
        ok[j] = o < 0 || o >= sg.cols || !sg.ok[o] ? 0 : same ? sg.ok[o] : 1;
        if (!ok[j]) continue;
        memcpy(sg.q2 + (size_t)j * (size_t)sg.nfft, sg.q + (size_t)o * (size_t)sg.nfft, (size_t)sg.nfft);
        kept++;
    }
    if (!kept) return SG_LOST;
    uint8_t *t = sg.q; sg.q = sg.q2; sg.q2 = t;
    memcpy(sg.ok, ok, sizeof(sg.ok));
    sg.first = first; sg.last = last;
    if (!same) return SG_STRETCHED;
    const size_t cols = (size_t)sg.cols, by = (size_t)(k < 0 ? -k : k), keep = cols - by;
    const size_t to = k < 0 ? by : 0, from = k < 0 ? 0 : by;
    for (int r = 0; r < sg.rows && by; r++) {
        if (sg.style == DS_WF_HQ) { uint16_t *p = sg.pix + (size_t)r * cols; memmove(p + to, p + from, keep * sizeof(*p)); }
        else { uint8_t *p = sg.dots + (size_t)r * cols; memmove(p + to, p + from, keep); }
    }
    return SG_SLID;
}

static void sg_blank(int c)
{
    for (int r = 0; r < sg.rows; r++) {
        if (sg.style == DS_WF_HQ) sg.pix[(size_t)r * (size_t)sg.cols + (size_t)c] = ramp[0];
        else sg.dots[(size_t)r * (size_t)sg.cols + (size_t)c] = LAP_DOT_CLEAR;
    }
}

int ds_waterfall_cols(int w, int style)
{
    int cw = 8, ch = 16;
    lap_cell_px(&cw, &ch);
    const int cols = style == DS_WF_HQ ? w * (cw > 0 ? cw : 8) : w * 2;
    return cols > SG_COLS_MAX ? SG_COLS_MAX : cols;
}

static bool sg_alloc(void)
{
    if (!sg.q) sg.q = malloc((size_t)SG_COLS_MAX * NFFT_MAX);
    if (!sg.pix) sg.pix = malloc((size_t)SG_COLS_MAX * SG_ROWS_MAX * sizeof(uint16_t));
    if (!sg.dots) sg.dots = malloc((size_t)SG_COLS_MAX * SG_ROWS_MAX);
    return sg.q && sg.pix && sg.dots;
}

void ds_waterfall(int x, int y, int w, int h, int ci, uint32_t first, uint32_t last, int style)
{
    if (w <= 0 || h <= 0) return;
    const ds_cap_t *c = ds_cap(ci);
    uint32_t pairs = 0;
    const int8_t *iq = c ? ds_cap_iq(ci, &pairs) : NULL;
    if (!iq || !pairs) {
        const char *why = !c ? "no capture" : (c->mark & DS_MARK_STAR) ? "loading the samples" : "samples not kept";
        ds_put(x + (w - (int)strlen(why)) / 2, y + h / 2, w, DS_FAINT, "%s", why);
        return;
    }
    if (!sg_alloc()) { ds_put(x + 1, y + h / 2, w - 2, DS_WARN, "no memory for the waterfall"); return; }
    if (!ramp_ok) ramp_build();
    if (last > pairs) last = pairs;
    if (first >= last) return;
    int cols, rows;
    if (style == DS_WF_HQ) {
        int cw = 8, ch = 16;
        lap_cell_px(&cw, &ch);
        cols = w * (cw > 0 ? cw : 8);
        rows = h * (ch > 0 ? ch : 16);
    } else {
        cols = w * 2;
        rows = h * 3;
    }
    if (cols > SG_COLS_MAX) cols = SG_COLS_MAX;
    if (rows > SG_ROWS_MAX) rows = SG_ROWS_MAX;
    if (style == DS_WF_DOTS && (cols < w * 2 || rows < h * 3)) {     /* lap_dots wants every dot */
        w = cols / 2;
        h = rows / 3;
    }
    const int nfft = style == DS_WF_HQ ? 256 : 128;
    const bool other = sg.id != c->id || sg.cols != cols || sg.rows != rows || sg.style != style || sg.nfft != nfft;
    const bool moved = !other && (sg.first != first || sg.last != last);
    const int how = moved ? sg_move(first, last) : SG_LOST;
    bool all = false;                           /* every column needs painting */
    if (other || (moved && how == SG_LOST)) {
        if (other && (sg.range_id != c->id || sg.style != style)) sg.range_id = 0;
        sg.id = c->id; sg.first = first; sg.last = last;
        sg.cols = cols; sg.rows = rows; sg.style = style; sg.nfft = nfft;
        memset(sg.ok, 0, sizeof(sg.ok));
        if (!sg.range_id) sg.lo = sg.hi = -1;
        all = true;
    } else if (how == SG_STRETCHED) all = true;
    else if (how == SG_SLID) for (int j = 0; j < cols; j++) if (!sg.ok[j]) sg_blank(j);
    const int len = sg_len(last - first, cols, nfft);
    if (sg.len != len) {
        sg.len = len;
        if (sg.range_id) { sg_ramp(); all = true; }
    }
    fft_setup(len);
    /* a slice of columns a frame: the empty ones first, then the stand-ins */
    static int fresh[SG_SLICE];
    int nfresh = 0, ready = 0;
    for (int pass = 0; pass < 2 && nfresh < SG_SLICE; pass++)
        for (int j = 0; j < cols && nfresh < SG_SLICE; j++)
            if (sg.ok[j] == pass) { sg_column(iq, pairs, j); sg.ok[j] = 2; fresh[nfresh++] = j; }
    for (int j = 0; j < cols; j++) ready += sg.ok[j] == 2;
    if (nfresh && !sg.range_id) {
        int lo, hi;
        sg_range(&lo, &hi);
        if (lo != sg.lo || hi != sg.hi) { sg.lo = lo; sg.hi = hi; all = true; }
        sg.base_lo = lo; sg.base_hi = hi; sg.base_len = len;
        if (ready == cols) sg.range_id = c->id ? c->id : 1;     /* its colours stay put from here on */
    }
    if (all) {
        for (int j = 0; j < cols; j++) { if (sg.ok[j]) sg_paint(j, j + 1); else sg_blank(j); }
        sg.serial++;
    } else if (nfresh || moved) {
        for (int i = 0; i < nfresh; i++) sg_paint(fresh[i], fresh[i] + 1);
        sg.serial++;
    }
    if (style == DS_WF_HQ) lap_image(x, y, w, h, sg.pix, sg.cols, sg.rows, sg.serial);
    else lap_dots(x, y, w, h, sg.dots);
    /* the frequency scale at the left edge: the capture's half rate either side */
    if (h >= 3 && w >= 10) {
        const float half = (float)c->meta.rate_hz / 2.0f;
        const uint8_t ink = DS_A(LAP_WHITE | LAP_BRIGHT);
        if (style == DS_WF_HQ) {
            lap_put_glass(x, y, ds_hzs(half, true), ink);
            lap_put_glass(x, y + h - 1, ds_hzs(-half, true), ink);
        } else {
            ds_put(x, y, 6, ink, "%s", ds_hzs(half, true));
            ds_put(x, y + h - 1, 6, ink, "%s", ds_hzs(-half, true));
        }
    }
    if (!moved && ready < cols) ds_put_r(x + w, y, 6, DS_FAINT, "%d%%", ready * 100 / cols);
}

/* ---- the listening waterfall --------------------------------------------------- */

#define LV_LINES 96
#define LV_BINS 256
static uint8_t *lv;             /* LV_LINES x LV_BINS levels 0..255 */
static uint16_t lv_n[LV_LINES];
static int lv_head, lv_count;
static uint8_t *lv_dots;
static bool lv_pushed;

void ds_live_push(const float *db, int bins, uint64_t center_hz, uint32_t span_hz, float lo_db, float hi_db)
{
    if (!db || bins <= 0) return;
    if (!(hi_db > lo_db)) hi_db = lo_db + 1.0f;
    const lap_wf_line_t line = { center_hz, span_hz, lo_db, hi_db, false };
    static float half[LV_BINS];
    const int step = bins > LV_BINS ? (bins + LV_BINS - 1) / LV_BINS : 1;
    if (lap_wf_push(db, bins, &line)) lv_pushed = true;
    if (step > 1) {
        /* The dots, and a board before API 2.25, take fewer. */
        for (int i = 0; i < bins / step; i++) {
            half[i] = db[i * step];
            for (int k = 1; k < step; k++) if (db[i * step + k] > half[i]) half[i] = db[i * step + k];
        }
        db = half; bins /= step;
        if (!lv_pushed && lap_wf_push(db, bins, &line)) lv_pushed = true;
    }
    if (!lv) lv = malloc((size_t)LV_LINES * LV_BINS);
    if (!lv) return;
    uint8_t *row = lv + (size_t)lv_head * LV_BINS;
    for (int i = 0; i < bins; i++) {
        float f = (db[i] - lo_db) / (hi_db - lo_db) * 255.0f;
        if (!(f > 0.0f)) f = 0.0f;
        if (f > 255.0f) f = 255.0f;
        row[i] = (uint8_t)f;
    }
    lv_n[lv_head] = (uint16_t)bins;
    lv_head = (lv_head + 1) % LV_LINES;
    if (lv_count < LV_LINES) lv_count++;
}

void ds_live_waterfall(int x, int y, int w, int h, int style)
{
    if (w <= 0 || h <= 0) return;
    if (style == DS_WF_HQ && lv_pushed) {
        lap_wf_draw(x, y, w, h, LAP_WF_MINI);
        return;
    }
    if (!lv || !lv_count) {
        const char *why = ds_listen_wait() ? ds_listen_wait() : "waiting for the first spectrum";
        ds_put(x + (w - (int)strlen(why)) / 2, y + h / 2, w, DS_FAINT, "%s", why);
        return;
    }
    const int dw = w * 2, dh = h * 3;
    if (!lv_dots) lv_dots = malloc((size_t)SG_COLS_MAX * SG_ROWS_MAX);
    if (!lv_dots || dw > SG_COLS_MAX || dh > SG_ROWS_MAX) return;
    /* each dot row a line, newest at the top. The scale runs 6 dB under
       the floor to 54 over; a single FFT a line swings some 6 dB, so only
       levels 15 dB over the floor (89 of 255) glow and the floor stays
       black, a burst standing alone */
    for (int r = 0; r < dh; r++) {
        uint8_t *out = lv_dots + (size_t)r * (size_t)dw;
        if (r >= lv_count) { memset(out, LAP_DOT_CLEAR, (size_t)dw); continue; }
        const int li = (lv_head - 1 - r + LV_LINES) % LV_LINES;
        const uint8_t *line = lv + (size_t)li * LV_BINS;
        const int n = lv_n[li];
        for (int c = 0; c < dw; c++) {
            int b0 = c * n / dw, b1 = (c + 1) * n / dw;
            if (b1 <= b0) b1 = b0 + 1;
            int m = 0;
            for (int b = b0; b < b1 && b < n; b++) if (line[b] > m) m = line[b];
            out[c] = heat_dot(m, 89, 255, c, r);
        }
    }
    lap_dots(x, y, w, h, lv_dots);
}

void ds_view_free(void)
{
    free(sg.q); free(sg.q2); free(sg.pix); free(sg.dots);
    memset(&sg, 0, sizeof(sg));
    free(lv); lv = NULL;
    free(lv_dots); lv_dots = NULL;
    lv_head = lv_count = 0;
    lv_pushed = false;
    ramp_ok = false;
}
