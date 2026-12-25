#include "fm_chart.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#ifndef FM_CHART_MATH_ONLY           /* the unit test wants the sums alone */
#include "../../ls_fieldkit.h"
#include "../../ls_map_ink.h"
#include "ls_tz.h"
#endif

#define M_LAT 111194.9
#define RAD   0.017453292519943295

static double wrap(double d) { return d > 180 ? d - 360 : d < -180 ? d + 360 : d; }

bool fm_chart_fit(fm_chart_t *c, tui_rect in, bool here, double lat, double lon,
                  const double (*at)[2], int n, int zoom, double asp)
{
    memset(c, 0, sizeof(*c));
    if (in.w < 8 || in.h < 4 || (!here && n < 1)) return false;
    c->in = in; c->w = in.w * 2; c->h = in.h * 4; c->here = here; c->asp = asp > 0 ? asp : 1;
    if (!here) {
        double la = 0, lo = 0;
        for (int i = 0; i < n; i++) { la += at[i][0]; lo += wrap(at[i][1] - at[0][1]); }
        lat = la / n; lon = wrap(at[0][1] + lo / n);
    }
    c->lat = lat; c->lon = lon;
    /* Everything inside, on whichever side of the pane is the tighter. */
    const double hw = (c->w / 2 - 6) * c->asp, hh = c->h / 2 - 5, coslat = cos(lat * RAD);
    double need = 0;
    for (int i = 0; i < n; i++) {
        const double e = fabs(wrap(at[i][1] - lon)) * M_LAT * coslat, no = fabs(at[i][0] - lat) * M_LAT;
        need = fmax(need, fmax(e / hw, no / hh));
    }
    /* One place, or several in one spot, still gets a chart a person can read. */
    c->m_dot = fmax(need, (n ? 400.0 : 8000.0) / fmin(hw, hh));
    while (zoom > 0) { c->m_dot /= 2; zoom--; }
    while (zoom < 0) { c->m_dot *= 2; zoom++; }
    return true;
}

void fm_chart_xy(const fm_chart_t *c, double lat, double lon, int *x, int *y)
{
    const double e = wrap(lon - c->lon) * M_LAT * cos(c->lat * RAD), n = (lat - c->lat) * M_LAT;
    *x = c->w / 2 + (int)lround(fmax(-1e6, fmin(1e6, e / (c->m_dot * c->asp))));
    *y = c->h / 2 - (int)lround(fmax(-1e6, fmin(1e6, n / c->m_dot)));
}
void fm_chart_go(const fm_chart_t *c, int x, int y, double deg, double m, int *x1, int *y1)
{
    *x1 = x + (int)lround(sin(deg * RAD) * m / (c->m_dot * c->asp));
    *y1 = y - (int)lround(cos(deg * RAD) * m / c->m_dot);
}
double fm_chart_ring(const fm_chart_t *c, bool imperial)
{
    const double reach = c->h / 2 * c->m_dot;
    const double unit = imperial ? (reach < 1800 ? 0.3048 : 1609.344) : reach < 2000 ? 1 : 1000;
    double step = pow(10, floor(log10(reach / unit)));
    if (step * 5 <= reach / unit * 0.55) step *= 5;
    else if (step * 2 <= reach / unit * 0.55) step *= 2;
    else if (step > reach / unit * 0.55) step /= 2;
    return step * unit;
}
#ifndef FM_CHART_MATH_ONLY
void fm_chart_ground(const fm_chart_t *c)
{
    const double ring = fm_chart_ring(c, ls_units_imperial());
    const int x = c->w / 2, y = c->h / 2;
    for (int i = 1; i <= 6; i++) {
        const int ry = (int)lround(ring * i / c->m_dot), rx = (int)lround(ring * i / (c->m_dot * c->asp));
        if (rx > c->w && ry > c->h) break;
        if (rx > 2 && ry > 2) ls_ink_ellipse(x, y, rx, ry, TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK), 1, -3);
    }
    ls_ink_line(0, y, c->w - 1, y, LS_ATTR_FAINT, 1, -4);
    ls_ink_line(x, 0, x, c->h - 1, LS_ATTR_FAINT, 1, -4);
}
void fm_chart_middle(tui_surface *sf, const fm_chart_t *c)
{
    const int cx = c->in.x + c->in.w / 2, cy = c->in.y + c->in.h / 2;
    tui_put_char(sf, c->in, cx, c->in.y, 'N', FK_B(TUI_WHITE));
    fk_label_keep(cx, c->in.y, 1, 1);
    if (!c->here) return;
    fk_put(sf, c->in, cx - 1, cy, FK_B(TUI_WHITE), "(@)");
    fk_label_keep(cx - 1, cy, 3, 1);
}
void fm_chart_words(tui_surface *sf, const fm_chart_t *c)
{
    const double ring = fm_chart_ring(c, ls_units_imperial());
    const int cx = c->in.x + c->in.w / 2, cy = c->in.y + c->in.h / 2;
    char t[24];
    for (int i = 1; i <= 3; i++) {
        const int up = (int)lround(ring * i / c->m_dot / 4);
        if (up < 2 || up >= c->in.h / 2) continue;
        const bool imp = ls_units_imperial(), far = ring >= (imp ? 800 : 1000);
        snprintf(t, sizeof(t), "%g %s", ring * i / (imp ? far ? 1609.344 : 0.3048 : far ? 1000 : 1), imp ? far ? "mi" : "ft" : far ? "km" : "m");
        fk_label(sf, c->in, cx, cy + up, 1, FK_B(TUI_BLUE), t, false);
    }
}
#endif
bool fm_chart_pass(double e, double n, double ve, double vn, double *m, double *s)
{
    const double v2 = ve * ve + vn * vn;
    if (v2 < 0.06) return false;          /* under half a knot is standing still */
    const double t = -(e * ve + n * vn) / v2;
    if (t <= 0) return false;
    if (s) *s = t;
    if (m) *m = hypot(e + ve * t, n + vn * t);
    return true;
}
