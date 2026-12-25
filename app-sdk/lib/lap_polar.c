/* See lap_polar.h. */
#include "lap_polar.h"
#include <math.h>
#include <string.h>

#define N LAP_POLAR_WAYS
#define STEP (360.0f / (float)N)
#define RAD 0.01745329f
#define GAP 2                                   /* ways left out that a line still crosses */

static int way(float deg)
{
    const float d = deg - 360 * floorf(deg / 360);
    return (int)(d / STEP + 0.5f) % N;
}
void lap_polar_clear(lap_polar_t *p) { memset(p, 0, sizeof(*p)); }
void lap_polar_put(lap_polar_t *p, float deg, float db)
{
    const int i = way(deg);
    if (!p->n[i]) p->db[i] = db;
    else p->db[i] += (db > p->db[i] ? 0.4f : 0.06f) * (db - p->db[i]);
    if (p->n[i] < 255) p->n[i]++;
}
/* The middle of three, so that one odd reading is no lobe. */
static float mid3(const lap_polar_t *p, int i)
{
    const int a = (i + N - 1) % N, b = (i + 1) % N;
    if (!p->n[i]) return NAN;
    if (!p->n[a] || !p->n[b]) return p->db[i];
    const float x = p->db[a], y = p->db[i], z = p->db[b];
    return fmaxf(fminf(x, y), fminf(fmaxf(x, y), z));
}
float lap_polar_at(const lap_polar_t *p, float deg)
{
    const float d = (deg - 360 * floorf(deg / 360)) / STEP;
    const int i = (int)d % N;
    const float a = mid3(p, i), b = mid3(p, (i + 1) % N), f = d - floorf(d);
    return isnan(a) ? (f > 0.5f ? b : a) : isnan(b) ? (f <= 0.5f ? a : b) : a + (b - a) * f;
}

void lap_polar_read(const lap_polar_t *p, lap_polar_fig_t *out)
{
    memset(out, 0, sizeof(*out));
    int top = -1, low = -1;
    float v[N];
    for (int i = 0; i < N; i++) {
        v[i] = mid3(p, i);
        if (isnan(v[i])) continue;
        out->heard++;
        if (top < 0 || v[i] > v[top]) top = i;
        if (low < 0 || v[i] < v[low]) low = i;
    }
    if (top < 0) return;
    out->top_db = v[top]; out->top_deg = (float)top * STEP;
    out->low_db = v[low]; out->low_deg = (float)low * STEP;
    /* A direction is a slow change over the turn. When one way differs from the
       next about as much as all of them differ, the level itself is unsteady. */
    float step = 0;
    int pairs = 0;
    for (int i = 0; i < N; i++) if (!isnan(v[i]) && !isnan(v[(i + 1) % N])) { step += fabsf(v[i] - v[(i + 1) % N]); pairs++; }
    out->clear = out->heard * 2 >= N && pairs > 0 && out->top_db - out->low_db >= 4 && out->top_db - out->low_db > 12 * step / (float)pairs;

    /* Out to both sides until it is 3 dB down. A quick turn leaves a way or two
       out, those are stepped over; a wider gap ends it. */
    float edge[2] = { 0, 0 };
    bool have[2] = { false, false };
    for (int s = 0; s < 2; s++) {
        float last = v[top];
        int from = 0;
        for (int k = 1; k < N / 2; k++) {
            const float now = v[(top + (s ? k : N - k)) % N];
            if (isnan(now)) { if (k - from > GAP) break; continue; }
            if (now <= v[top] - 3) {
                edge[s] = ((float)from + (last > now ? (float)(k - from) * (last - (v[top] - 3)) / (last - now) : 0)) * STEP;
                have[s] = true;
                break;
            }
            last = now;
            from = k;
        }
    }
    if (have[0] && have[1]) {                   /* the middle between them is surer than the one strongest way */
        out->width_deg = edge[0] + edge[1];
        const float m = out->top_deg + (edge[1] - edge[0]) / 2;
        out->top_deg = m - 360 * floorf(m / 360);
    }
    float sum = 0;
    int n = 0;
    for (int k = -3; k <= 3; k++) {
        const float b = v[(way(out->top_deg + 180) + k + N) % N];
        if (!isnan(b)) { sum += b; n++; }
    }
    if (n >= 4) out->back_db = out->top_db - sum / (float)n;
}

bool lap_polar_begin(lap_plot_t *plot, int x, int y, int w, int h)
{
    /* A cell is 10 wide and 17 high, so a dot is a little wider than high. */
    const float a = (float)(w * 10), b = (float)(h * 17), r = a < b ? a : b;
    return r > 0 && lap_plot_begin(plot, x, y, w, h, -a / r, a / r, -b / r, b / r);
}
static void at(float deg, float r, float *x, float *y) { *x = r * sinf(deg * RAD); *y = r * cosf(deg * RAD); }
void lap_polar_rings(lap_plot_t *plot, int rings, uint8_t attr)
{
    for (int k = 1; k <= rings; k++) {
        const float r = (float)k / (float)rings;
        for (float d = 0; d < 360; d += 6 / r) {
            float x, y;
            at(d, r * 0.995f, &x, &y);
            lap_plot_dot(plot, x, y, attr);
        }
    }
}
void lap_polar_shape(lap_plot_t *plot, const lap_polar_t *p, float up, float lo, float hi, int every, uint8_t attr)
{
    float lx = 0, ly = 0;
    int had = -N;
    for (int i = 0; i <= N + GAP; i++) {
        const float v = mid3(p, i % N);
        if (isnan(v)) continue;
        float r = (v - lo) / (hi - lo), x, y;
        r = r < 0 ? 0 : r > 1 ? 1 : r;
        at((float)i * STEP - up, r, &x, &y);
        if (i - had <= GAP + 1) lap_plot_line(plot, lx, ly, x, y, every, attr); else lap_plot_dot(plot, x, y, attr);
        lx = x; ly = y; had = i;
    }
}
void lap_polar_ray(lap_plot_t *plot, float deg, float from, float to, int every, uint8_t attr)
{
    float ax, ay, bx, by;
    at(deg, from, &ax, &ay);
    at(deg, to, &bx, &by);
    lap_plot_line(plot, ax, ay, bx, by, every, attr);
}
void lap_polar_cell(const lap_plot_t *plot, float deg, float r, int *col, int *row)
{
    float x, y;
    int px, py;
    at(deg, r, &x, &y);
    lap_plot_xy(plot, x, y, &px, &py);
    *col = plot->x + (px >= 0 ? px / 2 : -1);
    *row = plot->y + (py >= 0 ? py / 4 : -1);
}
