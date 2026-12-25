/* See lap_chart.h. The sums are RECEIVER's own (fm_chart.c). */
#include "lakeshark_app.h"
#include "lap_chart.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define M_LAT 111194.9
#define RAD   0.017453292519943295

/* An app has the float half of the maths library only. */
static double most(double a, double b) { return a > b ? a : b; }
static double least(double a, double b) { return a < b ? a : b; }
static double away(double a) { return a < 0 ? -a : a; }
static long near_(double a) { return (long)(a < 0 ? a - 0.5 : a + 0.5); }
static double wrap(double d) { return d > 180 ? d - 360 : d < -180 ? d + 360 : d; }

bool lap_chart_fit(lap_chart_t *c, int x, int y, int w, int h, bool here, double lat, double lon,
                   const double (*at)[2], int n, int zoom)
{
    memset(c, 0, sizeof(*c));
    if (w > 0 && w * h > LAP_CHART_CELLS) h = LAP_CHART_CELLS / w;
    if (w < 8 || h < 4 || (!here && n < 1)) return false;
    int cw = 10, ch = 17;
    lap_cell_px(&cw, &ch);
    c->x = x; c->y = y; c->w = w; c->h = h; c->here = here;
    c->asp = cw > 0 && ch > 0 ? cw * 2.0 / ch : 1;
    if (!here) {
        double la = 0, lo = 0;
        for (int i = 0; i < n; i++) { la += at[i][0]; lo += wrap(at[i][1] - at[0][1]); }
        lat = la / n; lon = wrap(at[0][1] + lo / n);
    }
    c->lat = lat; c->lon = lon;
    const double hw = (w - 6) * c->asp, hh = h * 2 - 5, coslat = cosf((float)(lat * RAD));
    double need = 0;
    for (int i = 0; i < n; i++) {
        const double e = away(wrap(at[i][1] - lon)) * M_LAT * coslat, no = away(at[i][0] - lat) * M_LAT;
        need = most(need, most(e / hw, no / hh));
    }
    /* One place, or several in one spot, still gets a chart a person can read. */
    c->m_dot = most(need, (n ? 400.0 : 8000.0) / least(hw, hh));
    for (; zoom > 0; zoom--) c->m_dot /= 2;
    for (; zoom < 0; zoom++) c->m_dot *= 2;
    return true;
}
void lap_chart_xy(const lap_chart_t *c, double lat, double lon, int *px, int *py)
{
    const double e = wrap(lon - c->lon) * M_LAT * cosf((float)(c->lat * RAD)), n = (lat - c->lat) * M_LAT;
    *px = c->w + (int)near_(most(-1e6, least(1e6, e / (c->m_dot * c->asp))));
    *py = c->h * 2 - (int)near_(most(-1e6, least(1e6, n / c->m_dot)));
}
void lap_chart_go(const lap_chart_t *c, int px, int py, double deg, double m, int *px1, int *py1)
{
    *px1 = px + (int)near_(sinf((float)(deg * RAD)) * (float)(m / (c->m_dot * c->asp)));
    *py1 = py - (int)near_(cosf((float)(deg * RAD)) * (float)(m / c->m_dot));
}
double lap_chart_ring(const lap_chart_t *c, bool imperial)
{
    const double reach = c->h * 2 * c->m_dot;
    const double unit = imperial ? (reach < 1800 ? 0.3048 : 1609.344) : reach < 2000 ? 1 : 1000;
    const double room = reach / unit * 0.55;
    double step = 1;                    /* the power of ten under the reach */
    while (step * 10 <= reach / unit) step *= 10;
    while (step > reach / unit && step > 1e-6) step /= 10;
    if (step * 5 <= room) step *= 5;
    else if (step * 2 <= room) step *= 2;
    else if (step > room) step /= 2;
    return step * unit;
}

void lap_chart_dot(lap_chart_t *c, int px, int py, uint8_t attr)
{
    static const uint8_t BIT[4][2] = { { 1, 8 }, { 2, 16 }, { 4, 32 }, { 64, 128 } };
    if (px < 0 || py < 0 || px >= c->w * 2 || py >= c->h * 4) return;
    const int at = py / 4 * c->w + px / 2;
    c->dot[at] |= BIT[py & 3][px & 1];
    c->ink[at] = attr;
}
void lap_chart_line(lap_chart_t *c, int px0, int py0, int px1, int py1, int every, uint8_t attr)
{
    /* Clipped by halves first: an end can lie a million dots away. */
    const double dx = px1 - px0, dy = py1 - py0;
    double a = 0, b = 1;
    const double p[4] = { -dx, dx, -dy, dy }, q[4] = { px0, c->w * 2 - 1 - px0, py0, c->h * 4 - 1 - py0 };
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0) { if (q[i] < 0) return; continue; }
        const double t = q[i] / p[i];
        if (p[i] < 0) a = most(a, t); else b = least(b, t);
    }
    if (a > b) return;
    const double x0 = px0 + a * dx, y0 = py0 + a * dy, ex = (b - a) * dx, ey = (b - a) * dy;
    const int n = (int)ceilf(fmaxf(fabsf((float)ex), fabsf((float)ey)));
    if (every < 1) every = 1;
    for (int i = 0; i <= n; i += every)
        lap_chart_dot(c, (int)near_(x0 + ex * i / (n ? n : 1)), (int)near_(y0 + ey * i / (n ? n : 1)), attr);
}
void lap_chart_ground(lap_chart_t *c, bool imperial, uint8_t rings, uint8_t axes)
{
    const double ring = lap_chart_ring(c, imperial);
    lap_chart_line(c, 0, c->h * 2, c->w * 2 - 1, c->h * 2, 4, axes);
    lap_chart_line(c, c->w, 0, c->w, c->h * 4 - 1, 4, axes);
    for (int i = 1; i <= 6; i++) {
        const double ry = ring * i / c->m_dot, rx = ry / c->asp;
        if (rx > c->w * 2 && ry > c->h * 4) break;
        if (rx < 3 || ry < 3) continue;
        const int n = (int)(6.283 * most(rx, ry) / 3);          /* a dot every third */
        for (int k = 0; k < n; k++) {
            const float t = (float)k * 6.2831853f / (float)n;
            lap_chart_dot(c, c->w + (int)near_(cosf(t) * (float)rx), c->h * 2 + (int)near_(sinf(t) * (float)ry), rings);
        }
    }
}
void lap_chart_flush(lap_chart_t *c)
{
    for (int i = 0; i < c->w * c->h; i++)
        if (c->dot[i]) lap_put_cell(c->x + i % c->w, c->y + i / c->w, LAP_BRAILLE(c->dot[i]), c->ink[i]);
    memset(c->dot, 0, sizeof(c->dot));
}

void lap_chart_keep(lap_chart_t *c, int x, int y, int w)
{
    if (c->names >= LAP_CHART_NAMES) return;
    c->name[c->names].x = (int16_t)x; c->name[c->names].y = (int16_t)y; c->name[c->names++].w = (int16_t)w;
}
void lap_chart_middle(lap_chart_t *c, uint8_t attr)
{
    const int cx = c->x + c->w / 2, cy = c->y + c->h / 2;
    lap_put_str(cx, c->y, "N", attr);
    lap_chart_keep(c, cx, c->y, 1);
    if (!c->here) return;
    lap_put_str(cx - 1, cy, "(@)", attr);
    lap_chart_keep(c, cx - 1, cy, 3);
}
bool lap_chart_name(lap_chart_t *c, int px, int py, uint8_t attr, const char *text, bool must)
{
    const int w = (int)strlen(text), x = c->x + px / 2, y = c->y + py / 4;
    if (!w || w > c->w || px < 0 || py < 0 || px >= c->w * 2 || py >= c->h * 4) return false;
    const int at_x[8] = { x + 2, x - 1 - w, x + 2, x + 2, x - 1 - w, x - 1 - w, x - w / 2, x - w / 2 };
    static const signed char at_y[8] = { 0, 0, 1, -1, 1, -1, 2, -2 };
    int go = -1;
    for (int k = 0; k < 8 && go < 0; k++) {
        const int nx = at_x[k], ny = y + at_y[k];
        bool room = nx >= c->x && nx + w <= c->x + c->w && ny >= c->y && ny < c->y + c->h;
        for (int i = 0; i < c->names && room; i++)
            room = ny != c->name[i].y || nx + w <= c->name[i].x || nx >= c->name[i].x + c->name[i].w;
        if (room) go = k;
    }
    if (go < 0 && !must) return false;
    int nx = go >= 0 ? at_x[go] : at_x[0] + w <= c->x + c->w ? at_x[0] : at_x[1];
    if (nx < c->x) nx = c->x;
    const int ny = go >= 0 ? y + at_y[go] : y;
    lap_chart_keep(c, nx - 1, ny, w + 2);
    lap_put_str(nx, ny, text, attr);
    return true;
}
void lap_chart_rings(lap_chart_t *c, bool imperial, uint8_t attr)
{
    const double ring = lap_chart_ring(c, imperial);
    const bool far = ring >= (imperial ? 800 : 1000);
    for (int i = 1; i <= 3; i++) {
        const int down = (int)near_(ring * i / c->m_dot / 4);
        if (down < 2 || down >= c->h / 2) continue;
        char t[24];
        snprintf(t, sizeof(t), "%g %s", ring * i / (imperial ? far ? 1609.344 : 0.3048 : far ? 1000 : 1),
                 imperial ? far ? "mi" : "ft" : far ? "km" : "m");
        (void)lap_chart_name(c, c->w, c->h * 2 + down * 4, attr, t, false);
    }
}

bool lap_chart_pass(double e, double n, double ve, double vn, double *m, double *s)
{
    const double v2 = ve * ve + vn * vn;
    if (v2 < 0.06) return false;                /* under half a knot is standing still */
    const double t = -(e * ve + n * vn) / v2;
    if (t <= 0) return false;
    if (s) *s = t;
    if (m) *m = hypotf((float)(e + ve * t), (float)(n + vn * t));
    return true;
}
