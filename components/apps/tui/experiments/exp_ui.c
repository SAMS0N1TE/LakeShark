/* See exp_ui.h. */
#include "exp_ui.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ls_calls.h"
#ifdef ESP_PLATFORM
#include "core/ls_tz.h"
#endif
#include "esp_attr.h"

#define M_PER_MI 1609.344
#define M_PER_FT 0.3048

/* ---------------------------------------------------------------- words -- */

int xk_put(tui_surface *sf, tui_rect c, int x, int y, uint8_t at, const char *f, ...)
{
    char t[160];
    va_list v; va_start(v, f); vsnprintf(t, sizeof(t), f, v); va_end(v);
    tui_put_str(sf, c, x, y, t, at);
    return x + (int)strlen(t);
}

void xk_put_r(tui_surface *sf, tui_rect c, int xe, int y, uint8_t at, const char *f, ...)
{
    char t[160];
    va_list v; va_start(v, f); vsnprintf(t, sizeof(t), f, v); va_end(v);
    tui_put_str(sf, c, xe - (int)strlen(t), y, t, at);
}

void xk_put_c(tui_surface *sf, tui_rect c, int y, uint8_t at, const char *f, ...)
{
    char t[160];
    va_list v; va_start(v, f); vsnprintf(t, sizeof(t), f, v); va_end(v);
    const int n = (int)strlen(t);
    tui_put_str(sf, c, n < c.w ? c.x + (c.w - n) / 2 : c.x, y, t, at);
}

int xk_kv(tui_surface *sf, tui_rect c, int x, int y, const char *label, uint8_t hue, const char *f, ...)
{
    char t[96];
    va_list v; va_start(v, f); vsnprintf(t, sizeof(t), f, v); va_end(v);
    /* One that would be cut is left out, unless it has the row to itself. */
    if (x > c.x && x + (int)(strlen(label) + 1 + strlen(t)) > c.x + c.w) return x;
    tui_put_str(sf, c, x, y, label, LS_ATTR_DIM);
    x += (int)strlen(label) + 1;
    tui_put_str(sf, c, x, y, t, XB(hue));
    return x + (int)strlen(t);
}

int xk_wrap(tui_surface *sf, tui_rect r, int y, int rows, uint8_t at, const char *text)
{
    int used = 0;
    while (*text && used < rows && r.w > 0) {
        int n = (int)strlen(text);
        if (n > r.w) {
            n = r.w;
            while (n > 0 && text[n] != ' ') n--;
            if (n == 0) n = r.w;
        }
        char line[160];
        if (n >= (int)sizeof(line)) n = (int)sizeof(line) - 1;
        memcpy(line, text, (size_t)n);
        line[n] = 0;
        tui_put_str(sf, r, r.x, y + used++, line, at);
        text += n;
        while (*text == ' ') text++;
    }
    return used;
}

/* -------------------------------------------------------------- numbers -- */

void xk_num(char *out, size_t n, long v)
{
    char t[16];
    snprintf(t, sizeof(t), "%ld", labs(v));
    const int len = (int)strlen(t);
    size_t at = 0;
    if (!n) return;
    if (v < 0 && at + 1 < n) out[at++] = '-';
    for (int i = 0; i < len && at + 1 < n; i++) {
        if (i && (len - i) % 3 == 0 && at + 2 < n) out[at++] = ',';
        out[at++] = t[i];
    }
    out[at] = 0;
}

void xk_age(char *out, size_t n, int64_t us)
{
    const long s = (long)(us / 1000000);
    if (us < 0) snprintf(out, n, "-");
    else if (s < 60) snprintf(out, n, "%lds", s);
    else if (s < 3600) snprintf(out, n, "%ldm", s / 60);
    else if (s < 86400) snprintf(out, n, "%ldh", s / 3600);
    else snprintf(out, n, "%ldd", s / 86400);
}

void xk_clock(char *out, size_t n, int64_t us)
{
    const long s = us > 0 ? (long)(us / 1000000) : 0;
    if (s < 3600) snprintf(out, n, "%ld:%02ld", s / 60, s % 60);
    else snprintf(out, n, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
}

/* The house UNITS choice. The PC bench has no settings: feet there, unless it asks. */
#ifdef ESP_PLATFORM
bool xk_us(void) { return ls_units_imperial(); }
#else
bool xk_us(void) { const char *m = getenv("LSSIM_METRIC"); return !m || !*m; }
#endif

void xk_dist(char *out, size_t n, double m)
{
    if (!isfinite(m)) snprintf(out, n, "--");
    else if (!xk_us()) snprintf(out, n, m < 1000 ? "%.0f m" : m < 10000 ? "%.1f km" : "%.0f km", m < 1000 ? m : m / 1000);
    else if (m < 0.2 * M_PER_MI) snprintf(out, n, "%.0f ft", m / M_PER_FT);
    else if (m < 10 * M_PER_MI) snprintf(out, n, "%.1f mi", m / M_PER_MI);
    else snprintf(out, n, "%.0f mi", m / M_PER_MI);
}

long xk_alt(double m) { return lround(xk_us() ? m / M_PER_FT : m); }
const char *xk_alt_u(void) { return xk_us() ? "ft" : "m"; }
double xk_speed(double mps) { return mps * 3600.0 / (xk_us() ? M_PER_MI : 1000.0); }
const char *xk_speed_u(void) { return xk_us() ? "mph" : "km/h"; }
float xk_f(float c) { return c * 1.8f + 32; }

/* --------------------------------------------------------------- layout -- */

bool xk_wide(tui_rect a) { return a.w >= 78 && a.w > a.h * 2; }

/* Two columns when the area is wide, one when it is not. What does not fit
   goes on a further view (VIEW turns to it): the first section stays on top
   of each, unless one needs the whole height for itself. */
static int s_view, s_views = 1;
int  xk_views(void) { return s_views; }
int  xk_view(void) { return s_view; }
void xk_view_next(void) { s_view = s_views > 1 ? (s_view + 1) % s_views : 0; }
void xk_view_first(void) { s_view = 0; s_views = 1; }

int xk_layout(tui_rect a, const xk_sec_t *s, int n, tui_rect *out)
{
    enum { MOST = 16 };
    const int cols = xk_wide(a) ? 2 : 1;
    int placed = 0, views = 1;
    int8_t on[MOST];                     /* the view each is on, -1 none */
    int count[2] = {1, 1};
    bool whole[2][MOST] = {{false}};     /* that view leaves the first one out */
    if (n > MOST) n = MOST;
    for (int i = 0; i < n; i++) { out[i] = tui_rect_make(a.x, a.y, 0, 0); on[i] = -1; }
    for (int c = 0; c < cols; c++) {
        const bool pin = c == 0 && n && s[0].min && s[0].min <= a.h;
        int left = 0, v = 0;
#define COL(i) ((i) && s[i].col ? 1 : 0)            /* the first one heads the left */
#define MINE(i) (s[i].min && s[i].min <= a.h && (cols == 1 || COL(i) == c) && !(pin && (i) == 0))
        for (int i = 0; i < n; i++) left += MINE(i);
        while (left && v < MOST) {
            int room = a.h - (pin ? s[0].min : 0), got = 0;
            for (int i = 0; i < n; i++)
                if (MINE(i) && on[i] < 0 && s[i].min <= room) { on[i] = (int8_t)v; room -= s[i].min; got++; }
            if (!got && pin && !v) { v++; continue; }     /* the head by itself */
            if (!got) {
                whole[c][v] = true;
                room = a.h;
                for (int i = 0; i < n; i++)
                    if (MINE(i) && on[i] < 0 && s[i].min <= room) { on[i] = (int8_t)v; room -= s[i].min; got++; }
            }
            left -= got;
            v++;
        }
        count[c] = v ? v : 1;
        if (count[c] > views) views = count[c];
    }
    s_views = views;
    if (s_view >= views) s_view = 0;
    for (int c = 0; c < cols; c++) {
        const int half = cols == 2 ? (a.w - 1) / 2 : a.w;
        const int x = c ? a.x + half + 1 : a.x, w = c ? a.w - half - 1 : half;
        const int v = s_view % count[c];
        bool in[MOST] = {false};
        int need = 0, grow = 0, last = -1;
        for (int i = 0; i < n; i++) {
            in[i] = (c == 0 && i == 0 && s[0].min && s[0].min <= a.h) ? !whole[0][v] : (cols == 1 || COL(i) == c) && on[i] == v;
            if (!in[i]) continue;
            need += s[i].min;
            grow += s[i].grow;
        }
        for (int i = 0; i < n; i++) if (in[i] && (s[i].grow || !grow)) last = i;
        int y = a.y, over = a.h - need, left = over;
        for (int i = 0; i < n; i++) {
            if (!in[i]) continue;
            int h = s[i].min;
            int more = grow ? over * s[i].grow / grow : 0;
            /* Nobody asked for more: the last one takes it, unless that is the head. */
            if (i == last && (grow || i)) more = left;
            h += more;
            left -= more;
            out[i] = tui_rect_make(x, y, w, h);
            y += h;
            placed++;
        }
    }
#undef MINE
#undef COL
    return placed;
}

/* --------------------------------------------------------------- plates -- */

tui_rect xk_plate(tui_surface *sf, tui_rect r, uint8_t hue, const char *title, const char *chip, uint8_t chip_hue)
{
    return ls_plate(sf, r, r, hue, title, chip, chip_hue);
}

int xk_big(tui_surface *sf, tui_rect c, int x, int y, const char *text, const char *unit, uint8_t hue)
{
    /* The dot figures have no signs: those go in as characters. */
    while (*text) {
        char part[16];
        size_t n = 0;
        if (*text == '+' || *text == '-') { tui_put_char(sf, c, x, y + 1, *text++, XB(hue)); x += 2; continue; }
        while (text[n] && text[n] != '+' && text[n] != '-' && n < sizeof(part) - 1) { part[n] = text[n]; n++; }
        part[n] = 0;
        x = ls_calls_big_text(sf, c, x, y, part, XB(hue));
        text += n;
    }
    if (unit && *unit) x = xk_put(sf, c, x + 1, y + 2, LS_PLATE_LABEL, "%s", unit);
    return x;
}

void xk_level(tui_surface *sf, tui_rect c, int x, int y, int w, float dbm, float lo, float hi, uint8_t hue)
{
    const int bar = w - 11;
    if (bar < 4) return;
    tui_put_char(sf, c, x, y, '[', XA(hue));
    ls_plate_meter(sf, c, x + 1, y, bar - 2, isfinite(dbm) ? (dbm - lo) / (hi - lo) : 0, hue);
    tui_put_char(sf, c, x + bar - 1, y, ']', XA(hue));
    if (isfinite(dbm)) xk_put_r(sf, c, x + w, y, XB(TUI_WHITE), "%4.0f dBm", (double)dbm);
    else xk_put_r(sf, c, x + w, y, LS_ATTR_DIM, "-- dBm");
}

void xk_rule(tui_surface *sf, tui_rect c, int y, const char *text, uint8_t hue)
{
    tui_hline(sf, c, c.x, y, c.w, '-', XA(hue));
    if (text && *text) xk_put(sf, c, c.x + 1, y, XB(hue), " %s ", text);
}

/* --------------------------------------------------------------- graphs -- */

uint8_t xk_heat(float f)
{
    return f > 0.86f ? XB(TUI_WHITE) : f > 0.7f ? XB(TUI_RED) : f > 0.52f ? XB(TUI_YELLOW) :
           f > 0.36f ? XB(TUI_GREEN) : f > 0.2f ? XB(TUI_CYAN) : XA(TUI_CYAN);
}

static float bin_at(const float *v, int n, float at)
{
    const int i = (int)at;
    if (i >= n - 1) return v[n - 1];
    const float a = v[i], b = v[i + 1];
    if (isnan(a) || isnan(b)) return at - i < 0.5f ? a : b;
    return a + (b - a) * (at - i);
}

static int dots_of(float v, float lo, float hi, int dots)
{
    const float f = (v - lo) / (hi - lo);
    return !(f > 0) ? 0 : f >= 1 ? dots : (int)(f * dots + 0.5f);
}

/* One of `dots` marks across the values; with fewer marks than values the
   loudest it stands for, so a narrow peak is never between two. */
static float mark_at(const float *v, int n, int mark, int dots)
{
    const float step = (float)(n - 1) / (dots - 1), at = mark * step;
    if (step <= 1) return bin_at(v, n, at);
    float most = NAN;
    for (int i = (int)fmaxf(0, ceilf(at - step / 2)); i < n && i <= at + step / 2; i++)
        if (!isnan(v[i]) && !(v[i] <= most)) most = v[i];
    return most;
}
void xk_hills(tui_surface *sf, tui_rect r, const float *v, const float *top, int n, float lo, float hi, uint8_t flat)
{
    if (r.w < 2 || r.h < 1 || n < 2 || !(hi > lo)) return;
    ls_ink_keep(r);
    const int dots = r.h * 4;
    for (int x = 0; x < r.w; x++) {
        int up[2], hold[2];
        for (int k = 0; k < 2; k++) {
            up[k] = dots_of(mark_at(v, n, x * 2 + k, r.w * 2), lo, hi, dots);
            hold[k] = top ? dots_of(mark_at(top, n, x * 2 + k, r.w * 2), lo, hi, dots) : 0;
        }
        for (int y = 0; y < r.h; y++) {
            const int base = (r.h - 1 - y) * 4;
            uint8_t bits = 0, held = 0;
            for (int k = 0; k < 2; k++) {
                if (up[k] > base) bits |= ls_braille_column((unsigned)(up[k] - base > 4 ? 4 : up[k] - base), k);
                if (hold[k] > base && hold[k] <= base + 4 && hold[k] > up[k] + 1)
                    held |= ls_braille_dot((unsigned)(hold[k] - base - 1), k);
            }
            if (!bits && !held) continue;
            ls_braille_put(sf, r, r.x + x, r.y + y, (int16_t)(0x2800 | bits | held),
                           !bits ? XA(TUI_WHITE) : flat ? flat : xk_heat((base + 2.0f) / dots));
        }
    }
}

void xk_rate(tui_surface *sf, tui_rect r, const float *v, int n, uint8_t hue, const char *span, const char *none)
{
    if (r.h < 3 || r.w < 12) return;
    float top = 0;
    for (int i = 0; i < n; i++) if (v[i] > top) top = v[i];
    const tui_rect g = tui_rect_make(r.x, r.y, r.w, r.h - 1);
    const int foot = r.y + r.h - 1;
    tui_hline(sf, r, r.x, foot, r.w, '-', LS_ATTR_FAINT);
    if (span) xk_put(sf, r, r.x, foot, LS_ATTR_DIM, "%s ago ", span);
    xk_put_r(sf, r, r.x + r.w, foot, LS_ATTR_DIM, " now");
    if (top <= 0) {
        if (none) xk_put_c(sf, g, g.y + (g.h - 1) / 2, LS_ATTR_DIM, "%s", none);
        return;
    }
    xk_hills(sf, g, v, NULL, n, 0, top < 4 ? 4 : top * 1.1f, XB(hue));
    xk_put(sf, r, r.x + r.w / 2 - 4, foot, LS_ATTR_DIM, " top %.0f ", (double)top);
}

/* --------------------------------------------------------------- canvas -- */

#define INK_W 160
#define INK_H 80
static EXT_RAM_BSS_ATTR uint8_t s_bits[INK_H][INK_W];
static EXT_RAM_BSS_ATTR uint8_t s_attr[INK_H][INK_W];
static tui_rect s_ink;

void xk_ink_begin(tui_rect r)
{
    if (r.w > INK_W) r.w = INK_W;
    if (r.h > INK_H) r.h = INK_H;
    s_ink = r;
    for (int y = 0; y < r.h; y++) memset(s_bits[y], 0, (size_t)r.w);
}

void xk_ink_dot(int x, int y, uint8_t at)
{
    if (x < 0 || y < 0 || x >= s_ink.w * 2 || y >= s_ink.h * 4) return;
    s_bits[y / 4][x / 2] |= ls_braille_dot((unsigned)(3 - y % 4), x & 1);
    s_attr[y / 4][x / 2] = at;
}

void xk_ink_line(int x0, int y0, int x1, int y1, uint8_t at, int gap)
{
    const int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    if (dx > 4000 || dy < -4000) return;
    int err = dx + dy, k = 0;
    for (;;) {
        if (gap < 2 || k++ % gap == 0) xk_ink_dot(x0, y0, at);
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void xk_ink_ring(int cx, int cy, int r, uint8_t at, int gap)
{
    if (r < 1) { xk_ink_dot(cx, cy, at); return; }
    const int n = (int)(r * 6.3f / (gap < 1 ? 1 : gap)) + 4;
    for (int i = 0; i < n; i++) {
        const float a = i * 6.2831853f / n;
        xk_ink_dot(cx + (int)lroundf(cosf(a) * r), cy + (int)lroundf(sinf(a) * r), at);
    }
}

void xk_ink_end(tui_surface *sf)
{
    ls_ink_keep(s_ink);
    for (int y = 0; y < s_ink.h; y++)
        for (int x = 0; x < s_ink.w; x++)
            if (s_bits[y][x]) ls_braille_put(sf, s_ink, s_ink.x + x, s_ink.y + y, (int16_t)(0x2800 | s_bits[y][x]), s_attr[y][x]);
}

/* ---------------------------------------------------------------- scope -- */

double xk_scope_range(double m)
{
    static const float MI[] = {0.1f, 0.25f, 0.5f, 1, 2, 3, 5, 7, 10, 15, 20, 30, 50, 75, 100, 150, 200, 300, 500, 1000};
    const double u = xk_us() ? M_PER_MI : 1000;
    for (unsigned i = 0; i < sizeof(MI) / sizeof(MI[0]); i++)
        if (m <= MI[i] * u) return MI[i] * u;
    return 2000 * u;
}

void xk_scope_begin(xk_scope_t *s, tui_rect r, double range_m, uint8_t hue)
{
    s->r = r;
    s->cx = r.w;                                /* dots: two a column, four a row */
    s->cy = r.h * 2;
    s->rad = (r.w * 2 < r.h * 4 ? r.w * 2 : r.h * 4) / 2 - 3;
    s->range_m = range_m > 0 ? range_m : M_PER_MI;
    xk_ink_begin(r);
    if (s->rad < 4) return;
    xk_ink_ring(s->cx, s->cy, s->rad, XA(hue), 2);
    xk_ink_ring(s->cx, s->cy, s->rad / 2, XA(TUI_BLUE), 4);
    xk_ink_line(s->cx, s->cy - s->rad, s->cx, s->cy + s->rad, XA(TUI_BLUE), 6);
    xk_ink_line(s->cx - s->rad, s->cy, s->cx + s->rad, s->cy, XA(TUI_BLUE), 6);
}

void xk_scope_dot(const xk_scope_t *s, double bearing, double metres, int *x, int *y)
{
    double d = metres / s->range_m;
    if (d > 1) d = 1;
    const double a = bearing * 0.017453292519943295;
    *x = s->cx + (int)lround(sin(a) * d * s->rad);
    *y = s->cy - (int)lround(cos(a) * d * s->rad);
}

void xk_scope_line(const xk_scope_t *s, double b0, double m0, double b1, double m1, uint8_t at)
{
    int x0, y0, x1, y1;
    xk_scope_dot(s, b0, m0, &x0, &y0);
    xk_scope_dot(s, b1, m1, &x1, &y1);
    xk_ink_line(x0, y0, x1, y1, at, 1);
}

void xk_scope_end(tui_surface *sf, const xk_scope_t *s, uint8_t hue)
{
    xk_ink_end(sf);
    if (s->rad < 4) return;
    const int cx = s->r.x + s->cx / 2, cy = s->r.y + s->cy / 4, ry = s->rad / 4, rx = s->rad / 2;
    tui_put_char(sf, s->r, cx, cy - ry, 'N', XB(TUI_WHITE));
    tui_put_char(sf, s->r, cx, cy + ry, 'S', XA(TUI_WHITE));
    tui_put_char(sf, s->r, cx - rx, cy, 'W', XA(TUI_WHITE));
    tui_put_char(sf, s->r, cx + rx, cy, 'E', XA(TUI_WHITE));
    tui_put_char(sf, s->r, cx, cy, '+', XB(TUI_WHITE));
    char t[16];
    xk_dist(t, sizeof(t), s->range_m);
    xk_put(sf, s->r, s->r.x, s->r.y, XA(hue), "%s", t);
}

void xk_scope_mark(tui_surface *sf, const xk_scope_t *s, double bearing, double metres, char mark, const char *name, uint8_t at)
{
    int dx, dy;
    xk_scope_dot(s, bearing, metres, &dx, &dy);
    const int x = s->r.x + dx / 2, y = s->r.y + dy / 4, n = name ? (int)strlen(name) : 0;
    tui_put_char(sf, s->r, x, y, mark, at);
    if (!n) return;
    const bool right = x + 2 + n <= s->r.x + s->r.w;
    const int nx = right ? x + 2 : x - 1 - n;
    tui_put_str(sf, s->r, nx, y, name, at);
    /* What is left of a name this one covered would read as part of it. */
    for (int side = 0; side < 2; side++) for (int k = side ? nx + n : nx - 1; k >= s->r.x && k < s->r.x + s->r.w && k != x; k += side ? 1 : -1) {
        const uint32_t c = sf->back[y * sf->w + k].ch;
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z'))) break;
        tui_put_char(sf, s->r, k, y, ' ', at);
    }
}

/* ----------------------------------------------------------------- list -- */

bool xk_list_fit(tui_surface *sf, xk_list_t *l, tui_rect r, int count, int rowh, uint8_t hue)
{
    l->count = count;
    l->rowh = rowh;
    l->up = l->down = tui_rect_make(0, 0, 0, 0);
    if (l->sel >= count) l->sel = count ? count - 1 : 0;
    if (l->sel < 0) l->sel = 0;
    int rows = r.h / rowh;
    if (rows < 1) rows = 1;
    if (count > rows && r.h >= rowh + 2) {
        /* Two rows of pager: half the width each, the page between them. */
        rows = (r.h - 2) / rowh;
        const int y = r.y + r.h - 2, w = r.w / 3;
        l->up = tui_rect_make(r.x, y, w, 2);
        l->down = tui_rect_make(r.x + r.w - w, y, w, 2);
        const bool more = l->first + rows < count;
        ls_plate_key(sf, l->up, l->up, "UP", hue, false, l->first > 0);
        ls_plate_key(sf, l->down, l->down, "DOWN", hue, false, more);
        char t[32];
        snprintf(t, sizeof(t), "%d of %d", (l->first + rows - 1) / rows + 1, (count + rows - 1) / rows);
        xk_put_c(sf, tui_rect_make(r.x, y, r.w, 1), y, LS_ATTR_DIM, "%s", t);
    }
    l->rows = rows;
    l->hit = tui_rect_make(r.x, r.y, r.w, rows * rowh < r.h ? rows * rowh : r.h);
    return ls_slide_view(&l->slide, l->hit, rowh, &l->first, count, rows, &l->sel);
}

bool xk_list_row(const xk_list_t *l, int i, tui_rect *out)
{
    if (i < l->first || i >= l->first + l->rows || i >= l->count) return false;
    *out = tui_rect_make(l->hit.x, l->hit.y + (i - l->first) * l->rowh, l->hit.w, l->rowh);
    return true;
}

void xk_list_mark(tui_surface *sf, const xk_list_t *l, int i, uint8_t hue)
{
    tui_rect r;
    if (i != l->sel || !xk_list_row(l, i, &r)) return;
    r = tui_rect_intersect(r, tui_surface_rect(sf));
    const uint8_t band = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT));
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++) sf->back[y * sf->w + x].attr = band;
}

bool xk_list_move(xk_list_t *l, ls_tk_t k)
{
    int to = l->sel;
    if (k == LS_TK_UP) to--;
    else if (k == LS_TK_DOWN) to++;
    else if (k == LS_TK_PGUP) to -= l->rows;
    else if (k == LS_TK_PGDN) to += l->rows;
    else return false;
    if (to < 0) to = 0;
    if (to >= l->count) to = l->count ? l->count - 1 : 0;
    l->sel = to;
    return true;
}

bool xk_list_touch(xk_list_t *l, int x, int y)
{
    if (l->up.w && tui_rect_contains(l->up, x, y)) {
        if (l->first) l->sel = l->first = l->first > l->rows ? l->first - l->rows : 0;
        return true;
    }
    if (l->down.w && tui_rect_contains(l->down, x, y)) {
        if (l->first + l->rows < l->count) l->sel = l->first += l->rows;
        return true;
    }
    if (!l->hit.w || !tui_rect_contains(l->hit, x, y)) return false;
    if (ls_slide_pick_tap_is_lift(&l->slide)) return true;
    const int i = l->first + (y - l->hit.y) / l->rowh;
    if (i < l->count) l->sel = i;
    return true;
}
