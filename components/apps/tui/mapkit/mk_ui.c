/* The cards, the ruler and the slider over MAP. UI task only. */
#include "mk.h"
#include "esp_timer.h"
#include "ls_tz.h"
#include "../ls_geo.h"
#include "../ls_hills.h"
#include "../ls_map_ink.h"
#include "../ls_tui_screen.h"
#include "../ls_tui_touch.h"
#include "../ls_tui_ui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static struct { tui_surface *sf; tui_rect body, card, strip; mk_ref sel; bool wide; } F;
static EXT_RAM_BSS_ATTR mk_card card;
static bool card_on;
static int card_cols;

/* ------------------------------------------------------------- replay -- */
enum { QUIET = 180, TAIL = 240, SEGS = 1400, SPAN_MAX = 7200 };
static struct { bool on, play; double t; int speed; int64_t step; uint32_t span; } R;
static EXT_RAM_BSS_ATTR mk_at then[MK_THINGS];
static uint32_t then_t = UINT32_MAX;
static int then_n;
typedef struct { int16_t x0, y0, x1, y1; uint8_t hue; } seg;
static EXT_RAM_BSS_ATTR seg tail[SEGS];
static int tails;
static EXT_RAM_BSS_ATTR struct { int16_t x, y; uint16_t thing; } spots[MK_THINGS];
static int nspots, nout;                  /* on the map then, and beyond its edge */
static EXT_RAM_BSS_ATTR float busy[260];
static uint32_t busy_at, busy_from;
static int busy_w;

/* ------------------------------------------------------------- measure -- */
static struct { int stage; mk_ref a, b; } M;    /* 1: the other end is not chosen */

/* ------------------------------------------------------------- the track -- */
static EXT_RAM_BSS_ATTR mk_fix track[240];
static EXT_RAM_BSS_ATTR int16_t track_x[240], track_y[240];
static int ntrack;
static EXT_RAM_BSS_ATTR float curve[120];
static uint32_t curve_span, curve_at;
static float curve_lo, curve_hi;

static bool same(const mk_ref *a, const mk_ref *b)
{
    return a->kind == b->kind && a->sub == b->sub && a->id == b->id && a->index == b->index &&
           (a->kind != MK_PLACE || (a->lat == b->lat && a->lon == b->lon));
}

/* The view, and a place to a dot in it without a logarithm: the third
   order of Mercator about the middle, right to a hundredth of a dot over
   the widest view it is used in. */
typedef struct { double lat, lon; float kx, ky; int w, h; } view_key;
static struct { view_key k; int32_t lat, lon; float a2, a3, sec; bool quick; } V;
static void view_take(void)
{
    view_key n = { .w = F.body.w, .h = F.body.h };
    V.quick = mk_h->view(&n.lat, &n.lon, &n.kx, &n.ky);
    if (V.k.lat == n.lat && V.k.lon == n.lon && V.k.kx == n.kx && V.k.ky == n.ky && V.k.w == n.w && V.k.h == n.h) return;
    V.k = n;
    V.lat = (int32_t)lround(n.lat * 1e6); V.lon = (int32_t)lround(n.lon * 1e6);
    const float p = (float)n.lat * .0174532925f, t = tanf(p);
    V.sec = 1 / cosf(p);
    V.a2 = t * .0174532925f / 2;
    V.a3 = (1 + 2 * t * t) * .0174532925f * .0174532925f / 6;
}
static bool view_same(view_key *k)
{
    if (k->lat == V.k.lat && k->lon == V.k.lon && k->kx == V.k.kx && k->ky == V.k.ky && k->w == V.k.w && k->h == V.k.h) return true;
    *k = V.k;
    return false;
}
static void dots(int32_t lat, int32_t lon, int *x, int *y)
{
    if (!V.quick) { mk_h->dot(lat * 1e-6, lon * 1e-6, x, y); return; }
    int32_t dl = lon - V.lon;
    if (dl > 180000000) dl -= 360000000;
    if (dl < -180000000) dl += 360000000;
    const float d = (lat - V.lat) * 1e-6f, up = d * V.sec * (1 + d * (V.a2 + d * V.a3));
    const float fx = F.body.w + dl * 1e-6f * V.k.kx, fy = F.body.h * 1.5f - up * V.k.ky;
    *x = (int)floorf(fx < -1e6f ? -1e6f : fx > 1e6f ? 1e6f : fx);
    *y = (int)floorf(fy < -1e6f ? -1e6f : fy > 1e6f ? 1e6f : fy);
}

static bool cut(double p, double q, double *a, double *b)
{
    if (p == 0) return q >= 0;
    const double r = q / p;
    if (p < 0) { if (r > *b) return false; if (r > *a) *a = r; }
    else { if (r < *a) return false; if (r < *b) *b = r; }
    return true;
}
/* The part of a line that is on the map, in dots. */
static bool on_map(int *x0, int *y0, int *x1, int *y1)
{
    const double dx = (double)*x1 - *x0, dy = (double)*y1 - *y0, w = F.body.w * 2 - 1, h = F.body.h * 3 - 1;
    double a = 0, b = 1;
    if (!cut(-dx, *x0, &a, &b) || !cut(dx, w - *x0, &a, &b) || !cut(-dy, *y0, &a, &b) || !cut(dy, h - *y0, &a, &b) || a > b) return false;
    const int ax = (int)lround(*x0 + a * dx), ay = (int)lround(*y0 + a * dy);
    *x1 = (int)lround(*x0 + b * dx); *y1 = (int)lround(*y0 + b * dy);
    *x0 = ax; *y0 = ay;
    return true;
}
static void line(int x0, int y0, int x1, int y1, uint8_t hue, int prio, int dash)
{
    if (on_map(&x0, &y0, &x1, &y1)) ls_ink_line(x0, y0, x1, y1, TUI_ATTR(hue, TUI_BLACK), (uint8_t)prio, dash);
}

static void clock_at(char *out, size_t cap, uint32_t t)
{
    const time_t wall = time(NULL);
    struct tm tm;
    if (wall > 1600000000 && ls_tz_local(wall - (time_t)(mk_now() - t), &tm)) {
        const int h = ls_tz_24h() ? tm.tm_hour : (tm.tm_hour + 11) % 12 + 1;
        snprintf(out, cap, "%d:%02d:%02d%s", h, tm.tm_min, tm.tm_sec, ls_tz_24h() ? "" : tm.tm_hour < 12 ? " am" : " pm");
    } else snprintf(out, cap, "%lu:%02lu", (unsigned long)(t / 60), (unsigned long)(t % 60));
}

static void replay_set(double t)
{
    const uint32_t now = mk_now(), from = now > R.span ? now - R.span : 0;
    R.t = t < from ? from : t > now ? now : t;
}

static void replay_start(void)
{
    if (!mk_book || mk_book->head < 2) { mk_h->say("Nothing has been heard yet"); return; }
    const uint32_t now = mk_now(), old = mk_log_oldest(mk_book, now);
    uint32_t span = (now - old + 59) / 60 * 60;
    R.span = span < 120 ? 120 : span > SPAN_MAX ? SPAN_MAX : span;
    R.on = true; R.play = false;
    if (!R.speed) R.speed = 60;
    then_t = UINT32_MAX;
    busy_w = 0;
    replay_set(now - R.span / 3.0);
    M.stage = 0;
}

static void replay_step(void)
{
    const int64_t us = esp_timer_get_time();
    if (R.play) {
        replay_set(R.t + (us - R.step) / 1e6 * R.speed);
        if (R.t >= mk_now()) R.play = false;
    }
    R.step = us;
    int c0, r0, c, r;
    if (ls_tui_touch_held(&c0, &r0, &c, &r) && tui_rect_contains(F.strip, c0, r0)) {
        R.play = false;
        replay_set(mk_now() - R.span + (double)(c - F.strip.x) / (F.strip.w - 1) * R.span);
    }
    static view_key view;
    const uint32_t t = (uint32_t)R.t;
    const bool moved = !view_same(&view);
    if ((t == then_t && !moved) || !mk_hold()) return;
    if (t != then_t) then_n = mk_log_at(mk_book, t, QUIET, then);
    then_t = t;
    /* The last minutes before that moment, as lines. */
    static EXT_RAM_BSS_ATTR int px[MK_THINGS], py[MK_THINGS];
    static EXT_RAM_BSS_ATTR uint32_t pt[MK_THINGS];
    memset(pt, 0, sizeof pt);
    tails = 0;
    const int used = mk_log_used(mk_book);
    for (int i = 0; i < used && tails < SEGS; i++) {
        const mk_fix *f = mk_log_fix(mk_book, i);
        if (!f || f->t > t || f->t + TAIL < t || !then[f->thing].on) continue;
        int x, y;
        dots(f->lat, f->lon, &x, &y);
        const int k = f->thing;
        if (pt[k] && f->t - pt[k] <= QUIET) {
            int x0 = px[k], y0 = py[k], x1 = x, y1 = y;
            if ((x0 != x1 || y0 != y1) && on_map(&x0, &y0, &x1, &y1))
                tail[tails++] = (seg){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1, mk_hue(mk_book->thing[k].kind, mk_book->thing[k].sub) };
        }
        px[k] = x; py[k] = y; pt[k] = f->t;
    }
    for (int k = 0; k < mk_book->things && tails < SEGS; k++) {
        if (!pt[k] || !then[k].on) continue;
        int x0 = px[k], y0 = py[k], x1, y1;
        dots((int32_t)lroundf(then[k].lat * 1e6f), (int32_t)lroundf(then[k].lon * 1e6f), &x1, &y1);
        if ((x0 != x1 || y0 != y1) && on_map(&x0, &y0, &x1, &y1))
            tail[tails++] = (seg){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1, mk_hue(mk_book->thing[k].kind, mk_book->thing[k].sub) };
    }
    mk_drop();
}

static void corners(int x, int y, int r, uint8_t hue)
{
    const uint8_t at = TUI_ATTR(hue, TUI_BLACK);
    for (int sx = -1; sx <= 1; sx += 2) for (int sy = -1; sy <= 1; sy += 2) {
        ls_ink_line(x + sx * r, y + sy * r, x + sx * (r - 2), y + sy * r, at, 8, 0);
        ls_ink_line(x + sx * r, y + sy * r, x + sx * r, y + sy * (r - 2), at, 8, 0);
    }
}

static void replay_canvas(void)
{
    for (int i = 0; i < tails; i++) ls_ink_line(tail[i].x0, tail[i].y0, tail[i].x1, tail[i].y1, TUI_ATTR(tail[i].hue & 7, TUI_BLACK), 2, 0);
    nspots = nout = 0;
    const int sel = mk_thing_of(&F.sel);
    for (int k = 0; mk_book && k < mk_book->things; k++) {
        int x, y;
        if (!then[k].on) continue;
        if (!mk_h->dot(then[k].lat, then[k].lon, &x, &y)) { nout++; continue; }
        const uint8_t hue = mk_hue(mk_book->thing[k].kind, mk_book->thing[k].sub), at = TUI_ATTR(k == sel ? TUI_WHITE | TUI_BRIGHT : hue, TUI_BLACK);
        if (then[k].course >= 0) {
            const double a = then[k].course * M_PI / 180;
            line(x, y, x + (int)lround(7 * sin(a)), y - (int)lround(7 * cos(a)), hue, 5, 0);
        }
        for (int d = -1; d <= 1; d++) { ls_ink_dot(x + d, y, at, 7); ls_ink_dot(x, y + d, at, 7); }
        if (k == sel) corners(x, y, 5, TUI_WHITE | TUI_BRIGHT);
        spots[nspots].x = (int16_t)x; spots[nspots].y = (int16_t)y; spots[nspots++].thing = (uint16_t)k;
    }
}

static void replay_text(void)
{
    const int sel = mk_thing_of(&F.sel);
    int left = F.body.w * F.body.h / 60;
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < nspots; i++) {
        const int k = spots[i].thing;
        if ((k == sel) != !pass || (pass && left-- <= 0)) continue;
        const mk_thing *p = &mk_book->thing[k];
        if (!p->name[0]) continue;
        const uint8_t hue = mk_hue(p->kind, p->sub);
        mk_h->label(F.sf, F.body, spots[i].x / 2, spots[i].y / 3, 2, p->name, NULL,
                    k == sel ? TUI_ATTR(TUI_BLACK, hue) : TUI_ATTR(hue, TUI_BLACK), k == sel,
                    ((uint64_t)(80 + p->kind) << 32) | (uint32_t)(p->id ^ p->id >> 32), 0);
    }
}

static void strip_draw(void)
{
    const tui_rect r = F.strip;
    if (r.h < 3) return;
    tui_fill(F.sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    const uint32_t now = mk_now(), from = now > R.span ? now - R.span : 0;
    if ((busy_at != now || busy_w != r.w) && mk_hold()) {
        busy_w = r.w < 260 ? r.w : 260; busy_at = now; busy_from = from;
        mk_log_busy(mk_book, now, R.span, busy, busy_w);
        mk_drop();
    }
    /* Its head: the moment, on a filled band. */
    char txt[24], ago[20], head[80];
    clock_at(txt, sizeof txt, (uint32_t)R.t);
    const uint32_t back = now - (uint32_t)R.t;
    if (back < 3600) snprintf(ago, sizeof ago, "%lu:%02lu ago", (unsigned long)(back / 60), (unsigned long)(back % 60));
    else snprintf(ago, sizeof ago, "%lu:%02lu:%02lu ago", (unsigned long)(back / 3600), (unsigned long)(back / 60 % 60), (unsigned long)(back % 60));
    const uint8_t band = TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT);
    tui_fill(F.sf, tui_rect_make(r.x, r.y, r.w, 1), ' ', band);
    snprintf(head, sizeof head, " %s  %s   %s", R.t >= now - 1 ? "NOW" : "THEN", txt, ago);
#ifndef ESP_PLATFORM
    extern bool mk_made_up;
    if (mk_made_up) memcpy(head, " SIM ", 5);
#endif
    tui_put_str(F.sf, r, r.x, r.y, head, band);
    char on[40];
    if (r.w < 62) snprintf(on, sizeof on, nout ? "%d of %d" : "%d", nspots, nspots + nout);
    else snprintf(on, sizeof on, nout ? "%d OF %d ON MAP" : "%d ON THE MAP", nspots, nspots + nout);
    snprintf(head, sizeof head, "%s ", on);
    if (R.play && r.w >= 62) snprintf(head, sizeof head, "%s  x%d ", on, R.speed);      /* else the SPEED key says it */
    tui_put_str(F.sf, r, r.x + r.w - (int)strlen(head), r.y, head, band);
    float top = 4;
    for (int i = 0; i < busy_w; i++) if (busy[i] > top) top = busy[i];
    const tui_rect g = tui_rect_make(r.x, r.y + 1, r.w, r.h - 2);
    ls_hills(F.sf, g, busy, NULL, busy_w, 0, top * 1.05f, 0);
    const int x = r.x + (int)lround((R.t - from) / R.span * (r.w - 1));
    for (int y = g.y; y < g.y + g.h; y++) tui_put_char(F.sf, r, x, y, '|', TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const int y = r.y + r.h - 1;
    for (int c = 0; c < r.w; c++) tui_put_char(F.sf, r, r.x + c, y, '-', LS_ATTR_FAINT);
    for (int k = 0; k <= 4; k++) {
        const uint32_t s = R.span - R.span * (uint32_t)k / 4;
        if (!s) snprintf(txt, sizeof txt, "NOW");
        else if (s >= 5400) snprintf(txt, sizeof txt, "%.1f h", s / 3600.0);
        else if (s >= 120 && s % 60 == 0) snprintf(txt, sizeof txt, "%lu min", (unsigned long)(s / 60));
        else snprintf(txt, sizeof txt, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
        const int len = (int)strlen(txt), at = (r.w - 1) * k / 4;
        const int tx = r.x + (k == 4 ? r.w - len : k ? at - len / 2 : 0);
        if (x < tx - 1 || x > tx + len) tui_put_str(F.sf, r, tx, y, txt, LS_ATTR_DIM);
    }
    tui_put_char(F.sf, r, x, y, '^', TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
}

/* ------------------------------------------------------------- measure -- */
static void measure_card(void)
{
    double la, lo, lb, lp, there = 0, m = 0, back = 0, unused;
    char a[28], b[28], txt[44];
    memset(&card, 0, sizeof card);
    card.thing = -1;
    card.hue = TUI_YELLOW | TUI_BRIGHT;
    snprintf(card.title, sizeof card.title, "MEASURE");
    mk_name(a, sizeof a, &M.a);
    mk_add(&card, "FROM", 0, "%s", a);
    if (M.stage == 1) {
        mk_add(&card, "TO", TUI_YELLOW | TUI_BRIGHT, "tap a place");
        card.f[1].wide = 0;
        return;
    }
    mk_name(b, sizeof b, &M.b);
    mk_add(&card, "TO", 0, "%s", b);
    if (!mk_where(&M.a, &la, &lo) || !mk_where(&M.b, &lb, &lp)) { mk_add(&card, "", TUI_RED | TUI_BRIGHT, "one end is gone"); return; }
    ls_geo_bearing_range(la, lo, lb, lp, &there, &m);
    ls_geo_bearing_range(lb, lp, la, lo, &back, &unused);
    mk_range(txt, sizeof txt, m);
    mk_add(&card, "APART", TUI_YELLOW | TUI_BRIGHT, "%s", txt);
    mk_add(&card, "THERE", 0, "%03d %s", (int)lround(there) % 360, ls_geo_compass(there));
    mk_add(&card, "BACK", 0, "%03d %s", (int)lround(back) % 360, ls_geo_compass(back));
    if (m > 30 && m < 400000) {
        /* What a radio path of that length wants free at its middle: six
           tenths of the first zone and the bulge of the earth at 4/3. */
        const double km = m / 1000, bulge = km * km / 67.95;
        static const struct { const char *name; double ghz; } BAND[] = { { "915 MHz", .915 }, { "2.4 GHz", 2.44 } };
        for (int i = 0; i < 2; i++) {
            mk_height(txt, sizeof txt, .6 * 17.32 * sqrt(km / 4 / BAND[i].ghz) + bulge);
            mk_add(&card, i ? "2.4 GHz" : "915 MHz", TUI_GREEN | TUI_BRIGHT, "clear %s", txt);
        }
    }
}

static void measure_canvas(void)
{
    double la, lo, lb, lp;
    int x0, y0, x1, y1;
    if (!mk_where(&M.a, &la, &lo)) return;
    if (mk_h->dot(la, lo, &x0, &y0)) corners(x0, y0, 5, TUI_YELLOW | TUI_BRIGHT);
    if (M.stage != 2 || !mk_where(&M.b, &lb, &lp)) return;
    if (mk_h->dot(lb, lp, &x1, &y1)) corners(x1, y1, 5, TUI_YELLOW | TUI_BRIGHT);
    line(x0, y0, x1, y1, TUI_YELLOW | TUI_BRIGHT, 6, 0);
}
static void measure_text(void)
{
    double la, lo, lb, lp, brg, m;
    int x0, y0, x1, y1;
    char txt[24];
    if (M.stage != 2 || !mk_where(&M.a, &la, &lo) || !mk_where(&M.b, &lb, &lp)) return;
    mk_h->dot(la, lo, &x0, &y0);
    mk_h->dot(lb, lp, &x1, &y1);
    if (!on_map(&x0, &y0, &x1, &y1)) return;
    ls_geo_bearing_range(la, lo, lb, lp, &brg, &m);
    mk_range(txt, sizeof txt, m);
    mk_h->label(F.sf, F.body, (x0 + x1) / 4, (y0 + y1) / 6, 1, txt, NULL, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT), true, (uint64_t)95 << 32 | 1, 0);
}

/* --------------------------------------------------------------- card -- */
static void curve_build(void)
{
    static mk_ref of;
    static bool was_on;
    const uint32_t now = R.on ? (uint32_t)(busy_from + R.span) : mk_now();
    if (card.thing < 0 || !card.curve || !mk_book) { card.curve = false; return; }
    if ((!same(&of, &F.sel) || was_on != R.on || curve_at != mk_now()) && mk_hold()) {
        of = F.sel; was_on = R.on; curve_at = mk_now();
        const mk_thing *p = &mk_book->thing[card.thing];
        const uint32_t held = mk_log_oldest(mk_book, now), first = p->first > held ? p->first : held;
        uint32_t span = R.on ? R.span : now - first + 1;
        curve_span = span < 60 ? 60 : span > SPAN_MAX ? SPAN_MAX : span;
        /* A node is heard now and then; its level holds between. */
        mk_log_curve(mk_book, card.thing, card.level, now, curve_span, card.level ? 1800 : QUIET, curve, 120);
        ntrack = mk_log_track(mk_book, card.thing, track, 240);
        mk_drop();
        curve_lo = 1e9f; curve_hi = -1e9f;
        for (int i = 0; i < 120; i++) if (!isnan(curve[i])) { if (curve[i] < curve_lo) curve_lo = curve[i]; if (curve[i] > curve_hi) curve_hi = curve[i]; }
    }
    if (curve_hi < curve_lo || ntrack < 2) card.curve = false;
}

/* A field with a row to itself: its words, or a narrow card's, need it. */
static bool full_row(const mk_field *f, int w)
{
    return f->wide || card_cols == 1 || (int)strlen(f->text) > (w - 2) / 2 - 10;
}
static int card_rows(int w)
{
    int rows = 0;
    bool half = false;
    for (int i = 0; i < card.n; i++) {
        if (full_row(&card.f[i], w)) { rows += half + 1; half = false; }
        else { rows += half; half = !half; }
    }
    return rows + half;
}

static void value_words(char *out, size_t cap, float v)
{
    if (card.level) snprintf(out, cap, "%.0f dBm", v / 10);
    else if (F.sel.kind == MK_SHIP) snprintf(out, cap, "%.1f kn", v / 10);
    else mk_height(out, cap, v);
}

/* foot: rows at the bottom that keys lie on; a card or the time ends above them. */
static void begin(tui_surface *sf, tui_rect body, int foot, const mk_ref *sel, bool hide_card, tui_rect *card_r, tui_rect *strip)
{
    F.sf = sf; F.body = body; F.wide = body.w >= 90;
    view_take();
    if (!same(&F.sel, sel)) { F.sel = *sel; card_on = false; curve_at = 0; ntrack = 0; }
    body.h -= foot;
    const int sh = body.h >= 30 ? 7 : body.h >= 14 ? 5 : 4;
    F.strip = R.on ? tui_rect_make(body.x, body.y + body.h - sh, body.w, sh) : tui_rect_make(0, -1, 0, 0);
    if (R.on) replay_step();
    *strip = F.strip;
    F.card = *card_r = tui_rect_make(0, -1, 0, 0);
    if ((!M.stage && sel->kind == MK_NONE) || body.w < 26 || body.h < 8) { card_on = false; return; }
    /* Twice a second is as often as anybody reads one. */
    static int64_t built;
    static uint32_t built_t;
    static int built_m;
    const int64_t us = esp_timer_get_time();
    if (!card_on || us - built > 500000 || built_t != (R.on ? then_t : 0) || built_m != M.stage) {
        built = us; built_t = R.on ? then_t : 0; built_m = M.stage;
        if (M.stage) { measure_card(); card_on = true; }
        else card_on = mk_card_build(&card, sel, R.on ? then_t : 0, then);
    }
    if (!card_on) return;
    curve_build();
    if (hide_card && !M.stage) { card_on = false; return; }
    const int w = F.wide ? 50 : body.w, room = body.h - (R.on ? sh : 0) - 2;
    card_cols = w >= 44 ? 2 : 1;
    int h = card_rows(w) + 2;
    if (card.curve && h + 4 <= room) h += 4; else card.curve = false;
    if (h > room) h = room;
    F.card = *card_r = F.wide ? tui_rect_make(body.x, body.y, w, h) : tui_rect_make(body.x, body.y + body.h - (R.on ? sh : 0) - h, w, h);
}

static void card_draw(void)
{
    const tui_rect r = F.card;
    if (r.h < 3) return;
    tui_fill(F.sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    ls_panel_box(F.sf, r, card.title, card.hue);
    const int wl = (int)strlen(card.what);
    if (wl && wl + (int)strlen(card.title) + 8 < r.w) {
        char s[30];
        snprintf(s, sizeof s, " %s ", card.what);
        tui_put_str(F.sf, r, r.x + r.w - wl - 4, r.y, s, TUI_ATTR(card.hue & 7, TUI_BLACK));
    }
    const tui_rect in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2 - (card.curve ? 4 : 0));
    int y = in.y, col = 0;
    for (int i = 0; i < card.n; i++) {
        const mk_field *f = &card.f[i];
        const bool full = full_row(f, r.w);
        if (full && col) { col = 0; y++; }
        if (y >= in.y + in.h) break;
        const int x = in.x + 1 + col * (in.w / 2), lw = 9;
        tui_put_str(F.sf, in, x, y, f->name, LS_ATTR_DIM);
        tui_rect clip = in;
        if (!full) clip.w = in.x + (col + 1) * (in.w / 2) - clip.x;
        tui_put_str(F.sf, clip, x + lw, y, f->text, TUI_ATTR(f->hue, TUI_BLACK));
        if (full) y++;
        else if (++col == 2) { col = 0; y++; }
    }
    if (!card.curve) return;
    /* What it has done, from the log: highest and lowest on the left. */
    const int gy = r.y + r.h - 5, lw = 11;
    const tui_rect g = tui_rect_make(r.x + 1 + lw, gy, r.w - 2 - lw, 3);
    char a[20], b[20];
    value_words(a, sizeof a, curve_hi);
    value_words(b, sizeof b, curve_lo);
    tui_put_str(F.sf, r, r.x + 2, gy, a, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    if (strcmp(a, b)) tui_put_str(F.sf, r, r.x + 2, gy + 2, b, LS_ATTR_DIM);
    const float pad = (curve_hi - curve_lo) * .12f + (card.level ? 20 : 15);
    ls_hills(F.sf, g, curve, NULL, 120, curve_lo - pad, curve_hi + .01f, TUI_ATTR(card.hue, TUI_BLACK));
    if (R.on) {
        const uint32_t end = busy_from + R.span, from = end - curve_span;
        const int x = g.x + (int)lround((R.t - from) / curve_span * (g.w - 1));
        for (int k = 0; k < 3; k++) tui_put_char(F.sf, g, x, g.y + k, '|', TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }
    char left[20];
    if (curve_span < 5400) snprintf(left, sizeof left, "%lu min", (unsigned long)((curve_span + 30) / 60));
    else snprintf(left, sizeof left, "%.1f h", curve_span / 3600.0);
    tui_put_str(F.sf, r, r.x + 2, gy + 3, card.level ? "SIGNAL" : F.sel.kind == MK_SHIP ? "SPEED" : "HEIGHT", LS_ATTR_DIM);
    for (int x = g.x; x < g.x + g.w; x++) tui_put_char(F.sf, r, x, gy + 3, '-', LS_ATTR_FAINT);
    tui_put_str(F.sf, r, g.x, gy + 3, left, LS_ATTR_DIM);
    tui_put_str(F.sf, r, g.x + g.w - 3, gy + 3, "NOW", LS_ATTR_DIM);
}

static void canvas(void)
{
    if (R.on) replay_canvas();
    else if (card.thing >= 0 && ntrack > 1 && F.sel.kind != MK_NONE && F.sel.kind != MK_PLACE && !M.stage) {
        static view_key view;
        static uint32_t of;
        if (!view_same(&view) || of != track[ntrack - 1].t + (uint32_t)ntrack) {
            of = track[ntrack - 1].t + (uint32_t)ntrack;
            for (int i = 0; i < ntrack; i++) {
                int x, y;
                dots(track[i].lat, track[i].lon, &x, &y);
                track_x[i] = (int16_t)(x < -16000 ? -16000 : x > 16000 ? 16000 : x);
                track_y[i] = (int16_t)(y < -16000 ? -16000 : y > 16000 ? 16000 : y);
            }
        }
        for (int i = 1; i < ntrack; i++)
            if (track[i].t - track[i - 1].t <= QUIET) line(track_x[i - 1], track_y[i - 1], track_x[i], track_y[i], card.hue, 3, 0);
    }
    if (M.stage) measure_canvas();
    else if (F.sel.kind == MK_PLACE && !R.on) {
        int x, y;
        if (mk_h->dot(F.sel.lat, F.sel.lon, &x, &y)) {
            for (int d = -2; d <= 2; d++) { ls_ink_dot(x + d, y + d, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK), 8); ls_ink_dot(x + d, y - d, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK), 8); }
            corners(x, y, 5, TUI_CYAN | TUI_BRIGHT);
        }
    } else if (F.sel.kind > MK_PEER && F.sel.kind != MK_MARK && F.sel.kind != MK_LINE && !R.on) {
        double lat, lon;
        int x, y;
        if (mk_where(&F.sel, &lat, &lon) && mk_h->dot(lat, lon, &x, &y)) corners(x, y, 6, TUI_WHITE | TUI_BRIGHT);
    }
}
static void text(void)
{
    if (R.on) replay_text();
    if (M.stage) measure_text();
}
static void finish(void)
{
    if (card_on) card_draw();
    if (R.on) strip_draw();
}

/* ------------------------------------------------------------ controls -- */
static bool past(void) { return R.on; }
/* Everything heard at that moment, on one map. */
static void fit_then(void)
{
    double s = 90, w = 180, n = -90, e = -180;
    if (!mk_hold()) return;
    for (int k = 0; k < mk_book->things; k++) {
        if (!then[k].on) continue;
        s = fmin(s, then[k].lat); n = fmax(n, then[k].lat);
        w = fmin(w, then[k].lon); e = fmax(e, then[k].lon);
    }
    mk_drop();
    if (n >= s && mk_h->fit) mk_h->fit(s, w, n, e);
}

static int keys(const mk_ref *sel, mk_key *out, int max)
{
    static char speed[12];
    int n = 0;
#define KEY(l, c) do { if (n < max) out[n++] = (mk_key){ l, c }; } while (0)
    if (R.on) {
        snprintf(speed, sizeof speed, "SPEED %dx", R.speed);
        KEY(R.play ? "PAUSE" : "PLAY", ' '); KEY(speed, 'a'); KEY("FIT ALL", 't'); KEY("LIVE", 'q');
    } else if (M.stage) {
        if (M.stage == 2) KEY("SWAP ENDS", 'a');
        else if (M.a.kind != MK_ME) KEY("FROM YOU", 'a');
        KEY("DONE", 'q');
    } else if (sel->kind >= MK_NODE && sel->kind != MK_MARK && sel->kind != MK_LINE) {
        /* One row: the card itself centres, and z, k and h work unsaid. */
        if (sel->kind != MK_PLACE && sel->kind != MK_WX && sel->kind != MK_ME) KEY("FOLLOW", 'g');
        else KEY("MARK IT", 'k');
        KEY("MEASURE", 'y');
        KEY("DONE", 'q');
    }
#undef KEY
    return n;
}

static bool key(char c, const mk_ref *sel)
{
    double lat, lon;
    if (R.on) {
        static const int SPEEDS[] = { 10, 60, 300 };
        switch (c) {
        case ' ':
            if (!R.play && R.t >= mk_now() - 1) replay_set(0);
            R.play = !R.play; R.step = esp_timer_get_time();
            return true;
        case ',': case '.': R.play = false; replay_set(R.t + (c == '.' ? 60 : -60)); return true;
        case 'a': { int i = 0; while (i < 3 && SPEEDS[i] != R.speed) i++; R.speed = SPEEDS[(i + 1) % 3]; return true; }
        case 't': fit_then(); return true;
        case 'q': R.on = R.play = false; return true;
        case 'w': R.on = R.play = false; return true;
        default: return false;
        }
    }
    if (M.stage) {
        if (c == 'q') { M.stage = 0; return true; }
        if (c == 'a') {
            if (M.stage == 1) M.a = (mk_ref){ .kind = MK_ME, .id = 1 };
            else { const mk_ref t = M.a; M.a = M.b; M.b = t; }
            card_on = false;
            return true;
        }
    }
    if (c == 'w' && sel->kind != MK_MARK && sel->kind != MK_LINE) { replay_start(); return true; }
    if (c == 'y') {
        M.stage = 1;
        if (sel->kind != MK_NONE) M.a = *sel;
        else if (mk_h->here(&lat, &lon, NULL)) M.a = (mk_ref){ .kind = MK_ME, .id = 1 };
        else { M.a = (mk_ref){ .kind = MK_PLACE }; mk_h->place(F.body.x + F.body.w / 2, F.body.y + F.body.h / 2, &M.a.lat, &M.a.lon); }
        card_on = false;
        return true;
    }
    if (sel->kind < MK_NODE || sel->kind == MK_MARK || sel->kind == MK_LINE || !mk_where(sel, &lat, &lon)) return false;
    if (c == 'z') { mk_h->go(lat, lon); return true; }
    if (c == 'h' && sel->kind == MK_PLACE) { mk_h->home(lat, lon); return true; }
    if (c == 'k') {
        char name[28];
        mk_name(name, sizeof name, sel);
        mk_h->mark(lat, lon, sel->kind == MK_PLACE ? NULL : name);
        return true;
    }
    return false;
}

static bool tap(int col, int row, const mk_ref *hit, mk_ref *sel)
{
    if (R.on) {
        if (tui_rect_contains(F.strip, col, row)) {
            R.play = false;
            replay_set(mk_now() - R.span + (double)(col - F.strip.x) / (F.strip.w - 1) * R.span);
            return true;
        }
        int best = -1, bd = 14 * 14;
        for (int i = 0; i < nspots; i++) {
            const int dx = (col - F.body.x) * 2 - spots[i].x, dy = (row - F.body.y) * 3 + 1 - spots[i].y, d = dx * dx + dy * dy;
            if (d < bd) { bd = d; best = spots[i].thing; }
        }
        *sel = (mk_ref){ .kind = MK_NONE };
        if (best >= 0) *sel = (mk_ref){ .kind = mk_book->thing[best].kind, .sub = mk_book->thing[best].sub, .id = mk_book->thing[best].id };
        return true;
    }
    if (M.stage) {
        M.b = *hit;
        M.stage = 2;
        card_on = false;
        return true;
    }
    return false;
}

static const char *title(void)
{
    return R.on ? "REPLAY" : M.stage ? "MEASURE" : NULL;
}
static void bind(const mk_host *host) { mk_h = host; }

bool mk_crossing(char *,size_t);
static void tick(void) { mk_feed();mk_photo_step(); }
const ls_mapkit *ls_mapkit_module(void)
{
    static const ls_mapkit api = { tick, bind, begin, canvas, text, finish, past, title, keys, key, tap, mk_where, mk_seed, mk_things, mk_track, mk_crossing, mk_photo };
    return &api;
}
