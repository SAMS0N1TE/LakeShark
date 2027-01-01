#include "ls_square_list.h"
#include "ls_key_face.h"
#include "ls_slide.h"
#include "ls_braille.h"
#include "ls_geo.h"
#include "ls_text.h"
#include "ls_i18n.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "core/ls_tz.h"
#ifdef ESP_PLATFORM
#include "core/settings.h"
#include "core/ls_location.h"
#else
#include <stdlib.h>
#ifdef _WIN32
#define localtime_r(t, m) (localtime_s((m), (t)) ? NULL : (m))
#endif
#endif
#include <math.h>
#include <stdio.h>
#include <string.h>

/* Every key wide enough for its own words; what is left over is shared out. */
static int key_need(const ls_sq_key_t *k)
{
    const int a = (int)strlen(ls_tr(k->label)), b = k->now ? (int)strlen(ls_tr(k->now)) : 0;
    return (a > b ? a : b) + 3;
}

static bool square_grid(tui_rect r, const ls_sq_key_t *k, int n)
{
    if (n<1 || r.x || r.h<4 || r.w<40 || !ls_tui_is_square()) return false;
    for (int i=0; i<n; ++i)
        if (key_need(&k[i])-2 > ls_key_slot(r,n,i).w) return false;
    return true;
}

tui_rect ls_sq_key_rect(tui_rect r, const ls_sq_key_t *k, int n, int at)
{
    if (at>=0 && at<n && square_grid(r,k,n)) return ls_key_slot(r,n,at);
    int need = 0, x = r.x;
    for (int i = 0; i < n; ++i) need += key_need(&k[i]);
    const int spare = r.w + 1 > need ? r.w + 1 - need : 0;
    for (int i = 0; i < n; ++i) {
        int w = key_need(&k[i]) + spare * (i + 1) / n - spare * i / n;
        if (i == at) return tui_rect_make(x, r.y, x + w - 1 > r.x + r.w ? r.x + r.w - x : w - 1, r.h);
        x += w;
    }
    return tui_rect_make(0, -1, 0, 0);
}

void ls_sq_key(tui_surface *sf, tui_rect r, const char *name, const char *now, uint8_t hue, bool on)
{
    if (r.w < 4 || r.h < 3) return;
    const char *label = ls_tr(name);
#if LS_HAS_SLIDES
    ls_btn_note_visible(label);
    /* The full-width receiver picker and the deck's RADIO key open the same picker. */
    if (!strcmp(name, "PICK RADIO")) ls_btn_note_visible(ls_tr("RADIO"));
#endif
    ls_key_face(sf,r,label,now && *now ? ls_tr(now) : NULL,hue|TUI_BRIGHT,on,
                !strcmp(name,"TUNE") ? "edge" : "page");
}

void ls_sq_keys_draw(tui_surface *sf, tui_rect r, const ls_sq_key_t *k, int n)
{
    if (square_grid(r,k,n)) {
        for (int i=0; i<n; i++) {
            const char *label=ls_tr(k[i].label);
#if LS_HAS_SLIDES
            ls_btn_note_visible(label);
#endif
            ls_key_paint(sf,ls_key_slot(r,n,i),label,k[i].now ? ls_tr(k[i].now) : NULL,
                         k[i].hue,k[i].on,"card",ls_key_split(r.w,n,i));
        }
        return;
    }
    for (int i = 0; i < n; ++i) ls_sq_key(sf, ls_sq_key_rect(r, k, n, i), k[i].label, k[i].now, k[i].hue, k[i].on);
}

int ls_sq_keys_hit(tui_rect r, const ls_sq_key_t *k, int n, int col, int row)
{
    for (int i = 0; i < n; ++i)
        if (tui_rect_contains(ls_sq_key_rect(r, k, n, i), col, row)) return k[i].id;
    return -1;
}

void ls_sq_when(char *out, size_t n, time_t t)
{
    static const char MON[12][4] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const time_t now = time(NULL);
    struct tm at, today;
    if (t < 1600000000 || !localtime_r(&t, &at) || !localtime_r(&now, &today)) { snprintf(out, n, "--:--"); return; }
    char clock[16];
#ifdef ESP_PLATFORM
    if (ls_tz_24h()) snprintf(clock, sizeof(clock), "%d:%02d", at.tm_hour, at.tm_min);
    else
#endif
    snprintf(clock, sizeof(clock), "%d:%02d%c", at.tm_hour % 12 ? at.tm_hour % 12 : 12, at.tm_min, at.tm_hour < 12 ? 'a' : 'p');
    if (at.tm_year == today.tm_year && at.tm_yday == today.tm_yday) snprintf(out, n, "%s", clock);
    else snprintf(out, n, "%s %d %s", MON[at.tm_mon % 12], at.tm_mday, clock);
}

void ls_sq_ago(int64_t ts_us, char *out, size_t n)
{
    const long s = (long)((esp_timer_get_time() - ts_us) / 1000000);
    if (s < 60) snprintf(out, n, "%lds", s < 0 ? 0L : s);
    else if (s < 3600) snprintf(out, n, "%ld min", s / 60);
    else snprintf(out, n, "%ld h", s / 3600);
}

#ifdef ESP_PLATFORM
/* The one unit setting; not chosen and nowhere to go by is miles. */
bool ls_sq_miles(void)
{
    double lat, lon;
    return ls_units_imperial() || (settings_units_rec() == 2 && ls_location_here(&lat, &lon) == LS_LOC_SRC_NONE);
}
#else
bool ls_sq_miles(void) { return !getenv("LSSIM_METRIC") && ls_units_imperial(); }
#endif
void ls_sq_range(char *out, size_t n, double km)
{
    const bool mi = ls_sq_miles();
    if (mi) km *= 0.621371;
    snprintf(out, n, "%.*f %s", km < 10, km, mi ? "mi" : "km");
}
void ls_sq_speed(char *out, size_t n, double kmh)
{
    const bool mi = ls_sq_miles();
    if (mi) kmh *= 0.621371;
    snprintf(out, n, "%.*f %s", kmh < 10, kmh, mi ? "mph" : "km/h");
}

void ls_sq_where(char *out, size_t n, double km, double brg, int64_t heard_us)
{
    char ago[16], far[16];
    ls_sq_range(far, sizeof(far), km);
    ls_sq_ago(heard_us, ago, sizeof(ago));
    if (km < 0) snprintf(out, n, "%s", ago);
    else snprintf(out, n, "%s %s  %s", far, ls_geo_compass(brg), ago);
}

static uint8_t bright(uint8_t hue) { return TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK); }

static void rule(tui_surface *sf, tui_rect r, int y, const char *left, const char *right, uint8_t hue)
{
    char t[48];
    tui_hline(sf, r, r.x, y, r.w, '=', TUI_ATTR(hue, TUI_BLACK));
    const int w = right ? snprintf(t, sizeof(t), " %.40s ", right) : 0;
    if (right) tui_put_str(sf, r, r.x + r.w - 1 - w, y, t, bright(TUI_WHITE));
    snprintf(t, sizeof(t), " %.*s ", r.w - w - 5 > 0 ? r.w - w - 5 : 0, left);
    tui_put_str(sf, r, r.x + 1, y, t, bright(hue));
}

/* Where they are: a ring of dots, a mark each in its kind's colour. */
#define SKY_W 21
static void around(tui_surface *sf, tui_rect r, int count, void (*get)(int, ls_sq_row_t *), double rim)
{
    const int cx = r.x + SKY_W / 2, cy = r.y + r.h / 2;
    /* A braille dot is 5 by 4.25 pixels. */
    const double ry = r.h * 2 - 1, rx = ry * 4.25 / 5;
    for (int ring = 1; ring <= 2; ring++) {
        uint8_t bits[SKY_W] = { 0 };
        for (int row = 0; row < r.h; row++) {
            memset(bits, 0, sizeof(bits));
            for (int a = 0; a < 90 * ring; a++) {
                const double t = a * 6.2831853 / (90 * ring);
                const int dx = (int)lround(SKY_W + sin(t) * rx * ring / 2), dy = (int)lround(r.h * 2 - cos(t) * ry * ring / 2);
                if (dy / 4 == row && dx >= 0 && dx < 2 * SKY_W) bits[dx / 2] |= ls_braille_dot(3 - dy % 4, dx % 2);
            }
            for (int c = 0; c < SKY_W; c++)
                if (bits[c]) ls_braille_put(sf, r, r.x + c, r.y + row, (int16_t)(0x2800 | bits[c]), ring == 2 ? TUI_ATTR(TUI_CYAN, TUI_BLACK) : LS_ATTR_FAINT);
        }
    }
    tui_put_char(sf, r, cx, r.y, 'N', bright(TUI_WHITE));
    tui_put_char(sf, r, cx, cy, '+', bright(TUI_WHITE));
    ls_sq_row_t w;
    for (int i = count - 1; i >= 0; i--) {
        get(i, &w);
        if (w.km < 0) continue;
        const double t = w.brg * 0.01745329, k = w.km / rim;
        tui_put_char(sf, r, cx + (int)lround(sin(t) * k * rx / 2), cy - (int)lround(cos(t) * k * ry / 4), i ? 'o' : '@', bright(w.hue));
    }
}

void ls_sq_list_draw(ls_sq_list_t *l, tui_surface *sf, tui_rect r, const char *title, const char *state, uint8_t hue,
                     int count, void (*get)(int i, ls_sq_row_t *out), const char *empty, int *sel)
{
    ls_sq_row_t w;
    double rim = 0;
    struct { const char *name; int n; uint8_t hue; } kind[7];
    int kinds = 0;
    l->bar = tui_rect_make(0, -1, 0, 0);
    l->count = count;
    rule(sf, r, r.y, title, state, hue);
    r.y++; r.h--;
    if (!count) { l->free = tui_rect_make(r.x, r.y + 3, r.w, r.h - 3); l->list = tui_rect_make(0, -1, 0, 0); tui_put_str(sf, r, r.x + 1, r.y + 1, ls_tr(empty), LS_ATTR_DIM); return; }
    for (int i = 0; i < count; i++) {
        get(i, &w);
        if (w.km > rim) rim = w.km;
        int k = 0;
        while (k < kinds && strcmp(kind[k].name, w.kind)) k++;
        if (k == 7) continue;
        if (k == kinds) { kind[kinds].name = w.kind; kind[kinds].n = 0; kind[kinds++].hue = w.hue; }
        kind[k].n++;
    }
    if (rim > 0 && r.h >= 17) {
        char t[32];
        const tui_rect sky = tui_rect_make(r.x + 1, r.y, r.w - 2, 9);
        around(sf, sky, count, get, rim);
        const int x = sky.x + SKY_W + 2, bw = sky.w - SKY_W - 2 - 14;
        for (int k = 0; k < kinds; k++) {
            snprintf(t, sizeof(t), "%2d %.10s", kind[k].n, kind[k].name);
            tui_put_str(sf, sky, x, sky.y + k, t, bright(kind[k].hue));
            const int dots = kind[k].n * 2 * bw / count;
            for (int c = 0; c < bw; c++) {
                const uint8_t b = (2 * c < dots ? ls_braille_dot(1, 0) : 0) | (2 * c + 1 < dots ? ls_braille_dot(1, 1) : 0);
                if (b) ls_braille_put(sf, sky, x + 14 + c, sky.y + k, (int16_t)(0x2800 | b), bright(kind[k].hue));
            }
        }
        memcpy(t, "rim ", 5);
        ls_sq_range(t + 4, sizeof(t) - 4, rim);
        tui_put_str(sf, sky, x, sky.y + 8, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
        r.y += 9; r.h -= 9;
    }
    if (sel && count) ls_open_key(sf, &r, l->open ? l->open : "OPEN", hue);
    l->list = r;
    static EXT_RAM_BSS_ATTR char wrap[4][48];
    /* Few entries get as many rows as their words take, no more. */
    const int ww = r.w - 4 < 47 ? r.w - 4 : 47;
    l->h = 2;
    for (int i = 0; i < count && count * 3 <= r.h; i++) {
        get(i, &w);
        const int lines = 1 + ls_wrap_text(w.line, ww, (char *)wrap, sizeof(wrap[0]), count * 4 <= r.h ? 3 : 2);
        if (lines > l->h) l->h = lines;
    }
    l->rows = r.h / l->h;
    const int used = count < l->rows ? count * l->h : r.h;
    l->free = tui_rect_make(r.x, r.y + used, r.w, r.h - used);
    l->sel = sel ? *sel : -1;
    (void)ls_slide_view(&l->drag, r, l->h, &l->top, count, l->rows, &l->sel);
    if (sel) *sel = l->sel;
    for (int i = 0; i < l->rows && l->top + i < count; i++) {
        const int y = r.y + l->h * i;
        get(l->top + i, &w);
        for (int k = 0; k < l->h && l->top + i == l->sel; k++) tui_put_char(sf, r, r.x, y + k, LS_TUI_BLOCK_FULL, bright(TUI_WHITE));
        tui_put_str(sf, r, r.x + 1, y, w.name, bright(w.hue));
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(w.right), y, w.right, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        const int all = ls_wrap_text(w.line, ww, (char *)wrap, sizeof(wrap[0]), l->h), lines = all < l->h ? all : l->h - 1;
        for (int k = 0; k < lines; k++) {
            tui_put_str(sf, r, r.x + 3, y + 1 + k, wrap[k], TUI_ATTR(TUI_WHITE, TUI_BLACK));
            tui_put_char(sf, r, r.x + 1, y + 1 + k, '|', TUI_ATTR(w.hue, TUI_BLACK));
        }
        if (all > lines && lines > 0) {              /* there is more of it on its own page */
            const int n = (int)strlen(wrap[lines - 1]);
            tui_put_str(sf, r, r.x + 3 + (n < ww - 4 ? n : ww - 4), y + lines, " ...", bright(w.hue));
        }
    }
}

int ls_sq_list_hit(const ls_sq_list_t *l, int col, int row)
{
    if (l->count && ls_open_key_hit(col, row)) return l->sel;
    if (!tui_rect_contains(l->list, col, row) || ls_slide_pick_tap_is_lift(&l->drag)) return -1;
    const int i = (row - l->list.y) / (l->h > 0 ? l->h : 2);
    return i < l->rows && l->top + i < l->count ? l->top + i : -1;
}

void ls_sq_open_draw(ls_sq_list_t *l, tui_surface *sf, tui_rect r, const char *title, uint8_t hue,
                     const ls_sq_kv_t *kv, int n, const char *text, int sel, int count)
{
    static char pos[32];
    static EXT_RAM_BSS_ATTR char wrap[8][48];
    l->list = l->free = tui_rect_make(0, -1, 0, 0);
    l->bar = tui_rect_make(r.x, r.y + r.h - LS_SQ_KEY_H, r.w, LS_SQ_KEY_H);
    snprintf(pos, sizeof(pos), "%d of %d", sel + 1, count);
    l->key[0] = (ls_sq_key_t){ "NEWER", TUI_CYAN, false, 0, sel > 0 ? "<" : "newest" };
    l->key[1] = (ls_sq_key_t){ "ALL", TUI_GREEN, false, 1, pos };
    l->key[2] = (ls_sq_key_t){ "OLDER", TUI_CYAN, false, 2, sel + 1 < count ? ">" : "oldest" };
    ls_sq_keys_draw(sf, l->bar, l->key, 3);
    r.h -= LS_SQ_KEY_H;
    rule(sf, r, r.y, title, NULL, hue);
    int y = r.y + 2;
    for (int i = 0; i < n && y < r.y + r.h; i++) {
        if (!kv[i].v[0]) continue;
        tui_put_str(sf, r, r.x + 1, y, kv[i].k, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, r, r.x + 11, y++, kv[i].v, bright(kv[i].hue));
    }
    if (!text || !text[0] || ++y >= r.y + r.h) return;
    tui_hline(sf, r, r.x, y, r.w, '-', TUI_ATTR(hue, TUI_BLACK));
    y++;
    while (text && y < r.y + r.h) {
        char para[340];
        const char *nl = strchr(text, '\n');
        snprintf(para, sizeof(para), "%.*s", nl ? (int)(nl - text) : (int)sizeof(para) - 1, text);
        const int lines = ls_wrap_text(para, r.w - 2 < 47 ? r.w - 2 : 47, (char *)wrap, sizeof(wrap[0]), 8);
        for (int i = 0; i < lines && y < r.y + r.h; i++, y++)
            tui_put_str(sf, r, r.x + 1, y, wrap[i], bright(TUI_WHITE));
        text = nl ? nl + 1 : NULL;
    }
}

int ls_sq_open_hit(const ls_sq_list_t *l, int col, int row)
{
    const int id = tui_rect_contains(l->bar, col, row) ? ls_sq_keys_hit(l->bar, l->key, 3, col, row) : -1;
    return id < 0 ? 2 : id - 1;
}
