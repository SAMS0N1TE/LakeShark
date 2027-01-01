#include "esp_attr.h"
#include "ls_fieldkit.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "ls_key_face.h"

#include "ls_braille.h"
#include "ls_calls.h"
#include "ls_deskui.h"
#include "ls_map_ink.h"
#include "ls_radio_panel.h"
#include "ls_tz.h"

int fk_put(tui_surface *sf, tui_rect c, int x, int y, uint8_t at, const char *f, ...)
{
    char t[160];
    va_list v;
    va_start(v, f);
    vsnprintf(t, sizeof(t), f, v);
    va_end(v);
    tui_put_str(sf, c, x, y, t, at);
    return (int)strlen(t);
}
void fk_right(tui_surface *sf, tui_rect c, int xe, int y, uint8_t at, const char *s) { tui_put_str(sf, c, xe - (int)strlen(s), y, s, at); }
void fk_mid(tui_surface *sf, tui_rect c, int y, uint8_t at, const char *s) { tui_put_str(sf, c, c.x + (c.w - (int)strlen(s)) / 2, y, s, at); }

int fk_big_width(const char *s)
{
    int w = 0;
    char run[24];
    for (const char *p = s; *p;) {
        if (*p == '-') { w += 3; p++; continue; }
        size_t n = strcspn(p, "-");
        if (n >= sizeof(run)) n = sizeof(run) - 1;
        memcpy(run, p, n);
        run[n] = 0;
        w += ls_calls_big_width(run);
        p += n;
    }
    return w;
}
int fk_big(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at)
{
    char run[24];
    for (const char *p = s; *p;) {
        if (*p == '-') { tui_put_str(sf, c, x, y + 1, "--", at); x += 3; p++; continue; }
        size_t n = strcspn(p, "-");
        if (n >= sizeof(run)) n = sizeof(run) - 1;
        memcpy(run, p, n);
        run[n] = 0;
        x = ls_calls_big_text(sf, c, x, y, run, at);
        p += n;
    }
    return x;
}

tui_rect fk_glass(tui_surface *sf, tui_rect r, const char *title)
{
    ls_radio_bezel(sf, r, title);
    if (!ls_dui_desk())
        for (int i = 0; i < 4; i++) tui_put_char(sf, r, i & 1 ? r.x + r.w - 1 : r.x, i & 2 ? r.y + r.h - 1 : r.y, '+', FK_A(TUI_CYAN));
    return tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
}
void fk_value(tui_surface *sf, tui_rect c, int x, int y, const char *label, const char *value, uint8_t at)
{
    tui_put_str(sf, c, x, y, label, LS_ATTR_DIM);
    tui_put_str(sf, c, x, y + 1, value, at);
}

void fk_tabs(tui_surface *sf, tui_rect r, const fk_tab_t *t, int n, int on, tui_rect *hit)
{
    const tui_rect row = r;
    const bool two = r.h >= 4 && t[0].art;
    int text[8], down = 0, left = 0;
    for (int i = 0; i < n && i < 8; i++) {
        const int a = (int)strlen(t[i].name), b = two && t[i].art ? (int)strlen(t[i].art) : 0;
        text[i] = (a > b ? a : b) + 2;
    }
    if (n <= 8) left = ls_lens_keys(row, n, text, two ? 2 : 1, &down);
    for (int i = 0; i < n; i++) {
        int count = n, at = i;
        r = ls_lens_side(row, left, &count, &at);
        const int w = r.w / count;
        const int x = r.x + at * w, bw = at == count - 1 ? r.x + r.w - x : w - 1;
        const bool lit = i == on;
        const uint8_t edge = lit ? FK_B(t[i].hue) : FK_A(t[i].hue);
        const char rule = lit ? '=' : '-';
        hit[i] = tui_rect_make(x, r.y, bw, r.h);
        for (int k = 0; k < 2; k++) {
            const int y = k ? r.y + r.h - 1 : r.y;
            tui_put_char(sf, r, x, y, '+', edge);
            tui_hline(sf, r, x + 1, y, bw - 2, rule, edge);
            tui_put_char(sf, r, x + bw - 1, y, '+', edge);
        }
        tui_vline(sf, r, x, r.y + 1, r.h - 2, '|', edge);
        tui_vline(sf, r, x + bw - 1, r.y + 1, r.h - 2, '|', edge);
        tui_fill(sf, tui_rect_make(x + 1, r.y + 1, bw - 2, r.h - 2), lit ? ' ' : LS_TUI_SHADE_25,
                 lit ? TUI_ATTR(TUI_BLACK, t[i].hue) : FK_A(t[i].hue));
        char b[24];
        const int ly = r.y + 1 + (r.h - 2 - (two ? 2 : 1)) / 2 + down;
        int k = snprintf(b, sizeof(b), " %s ", t[i].name);
        if (k > bw) k = snprintf(b, sizeof(b), "%.*s", bw - 2, t[i].name);
        tui_put_str(sf, r, x + (bw - k) / 2, ly, b, FK_B(TUI_WHITE));
        if (two && t[i].art) { k = snprintf(b, sizeof(b), " %s ", t[i].art); tui_put_str(sf, r, x + (bw - k) / 2, ly + 1, b, FK_B(t[i].hue)); }
    }
}
int fk_tab_at(const tui_rect *hit, int n, int col, int row)
{
    for (int i = 0; i < n; i++) if (tui_rect_contains(hit[i], col, row)) return i;
    return -1;
}

float fk_dot_aspect(void)
{
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    return cw < 1 || ch < 1 ? 1.18f : (cw / 2.0f) / (ch / 4.0f);
}

uint8_t fk_heat(float v)
{
    return v > 0.86f ? FK_B(TUI_WHITE) : v > 0.7f ? FK_B(TUI_RED) : v > 0.52f ? FK_B(TUI_YELLOW) :
           v > 0.36f ? FK_B(TUI_GREEN) : v > 0.2f ? FK_B(TUI_CYAN) : FK_A(TUI_CYAN);
}
void fk_hills(tui_surface *sf, tui_rect r, fk_get_fn get, void *ctx, int n, float lo, float hi, uint8_t hue)
{
    if (r.w < 2 || r.h < 1 || n < 1 || !(hi > lo)) return;
    ls_ink_keep(r);
    const int dots = r.h * 4;
    for (int x = 0; x < r.w; x++) {
        int up[2];
        for (int k = 0; k < 2; k++) {
            /* The highest of the values this column of dots stands for, so a
               short peak is not lost between two columns. */
            const int c = x * 2 + k, a = (int)((int64_t)c * n / (r.w * 2)), b = (int)((int64_t)(c + 1) * n / (r.w * 2));
            float v = NAN, w;
            for (int i = a; i < (b > a ? b : a + 1) && i < n; i++) if (get(ctx, i, &w) && (!isfinite(v) || w > v)) v = w;
            const float f = (v - lo) / (hi - lo);
            up[k] = !isfinite(f) ? 0 : f <= 0 ? 1 : f >= 1 ? dots : 1 + (int)(f * (dots - 1) + 0.5f);
        }
        for (int y = 0; y < r.h; y++) {
            const int base = (r.h - 1 - y) * 4;
            uint8_t bits = 0;
            for (int k = 0; k < 2; k++)
                if (up[k] > base) bits |= ls_braille_column((unsigned)(up[k] - base > 4 ? 4 : up[k] - base), k);
            if (bits) ls_braille_put(sf, r, r.x + x, r.y + y, (int16_t)(0x2800 | bits), hue ? hue : fk_heat((base + 2.0f) / dots));
        }
    }
}

const char *fk_len(double m, char *out, size_t n)
{
    const bool imp = ls_units_imperial();
    snprintf(out, n, "%.0f %s", imp ? m * 3.28084 : m, imp ? "ft" : "m");
    return out;
}
const char *fk_dist(double m, char *out, size_t n)
{
    const bool imp = ls_units_imperial();
    const double big = imp ? m / 1609.344 : m / 1000;
    if (imp ? m < 304.8 : m < 1000) return fk_len(m, out, n);
    snprintf(out, n, big < 10 ? "%.2f %s" : big < 1000 ? "%.1f %s" : "%.0f %s", big, imp ? "mi" : "km");
    return out;
}
double fk_speed(double mps) { return mps * (ls_units_imperial() ? 2.236936 : 3.6); }
const char *fk_speed_unit(void) { return ls_units_imperial() ? "mph" : "km/h"; }

int fk_scale(tui_surface *sf, tui_rect c, int x, int y, int cells, double m_per_cell, uint8_t at)
{
    if (cells < 4 || !(m_per_cell > 0)) return 0;
    const bool imp = ls_units_imperial();
    /* Feet up to half a mile, then miles; metres, then kilometres. */
    double unit = imp ? 0.3048 : 1, room = cells * m_per_cell / unit;
    const bool far = imp ? room > 2640 : room > 2000;
    if (far) { room = cells * m_per_cell / (imp ? 1609.344 : 1000); unit = imp ? 1609.344 : 1000; }
    double step = pow(10, floor(log10(room)));
    if (step * 5 <= room) step *= 5; else if (step * 2 <= room) step *= 2;
    const int w = (int)lround(step * unit / m_per_cell);
    if (w < 2) return 0;
    tui_hline(sf, c, x, y, w, '-', at);
    tui_put_char(sf, c, x, y, '|', at);
    tui_put_char(sf, c, x + w - 1, y, '|', at);
    char t[24];
    const int k = snprintf(t, sizeof(t), step < 1 ? " %.1f %s" : " %.0f %s", step, far ? imp ? "mi" : "km" : imp ? "ft" : "m");
    tui_put_str(sf, c, x + w, y, t, at);
    return w + k;
}

const char *fk_clock(time_t t, char *out, size_t n)
{
    struct tm tm;
    if (t <= 0 || !ls_tz_local(t, &tm)) snprintf(out, n, "--:--");
    else ls_tz_clock_text(out, n, tm.tm_hour, tm.tm_min, ls_tz_24h());
    return out;
}
const char *fk_span(uint32_t s, char *out, size_t n)
{
    if (s < 60) snprintf(out, n, "%u s", (unsigned)s);
    else if (s < 3600) snprintf(out, n, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
    else snprintf(out, n, "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    return out;
}

void fk_ties(const fk_spot_t *s, const fk_tie_t *t, int n)
{
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < n; i++) {
        const fk_spot_t *a = &s[t[i].a];
        const uint32_t age = t[i].age_ms;
        if (t[i].b < 0) {
            if (pass && age < FK_FLIGHT_MS) ls_ink_ellipse(a->x, a->y, 5 + (int)(age * 18 / FK_FLIGHT_MS), 4 + (int)(age * 16 / FK_FLIGHT_MS), FK_B(TUI_CYAN), 3, 0);
            continue;
        }
        const fk_spot_t *b = &s[t[i].b];
        if (!pass) ls_ink_line(a->x, a->y, b->x, b->y, age < 3000 ? FK_B(TUI_WHITE) : age < 60000 ? FK_A(TUI_GREEN) : LS_ATTR_FAINT, age < 3000 ? 3 : 1, age < 60000 ? 0 : -2);
        else if (age < FK_FLIGHT_MS) {
            const int x = a->x + (b->x - a->x) * (int)age / (int)FK_FLIGHT_MS, y = a->y + (b->y - a->y) * (int)age / (int)FK_FLIGHT_MS;
            for (int r = 1; r <= 2; r++) ls_ink_ellipse(x, y, r, r, FK_B(TUI_YELLOW), 5, 0);
        }
    }
}
void fk_spots(tui_surface *sf, tui_rect in, const fk_spot_t *s, int n)
{
    tui_rect put[48];
    int np = 0;
    for (int i = 0; i < n; i++) {
        const int w = (int)strlen(s[i].text);
        int x = in.x + s[i].x / 2 - w / 2, y0 = in.y + s[i].y / 4, y = y0;
        if (x + w > in.x + in.w) x = in.x + in.w - w;
        if (x < in.x) x = in.x;
        for (int k = 0; k < 9; k++) {                       /* its own row, else the nearest free one */
            y = y0 + (k & 1 ? (k + 1) / 2 : -(k / 2));
            bool free = y >= in.y && y < in.y + in.h;
            for (int q = 0; q < np && free; q++) free = put[q].y != y || x >= put[q].x + put[q].w + 1 || put[q].x >= x + w + 1;
            if (free) break;
            if (k == 8) y = y0;
        }
        if (np < (int)(sizeof(put) / sizeof(put[0]))) put[np++] = tui_rect_make(x, y, w, 1);
        tui_put_str(sf, in, x, y, s[i].text, s[i].hot ? TUI_ATTR(TUI_BLACK, TUI_ATTR_FG(s[i].ink)) : s[i].dim ? LS_ATTR_DIM : s[i].ink);
    }
}

EXT_RAM_BSS_ATTR static tui_rect s_label[72];
static int s_nlabel;
void fk_label_begin(void) { s_nlabel = 0; }
void fk_label_keep(int x, int y, int w, int h)
{
    if (s_nlabel < (int)(sizeof(s_label) / sizeof(s_label[0]))) s_label[s_nlabel++] = tui_rect_make(x, y, w, h);
}
bool fk_label(tui_surface *sf, tui_rect in, int x, int y, int gap, uint8_t at, const char *text, bool must)
{
    const int w = (int)strlen(text);
    if (!w || w > in.w) return false;
    const int at_x[8] = { x + gap, x - gap - w + 1, x + gap, x + gap, x - gap - w + 1, x - gap - w + 1, x - w / 2, x - w / 2 };
    static const signed char at_y[8] = { 0, 0, 1, -1, 1, -1, 2, -2 };
    for (int k = 0; k < 8; k++) {
        const int px = at_x[k], py = y + at_y[k];
        if (px < in.x || px + w > in.x + in.w || py < in.y || py >= in.y + in.h) continue;
        bool room = true;
        for (int i = 0; i < s_nlabel && room; i++) {
            const tui_rect *q = &s_label[i];
            room = px + w <= q->x || px >= q->x + q->w || py < q->y || py >= q->y + q->h;
        }
        if (!room) continue;
        fk_label_keep(px - 1, py, w + 2, 1);
        tui_put_str(sf, in, px, py, text, at);
        return true;
    }
    if (!must) return false;
    int px = x + gap + w <= in.x + in.w ? x + gap : x - gap - w + 1;
    if (px < in.x) px = in.x;
    fk_label_keep(px - 1, y, w + 2, 1);
    tui_put_str(sf, in, px, y, text, at);
    return true;
}
