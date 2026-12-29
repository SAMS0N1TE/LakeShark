#include "lap_film.h"
#include "lakeshark_app.h"
#include "lap_plot.h"
#include <math.h>
#include <string.h>

static const uint8_t BIT[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };

size_t lap_film_bytes(int bins, int slots) { return bins > 0 && slots > 0 ? (size_t)bins * (size_t)slots : 0; }
void lap_film_clear(lap_film_t *f)
{
    if (f->v) memset(f->v, 0, lap_film_bytes(f->bins, f->slots));
    f->ms = 0;
    f->used = 0;
    f->slot_ms = f->first_ms;
}
bool lap_film_init(lap_film_t *f, void *mem, int bins, int slots, uint32_t slot_ms, float bottom_db)
{
    memset(f, 0, sizeof(*f));
    if (!mem || bins < 1 || slots < 2 || slots % 2 || !slot_ms) return false;
    f->bins = bins; f->slots = slots; f->v = mem; f->bottom = bottom_db; f->first_ms = slot_ms;
    lap_film_clear(f);
    return true;
}
static void fold(lap_film_t *f)
{
    const int half = f->slots / 2;
    for (int s = 0; s < half; s++) {
        uint8_t *d = f->v + (size_t)s * f->bins;
        const uint8_t *a = f->v + (size_t)(2 * s) * f->bins, *b = a + f->bins;
        for (int k = 0; k < f->bins; k++) d[k] = a[k] > b[k] ? a[k] : b[k];
    }
    memset(f->v + (size_t)half * f->bins, 0, (size_t)(f->slots - half) * f->bins);
    f->slot_ms *= 2;
    f->used = (f->used + 1) / 2;
}
void lap_film_add(lap_film_t *f, const float *db, int n, uint32_t now_ms)
{
    if (!f->v || n < f->bins) return;
    if (f->used) f->ms += now_ms - f->last_ms;
    f->last_ms = now_ms;
    while (f->ms / f->slot_ms >= (uint64_t)f->slots) fold(f);
    const int s = (int)(f->ms / f->slot_ms);
    f->used = s + 1;
    uint8_t *d = f->v + (size_t)s * f->bins;
    for (int k = 0, b = 0; k < f->bins; k++) {
        const int a = b;
        b = n == f->bins ? k + 1 : (int)((int64_t)(k + 1) * n / f->bins);
        float v = db[a];
        for (int i = a + 1; i < b; i++) if (db[i] > v) v = db[i];
        v -= f->bottom;
        const uint8_t q = v >= 254 ? 255 : v > 0 ? (uint8_t)(1 + (int)v) : 1;
        if (q > d[k]) d[k] = q;
    }
}
void lap_film_shift(lap_film_t *f, int d)
{
    if (!f->v || !d) return;
    const int a = d < 0 ? -d : d;
    for (int s = 0; s < f->used; s++) {
        uint8_t *r = f->v + (size_t)s * f->bins;
        if (a >= f->bins) { memset(r, 0, (size_t)f->bins); continue; }
        if (d > 0) { memmove(r, r + a, (size_t)(f->bins - a)); memset(r + f->bins - a, 0, (size_t)a); }
        else { memmove(r + a, r, (size_t)(f->bins - a)); memset(r, 0, (size_t)a); }
    }
}
static uint8_t most(const lap_film_t *f, int s0, int s1, int b0, int b1)
{
    uint8_t m = 0;
    if (s0 < 0) s0 = 0;
    if (b0 < 0) b0 = 0;
    if (s1 > f->used) s1 = f->used;
    if (b1 > f->bins) b1 = f->bins;
    for (int s = s0; s < s1; s++) {
        const uint8_t *r = f->v + (size_t)s * f->bins;
        for (int b = b0; b < b1; b++) if (r[b] > m) m = r[b];
    }
    return m;
}
static float level(const lap_film_t *f, uint8_t q) { return q ? f->bottom + (float)q - 0.5f : NAN; }
float lap_film_max(const lap_film_t *f, int s0, int s1, int b0, int b1)
{
    return f->v ? level(f, most(f, s0, s1, b0, b1)) : NAN;
}
/* Slots a dot row stands for: whole ones, so a picture only moves by whole dots. */
static int group(const lap_film_t *f, int h) { const int d = h * 4; return f->used > d ? (f->used + d - 1) / d : 1; }

/* Slots of dot row d, 0 on top. */
static bool row_slots(const lap_film_t *f, int k, int d, int *s0, int *s1)
{
    const int g = (f->used - 1) / k - d;
    *s0 = g * k; *s1 = *s0 + k;
    return g >= 0;
}
void lap_film_draw(const lap_film_t *f, int x, int y, int w, int h, float lit, float hot)
{
    if (!f->v || !f->used || w < 1 || h < 1) return;
    const int k = group(f, h);
    const uint32_t bins = (uint32_t)f->bins, all = (uint32_t)w * 2;
    const float lq = lit - f->bottom + 1;
    for (int cy = 0; cy < h; cy++) {
        int first[4];                           /* the slots of these four rows of dots, below 0 for none */
        for (int r = 0; r < 4; r++) { int s1; row_slots(f, k, cy * 4 + r, &first[r], &s1); }
        for (int cx = 0; cx < w; cx++) {
            uint8_t dots = 0, top = 0;
            for (int s = 0; s < 2; s++) {
                const uint32_t d = (uint32_t)(cx * 2 + s);
                const int b0 = (int)(d * bins / all);
                int b1 = (int)((d + 1) * bins / all);
                if (b1 <= b0) b1 = b0 + 1;
                for (int r = 0; r < 4; r++) {
                    if (first[r] < 0) continue;
                    const uint8_t q = most(f, first[r], first[r] + k, b0, b1);
                    if (q > top) top = q;
                    if ((float)q >= lq) dots |= BIT[s][r];
                }
            }
            if (dots) lap_put_cell(x + cx, y + cy, LAP_BRAILLE(dots), lap_plot_heat(0.25f + 0.75f * (level(f, top) - lit) / (hot > lit ? hot - lit : 1)));
            else if (top) lap_put_cell(x + cx, y + cy, LAP_BRAILLE(0x04), LAP_ATTR(LAP_BLACK | LAP_BRIGHT, LAP_BLACK));
        }
    }
}
uint64_t lap_film_row_ms(const lap_film_t *f, int h, int row)
{
    if (!f->used || h < 1) return 0;
    const uint64_t g = (uint64_t)f->slot_ms * (uint64_t)group(f, h), into = f->ms % g;     /* the newest dot is part full */
    return row ? into + g * (uint64_t)(row * 4 - 1) : 0;
}
bool lap_film_pick(const lap_film_t *f, int w, int h, int col, int row, lap_film_spot_t *out)
{
    if (!f->v || !f->used || w < 1 || h < 1) return false;
    const int k = group(f, h);
    uint8_t best = 0;
    for (int d = (row - 1) * 4; d < (row + 2) * 4; d++) {
        int s0, s1;
        if (d < 0 || d >= h * 4 || !row_slots(f, k, d, &s0, &s1)) continue;
        if (s1 > f->used) s1 = f->used;
        int b0 = (int)((int64_t)(col - 1) * f->bins / w), b1 = (int)((int64_t)(col + 2) * f->bins / w);
        if (b0 < 0) b0 = 0;
        if (b1 > f->bins) b1 = f->bins;
        for (int s = s0; s < s1; s++)
            for (int b = b0; b < b1; b++) {
                const uint8_t q = f->v[(size_t)s * f->bins + b];
                if (q <= best) continue;
                best = q;
                const uint64_t end = (uint64_t)(s + 1) * f->slot_ms;
                *out = (lap_film_spot_t){ b, level(f, q), f->ms > end ? f->ms - end : 0, f->slot_ms,
                                          (int)((int64_t)b * w / f->bins), d / 4 };
            }
    }
    return best > 0;
}
int lap_film_lane(const lap_film_t *f, int b0, int b1, float *out, int n)
{
    if (!f->v || n < 1) return 0;
    for (int i = 0; i < n; i++) {
        const int s0 = (int)((int64_t)i * f->used / n);
        int s1 = (int)((int64_t)(i + 1) * f->used / n);
        if (s1 <= s0) s1 = s0 + 1;
        out[i] = lap_film_max(f, s0, s1, b0, b1);
    }
    return n;
}
