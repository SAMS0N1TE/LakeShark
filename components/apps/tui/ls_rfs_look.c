#include "ls_rfs_look.h"

#include <math.h>
#include <string.h>

#define M_PER_DEG_LAT 111132.0

bool ls_rfs_look_cell(const ls_rfs_grid_t *g, double lat, double lon, int *ix, int *iy)
{
    if (!g || !g->origin_set || !(g->cell_m > 0) || !isfinite(lat) || !isfinite(lon)) return false;
    double dlon = lon - g->lon0;
    if (dlon > 180) dlon -= 360;
    if (dlon < -180) dlon += 360;
    const double x = floor(dlon * g->m_per_deg_lon / g->cell_m), y = floor((lat - g->lat0) * M_PER_DEG_LAT / g->cell_m);
    if (fabs(x) > INT16_MAX || fabs(y) > INT16_MAX) return false;
    *ix = (int)x;
    *iy = (int)y;
    return true;
}

bool ls_rfs_look_between(const ls_rfs_grid_t *g, int ix, int iy, int ch, ls_rfs_metric_t m, int reach, float *out)
{
    if (!g || !out || ls_rfs_grid_find(g, ix, iy) >= 0) return false;
    float sum = 0, weight = 0;
    int near = 0;
    for (int dy = -reach; dy <= reach; dy++)
        for (int dx = -reach; dx <= reach; dx++) {
            const int d2 = dx * dx + dy * dy;
            if (!d2 || d2 > reach * reach) continue;
            float v;
            if (!ls_rfs_grid_value(g, ls_rfs_grid_find(g, ix + dx, iy + dy), ch, m, &v)) continue;
            sum += v / d2;
            weight += 1.0f / d2;
            near++;
        }
    if (near < 2) return false;
    *out = sum / weight;
    return true;
}

void ls_rfs_look_window(const ls_rfs_grid_t *g, int x0, int y0, int cols, int rows, int ch, ls_rfs_metric_t m,
                        int reach, float *val, float *weight, uint8_t *near)
{
    const int n = cols * rows;
    for (int i = 0; i < n; i++) { val[i] = weight[i] = 0; near[i] = 0; }
    for (int i = 0; g && i < g->count; i++) {
        const int cx = g->cell[i].ix - x0, cy = g->cell[i].iy - y0;
        if (cx < -reach || cy < -reach || cx >= cols + reach || cy >= rows + reach) continue;
        const bool in = cx >= 0 && cy >= 0 && cx < cols && cy < rows;
        float v;
        const bool heard = ls_rfs_grid_value(g, i, ch, m, &v);
        /* A walked cell is never estimated, heard or not. */
        if (in) { near[cy * cols + cx] = heard ? LS_RFS_WALKED : LS_RFS_WALKED - 1; val[cy * cols + cx] = heard ? v : 0; }
        if (!heard) continue;
        for (int dy = -reach; dy <= reach; dy++) {
            const int y = cy + dy;
            if (y < 0 || y >= rows) continue;
            for (int dx = -reach; dx <= reach; dx++) {
                const int x = cx + dx, d2 = dx * dx + dy * dy, k = y * cols + x;
                if (x < 0 || x >= cols || !d2 || d2 > reach * reach || near[k] >= LS_RFS_WALKED - 1) continue;
                val[k] += v / d2;
                weight[k] += 1.0f / d2;
                near[k]++;
            }
        }
    }
    for (int i = 0; i < n; i++) {
        if (near[i] == LS_RFS_WALKED) continue;
        if (near[i] == LS_RFS_WALKED - 1) near[i] = 0;
        val[i] = near[i] >= 2 && weight[i] > 0 ? val[i] / weight[i] : NAN;
    }
}

bool ls_rfs_look_cover(const ls_rfs_grid_t *g, ls_rfs_cover_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!g || g->count < 1) return false;
    out->cells = g->count;
    out->x0 = out->x1 = g->cell[0].ix;
    out->y0 = out->y1 = g->cell[0].iy;
    for (int i = 0; i < g->count; i++) {
        const ls_rfs_cell_t *c = &g->cell[i];
        if (c->ix < out->x0) out->x0 = c->ix;
        if (c->ix > out->x1) out->x1 = c->ix;
        if (c->iy < out->y0) out->y0 = c->iy;
        if (c->iy > out->y1) out->y1 = c->iy;
        out->rows += c->rows;
    }
    const double one = (double)g->cell_m * g->cell_m;
    const double box = (double)(out->x1 - out->x0 + 1) * (out->y1 - out->y0 + 1);
    out->area_m2 = one * g->count;
    out->box_m2 = one * box;
    out->percent = (int)(100.0 * g->count / box + 0.5);
    return true;
}

int ls_rfs_look_best(const ls_rfs_grid_t *g, int ch, ls_rfs_metric_t m, float *v)
{
    int best = -1;
    float top = 0, x;
    for (int i = 0; g && i < g->count; i++)
        if (ls_rfs_grid_value(g, i, ch, m, &x) && (best < 0 || x > top)) { best = i; top = x; }
    if (best >= 0 && v) *v = top;
    return best;
}

int ls_rfs_look_spread(const ls_rfs_grid_t *g, int ch, ls_rfs_metric_t m, float lo, float hi, uint16_t *bin, int n)
{
    memset(bin, 0, (size_t)n * sizeof(bin[0]));
    int counted = 0;
    float v;
    for (int i = 0; g && hi > lo && i < g->count; i++) {
        if (!ls_rfs_grid_value(g, i, ch, m, &v)) continue;
        int k = (int)floorf((v - lo) / (hi - lo) * n);
        bin[k < 0 ? 0 : k >= n ? n - 1 : k]++;
        counted++;
    }
    return counted;
}

int ls_rfs_look_same_channel(const ls_rfs_ch_t *now, const ls_rfs_ch_t *then, int nthen)
{
    int best = -1;
    uint32_t off = 0;
    for (int i = 0; i < nthen; i++) {
        const uint32_t d = now->hz > then[i].hz ? now->hz - then[i].hz : then[i].hz - now->hz;
        const uint32_t half = (now->bw_hz > then[i].bw_hz ? now->bw_hz : then[i].bw_hz) / 2;
        if (d <= half && (best < 0 || d < off)) { best = i; off = d; }
    }
    return best;
}

bool ls_rfs_look_change(const ls_rfs_grid_t *now, const ls_rfs_grid_t *then, const int *map, int ch,
                        ls_rfs_metric_t m, float *delta, ls_rfs_change_t *out)
{
    memset(out, 0, sizeof(*out));
    out->most_cell = out->least_cell = -1;
    if (!now || !then || !map || !delta) return false;
    double sum = 0;
    for (int i = 0; i < now->count; i++) {
        delta[i] = NAN;
        double lat, lon;
        int ix, iy;
        ls_rfs_grid_centre(now, i, &lat, &lon);
        if (!ls_rfs_look_cell(then, lat, lon, &ix, &iy)) continue;
        const int k = ls_rfs_grid_find(then, ix, iy);
        if (k < 0) continue;
        float a = NAN, b = NAN, v;
        for (int c = ch < 0 ? 0 : ch; c < (ch < 0 ? now->nch : ch + 1); c++) {
            if (map[c] < 0) continue;
            if (ls_rfs_grid_value(now, i, c, m, &v) && !(v <= a)) a = v;
            if (ls_rfs_grid_value(then, k, map[c], m, &v) && !(v <= b)) b = v;
        }
        if (!isfinite(a) || !isfinite(b)) continue;
        const float d = delta[i] = a - b;
        out->common++;
        sum += d;
        if (d >= LS_RFS_CHANGE_DB) out->louder++;
        if (d <= -LS_RFS_CHANGE_DB) out->quieter++;
        if (out->most_cell < 0 || d > out->most) { out->most = d; out->most_cell = i; }
        if (out->least_cell < 0 || d < out->least) { out->least = d; out->least_cell = i; }
    }
    if (out->common) out->mean = (float)(sum / out->common);
    return out->common > 0;
}
