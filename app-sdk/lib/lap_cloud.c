#include "lap_cloud.h"
#include "lakeshark_app.h"
#include <math.h>
#include <string.h>

static const float FROM[LAP_CLOUD_INKS] = { 0, 0.01f, 0.05f, 0.15f, 0.35f, 0.70f };
static const uint8_t INK[LAP_CLOUD_INKS] = { LAP_BLUE, LAP_BLUE | LAP_BRIGHT, LAP_CYAN, LAP_GREEN | LAP_BRIGHT,
                                             LAP_YELLOW | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT };
static const uint8_t BIT[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };

size_t lap_cloud_bytes(int bins, int levels)
{
    return bins > 0 && levels > 0 ? sizeof(float) * (size_t)bins * (size_t)(levels + 1) : 0;
}
void lap_cloud_clear(lap_cloud_t *c)
{
    if (c->hit) memset(c->hit, 0, lap_cloud_bytes(c->bins, c->levels));
    c->w = 1;
    c->lines = 0;
}
bool lap_cloud_init(lap_cloud_t *c, void *mem, int bins, int levels, float bottom_db, float step_db)
{
    memset(c, 0, sizeof(*c));
    if (!mem || bins < 1 || levels < 2 || !(step_db > 0)) return false;
    c->bins = bins; c->levels = levels; c->bottom = bottom_db; c->step = step_db;
    c->hit = mem;
    c->seen = c->hit + (size_t)bins * (size_t)levels;
    c->grow = 1;
    lap_cloud_clear(c);
    return true;
}
void lap_cloud_memory(lap_cloud_t *c, float lines)
{
    c->keep = lines > 1 ? lines : 0;
    c->grow = lines > 1 ? expf(1 / lines) : 1;
}
static int level(const lap_cloud_t *c, float db)
{
    const float k = (db - c->bottom) / c->step;
    return k >= (float)(c->levels - 1) ? c->levels - 1 : k > 0 ? (int)k : 0;      /* not a number: the lowest */
}
void lap_cloud_add(lap_cloud_t *c, const float *db)
{
    if (!c->hit) return;
    if (c->w > 1e15f) {                         /* newer lines weigh more; start again at 1 before it overflows */
        const float k = 1 / c->w;
        const size_t n = (size_t)c->bins * (size_t)(c->levels + 1);
        for (size_t i = 0; i < n; i++) c->hit[i] = c->hit[i] * k > 1e-12f ? c->hit[i] * k : 0;
        c->w = 1;
    }
    for (int b = 0; b < c->bins; b++) {
        c->hit[b * c->levels + level(c, db[b])] += c->w;
        c->seen[b] += c->w;
    }
    c->w *= c->grow;
    c->lines++;
}
void lap_cloud_shift(lap_cloud_t *c, int d)
{
    if (!c->hit || !d) return;
    const int n = c->bins, L = c->levels, a = d < 0 ? -d : d;
    if (a >= n) { lap_cloud_clear(c); return; }
    const size_t row = sizeof(float) * (size_t)L, left = (size_t)(n - a);
    if (d > 0) {
        memmove(c->hit, c->hit + a * L, row * left);
        memmove(c->seen, c->seen + a, sizeof(float) * left);
        memset(c->hit + (n - a) * L, 0, row * (size_t)a);
        memset(c->seen + (n - a), 0, sizeof(float) * (size_t)a);
    } else {
        memmove(c->hit + a * L, c->hit, row * left);
        memmove(c->seen + a, c->seen, sizeof(float) * left);
        memset(c->hit, 0, row * (size_t)a);
        memset(c->seen, 0, sizeof(float) * (size_t)a);
    }
}
/* What still counts as kept: with a memory, one line three memories old. */
static float least(const lap_cloud_t *c, int bin)
{
    return c->keep ? c->seen[bin] * 0.05f / c->keep : 0;
}
float lap_cloud_share(const lap_cloud_t *c, int bin, float db)
{
    if (!c->hit || bin < 0 || bin >= c->bins || !(c->seen[bin] > 0)) return -1;
    float sum = 0;
    const float *h = c->hit + bin * c->levels;
    for (int k = level(c, db); k < c->levels; k++) sum += h[k];
    return sum <= least(c, bin) ? 0 : sum >= c->seen[bin] ? 1 : sum / c->seen[bin];
}
float lap_cloud_usual(const lap_cloud_t *c, int bin)
{
    if (!c->hit || bin < 0 || bin >= c->bins || !(c->seen[bin] > 0)) return NAN;
    float sum = 0;
    const float *h = c->hit + bin * c->levels, half = c->seen[bin] * 0.5f;
    for (int k = 0; k < c->levels; k++)
        if ((sum += h[k]) >= half) return c->bottom + c->step * ((float)k + 0.5f);
    return c->bottom + c->step * (float)c->levels;
}
float lap_cloud_top(const lap_cloud_t *c, int bin)
{
    if (!c->hit || bin < 0 || bin >= c->bins || !(c->seen[bin] > 0)) return NAN;
    const float *h = c->hit + bin * c->levels, min = least(c, bin);
    for (int k = c->levels - 1; k > 0; k--)
        if (h[k] > min) return c->bottom + c->step * ((float)k + 0.5f);
    return c->bottom;
}
float lap_cloud_from(int ink) { return FROM[ink < 0 ? 0 : ink >= LAP_CLOUD_INKS ? LAP_CLOUD_INKS - 1 : ink]; }
uint8_t lap_cloud_ink(float share)
{
    int k = LAP_CLOUD_INKS - 1;
    while (k > 0 && share < FROM[k]) k--;
    return LAP_ATTR(INK[k], LAP_BLACK);
}

void lap_cloud_draw(const lap_cloud_t *c, int x, int y, int w, int h, float lo, float hi, float rare, const float *live)
{
    if (!c->hit || w < 1 || h < 1 || !(hi > lo)) return;
    const float per = (hi - lo) / (float)(h * 4);               /* dB a dot */
    for (int cx = 0; cx < w; cx++) {
        int from[2], to[2], now[2] = { -1, -1 };
        for (int s = 0; s < 2; s++) {
            const int d = cx * 2 + s;
            from[s] = (int)((int64_t)d * c->bins / (w * 2));
            to[s] = (int)((int64_t)(d + 1) * c->bins / (w * 2));
            if (to[s] <= from[s]) to[s] = from[s] + 1;
            if (live) {
                float v = live[from[s]];
                for (int b = from[s] + 1; b < to[s]; b++) if (live[b] > v) v = live[b];
                now[s] = (int)((hi - v) / per);
            }
        }
        for (int cy = 0; cy < h; cy++) {
            uint8_t dots = 0, line = 0;
            float cell = 0;
            const float top = hi - per * (float)(cy * 4);
            for (int s = 0; s < 2; s++) {
                for (int b = from[s]; b < to[s]; b++) {
                    if (!(c->seen[b] > 0)) continue;
                    const float *hit = c->hit + b * c->levels, min = least(c, b);
                    float sum = 0;
                    int had = -1;
                    for (int r = 0; r < 4; r++) {
                        const float db = top - per * ((float)r + 0.5f);
                        if (db < c->bottom) break;
                        const int k = level(c, db);
                        if (!(hit[k] > min)) continue;
                        dots |= BIT[s][r];
                        if (k != had) sum += hit[k];
                        had = k;
                    }
                    if (sum > cell * c->seen[b]) cell = sum / c->seen[b];
                }
                if (now[s] >= cy * 4 && now[s] < cy * 4 + 4) line |= BIT[s][now[s] - cy * 4];
            }
            if (!(dots | line)) continue;
            uint8_t ink = lap_cloud_ink(cell);
            if (dots && cell < FROM[1] && top - per * 4 >= rare - per * 2) ink = LAP_CLOUD_RARE;
            lap_put_cell(x + cx, y + cy, LAP_BRAILLE(dots | line), dots ? ink : LAP_ATTR(LAP_WHITE, LAP_BLACK));
        }
    }
}

void lap_cloud_often(const float *share, int bins, int x, int y, int w, int h)
{
    if (bins < 1 || w < 1 || h < 1) return;
    for (int cx = 0; cx < w; cx++) {
        int tall[2];
        float most = 0;
        for (int s = 0; s < 2; s++) {
            const int d = cx * 2 + s, from = (int)((int64_t)d * bins / (w * 2));
            int to = (int)((int64_t)(d + 1) * bins / (w * 2));
            float v = share[from];
            if (to <= from) to = from + 1;
            for (int b = from + 1; b < to; b++) if (share[b] > v) v = share[b];
            tall[s] = v > 0.0001f ? (int)((log10f(v) + 3) / 3 * (float)(h * 4 - 1) + 1.5f) : 0;
            if (v > 0.0001f && tall[s] < 1) tall[s] = 1;
            if (v > most) most = v;
        }
        for (int cy = 0; cy < h; cy++) {
            uint8_t dots = 0;
            for (int s = 0; s < 2; s++)
                for (int r = 0; r < 4; r++)
                    if (h * 4 - (cy * 4 + r) <= tall[s]) dots |= BIT[s][r];
            if (dots) lap_put_cell(x + cx, y + cy, LAP_BRAILLE(dots), most < FROM[1] ? LAP_CLOUD_RARE : lap_cloud_ink(most));
        }
    }
}
