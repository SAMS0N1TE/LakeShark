/* See lap_plot.h. */
#include "lakeshark_app.h"
#include "lap_plot.h"
#include <math.h>
#include <string.h>

bool lap_plot_begin(lap_plot_t *p, int x, int y, int w, int h, float x0, float x1, float y0, float y1)
{
    if (w > 0 && w * h > LAP_PLOT_CELLS) h = LAP_PLOT_CELLS / w;
    p->x = x; p->y = y; p->w = w > 0 ? w : 0; p->h = h > 0 ? h : 0;
    p->x0 = x0; p->x1 = x1; p->y0 = y0; p->y1 = y1;
    if (w < 1 || h < 1 || !(x0 < x1 || x1 < x0) || !(y0 < y1 || y1 < y0)) { p->w = p->h = 0; return false; }
    memset(p->dot, 0, (size_t)(w * h));
    return true;
}
static int whole(float f) { return f < -30000 ? -30000 : f > 30000 ? 30000 : (int)floorf(f + 0.5f); }
void lap_plot_xy(const lap_plot_t *p, float vx, float vy, int *px, int *py)
{
    *px = whole((vx - p->x0) / (p->x1 - p->x0) * (float)(p->w * 2 - 1));
    *py = whole((p->y1 - vy) / (p->y1 - p->y0) * (float)(p->h * 4 - 1));
}
void lap_plot_px(lap_plot_t *p, int px, int py, uint8_t attr)
{
    static const uint8_t BIT[4][2] = { { 1, 8 }, { 2, 16 }, { 4, 32 }, { 64, 128 } };
    if (px < 0 || py < 0 || px >= p->w * 2 || py >= p->h * 4) return;
    const int at = py / 4 * p->w + px / 2;
    p->dot[at] |= BIT[py & 3][px & 1];
    p->ink[at] = attr;
}
void lap_plot_dot(lap_plot_t *p, float vx, float vy, uint8_t attr)
{
    int x, y;
    if (!p->w) return;
    lap_plot_xy(p, vx, vy, &x, &y);
    lap_plot_px(p, x, y, attr);
}
void lap_plot_mark(lap_plot_t *p, float vx, float vy, uint8_t attr)
{
    int x, y;
    if (!p->w) return;
    lap_plot_xy(p, vx, vy, &x, &y);
    for (int i = 0; i < 9; i++) lap_plot_px(p, x - 1 + i % 3, y - 1 + i / 3, attr);
}
static void dots(lap_plot_t *p, int x0, int y0, int x1, int y1, int every, uint8_t attr)
{
    const int dx = x1 - x0, dy = y1 - y0, ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy, n = ax > ay ? ax : ay;
    /* An end may lie far outside: only the steps that can fall inside are walked. */
    float a = 0, b = 1;
    const float q[4] = { (float)x0, (float)(p->w * 2 - 1 - x0), (float)y0, (float)(p->h * 4 - 1 - y0) };
    const float d[4] = { (float)-dx, (float)dx, (float)-dy, (float)dy };
    for (int i = 0; i < 4; i++) {
        if (d[i] == 0) { if (q[i] < 0) return; continue; }
        const float t = q[i] / d[i];
        if (d[i] < 0) a = fmaxf(a, t); else b = fminf(b, t);
    }
    if (a > b) return;
    if (every < 1) every = 1;
    int i = (int)(a * (float)n);
    for (i -= i % every; i <= n && (float)i <= b * (float)n + 1; i += every)
        lap_plot_px(p, x0 + (n ? (int)floorf((float)dx * (float)i / (float)n + 0.5f) : 0), y0 + (n ? (int)floorf((float)dy * (float)i / (float)n + 0.5f) : 0), attr);
}
void lap_plot_line(lap_plot_t *p, float ax, float ay, float bx, float by, int every, uint8_t attr)
{
    int x0, y0, x1, y1;
    if (!p->w) return;
    lap_plot_xy(p, ax, ay, &x0, &y0);
    lap_plot_xy(p, bx, by, &x1, &y1);
    dots(p, x0, y0, x1, y1, every, attr);
}
void lap_plot_column(lap_plot_t *p, float vx, float from, float to, uint8_t attr) { lap_plot_line(p, vx, from, vx, to, 1, attr); }
void lap_plot_trace(lap_plot_t *p, const float *v, int n, uint8_t attr)
{
    int lx = 0, ly = 0, x, y;
    bool had = false;
    if (!p->w || n < 2) return;
    for (int i = 0; i < n; i++) {
        if (!(v[i] == v[i])) { had = false; continue; }
        lap_plot_xy(p, p->x0, v[i], &x, &y);
        x = i * (p->w * 2 - 1) / (n - 1);
        if (had) dots(p, lx, ly, x, y, 1, attr); else lap_plot_px(p, x, y, attr);
        lx = x; ly = y; had = true;
    }
}
void lap_plot_grid(lap_plot_t *p, float step_x, float step_y, uint8_t attr)
{
    if (!p->w) return;
    const float xa = fminf(p->x0, p->x1), xb = fmaxf(p->x0, p->x1), ya = fminf(p->y0, p->y1), yb = fmaxf(p->y0, p->y1);
    if (step_x > 0 && (xb - xa) / step_x < 200)
        for (float v = ceilf(xa / step_x) * step_x; v <= xb; v += step_x) lap_plot_line(p, v, p->y0, v, p->y1, 4, attr);
    if (step_y > 0 && (yb - ya) / step_y < 200)
        for (float v = ceilf(ya / step_y) * step_y; v <= yb; v += step_y) lap_plot_line(p, p->x0, v, p->x1, v, 4, attr);
}
void lap_plot_flush(lap_plot_t *p)
{
    for (int i = 0; i < p->w * p->h; i++)
        if (p->dot[i]) lap_put_cell(p->x + i % p->w, p->y + i / p->w, LAP_BRAILLE(p->dot[i]), p->ink[i]);
    if (p->w) memset(p->dot, 0, (size_t)(p->w * p->h));
}
void lap_plot_word(const lap_plot_t *p, float vx, float vy, const char *text, uint8_t attr)
{
    int x, y;
    const int n = (int)strlen(text);
    if (n > p->w || !n) return;
    lap_plot_xy(p, vx, vy, &x, &y);
    if (y < 0 || y >= p->h * 4) return;
    x = x / 2 + 1;
    if (x > p->w - n) x = p->w - n;
    lap_put_str(p->x + (x < 0 ? 0 : x), p->y + y / 4, text, attr);
}
float lap_plot_step(float span, int most)
{
    if (!(span > 0) || most < 1) return 1;
    float s = 1;
    while (span / s > (float)most) s *= 10;
    while (span / (s / 10) <= (float)most) s /= 10;
    return span / (s / 5) <= (float)most ? s / 5 : span / (s / 2) <= (float)most ? s / 2 : s;
}
uint8_t lap_plot_heat(float f)
{
    static const uint8_t HEAT[8] = { LAP_BLUE, LAP_BLUE | LAP_BRIGHT, LAP_CYAN, LAP_GREEN, LAP_GREEN | LAP_BRIGHT,
                                     LAP_YELLOW | LAP_BRIGHT, LAP_RED | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT };
    return LAP_ATTR(HEAT[f <= 0 ? 0 : f >= 1 ? 7 : (int)(f * 8)], LAP_BLACK);
}
char lap_plot_ink(float f) { return " .:-=+*#"[f <= 0 ? 0 : f >= 1 ? 7 : (int)(f * 8)]; }
