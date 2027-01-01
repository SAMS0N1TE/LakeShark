/* SIGNALS: what a T-Beam 1W with LEARN found. The table with a picture of the
   bands it listens to, and a page for each signal with its facts, its rhythm
   and its hours. The work is in learn/ln_run.c; this draws and takes keys. */
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_app.h"
#include "../../ls_calls.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_options.h"
#include "../../ls_picker.h"
#include "../../ls_radio_panel.h"
#include "../../learn/ln_net.h"
#include "../../learn/ln_run.h"
#include "scr_sq_kit.h"
#include "esp_attr.h"
#include "esp_timer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define HUE TUI_CYAN
#define NODE_APP "tbeam_node"
#define LV_LO (-120)                    /* the picture's floor and top, dBm */
#define LV_HI (-30)

/* The ranges the 1W looks through. */
static const struct { char name[4]; uint16_t lo, hi; } BAND[] = {
    { "150", 150, 174 }, { "315", 300, 350 }, { "433", 420, 450 }, { "460", 450, 470 },
    { "860", 851, 870 }, { "915", 902, 928 }, { "930", 928, 942 }, { "2.4", 2400, 2484 },
};
#define BANDS ((int)(sizeof(BAND) / sizeof(BAND[0])))
static const uint8_t STATE_HUE[LN_STATES] = { TUI_YELLOW, TUI_CYAN, TUI_GREEN, TUI_MAGENTA, TUI_BLUE, TUI_RED };
static const char *const SORT[LN_SORTS] = { "NEW", "STRONG", "RARE", "LAST SEEN" };
static const char SORT_KEY[] = "1234";

static EXT_RAM_BSS_ATTR uint16_t s_ord[LN_ROWS];
static EXT_RAM_BSS_ATTR char s_say[96];
static int64_t s_say_us;
static int s_n, s_sel, s_first, s_rows, s_band = -1, s_focus = -1, s_slot;
static uint32_t s_id;                   /* the picked one, wherever it is in the order */
static bool s_open, s_free, s_mine;     /* its page is up; the list was moved by hand; the pick is the user's */
static uint32_t s_change;
static bool s_unheard;                  /* peaks of the sweeps that no visit has heard are listed too */
static bool s_built;
static ls_slide_pick_t s_drag;
static tui_rect s_list, s_air;

static void say(const char *t) { snprintf(s_say, sizeof(s_say), "%s", t); s_say_us = esp_timer_get_time(); }
static const ln_row_t *picked(void) { ln_store_t *s = ln_store(); return s && s_sel >= 0 && s_sel < s_n ? &s->row[s_ord[s_sel]] : NULL; }
static uint8_t hue_of(const ln_row_t *r) { return STATE_HUE[r->state % LN_STATES]; }
static bool in_band(const ln_row_t *r, int b) { const uint32_t m = r->hz / 1000000u; return b < 0 || (m >= BAND[b].lo && m < BAND[b].hi); }

static bool shown(const ln_row_t *r) { return (ln_all() || ln_tellable(r)) && (s_unheard || !(r->flags & LN_F_UNHEARD)); }

/* The list as it is asked for, again whenever the table or the question
   changed. The picked signal stays picked. */
static void rebuild(bool force)
{
    ln_store_t *s = ln_store();
    if (!s || (s_built && !force && s_change == s->change)) return;
    s_built = true;
    s_change = s->change;
    int k = 0;
    const int n = ln_order(s, (ln_sort_t)ln_sort(), ln_all(), s_ord, LN_ROWS);
    for (int i = 0; i < n; i++) if (in_band(&s->row[s_ord[i]], s_band) && shown(&s->row[s_ord[i]])) s_ord[k++] = s_ord[i];
    s_n = k;
    int at = -1;
    for (int i = 0; s_mine && i < k && at < 0; i++) if (s->row[s_ord[i]].id == s_id) at = i;
    s_sel = at >= 0 ? at : !s_mine ? 0 : s_sel >= k ? (k ? k - 1 : 0) : s_sel;
    s_id = k ? s->row[s_ord[s_sel]].id : 0;
    if (!k) s_open = false;
}
static void pick(int i)
{
    if (!s_n) return;
    s_sel = i < 0 ? 0 : i >= s_n ? s_n - 1 : i;
    s_id = picked()->id;
    s_mine = true;
    s_free = false;
}

/* ------------------------------------------------------------- the words -- */

static bool ago(const ln_row_t *r, char *out, size_t n)
{
    const int64_t s = (int64_t)time(NULL) - r->last;
    out[0] = 0;
    if (!r->last || s < -3600 || time(NULL) < 1700000000) return false;
    if (s < 60) snprintf(out, n, "now");
    else if (s < 7200) snprintf(out, n, "%d min ago", (int)(s / 60));
    else if (s < 172800) snprintf(out, n, "%d h ago", (int)(s / 3600));
    else snprintf(out, n, "%d days ago", (int)(s / 86400));
    return true;
}
/* "2FSK 14 kHz" */
static void kind_text(const ln_row_t *r, char *out, size_t n)
{
    char w[16] = "";
    if (r->bw) ln_khz(r->bw, w, sizeof(w));
    const bool named = r->name[0] && r->mod;
    snprintf(out, n, "%s%s%s", named ? ln_mod_name(r->mod) : "", named && w[0] ? "  " : "", w);
}
/* "40 ms every 15 s" */
static void pace_text(const ln_row_t *r, char *out, size_t n)
{
    char l[16], e[16];
    ln_span(r->ms, l, sizeof(l));
    ln_span(r->every, e, sizeof(e));
    if (ln_steady(r)) snprintf(out, n, "always on");
    else if (r->ms && r->every) snprintf(out, n, "%s every %s", l, e);
    else if (r->ms) snprintf(out, n, "%s bursts", l);
    else if (r->every) snprintf(out, n, "every %s", e);
    else out[0] = 0;
}
static float level(const ln_row_t *r, int dbm)
{
    const float f = r->flags & LN_F_DBM ? (float)(dbm - LV_LO) / (LV_HI - LV_LO) : 0;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

/* ----------------------------------------------------------- the pictures -- */

/* Where dot `x` of `w` is for a frequency in a window, or -1. */
static int dot_at(uint32_t hz, uint32_t lo, uint32_t hi, int w)
{
    return hz < lo || hz >= hi ? -1 : (int)((uint64_t)(hz - lo) * (unsigned)w / (hi - lo));
}
/* One window of the air: a stem for each signal, as high as it is strong, in
   the colour of what is known about it. */
static void window(tui_surface *sf, tui_rect g, uint32_t lo, uint32_t hi, const ln_row_t *at)
{
    ln_store_t *s = ln_store();
    const int w = g.w * 2, h = g.h * 4;
    for (int x = 0; x < w; x += 2) sq_dot(sf, g, x, h - 1, LS_ATTR_FAINT);
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < s->n; i++) {
        const ln_row_t *r = &s->row[i];
        const bool me = at && r->id == at->id;
        const int x = dot_at(r->hz, lo, hi, w);
        if (x < 0 || me != (pass == 1) || (!me && !shown(r))) continue;
        const int up = 1 + (int)(level(r, r->dbm) * (h - 2));
        sq_stem(sf, g, x, h - 1, h - 1 - up, me ? SQ_BRIGHT(TUI_WHITE) : SQ_BRIGHT(hue_of(r)));
    }
}
static void put_mid(tui_surface *sf, tui_rect r, int x, int y, const char *t, uint8_t at)
{
    x -= (int)strlen(t) / 2;
    if (x + (int)strlen(t) > r.x + r.w) x = r.x + r.w - (int)strlen(t);
    tui_put_str(sf, r, x < r.x ? r.x : x, y, t, at);
}
static void scale(tui_surface *sf, tui_rect r, int y, uint32_t lo, uint32_t hi)
{
    char t[16];
    for (int i = 0; i < 3; i++) {
        const uint32_t hz = lo + (hi - lo) / 2 * (unsigned)i;
        ln_mhz(hz, t, sizeof(t));
        if (hz % 1000000u == 0) *strchr(t, '.') = 0;
        put_mid(sf, r, r.x + (r.w - 1) * i / 2, y, t, LS_ATTR_DIM);
    }
}
/* Its bands side by side, each on its own scale, or one of them alone. */
static void air(tui_surface *sf, tui_rect r)
{
    const ln_row_t *at = picked();
    s_air = r;
    if (r.h < 2 || !ln_store()) return;
    if (s_band >= 0) {
        const uint32_t lo = BAND[s_band].lo * 1000000u, hi = BAND[s_band].hi * 1000000u;
        window(sf, tui_rect_make(r.x, r.y, r.w, r.h - 1), lo, hi, at);
        scale(sf, r, r.y + r.h - 1, lo, hi);
        return;
    }
    for (int i = 0; i < BANDS; i++) {
        const int x = r.x + (r.w + 1) * i / BANDS, w = r.x + (r.w + 1) * (i + 1) / BANDS - 1 - x;
        window(sf, tui_rect_make(x, r.y, w, r.h - 1), BAND[i].lo * 1000000u, BAND[i].hi * 1000000u, at);
        put_mid(sf, r, x + w / 2, r.y + r.h - 1, BAND[i].name, at && in_band(at, i) ? SQ_BRIGHT(TUI_WHITE) : LS_ATTR_DIM);
        if (i) for (int y = 0; y < r.h; y++) tui_put_char(sf, r, x - 1, r.y + y, '|', LS_ATTR_FAINT);
    }
}
/* Its bursts as they come, drawn to scale. */
static void rhythm(tui_surface *sf, tui_rect r, const ln_row_t *s)
{
    char t[40];
    const tui_rect g = tui_rect_make(r.x, r.y, r.w, r.h - 1);
    const int w = g.w * 2, h = g.h * 4, foot = r.y + r.h - 1;
    const uint8_t on = SQ_BRIGHT(hue_of(s));
    if (g.h < 1) return;
    if (ln_steady(s)) {
        for (int x = 0; x < w; x++) sq_stem(sf, g, x, h - 1, 1, on);
        put_mid(sf, r, r.x + r.w / 2, foot, "always on", LS_ATTR_DIM);
        return;
    }
    for (int x = 0; x < w; x += 2) sq_dot(sf, g, x, h - 1, LS_ATTR_FAINT);
    if (!s->ms) { put_mid(sf, r, r.x + r.w / 2, foot, "not timed yet", LS_ATTR_DIM); return; }
    /* four of them, or the one that is known */
    const uint64_t all = s->every > s->ms ? (uint64_t)s->every * 4 : (uint64_t)s->ms * 4;
    for (uint64_t t0 = s->every > s->ms ? s->every / 2 : s->ms * 3 / 2; t0 < all; t0 += s->every > s->ms ? s->every : all) {
        int x0 = (int)(t0 * (unsigned)w / all), x1 = (int)((t0 + s->ms) * (unsigned)w / all);
        for (int x = x0; x <= x1 && x < w; x++) sq_stem(sf, g, x, h - 1, 1, on);
    }
    tui_put_str(sf, r, r.x, foot, "0", LS_ATTR_DIM);
    ln_span((uint32_t)(all > UINT32_MAX ? UINT32_MAX : all), t, sizeof(t));
    tui_put_str(sf, r, r.x + r.w - (int)strlen(t), foot, t, LS_ATTR_DIM);
    pace_text(s, t, sizeof(t));
    put_mid(sf, r, r.x + r.w / 2, foot, t, SQ_INK(TUI_WHITE));
}
/* The hours of the day it was heard in, on the clock here. */
static void hours(tui_surface *sf, tui_rect r, const ln_row_t *s)
{
    const tui_rect g = tui_rect_make(r.x, r.y, r.w, r.h - 1);
    const int w = g.w * 2, h = g.h * 4, foot = r.y + r.h - 1;
    const time_t now = time(NULL);
    struct tm tm;
    int shift = 0, here = -1;
    if (g.h < 1) return;
    if (now > 1700000000 && ls_tz_local(now, &tm)) { shift = (tm.tm_hour - (int)(now / 3600 % 24) + 24) % 24; here = tm.tm_hour; }
    for (int i = 0; i < 24; i++) {
        const int v = s->hour[(i - shift + 24) % 24], up = v * (h - 1) / 9;
        const uint8_t hue = i < 6 ? TUI_BLUE : i < 12 ? TUI_YELLOW : i < 18 ? TUI_GREEN : TUI_MAGENTA;
        for (int x = i * w / 24; x < (i + 1) * w / 24 - 1; x++) sq_stem(sf, g, x, h - 1, h - 1 - up, v ? SQ_BRIGHT(hue) : LS_ATTR_FAINT);
        if (i % 6) continue;
        char t[4];
        snprintf(t, sizeof(t), "%02d", i);
        tui_put_str(sf, r, r.x + i * r.w / 24, foot, t, i == here ? SQ_BRIGHT(TUI_WHITE) : LS_ATTR_DIM);
    }
    if (here >= 0 && here % 6) tui_put_char(sf, r, r.x + (here * 2 + 1) * r.w / 48, foot, '^', SQ_BRIGHT(TUI_WHITE));
}

/* --------------------------------------------------------------- the list -- */

/* Nobody there: a T-Beam with nothing coming out of its antenna. */
static void nothing(tui_surface *sf, tui_rect r, const char *why)
{
    static const char *const ART[] = {
        "      .            ", "      |            ", " .----+----------. ", " | .----.  : : :  |", " | |1 W |  : : :  |", " | '----'  LEARN  |", " '----------------'",
    };
    int y = r.y + (r.h - 11) / 2;
    if (y < r.y) y = r.y;
    if (r.h >= 11) for (int i = 0; i < 7; i++) tui_put_str(sf, r, r.x + (r.w - 19) / 2, y + i, ART[i], SQ_INK(i < 2 ? TUI_YELLOW : TUI_CYAN));
    y += r.h >= 11 ? 9 : 0;
    put_mid(sf, r, r.x + r.w / 2, y, why, SQ_BRIGHT(TUI_WHITE));
}
/* How many there are of those, in the band that is picked. */
static int unheard(void)
{
    ln_store_t *s = ln_store();
    int n = 0;
    for (int i = 0; s && i < s->n; i++) n += s->row[i].flags & LN_F_UNHEARD && in_band(&s->row[i], s_band) && (ln_all() || ln_tellable(&s->row[i]));
    return n;
}
static void list(tui_surface *sf, tui_rect r)
{
    char t[64], u[40];
    s_list = r;
    s_rows = r.h / 2 > 0 ? r.h / 2 : 1;
    if (!s_n) {
        ln_state_view_t v;
        ln_view(&v);
        nothing(sf, r, !ln_store() ? "not enough memory" : ln_store()->n ? s_band >= 0 ? s_unheard ? "nothing in this band" : "nothing heard in this band yet" :
                       unheard() ? "nothing heard in a visit yet" : "only its own and ignored ones: OPTIONS, SHOW" :
                       v.busy ? "reading" : v.trouble ? v.trouble : v.via ? "nothing found yet" : "no signals yet");
        return;
    }
    if (ls_slide_list(&s_drag, r, 2, &s_first, s_n, s_rows, &s_sel)) {
        pick(s_sel);
        s_free = true;
    }
    if (!s_free) {
        if (s_sel < s_first) s_first = s_sel;
        if (s_sel >= s_first + s_rows) s_first = s_sel - s_rows + 1;
    }
    if (s_first > s_n - s_rows) s_first = s_n - s_rows;
    if (s_first < 0) s_first = 0;
    const int right = r.x + r.w - 3, bar = r.w >= 80 ? 22 : r.w >= 46 ? 12 : 0;
    for (int i = 0; i < s_rows && s_first + i < s_n; i++) {
        const ln_row_t *s = &ln_store()->row[s_ord[s_first + i]];
        const int y = r.y + i * 2;
        const bool on = s_first + i == s_sel;
        const uint8_t hue = hue_of(s);
        for (int k = 0; k < 2; k++) {
            tui_put_char(sf, r, r.x, y + k, on ? LS_TUI_BLOCK_FULL : '|', on ? SQ_BRIGHT(HUE) : SQ_INK(hue));
            if (on) tui_put_char(sf, r, r.x + r.w - 2, y + k, LS_TUI_BLOCK_FULL, SQ_BRIGHT(HUE));
        }
        ln_mhz(s->hz, u, sizeof(u));
        snprintf(t, sizeof(t), "%9s", u);
        tui_put_str(sf, r, r.x + 1, y, t, SQ_BRIGHT(on ? HUE : TUI_WHITE));
        const int lx = right - 5;
        snprintf(t, sizeof(t), "%.*s", lx - bar - r.x - 13, ln_title(s));
        tui_put_str(sf, r, r.x + 12, y, t, SQ_BRIGHT(on ? TUI_WHITE : hue));
        if (s->flags & LN_F_DBM) {
            snprintf(t, sizeof(t), "%4d", s->dbm);
            tui_put_str(sf, r, lx, y, t, SQ_BRIGHT(TUI_WHITE));
            if (bar) ls_meter_ascii(sf, r, lx - bar, y, bar - 1, level(s, s->dbm), hue);
        }
        snprintf(t, sizeof(t), "%9s", ln_state_name(s->state));
        tui_put_str(sf, r, r.x + 1, y + 1, t, SQ_INK(hue));
        int end = right;
        if (ago(s, u, sizeof(u))) { end -= (int)strlen(u); tui_put_str(sf, r, end, y + 1, u, SQ_INK(TUI_WHITE)); }
        kind_text(s, t, sizeof(t));
        const int room = end - 1 - (r.x + 12);
        const char *use = s->name[0] ? "" : ln_band_use(s->hz);
        /* without a name its band says more than its width */
        if (use[0] && (int)strlen(use) <= room) {
            if ((int)(strlen(t) + strlen(use)) + 2 > room) t[0] = 0;
            if (t[0]) strcat(t, "  ");
            strcat(t, use);
        }
        pace_text(s, u, sizeof(u));
        if ((int)(strlen(t) + strlen(u)) + 2 <= room && u[0]) { if (t[0]) strcat(t, "  "); strcat(t, u); }
        t[ls_fit_words(t, room)] = 0;
        tui_put_str(sf, r, r.x + 12, y + 1, t, LS_ATTR_DIM);
    }
    sq_place(sf, r, s_first, s_n, s_rows, HUE);
}

/* ------------------------------------------------------------- one signal -- */

typedef struct { const char *k; char v[24]; } fact_t;
static int facts(const ln_row_t *s, fact_t *f)
{
    int n = 0;
#define FACT(key, ...) do { f[n].k = key; snprintf(f[n].v, sizeof(f[n].v), __VA_ARGS__); n++; } while (0)
    char t[24];
    if (s->mod) FACT("type", "%s", ln_mod_name(s->mod));
    if (s->bw) { ln_khz(s->bw, t, sizeof(t)); FACT("width", "%s", t); }
    if (s->span) { ln_khz(s->span, t, sizeof(t)); FACT("spread", "%s", t); }
    if (s->bd) FACT("rate", "%lu baud", (unsigned long)s->bd);
    if (s->dev) { ln_khz(s->dev, t, sizeof(t)); FACT("shift", "%s", t); }
    if (s->conf) FACT("sure", "%d %%", s->conf);
    if (s->n) FACT("heard", "%lu time%s", (unsigned long)s->n, s->n == 1 ? "" : "s");
    if (s->first) { sq_date(t, sizeof(t), s->first, true); FACT("first", "%s", t); }
    if (s->last) { sq_date(t, sizeof(t), s->last, true); FACT("last", "%s", t); }
#undef FACT
    return n;
}
/* In two columns, down the first and then the second. */
static void fact_grid(tui_surface *sf, tui_rect r, const ln_row_t *s, int cols)
{
    fact_t f[10];
    const int n = facts(s, f), rows = (n + cols - 1) / cols;
    for (int i = 0; i < n; i++) {
        const int x = r.x + i / (rows ? rows : 1) * r.w / cols, y = r.y + i % (rows ? rows : 1);
        tui_put_str(sf, r, x, y, f[i].k, LS_ATTR_DIM);
        tui_put_str(sf, r, x + 8, y, f[i].v, SQ_BRIGHT(TUI_WHITE));
    }
}
static int fact_rows(const ln_row_t *s, int cols) { fact_t f[10]; return (facts(s, f) + cols - 1) / cols; }

static void meter(tui_surface *sf, tui_rect r, int y, const ln_row_t *s)
{
    char t[32];
    if (!(s->flags & LN_F_DBM)) { tui_put_str(sf, r, r.x, y, "no level yet", LS_ATTR_DIM); return; }
    snprintf(t, sizeof(t), "%d dBm, best %d", s->dbm, s->max);
    const int w = r.w - 1 - (int)strlen(t);
    ls_meter_ascii(sf, r, r.x, y, w, level(s, s->dbm), hue_of(s));
    if (s->max > s->dbm) tui_put_char(sf, r, r.x + 1 + (int)(level(s, s->max) * (w - 3)), y, '|', SQ_BRIGHT(TUI_WHITE));
    tui_put_str(sf, r, r.x + r.w - (int)strlen(t), y, t, SQ_BRIGHT(TUI_WHITE));
}
static tui_rect box(tui_surface *sf, tui_rect r, const char *title, uint8_t hue)
{
    ls_panel_box(sf, r, title, hue);
    return tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
}
/* Who the neighbours are, over their stems while there is room, in two rows. */
static void near_names(tui_surface *sf, tui_rect r, uint32_t lo, uint32_t hi, const ln_row_t *at)
{
    ln_store_t *s = ln_store();
    int end[2] = { r.x - 1, r.x - 1 };
    uint32_t from = lo;
    for (;;) {                                  /* from the left, whatever the table's order */
        const ln_row_t *next = NULL;
        for (int i = 0; i < s->n; i++) {
            const ln_row_t *q = &s->row[i];
            if (q->hz > from && q->hz < hi && (shown(q) || q->id == at->id) && (!next || q->hz < next->hz)) next = q;
        }
        if (!next) return;
        from = next->hz;
        const char *t = ln_title(next);
        const int w = (int)strlen(t);
        int x = r.x + dot_at(next->hz, lo, hi, r.w * 2) / 2 - w / 2;
        if (x < r.x) x = r.x;
        if (x + w > r.x + r.w) x = r.x + r.w - w;
        for (int k = 0; k < 2; k++) if (x > end[k]) {
            tui_put_str(sf, r, x, r.y + k, t, next->id == at->id ? SQ_BRIGHT(TUI_WHITE) : SQ_BRIGHT(hue_of(next)));
            end[k] = x + w;
            break;
        }
    }
}
static void signal_page(tui_surface *sf, tui_rect r, const ln_row_t *s)
{
    char t[24];
    /* the figures, what it is, how strong */
    const int head = 9, cols = r.w >= 60 ? 3 : 2, fr = fact_rows(s, cols) + 2;
    const tui_rect top = tui_rect_make(r.x, r.y, r.w, head), in = box(sf, top, ln_title(s), hue_of(s));
    ln_mhz(s->hz, t, sizeof(t));
    /* the figures to the left, the rest of the line under one another at the right */
    const int side = 12, right = in.x + in.w;
    ls_radio_digits_draw(sf, tui_rect_make(in.x, top.y, in.w - side, top.h), 1, t, SQ_BRIGHT(hue_of(s)));
    ls_radio_chip(sf, in, right - (int)strlen(ln_state_name(s->state)) - 2, top.y + 1, ln_state_name(s->state), true, hue_of(s));
    if (s->flags & LN_F_SAVED) ls_radio_chip(sf, in, right - 7, top.y + 2, "SAVED", true, TUI_YELLOW);
    if (ago(s, t, sizeof(t))) tui_put_str(sf, in, right - (int)strlen(t), top.y + 3, t, SQ_INK(TUI_WHITE));
    tui_put_str(sf, in, right - 3, top.y + 5, "MHz", SQ_BRIGHT(TUI_WHITE));
    if (!s->name[0]) tui_put_str(sf, in, in.x, top.y + 6, ln_band_use(s->hz), LS_ATTR_DIM);
    meter(sf, in, top.y + 7, s);
    int y = r.y + head, left = r.h - head;
    if (left < 4) return;
    if (fr <= left) { fact_grid(sf, box(sf, tui_rect_make(r.x, y, r.w, fr), "FACTS", TUI_YELLOW), s, cols); y += fr; left -= fr; }
    /* what is left is shared by the rhythm, the hours and its neighbours */
    const int parts = left >= 21 ? 3 : left >= 9 ? 2 : left >= 5 ? 1 : 0;
    const int one = parts == 2 ? left - left / 2 : parts ? left / parts > 12 ? 12 : left / parts : 0;
    if (parts) { hours(sf, box(sf, tui_rect_make(r.x, y, r.w, parts == 1 ? left : one), "HOURS", TUI_GREEN), s); y += one; }
    if (parts > 1) { rhythm(sf, box(sf, tui_rect_make(r.x, y, r.w, parts == 2 ? left - one : one), "BURSTS", TUI_MAGENTA), s); y += one; }
    if (parts > 2) {
        const uint32_t lo = s->hz > 2500000u ? s->hz - 2500000u : 0, hi = lo + 5000000u;
        const tui_rect n = box(sf, tui_rect_make(r.x, y, r.w, r.y + r.h - y), "AROUND IT", HUE);
        near_names(sf, n, lo, hi, s);
        window(sf, tui_rect_make(n.x, n.y + 2, n.w, n.h - 3), lo, hi, s);
        scale(sf, n, n.y + n.h - 1, lo, hi);
    }
}

/* -------------------------------------------------------------- the keys -- */

enum { A_SYNC, A_BAND, A_OPT, A_SORT, A_TUNE, A_OPEN, A_SAVE, A_IGN, A_LOOK, A_LIST, A_UNHEARD };
static const ls_opt_ctx_t OPTIONS;

static bool no_way(void) { ln_state_view_t v; ln_view(&v); return !v.via && !ln_host()[0]; }
static void band_done(int i) { s_band = i - 1; s_first = 0; s_free = s_mine = false; rebuild(true); }
static void bands(void)
{
    char t[40], u[24];
    ls_picker_open("BAND / MHz", band_done);
    for (int b = -1; b < BANDS; b++) {
        int n = 0;
        ln_store_t *s = ln_store();
        for (int i = 0; s && i < s->n; i++) n += in_band(&s->row[i], b) && shown(&s->row[i]);
        if (b < 0) snprintf(t, sizeof(t), "ALL");
        else snprintf(t, sizeof(t), "%d to %d", BAND[b].lo, BAND[b].hi);
        snprintf(u, sizeof(u), "%d", n);
        ls_picker_add(t, u);
    }
    ls_picker_select(s_band + 1);
}
static void sort_by(int i) { ln_set_sort((uint8_t)i); s_first = 0; s_free = false; if (!s_open) s_mine = false; rebuild(true); }

static void act(int a)
{
    const ln_row_t *r = picked();
    char msg[96] = "";
    switch (a) {
    case A_SYNC:
        if (!no_way()) ln_sync();
        else if (!ls_app_open_id(NODE_APP)) say("The NODE app is not here: it is in the STORE");
        return;
    case A_BAND: bands(); return;
    case A_OPT: ls_opt_open(&OPTIONS); return;
    case A_SORT: sort_by((ln_sort() + 1) % LN_SORTS); return;
    case A_LIST: s_open = false; return;
    case A_UNHEARD: s_unheard = !s_unheard; s_first = 0; s_free = false; rebuild(true); return;
    default: break;
    }
    if (!r) return;
    const uint32_t id = r->id;
    if (a == A_TUNE) ln_tune(id);
    if (a == A_OPEN) ln_open_in(id);
    if (a == A_SAVE) ln_save(id, msg, sizeof(msg));
    if (a == A_IGN) { ln_ignore(id, msg, sizeof(msg)); rebuild(true); }
    if (a == A_LOOK) ln_look(id, msg, sizeof(msg));
    if (msg[0]) say(msg);
}

static char s_un[8];
static ls_btn_t key_of(int a, char *room, size_t n)
{
    const ln_row_t *r = picked();
    ln_state_view_t v;
    switch (a) {
    case A_SYNC:
        ln_view(&v);
        if (no_way()) return (ls_btn_t){ "LINK", "IN NODE", 'n', false, false, false };
        return (ls_btn_t){ "SYNC", v.busy ? "READING" : "NOW", 'y', v.busy, false, false };
    case A_BAND: return (ls_btn_t){ "BAND", s_band < 0 ? "ALL" : BAND[s_band].name, 'b', s_band >= 0, false, false };
    case A_OPT: return ls_opt_button(&OPTIONS);
    case A_SORT: return (ls_btn_t){ "SORT", SORT[ln_sort()], 'r', false, false, false };
    case A_TUNE:
        if (r) ln_tune_name(r, room, n);
        return (ls_btn_t){ "TUNE", room[0] ? room : "NOT HERE", 't', false, !r, false };
    case A_OPEN: return (ls_btn_t){ "OPEN IN", "ANY APP", 'p', false, !r, false };
    case A_SAVE: return (ls_btn_t){ "SAVE", r && r->flags & LN_F_SAVED ? "SAVED" : "IN FREQS", 's', r && r->flags & LN_F_SAVED, !r, false };
    case A_IGN: return (ls_btn_t){ "IGNORE", r && r->state == LN_IGNORED ? "ON" : "OFF", 'i', r && r->state == LN_IGNORED, !r, false };
    case A_LOOK: ln_view(&v); return (ls_btn_t){ "LOOK", v.via == LN_VIA_BT ? "1W, NOW" : "NO LINK", 'l', false, !r || v.via != LN_VIA_BT, false };
    case A_UNHEARD: snprintf(s_un, sizeof(s_un), "%d", unheard()); return (ls_btn_t){ "UNHEARD", s_un, 'h', s_unheard, false, false };
    default: return (ls_btn_t){ "LIST", room, 'x', false, false, false };
    }
}
static const uint8_t HUES[] = { [A_SYNC] = TUI_GREEN, [A_BAND] = TUI_CYAN, [A_OPT] = TUI_YELLOW, [A_SORT] = TUI_MAGENTA, [A_TUNE] = TUI_GREEN,
                                [A_OPEN] = TUI_CYAN, [A_SAVE] = TUI_YELLOW, [A_IGN] = TUI_RED, [A_LOOK] = TUI_MAGENTA, [A_LIST] = TUI_CYAN, [A_UNHEARD] = TUI_BLUE };
static uint8_t s_keys[11], s_nkeys;
static void bar(tui_surface *sf, tui_rect r, int rows, const uint8_t *a, int n)
{
    static char room[24], count[24];
    ls_btn_t k[11];
    uint8_t hue[11];
    snprintf(count, sizeof(count), "%d of %d", s_sel + 1, s_n);
    s_nkeys = (uint8_t)n;
    for (int i = 0; i < n; i++) {
        s_keys[i] = a[i];
        if (a[i] == A_TUNE) room[0] = 0;
        k[i] = key_of(a[i], a[i] == A_LIST ? count : room, sizeof(room));
        hue[i] = HUES[a[i]];
    }
    if (ls_tui_is_square()) ls_btn_bar_square(sf, r, k, n, s_focus, LS_BTN_SLOT_SCREEN);
    else ls_btn_bar_grid_slot(sf, r, k, n, s_focus, LS_BTN_SLOT_SCREEN, rows, hue);
}
static void sorts(tui_surface *sf, tui_rect r)
{
    ls_btn_t k[LN_SORTS];
    static const uint8_t hue[LN_SORTS] = { TUI_MAGENTA, TUI_MAGENTA, TUI_MAGENTA, TUI_MAGENTA };
    for (int i = 0; i < LN_SORTS; i++) k[i] = (ls_btn_t){ SORT[i], NULL, SORT_KEY[i], ln_sort() == i, false, false };
    ls_btn_bar_grid_slot(sf, r, k, LN_SORTS, -1, LS_BTN_SLOT_QUICK, 1, hue);
}

/* -------------------------------------------------------------- OPTIONS -- */

static int all_get(const ls_opt_t *o) { (void)o; return ln_all(); }
static void all_set(const ls_opt_t *o, int v) { (void)o; ln_set_all(v != 0); rebuild(true); }
static const char *host_text(const ls_opt_t *o) { (void)o; return ln_host(); }
static void host_set(const ls_opt_t *o, const char *t) { (void)o; if (!ln_set_host(t)) say("That is no address on a home network"); }
static void host_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%s", ln_host()[0] ? ln_host() : "NONE"); }
static const char *key_text(const ls_opt_t *o) { (void)o; return ""; }
static void key_set(const ls_opt_t *o, const char *t) { (void)o; if (!ln_set_key(t)) say("A key is the 32 digits the 1W shows"); }
static void key_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%s", ln_key_set()); }
static void again(const ls_opt_t *o) { (void)o; ln_reread(); say("Reading all of it again"); }
static const char *const SHOWN[] = { "FOUND", "ALL" };
static const ls_opt_t OPT[] = {
    { .label = "1W IP", .kind = LS_OPT_TEXT, .text = host_text, .set_text = host_set, .show = host_show, .max = 15 },
    { .label = "1W KEY", .kind = LS_OPT_TEXT, .text = key_text, .set_text = key_set, .show = key_show, .max = LN_KEY_MAX },
    { .label = "SHOW", .kind = LS_OPT_TOGGLE, .names = SHOWN, .get = all_get, .set = all_set },
    { .label = "READ ALL AGAIN", .kind = LS_OPT_ACTION, .act = again, .leaves = true },
};
static const ls_opt_ctx_t OPTIONS = { .name = "LEARN", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT) };

/* ------------------------------------------------------------- the frame -- */

/* The link and how fresh the table is; what is wrong comes first. */
static uint8_t status(char *out, size_t n, bool narrow)
{
    ln_state_view_t v;
    ln_view(&v);
    const char *by = v.via == LN_VIA_BT ? &"1W on Bluetooth"[narrow ? 6 : 0] : v.via == LN_VIA_WIFI ? &"1W on Wi-Fi"[narrow ? 6 : 0] : "";
    if (v.trouble) { snprintf(out, n, "%s", v.trouble); return SQ_BRIGHT(TUI_RED); }
    if (v.busy) { snprintf(out, n, "%s, reading", by); return SQ_BRIGHT(TUI_YELLOW); }
    if (!v.card && s_n) { snprintf(out, n, "%s%sno SD card", by, by[0] ? ", " : ""); return SQ_BRIGHT(TUI_YELLOW); }
    char t[16];
    ln_span((uint32_t)((esp_timer_get_time() - v.synced_us) / 1000), t, sizeof(t));
    if (!v.synced_us) snprintf(out, n, "%s", by);
    else if (esp_timer_get_time() - v.synced_us < 60000000) snprintf(out, n, "%s, up to date", by);
    else snprintf(out, n, "%s, read %s ago", by, t);
    return SQ_BRIGHT(TUI_GREEN);
}
static void title_line(tui_surface *sf, tui_rect r)
{
    char t[64];
    ln_store_t *s = ln_store();
    int fresh = 0;
    for (int i = 0; i < s_n; i++) fresh += s->row[s_ord[i]].state == LN_NEW;
    if (fresh) snprintf(t, sizeof(t), "%d signals, %d new", s_n, fresh);
    else snprintf(t, sizeof(t), "%d signal%s", s_n, s_n == 1 ? "" : "s");
    const int w = (int)strlen(t);
    tui_put_str(sf, r, r.x + r.w - w, r.y, t, SQ_BRIGHT(fresh ? TUI_YELLOW : TUI_WHITE));
    const uint8_t at = status(t, sizeof(t), r.w < 50);
    if (s_say[0] && esp_timer_get_time() - s_say_us < 8000000) tui_put_str(sf, tui_rect_make(r.x, r.y, r.w - w - 1, 1), r.x, r.y, s_say, SQ_BRIGHT(TUI_YELLOW));
    else if (s_n) tui_put_str(sf, tui_rect_make(r.x, r.y, r.w - w - 1, 1), r.x, r.y, t, at);     /* an empty list says it itself */
}
static void news(tui_surface *sf, tui_rect a, int y)
{
    char t[64];
    const bool fresh = s_say[0] && esp_timer_get_time() - s_say_us < 8000000;
    const uint8_t at = status(t, sizeof(t), false);
    ls_safe_line(sf, a, y, fresh ? s_say : t, fresh ? SQ_BRIGHT(TUI_YELLOW) : at);
}

static const uint8_t LIST_KEYS[] = { A_SYNC, A_UNHEARD, A_BAND, A_OPT }, SIGNAL_KEYS[] = { A_TUNE, A_OPEN, A_SAVE, A_IGN, A_LOOK, A_LIST },
    WIDE_KEYS[] = { A_TUNE, A_OPEN, A_SAVE, A_IGN, A_LOOK, A_SORT, A_UNHEARD, A_BAND, A_SYNC, A_OPT },
    SQ_LIST_KEYS[] = { A_SORT, A_UNHEARD, A_BAND, A_SYNC, A_OPT }, SQ_SIGNAL_KEYS[] = { A_TUNE, A_OPEN, A_SAVE, A_IGN, A_LOOK };

static void draw_square(tui_surface *sf, tui_rect a, const ln_row_t *r)
{
    const int keys = a.y + a.h - 4;
    const tui_rect in = tui_rect_make(a.x + 1, a.y, a.w - 2, keys - a.y);
    if (!s_open || !r) {
        title_line(sf, tui_rect_make(in.x, a.y, in.w, 1));
        const int h = in.h - 1 >= 16 ? 5 : 0;
        tui_rect l = tui_rect_make(in.x, a.y + 1, in.w, in.h - 1 - h);
        if (s_n) ls_open_key(sf, &l, "OPEN", HUE);
        list(sf, l);
        if (h) air(sf, tui_rect_make(in.x, keys - h + 1, in.w, h - 1));
        bar(sf, tui_rect_make(a.x + 1, keys, a.w - 2, 4), 1, SQ_LIST_KEYS, 5);
        return;
    }
    char t[24];
    int y = a.y;
    ln_mhz(r->hz, t, sizeof(t));
    const int w = ls_calls_big_text(sf, in, in.x, y, t, SQ_BRIGHT(hue_of(r)));
    snprintf(t, sizeof(t), "%.*s", in.w - w - 3, ln_title(r));
    tui_put_str(sf, in, in.x + in.w - (int)strlen(t), y, t, SQ_BRIGHT(TUI_WHITE));
    tui_put_str(sf, in, in.x + in.w - (int)strlen(ln_state_name(r->state)), y + 1, ln_state_name(r->state), SQ_BRIGHT(hue_of(r)));
    if (ago(r, t, sizeof(t))) tui_put_str(sf, in, in.x + in.w - (int)strlen(t), y + 2, t, SQ_INK(TUI_WHITE));
    if (!r->name[0]) tui_put_str(sf, in, in.x, y + 3, ln_band_use(r->hz), LS_ATTR_DIM);
    y += 4;
    meter(sf, in, y, r);
    y += 2;
    const int fr = fact_rows(r, 2), left = keys - 1 - y - fr - 2;
    fact_grid(sf, tui_rect_make(in.x, y, in.w, fr), r, 2);
    y += fr;
    sq_rule(sf, in, y++, "HOURS", NULL, TUI_GREEN);
    hours(sf, tui_rect_make(in.x, y, in.w, left / 2 + left % 2), r);
    y += left / 2 + left % 2;
    sq_rule(sf, in, y++, "BURSTS", NULL, TUI_MAGENTA);
    rhythm(sf, tui_rect_make(in.x, y, in.w, left / 2), r);
    news(sf, a, keys - 1);
    bar(sf, tui_rect_make(a.x + 1, keys, a.w - 2, 4), 1, SQ_SIGNAL_KEYS, 5);
}

static void draw(tui_surface *sf, tui_rect a)
{
    s_list = s_air = tui_rect_make(0, -1, 0, 0);
    if (a.w < 40 || a.h < 18) { ls_panel_notice(sf, a, NULL, "Enlarge the pane", NULL); return; }
    char t[96];
    const uint32_t want = ln_wanted();
    if (want) { s_id = want; s_open = s_mine = true; s_band = -1; s_built = false; if (ln_store() && ln_find(ln_store(), want) && ln_find(ln_store(), want)->flags & LN_F_UNHEARD) s_unheard = true; if (ln_store() && ln_find(ln_store(), want) && !ln_tellable(ln_find(ln_store(), want))) ln_set_all(true); }
    if (ln_said(t, sizeof(t))) say(t);
    rebuild(false);
    const ln_row_t *r = picked();
    if (ls_tui_is_square()) { draw_square(sf, a, r); return; }
    if (a.w >= 100 && a.w > a.h * 2) {
        const int body = a.h - 5, lw = a.w * 11 / 20;
        const tui_rect l = tui_rect_make(a.x, a.y, lw, body);
        title_line(sf, tui_rect_make(l.x + 1, l.y, l.w - 2, 1));
        air(sf, box(sf, tui_rect_make(l.x, l.y + 1, l.w, 7), "BANDS", TUI_GREEN));
        ls_panel_box(sf, tui_rect_make(l.x, l.y + 8, l.w, l.h - 8), "SIGNALS", HUE);
        list(sf, tui_rect_make(l.x + 1, l.y + 9, l.w - 2, l.h - 10));
        const tui_rect rr = tui_rect_make(a.x + lw + 1, a.y, a.w - lw - 1, body);
        if (r) signal_page(sf, rr, r);
        else { ls_panel_box(sf, rr, "SIGNAL", TUI_BLUE); put_mid(sf, rr, rr.x + rr.w / 2, rr.y + rr.h / 2, "none picked", LS_ATTR_DIM); }
        bar(sf, tui_rect_make(a.x, a.y + a.h - 4, a.w, 4), 1, WIDE_KEYS, 10);
        return;
    }
    if (s_open && r) {
        signal_page(sf, tui_rect_make(a.x, a.y, a.w, a.h - 9), r);
        news(sf, a, a.y + a.h - 9);
        bar(sf, tui_rect_make(a.x, a.y + a.h - 8, a.w, 8), 2, SIGNAL_KEYS, 6);
        return;
    }
    const int h = a.h >= 60 ? 12 : a.h >= 40 ? 8 : 0;
    title_line(sf, tui_rect_make(a.x + 1, a.y, a.w - 2, 1));
    if (h) air(sf, box(sf, tui_rect_make(a.x, a.y + 1, a.w, h), "BANDS", TUI_GREEN));
    tui_rect l = tui_rect_make(a.x, a.y + 1 + h, a.w, a.h - 9 - h);
    if (s_n) ls_open_key(sf, &l, "OPEN", HUE);
    ls_panel_box(sf, l, "SIGNALS", HUE);
    list(sf, tui_rect_make(l.x + 1, l.y + 1, l.w - 2, l.h - 2));
    sorts(sf, tui_rect_make(a.x, a.y + a.h - 8, a.w, 4));
    bar(sf, tui_rect_make(a.x, a.y + a.h - 4, a.w, 4), 1, LIST_KEYS, 4);
}

/* ---------------------------------------------------------------- input -- */

static bool key(ls_tk_t k, char c)
{
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (k == LS_TK_UP || k == LS_TK_DOWN) { pick(s_sel + (k == LS_TK_UP ? -1 : 1)); return true; }
    if (k == LS_TK_F5 || k == LS_TK_F6) { pick(s_sel + (k == LS_TK_F5 ? -s_rows : s_rows)); return true; }
    if (k == LS_TK_TAB || k == LS_TK_LEFT || k == LS_TK_RIGHT) { ls_btn_navigate(k, &s_slot, &s_focus, false); return true; }
    if (k == LS_TK_ENTER) {
        if (s_focus >= 0 && s_focus < s_nkeys && ls_btn_enabled(LS_BTN_SLOT_SCREEN, s_focus)) act(s_keys[s_focus]);
        else if (s_open) act(A_TUNE);
        else if (picked()) { pick(s_sel); s_open = true; }
        return true;
    }
    if (k == LS_TK_ESC && s_open) { s_open = false; s_focus = -1; return true; }
    if (k != LS_TK_CHAR || !c) return false;
    const char *p = strchr(SORT_KEY, c);
    if (p) { sort_by((int)(p - SORT_KEY)); return true; }
    static const char KEYS[] = "ybortpsilxh";
    if (c == 'n') c = 'y';
    p = strchr(KEYS, c);
    if (!p) return false;
    act((int)(p - KEYS));
    return true;
}

static bool touch(int x, int y)
{
    if (ls_open_key_hit(x, y)) { s_focus = -1; return key(LS_TK_ENTER, 0); }
    int i = ls_btn_hit_slot(x, y, LS_BTN_SLOT_SCREEN);
    if (i >= 0) { if (i < s_nkeys && ls_btn_enabled(LS_BTN_SLOT_SCREEN, i)) act(s_keys[i]); return true; }
    i = ls_btn_hit_slot(x, y, LS_BTN_SLOT_QUICK);
    if (i >= 0 && s_air.y >= 0) { sort_by(i); return true; }
    if (tui_rect_contains(s_list, x, y) && s_n) {
        if (ls_slide_pick_tap_is_lift(&s_drag)) return true;
        const int k = s_first + (y - s_list.y) / 2;
        if (k < s_n) { pick(k); s_open = true; s_focus = -1; }
        return true;
    }
    if (tui_rect_contains(s_air, x, y)) {
        if (s_band < 0) { band_done(1 + (x - s_air.x) * BANDS / s_air.w); return true; }
        int best = -1, off = 6;                 /* the nearest one, within three cells */
        for (int k = 0; k < s_n; k++) {
            const int d = dot_at(ln_store()->row[s_ord[k]].hz, BAND[s_band].lo * 1000000u, BAND[s_band].hi * 1000000u, s_air.w * 2);
            if (d >= 0 && abs(d - (x - s_air.x) * 2) < off) { off = abs(d - (x - s_air.x) * 2); best = k; }
        }
        if (best >= 0) pick(best);
        return true;
    }
    return true;
}

/* Sideways on a signal is the next one in the list. */
static bool swipe(int dx, int dy, int x, int y)
{
    (void)dy; (void)x; (void)y;
    if (!dx || !s_open) return false;
    pick(s_sel + (dx < 0 ? 1 : -1));
    return true;
}

static void enter(void) { s_unheard = false; s_focus = -1; s_slot = 0; s_built = false; s_free = false; ln_page(true); }
static void leave(void) { ln_page(false); }

const ls_tui_screen_t ls_scr_learn = {
    .name = "SIGNALS", .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch, .swipe = swipe,
};
