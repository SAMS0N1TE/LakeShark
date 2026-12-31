/* IRIDIUM: the satellites going over right now, from their own calls.

   Every Iridium satellite calls on 1626.2708 MHz. The app hears the calls,
   sorts them by satellite, and from the way their pitch falls reads when each
   one is nearest, how near and how high it stands. SKY shows every satellite as
   the hill it climbs over your horizon, CURVE the measured pitch under it,
   PASSES the ones before. Which way to look a single antenna cannot tell. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_fft.h"
#include "lap_listen.h"
#include "lap_plot.h"
#include "lap_rules.h"
#include "irid.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define A(c) LAP_ATTR(c, LAP_BLACK)
#define HI(c) A((c) | LAP_BRIGHT)
enum { SKY, CURVE, PASSES, PAGES };
enum { OPT_OVER = 1, OPT_AUTO, OPT_GAIN, OPT_BUZZ, OPT_FORGET };
#define SETTINGS 0x31524931u
#define MI 0.621371f

static irid_t R;
static lap_listen_t L;
static lap_plot_t P;
static irid_pass_t past[IRID_PASSES];           /* newest first; when 0 unless the clock was set */
static int npast;
static struct { uint32_t magic; int16_t over, gain; uint8_t buzz, metric_spare; char radio[16]; } set;
static struct {
    int page, sel, kh;
    bool small, wide, metric, ready;            /* ready: the engine knows this radio's rate */
    uint32_t t0_ms, rate;
    uint64_t first, center;
    double base;
    int note_job;
    char note[3000], path[64], said[48];
    uint32_t said_ms;
    lap_btn_t keys[4];
    lap_chip_t left[4], right[1];
    char chip[2][24];
    char key_text[2][16];
} s;

static float now_s(void) { return (float)(lap_millis() - s.t0_ms) / 1000.0f; }
static uint8_t hue(int sat)
{
    static const uint8_t H[] = { LAP_WHITE, LAP_CYAN | LAP_BRIGHT, LAP_YELLOW | LAP_BRIGHT, LAP_MAGENTA | LAP_BRIGHT, LAP_GREEN | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT };
    return H[sat > 0 ? 1 + (sat - 1) % 5 : 0];
}
static void say(const char *t) { snprintf(s.said, sizeof(s.said), "%s", t); s.said_ms = lap_millis(); }
/* " 612 mi", whichever the board shows. */
static const char *dist(char *b, size_t cap, float km) { snprintf(b, cap, s.metric ? "%.0f km" : "%.0f mi", s.metric ? km : km * MI); return b; }
static float unit(float km) { return s.metric ? km : km * MI; }
static void clock_text(char *b, size_t cap, float secs)
{
    const int v = (int)fabsf(secs);
    if (v < 3600) snprintf(b, cap, "%d:%02d", v / 60, v % 60);
    else snprintf(b, cap, "%dh%02d", v / 3600, v / 60 % 60);
}
static int word(int x, int y, int end, const char *t, uint8_t attr)
{
    char b[96];
    if (x >= end) return x;
    snprintf(b, sizeof(b), "%.*s", end - x, t);
    lap_put_str(x, y, b, attr);
    return x + (int)strlen(b);
}

/* ---- hearing ------------------------------------------------------------ */

static void keep(void) { lap_save_write("passes", past, (size_t)npast * sizeof(past[0]), 1); }
static void settings(void)
{
    set.magic = SETTINGS;
    memcpy(set.radio, L.want, sizeof(set.radio));
    lap_settings_set("iridium", &set, sizeof(set));
}
static void event(int e, float now)
{
    if (e == IRID_NEAREST) {
        if (set.buzz) lap_haptic(LAP_HAPTIC_CONFIRM);
        lap_rule_says("nearest", "An Iridium satellite is nearest");
        return;
    }
    if (R.over_now.bursts < 8) return;
    lap_time_t t;
    memset(&t, 0, sizeof(t));
    lap_time(&t);
    if (npast == IRID_PASSES) npast--;
    memmove(past + 1, past, (size_t)npast * sizeof(past[0]));
    past[0] = R.over_now;
    const uint32_t unix_s = (uint32_t)t.unix;
    past[0].when = t.synced && now > R.over_now.t0 ? unix_s - (uint32_t)(now - R.over_now.t0) : 0;
    npast++;
    lap_rule_says("pass", "An Iridium pass is over");
    keep();
}
static void hear(void)
{
    static int16_t iq[2 * 2048];
    if (lap_listen_step(&L)) {
        /* An SDR has a mark of its own in the middle: the channel goes beside it. */
        const bool lr = L.radios[L.radio].kind == LAP_RADIO_KIND_LR2021;
        const uint64_t want = lr ? IRID_RING_HZ : IRID_RING_HZ + 62000u;
        if (L.hz != want) lap_listen_tune(&L, want);
        for (int k = 0, n; k < 40 && (n = lap_listen_read(&L, iq, 2048)) > 0; k++) {
            if (!s.ready || L.meta.rate_hz != s.rate || L.meta.center_hz != s.center) {
                s.rate = L.meta.rate_hz; s.center = L.meta.center_hz; s.first = L.meta.first_sample;
                s.base = (double)now_s();
                s.ready = irid_start(&R, s.rate, (uint32_t)s.center, (float)set.over);
                if (!s.ready) { snprintf(L.why, sizeof(L.why), "%s is not on the channel yet", lap_listen_name(&L)); continue; }
            }
            const uint32_t ms = (uint32_t)((L.meta.first_sample - s.first) * 1000u / s.rate);
            irid_feed(&R, iq, n, s.base + (double)ms / 1000.0, (L.meta.flags & LAP_IQ_GAP) != 0);
        }
    } else s.ready = false;
    const float now = now_s();
    for (int e; (e = irid_tick(&R, now)) != IRID_NONE;) event(e, now);
}

/* ---- pictures ----------------------------------------------------------- */

/* The window both pictures share, seconds from now. */
static float back(void) { return s.wide ? 660 : 480; }
static float ahead(void) { return s.wide ? 780 : 540; }
static void minutes(int x, int y, int w)
{
    const float a = -back(), b = ahead();
    lap_hline(x, y, w, '-', LAP_UI_FAINT);
    const float step = lap_plot_step((b - a) / 60, w / 9);
    for (float m = ceilf(a / 60 / step) * step; m * 60 < b; m += step) {
        const int c = x + (int)((m * 60 - a) / (b - a) * (float)(w - 1) + 0.5f);
        char t[12];
        if (m == 0) snprintf(t, sizeof(t), "NOW"); else snprintf(t, sizeof(t), "%+.0fm", m);
        const int n = (int)strlen(t), at = c - n / 2;
        if (at >= x && at + n <= x + w) lap_put_str(at, y, t, m == 0 ? LAP_UI_TEXT : LAP_UI_DIM);
    }
}
static void foretold(int bottom, float now)
{
    if (R.next_err <= 0) return;
    for (int i = 0; i < IRID_SATS; i++)                         /* it is already heard */
        if (R.sat[i].id && R.sat[i].fitted && fabsf(R.sat[i].fit.t0 - R.next_t) < 100) return;
    const float at = R.next_t - now;
    if (at > ahead() || at < -20) return;
    lap_plot_line(&P, at - R.next_err, (float)bottom, at - R.next_err, P.y1, 6, LAP_UI_FAINT);
    lap_plot_line(&P, at + R.next_err, (float)bottom, at + R.next_err, P.y1, 6, LAP_UI_FAINT);
    lap_plot_line(&P, at, (float)bottom, at, P.y1, 3, A(LAP_WHITE));
}
/* Whole where it was heard, from..to; the rest, what is still to come above
   all, is reckoned and stays a row of far dots. */
static void hill(const lap_pass_t *p, float now, uint8_t ink, float from, float to)
{
    const float half = lap_pass_half(p), step = half / 40;
    float lt = 0, le = 0;
    int k = 0;
    for (float t = -half; t <= half + 1; t += step, k++) {
        float deg;
        lap_pass_at(p, p->t0 + t, NULL, &deg, NULL);
        const float at = p->t0 + t - now;
        if (t > -half && at + now > from && lt + now < to) lap_plot_line(&P, lt, le, at, deg, 1, ink);
        else if (k % 3 == 0) lap_plot_dot(&P, at, deg, ink);
        lt = at; le = deg;
    }
}
static void sky(int x, int y, int w, int h, float now)
{
    static char title[40];
    int up = 0;
    for (int i = 0; i < IRID_SATS; i++) if (R.sat[i].id > 0) up++;
    snprintf(title, sizeof(title), " SKY: %d HEARD NOW ", up);
    lap_ui_bezel(x, y, w, h, title);
    const int px = x + 4, pw = w - 5, ph = h - 3;
    if (ph < 3 || !lap_plot_begin(&P, px, y + 1, pw, ph, -back(), ahead(), 0, 90)) return;
    lap_plot_grid(&P, 0, 30, A(LAP_BLUE));
    lap_plot_line(&P, 0, 0, 0, 90, 4, LAP_UI_FAINT);
    foretold(0, now);
    for (int i = 0; i < npast; i++)                             /* the ones that went, still in the window */
        if (past[i].sure && past[i].t0 > now - back() - 460 && past[i].t0 < now) {
            const lap_pass_t p = lap_pass_make(IRID_RING_HZ, LAP_PASS_IRIDIUM_KM, past[i].t0, past[i].km);
            hill(&p, now, LAP_UI_FAINT, 0, 0);
        }
    for (int i = 0; i < IRID_SATS; i++) if (R.sat[i].id && R.sat[i].fitted) hill(&R.sat[i].fit, now, A(hue(R.sat[i].id) & 7), R.sat[i].first, R.sat[i].last);
    for (int k = 0; k < IRID_LOG; k++) {                        /* every call, where its satellite stood */
        const irid_burst_t *b = irid_ago(&R, k);
        if (!b || b->t < now - back()) break;
        float deg = 1.5f;
        const irid_sat_t *v = NULL;
        for (int i = 0; i < IRID_SATS; i++) if (R.sat[i].id && R.sat[i].id == b->sat) v = &R.sat[i];
        if (v && v->fitted) lap_pass_at(&v->fit, b->t, NULL, &deg, NULL);
        lap_plot_dot(&P, b->t - now, deg, A(hue(b->sat)));
    }
    lap_plot_flush(&P);
    for (int i = 0; i < IRID_SATS; i++) {                       /* how high each hill goes, on its top */
        const irid_sat_t *v = &R.sat[i];
        if (v->id <= 0 || !v->fitted || fabsf(v->fit.t0 - now) < (s.wide ? 40 : 70)) continue;
        char t[12];
        int dx, dy;
        snprintf(t, sizeof(t), "%.0f deg", v->fit.top_deg);
        lap_plot_xy(&P, v->fit.t0 - now, v->fit.top_deg, &dx, &dy);
        const int cx = px + dx / 2 - (int)strlen(t) / 2, cy = y + dy / 4;
        if (cx > px && cx + (int)strlen(t) < px + pw && cy > y) lap_put_str(cx, cy, t, A(hue(v->id)));
    }
    lap_put_str(x + 1, y + 1, "90", LAP_UI_DIM);
    if (ph > 7) { lap_put_str(x + 1, y + 1 + (ph - 1) / 3, "60", LAP_UI_DIM); lap_put_str(x + 1, y + 1 + (ph - 1) * 2 / 3, "30", LAP_UI_DIM); }
    minutes(px, y + h - 2, pw);
    lap_put_cell(x + 2, y + h - 2, '0', LAP_UI_DIM);
    for (int i = 0; i < IRID_SATS; i++) {                       /* and each one where it is */
        const irid_sat_t *v = &R.sat[i];
        if (!v->id || !v->fitted) continue;
        float deg;
        int dx, dy;
        lap_pass_at(&v->fit, now, NULL, &deg, NULL);
        if (deg < 0) continue;
        lap_plot_xy(&P, 0, deg, &dx, &dy);
        int cx = px + dx / 2, side = 0;
        const int cy = y + 1 + dy / 4;
        bool near = false;                                      /* another within a row: the number has to do */
        for (int k = 0; k < IRID_SATS; k++) {
            const irid_sat_t *q = &R.sat[k];
            float qd;
            int qx, qy;
            if (k == i || q->id <= 0 || !q->fitted) continue;
            lap_pass_at(&q->fit, now, NULL, &qd, NULL);
            if (qd < 0) continue;
            lap_plot_xy(&P, 0, qd, &qx, &qy);
            qy = y + 1 + qy / 4;
            if (qy - cy <= 1 && cy - qy <= 1) near = true;
            if (qy == cy && k < i) side++;
        }
        cx += 2 * side;
        if (near) { lap_put_cell(cx, cy, '0' + v->id % 10, LAP_ATTR(LAP_BLACK, hue(v->id))); continue; }
        lap_put_str(cx - 3, cy, "##(", A(hue(v->id) & 7));
        lap_put_cell(cx, cy, '0' + v->id % 10, LAP_ATTR(LAP_BLACK, hue(v->id)));
        lap_put_str(cx + 1, cy, ")##", A(hue(v->id) & 7));
    }
    if (R.next_err > 0 && R.next_t > now && R.next_t - now < ahead() - 60) lap_plot_word(&P, R.next_t - now, 84, "NEXT?", LAP_UI_DIM);
}
static void curve(int x, int y, int w, int h, float now)
{
    lap_ui_bezel(x, y, w, h, " PITCH OF CALLS, kHz ");
    const int px = x + 4, pw = w - 5, ph = h - 3;
    const float mid = R.offset_known ? R.offset / 1000 : 0;
    if (ph < 3 || !lap_plot_begin(&P, px, y + 1, pw, ph, -back(), ahead(), mid - 42, mid + 42)) return;
    lap_plot_grid(&P, 0, 20, A(LAP_BLUE));
    lap_plot_line(&P, 0, mid - 42, 0, mid + 42, 4, LAP_UI_FAINT);
    foretold((int)mid - 42, now);
    for (int i = 0; i < IRID_SATS; i++) {
        const irid_sat_t *v = &R.sat[i];
        if (!v->id || !v->fitted) continue;
        const float half = lap_pass_half(&v->fit);
        float lt = 0, lf = 0;
        int k = 0;
        for (float t = -half; t <= half + 1; t += half / 40, k++) {
            float f;
            lap_pass_at(&v->fit, v->fit.t0 + t, NULL, NULL, &f);
            f = (f + v->fit.offset_hz) / 1000;
            const float at = v->fit.t0 + t - now;
            if (t > -half && at + now > v->first && lt + now < v->last) lap_plot_line(&P, lt, lf, at, f, 1, A(hue(v->id) & 7));
            else if (k % 3 == 0) lap_plot_dot(&P, at, f, A(hue(v->id) & 7));
            lt = at; lf = f;
        }
    }
    for (int k = 0; k < IRID_LOG; k++) {
        const irid_burst_t *b = irid_ago(&R, k);
        if (!b || b->t < now - back()) break;
        lap_plot_dot(&P, b->t - now, b->hz / 1000, A(hue(b->sat)));
    }
    lap_plot_flush(&P);
    char t[12];
    for (int k = 40; k >= -40; k -= ph > 9 ? 20 : 40) {
        int dx, dy;
        lap_plot_xy(&P, 0, (float)k, &dx, &dy);
        if (dy < 0 || dy >= ph * 4) continue;
        snprintf(t, sizeof(t), "%+3d", k);
        lap_put_str(x + 1, y + 1 + dy / 4, k ? t : "  0", LAP_UI_DIM);
    }
    minutes(px, y + h - 2, pw);
}

/* What the radio hears this second around the channel, and the last call on it. */
static void air(int x, int y, int w, int h, float now)
{
    static char title[48];
    snprintf(title, sizeof(title), " CALLS A MINUTE: %d ", irid_rate(&R, now, 60));
    lap_ui_bezel(x, y, w, h, title);
    const int ph = h - 3;
    if (ph < 2) return;
    if (!s.ready || R.blocks < 200) {
        word(x + 2, y + 1 + ph / 2, x + w - 1, L.run_ms ? "measuring the noise" : L.why[0] ? "" : "opening the radio", LAP_UI_DIM);
        return;
    }
    lap_plot_begin(&P, x + 1, y + 1, w - 2, ph, -IRID_REACH_HZ / 1000, IRID_REACH_HZ / 1000, -3, 36);
    lap_plot_line(&P, -100, (float)set.over, 100, (float)set.over, 4, A(LAP_YELLOW));
    static float v[246];
    const int n = (w - 2) * 2 < 246 ? (w - 2) * 2 : 246;
    for (int i = 0; i < n; i++) {
        const int a = R.lo + i * (R.hi - R.lo) / n, b = R.lo + (i + 1) * (R.hi - R.lo) / n;
        float m = 0;
        for (int k = a; k <= b && k <= R.hi; k++) m = fmaxf(m, R.seen[k] / (R.floor[k] + 1e-20f));
        v[i] = lap_fft_db(m);
        if (v[i] < -3) v[i] = -3;
    }
    lap_plot_trace(&P, v, n, HI(LAP_CYAN));
    lap_plot_flush(&P);
    lap_hline(x + 1, y + h - 2, w - 2, '-', LAP_UI_FAINT);
    lap_put_str(x + 1, y + h - 2, "-50k", LAP_UI_DIM);
    lap_put_str(x + w - 5, y + h - 2, "+50k", LAP_UI_DIM);
    lap_put_str(x + (w - 9) / 2, y + h - 2, "1626.2708", HI(LAP_YELLOW));
    const irid_burst_t *b = irid_ago(&R, 0);
    if (b && now - b->t < 3) {
        char t[32];
        int dx, dy;
        lap_plot_xy(&P, b->hz / 1000, fminf(b->snr, 34), &dx, &dy);
        const int c = x + 1 + dx / 2, r = y + 1 + dy / 4;
        lap_put_cell(c, r, 'v', A(hue(b->sat)));
        snprintf(t, sizeof(t), "%+.1fk +%.0f dB", b->hz / 1000, b->snr);
        const int tl = (int)strlen(t);
        lap_put_str(c + 2 + tl < x + w ? c + 2 : c - 1 - tl, r, t, A(hue(b->sat)));
    }
}

/* ---- in figures --------------------------------------------------------- */

static int big_time(int x, int y, float secs, uint8_t ink)
{
    char t[12];
    clock_text(t, sizeof(t), secs);
    for (const char *c = t; *c; c++) {
        if (*c == ':') { lap_put_cell(x, y + 1, '#', ink); lap_put_cell(x, y + 3, '#', ink); x += 2; continue; }
        if (lap_big_char(x, y, *c, ink)) x += 4;
    }
    return x;
}
/* The satellite to look at now, or how it stands while there is none. Eight rows, four in the short form. */
static void readout(int x, int y, int w, float now)
{
    const irid_sat_t *v = irid_best(&R, now);
    char t[80], a[16];
    const int end = x + w;
    if (!v || !v->fitted) {
        const float on = L.run_ms ? (float)(lap_millis() - L.run_ms) / 1000 : 0;
        clock_text(a, sizeof(a), on);
        if (!L.run_ms) { word(x, y, end, lap_listen_word(&L), lap_listen_ink(&L)); word(x, y + 1, end, L.why, HI(LAP_YELLOW)); }
        else if (v) {
            snprintf(t, sizeof(t), "SATELLITE %d COMES UP", v->id);
            word(x, y, end, t, A(hue(v->id)));
            snprintf(t, sizeof(t), "%d calls in %.0f s: not enough yet to say when", v->bursts, v->last - v->first);
            word(x, y + 1, end, t, LAP_UI_TEXT);
        } else {
            word(x, y, end, on < 600 ? "LISTENING FOR THE FIRST ONE" : "NOTHING FOR TEN MINUTES", on < 600 ? HI(LAP_CYAN) : HI(LAP_YELLOW));
            snprintf(t, sizeof(t), on < 600 ? "%s on the channel, noise %.0f dBFS" : "%s: no open sky, or no antenna for 1.6 GHz", a, irid_floor_db(&R));
            word(x, y + 1, end, t, LAP_UI_TEXT);
        }
        if (v) lap_ui_meter(x, y + 2, w < 44 ? w : 44, irid_ready(v), hue(v->id));
        else if (L.run_ms) {
            snprintf(t, sizeof(t), "%u calls so far, %u other carriers", (unsigned)R.bursts, (unsigned)R.steady);
            word(x, y + 2, end, t, LAP_UI_DIM);
        }
        if (R.next_err > 0 && R.next_t > now) {
            clock_text(a, sizeof(a), R.next_t - now);
            snprintf(t, sizeof(t), "NEXT nearest in %s +-%.0f s", a, R.next_err);
            word(x, y + 3, end, t, HI(LAP_GREEN));
        }
        return;
    }
    const lap_pass_t *p = &v->fit;
    const float to = p->t0 - now;
    float km, deg;
    lap_pass_at(p, now, &km, &deg, NULL);
    const uint8_t ink = A(hue(v->id));
    int rx = x;
    if (!s.small) {
        snprintf(t, sizeof(t), to >= 0 ? "SATELLITE %d IS NEAREST IN" : "SINCE SATELLITE %d WAS NEAREST", v->id);
        rx = word(x, y, end, t, ink);
        snprintf(t, sizeof(t), "+-%.0f s", p->t0_err);
        word(rx + 2, y, end, t, LAP_UI_DIM);
        rx = big_time(x, y + 2, to, ink) + 2;
    } else {
        clock_text(a, sizeof(a), to);
        if (to >= 0) snprintf(t, sizeof(t), "SAT %d NEAREST IN %s +-%.0f s", v->id, a, p->t0_err);
        else snprintf(t, sizeof(t), "SAT %d WAS NEAREST %s AGO", v->id, a);
        word(x, y++, end, t, ink);
    }
    const int top = s.small ? y : y + 2;
    static const char *const NAME[4] = { "NEAREST", "HIGHEST", "NOW", "NEXT" }, *const SHORT[4] = { "NEAR", "HIGH", "NOW", "NEXT" };
    for (int i = 0; i < (s.small ? 3 : 4); i++) {
        if (i == 0) snprintf(t, sizeof(t), "%s +-%.0f", dist(a, sizeof(a), p->near_km), unit(p->near_err));
        if (i == 1) snprintf(t, sizeof(t), "%.0f deg +-%.0f", p->top_deg, p->top_err);
        if (i == 2) {
            if (deg > 0) snprintf(t, sizeof(t), "%s, %.0f deg", dist(a, sizeof(a), km), deg);
            else snprintf(t, sizeof(t), "below the horizon");
        }
        if (i == 3) {
            const float due = R.next_err > 0 && R.next_t > now ? R.next_t - now : 0;
            clock_text(a, sizeof(a), due);
            if (due > 0) snprintf(t, sizeof(t), "in %s +-%.0f s", a, R.next_err); else snprintf(t, sizeof(t), "--");
        }
        const int r = top + i;
        int at = rx + 8;
        if (at + (int)strlen(t) > end) at = rx + 5;             /* a narrow column: shorter names */
        if (at + (int)strlen(t) > end) continue;
        lap_put_str(rx, r, at == rx + 8 ? NAME[i] : SHORT[i], LAP_UI_DIM);
        word(at, r, end, t, i == 2 ? HI(LAP_GREEN) : i == 3 ? LAP_UI_DIM : LAP_UI_TEXT);
    }
}

/* ---- the ones before ---------------------------------------------------- */

static void when_text(char *b, size_t cap, const irid_pass_t *v, const lap_time_t *t)
{
    uint32_t back_s;
    if (!t->synced || !irid_since(v, (uint32_t)t->unix, &back_s)) {
        if (v->t0 > 0 && v->t0 <= now_s()) { char a[12]; clock_text(a, sizeof(a), now_s() - v->t0); snprintf(b, cap, "%s ago", a); }
        else snprintf(b, cap, "earlier");
        return;
    }
    /* The board's own clock says what local time is; go back from there. */
    int m = t->hour * 60 + t->minute - (int)(back_s / 60 % 1440), d = (int)(back_s / 86400);
    if (m < 0) { m += 1440; d++; }
    if (d) snprintf(b, cap, "%02d:%02d -%dd", m / 60, m % 60, d); else snprintf(b, cap, "%02d:%02d", m / 60, m % 60);
}
static void list(int x, int y, int w, int h, bool whole)
{
    static char title[32];
    snprintf(title, sizeof(title), " PASSES HEARD: %d ", npast);
    lap_ui_bezel(x, y, w, h, title);
    lap_time_t t;
    memset(&t, 0, sizeof(t));
    lap_time(&t);
    char b[96], a[16], c[16];
    if (!npast) { word(x + 2, y + 1, x + w - 1, "the first one is written here when it has set", LAP_UI_DIM); return; }
    snprintf(b, sizeof(b), "%-10s %-9s %-13s %s", "NEAREST", "HIGH", "AWAY", w >= 52 ? "CALLS  BEST" : "CALLS");
    word(x + 2, y + 1, x + w - 1, b, HI(LAP_YELLOW));
    if (whole && s.sel > npast - 1) s.sel = npast - 1;
    const int rows = h - 3, from = whole && s.sel >= rows ? s.sel - rows + 1 : 0;
    for (int i = 0; i < rows && from + i < npast; i++) {
        const irid_pass_t *v = &past[from + i];
        when_text(a, sizeof(a), v, &t);
        const int r = y + 2 + i;
        if (v->sure) {
            snprintf(c, sizeof(c), "%.0f +-%.0f", unit(v->km), unit(v->km_err));
            snprintf(b, sizeof(b), "%-10s %2d +-%-4d %-13s", a, v->top, v->top_err, c);
        } else snprintf(b, sizeof(b), "%-10s %-23s", a, "not enough heard");
        int at = word(x + 2, r, x + w - 1, b, whole && from + i == s.sel ? HI(LAP_YELLOW) : v->sure ? LAP_UI_TEXT : LAP_UI_DIM);
        snprintf(b, sizeof(b), w >= 52 ? " %5d  +%d dB" : " %5d", v->bursts, v->best);
        at = word(at, r, x + w - 1, b, LAP_UI_DIM);
        if (v->sure && x + w - at > 12) lap_ui_meter(at + 1, r, x + w - at - 3 < 32 ? x + w - at - 3 : 32, (float)v->top / 90, LAP_CYAN | LAP_BRIGHT);
    }
}
/* When the high ones come: every kept pass by the hour of the last day. */
static void day(int x, int y, int w, int h)
{
    lap_ui_bezel(x, y, w, h, " HEIGHT BY HOUR ");
    lap_time_t t;
    memset(&t, 0, sizeof(t));
    lap_time(&t);
    if (!t.synced) { word(x + 2, y + 1, x + w - 1, "the clock is not set: GPS or Wi-Fi sets it", HI(LAP_YELLOW)); return; }
    const int px = x + 4, pw = w - 5, ph = h - 3;
    if (!lap_plot_begin(&P, px, y + 1, pw, ph, -24, 0, 0, 90)) return;
    lap_plot_grid(&P, 0, 30, A(LAP_BLUE));
    const uint32_t unix_s = (uint32_t)t.unix;
    for (int i = 0; i < npast; i++) {
        uint32_t back_s;
        if (!past[i].sure || !irid_since(&past[i], unix_s, &back_s) || back_s > 86400) continue;
        const float at = -(float)back_s / 3600;
        const uint8_t ink = past[i].top >= 60 ? HI(LAP_YELLOW) : past[i].top >= 30 ? HI(LAP_GREEN) : A(LAP_CYAN);
        lap_plot_column(&P, at, 0, past[i].top, ink);
        lap_plot_mark(&P, at, past[i].top, ink);
    }
    lap_plot_flush(&P);
    lap_put_str(x + 1, y + 1, "90", LAP_UI_DIM);
    lap_hline(px, y + h - 2, pw, '-', LAP_UI_FAINT);
    for (int k = -24; k <= 0; k += 6) {
        char b[8];
        snprintf(b, sizeof(b), "%02d:00", ((t.hour + k) % 24 + 24) % 24);
        const int c = px + (k + 24) * (pw - 5) / 24;
        lap_put_str(c, y + h - 2, b, LAP_UI_DIM);
    }
}

/* ---- what is kept ------------------------------------------------------- */

static void note(void)
{
    lap_time_t t;
    memset(&t, 0, sizeof(t));
    lap_time(&t);
    const float now = now_s();
    int n = snprintf(s.note, sizeof(s.note), "# IRIDIUM %04d-%02d-%02d %02d:%02d\n%04d-%02d-%02dT%02d:%02d:%02d\n\n%u calls on 1626.2708 MHz, radio %s\n",
                     t.year, t.month, t.day, t.hour, t.minute, t.year, t.month, t.day, t.hour, t.minute, t.second, (unsigned)R.bursts, lap_listen_name(&L));
    for (int i = 0; i < IRID_SATS; i++) {
        const irid_sat_t *v = &R.sat[i];
        if (!v->id || !v->fitted) continue;
        n += snprintf(s.note + n, sizeof(s.note) - (size_t)n, "satellite %d: nearest in %.0f s +-%.0f, %.0f km +-%.0f, highest %.0f deg +-%.0f, %d calls\n",
                      v->id, v->fit.t0 - now, v->fit.t0_err, v->fit.near_km, v->fit.near_err, v->fit.top_deg, v->fit.top_err, v->bursts);
    }
    n += snprintf(s.note + n, sizeof(s.note) - (size_t)n, "\n| nearest | highest deg | km | calls |\n|---|---|---|---|\n");
    for (int i = 0; i < npast && n < (int)sizeof(s.note) - 90; i++) {
        char a[16];
        when_text(a, sizeof(a), &past[i], &t);
        n += past[i].sure ? snprintf(s.note + n, sizeof(s.note) - (size_t)n, "| %s | %d +-%d | %d +-%d | %d |\n", a, past[i].top, past[i].top_err, past[i].km, past[i].km_err, past[i].bursts)
                          : snprintf(s.note + n, sizeof(s.note) - (size_t)n, "| %s | - | - | %d |\n", a, past[i].bursts);
    }
    snprintf(s.path, sizeof(s.path), "/sdcard/notes/iridium-%04d%02d%02d-%02d%02d%02d.md", t.year, t.month, t.day, t.hour, t.minute, t.second);
    lap_sd_mkdir("/sdcard/notes");
    s.note_job = lap_sd_write(s.path, 0, s.note, (uint32_t)n);
    say(s.note_job >= 0 ? "saving to NOTES" : "NOTES is busy, try again");
}

/* ---- options ------------------------------------------------------------ */

static double opt_get(int id)
{
    return id == OPT_OVER ? set.over : id == OPT_AUTO ? L.gain == LAP_GAIN_AUTO : id == OPT_GAIN ? (L.gain == LAP_GAIN_AUTO ? 0 : L.gain / 10.0) : id == OPT_BUZZ ? set.buzz : 0;
}
static void opt_set(int id, double v)
{
    if (id == OPT_OVER) { set.over = (int16_t)v; R.over = powf(10, (float)set.over / 10); }
    if (id == OPT_AUTO) L.gain = v > 0.5 ? LAP_GAIN_AUTO : 300;
    if (id == OPT_GAIN) L.gain = (int)(v * 10);
    if ((id == OPT_AUTO || id == OPT_GAIN) && L.h > 0) lap_rx_gain(L.h, L.gain);
    if (id == OPT_BUZZ) set.buzz = v > 0.5;
    if (id == OPT_FORGET) { npast = 0; keep(); say("passes forgotten"); }
    set.gain = (int16_t)L.gain;
    settings();
}
static void options(void)
{
    static lap_opt_t row[5];
    static lap_opt_list_t all;
    const lap_radio_info_t *r = L.radio >= 0 ? &L.radios[L.radio] : NULL;
    int n = 0;
    row[n++] = (lap_opt_t){ .label = "A CALL STANDS OUT BY", .kind = LAP_OPT_LEVEL, .id = OPT_OVER, .lo = 10, .hi = 24, .step = 1, .unit = "dB" };
    if (r && r->features & LAP_RXF_GAIN) {
        row[n++] = (lap_opt_t){ .label = "AUTO GAIN", .kind = LAP_OPT_TOGGLE, .id = OPT_AUTO };
        row[n++] = (lap_opt_t){ .label = "GAIN", .kind = LAP_OPT_LEVEL, .id = OPT_GAIN, .lo = r->gain_min / 10.0, .hi = r->gain_max / 10.0, .step = 2, .unit = "dB" };
    }
    row[n++] = (lap_opt_t){ .label = "BUZZ WHEN NEAREST", .kind = LAP_OPT_TOGGLE, .id = OPT_BUZZ };
    row[n++] = (lap_opt_t){ .label = "FORGET THE PASSES", .kind = LAP_OPT_ACTION, .id = OPT_FORGET, .step = LAP_OPT_ERASES };
    all = (lap_opt_list_t){ "IRIDIUM", row, n, opt_get, opt_set };
    lap_options_open(&all);
}

/* ---- the page ----------------------------------------------------------- */

static void draw(void)
{
    hear();
    if (s.note_job > 0) {
        const int r = lap_sd_poll(s.note_job);
        if (r != LAP_SD_PENDING) { say(r >= 0 ? "saved to NOTES" : "not saved: no SD card"); s.note_job = 0; }
    }
    if (strcmp(set.radio, L.want)) settings();
    const int W = lap_cols(), H = lap_rows();
    const float now = now_s();
    lap_clear(LAP_UI_DIM);
    s.wide = W >= 90;
    s.small = !s.wide && H < 40;
    lap_caps_t c;
    s.metric = lap_caps(&c, sizeof(c)) == 0 && (c.display_flags & LAP_DISPLAY_METRIC);

    snprintf(s.key_text[0], sizeof(s.key_text[0]), "%s", lap_listen_name(&L));
    static const char *const PAGE[PAGES] = { "SKY", "CURVE", "PASSES" };
    s.keys[0] = (lap_btn_t){ "VIEW", PAGE[s.page], 'v', false, false, false };
    s.keys[1] = (lap_btn_t){ "RADIO", s.key_text[0], 'r', false, false, !L.run_ms && L.why[0] };
    s.keys[2] = (lap_btn_t){ "NOTE", "SAVE", 'n', s.note_job > 0, false, false };
    s.keys[3] = (lap_btn_t)LAP_BTN_OPTIONS;
    s.kh = lap_ui_keys_rows(4);
    const int bottom = H - s.kh;
    lap_ui_keys(0, bottom, W, s.kh, s.keys, 4, -1);

    s.left[0] = (lap_chip_t){ lap_listen_word(&L), L.run_ms != 0, LAP_UI_LIVE };
    snprintf(s.chip[0], sizeof(s.chip[0]), "%u CALLS", (unsigned)R.bursts);
    s.left[1] = (lap_chip_t){ s.chip[0], R.bursts > 0, LAP_CYAN };
    snprintf(s.chip[1], sizeof(s.chip[1]), "OFF %+.1fk", R.offset / 1000);
    s.left[2] = (lap_chip_t){ s.chip[1], R.offset_known, LAP_MAGENTA };
    s.right[0] = (lap_chip_t){ "1626.27", true, LAP_YELLOW };
    lap_ui_rail(0, 0, W, s.left, W < 50 || !R.offset_known ? 2 : 3, s.right, 1);

    const int y = 1, h = bottom - y;
    if (s.page == PASSES) {
        const int dh = s.small ? 8 : s.wide ? h : 16;
        if (s.wide) { list(0, y, W * 3 / 5, h, true); day(W * 3 / 5 + 1, y, W - W * 3 / 5 - 1, dh); }
        else { day(0, y, W, dh); list(0, y + dh, W, h - dh, true); }
    } else if (s.wide) {
        const int lw = W * 5 / 8, rx = lw + 1, rw = W - rx;
        const int sh = h * 11 / 20;
        sky(0, y, lw, sh, now);
        curve(0, y + sh, lw, h - sh, now);
        readout(rx + 1, y, rw - 1, now);
        const int ah = h - 7 > 16 ? 9 : h - 7;
        air(rx, y + 7, rw, npast ? ah : h - 7, now);
        if (npast && h - 7 - ah >= 4) list(rx, y + 7 + ah, rw, h - 7 - ah, false);
    } else if (s.small) {
        const int ph = h - 5 - 5;
        if (s.page == CURVE) curve(0, y, W, ph, now); else sky(0, y, W, ph, now);
        readout(1, y + ph, W - 2, now);
        air(0, bottom - 5 - 1, W, 6, now);
    } else {
        /* No rows for passes until there is one: the sky has them. */
        const int ah = h * 15 / 100, lh = npast ? (npast + 3 < h * 18 / 100 ? npast + 3 : h * 18 / 100) : 0, ch = h * 24 / 100, sh = h - 8 - ch - ah - lh;
        sky(0, y, W, sh, now);
        readout(2, y + sh + 1, W - 4, now);
        curve(0, y + sh + 8, W, ch, now);
        air(0, y + sh + 8 + ch, W, ah, now);
        if (lh) list(0, y + sh + 8 + ch + ah, W, lh, false);
    }
    if (s.said[0] && lap_millis() - s.said_ms < 4000) {
        const int n = (int)strlen(s.said) + 2;
        lap_fill(W - n, bottom - 1, n, 1, ' ', LAP_ATTR(LAP_BLACK, LAP_YELLOW));
        lap_put_str(W - n + 1, bottom - 1, s.said, LAP_ATTR(LAP_BLACK, LAP_YELLOW));
    }
}
static bool key(lap_key_t k, char ch)
{
    if (s.page == PASSES && (k == LAP_KEY_UP || k == LAP_KEY_DOWN)) {
        s.sel += k == LAP_KEY_UP ? -1 : 1;
        if (s.sel < 0) s.sel = 0;
        return true;
    }
    if (k != LAP_KEY_CHAR) return false;
    switch (ch | 0x20) {
    case 'v':
        s.page = (s.page + 1) % PAGES;
        if (s.page == CURVE && !s.small) s.page = PASSES;       /* both are on one page there */
        return true;
    case 'r': lap_listen_pick(&L, "RADIO FOR IRIDIUM"); return true;
    case 'n': note(); return true;
    case 'o': options(); return true;
    default: return false;
    }
}
static bool touch(int col, int row)
{
    const int i = lap_ui_key_hit(col, row);
    if (i >= 0) return key(LAP_KEY_CHAR, s.keys[i].key);
    return false;
}
static void enter(void)
{
    memset(&s, 0, sizeof(s));
    irid_clear(&R);
    s.t0_ms = lap_millis() - 1000;
    lap_listen_init(&L, IRID_RING_HZ, 250000);
    if (lap_settings_get("iridium", &set, sizeof(set)) != (int)sizeof(set) || set.magic != SETTINGS) {
        memset(&set, 0, sizeof(set));
        set.over = 14; set.gain = LAP_GAIN_AUTO; set.buzz = 1;
    }
    set.radio[sizeof(set.radio) - 1] = 0;
    memcpy(L.want, set.radio, sizeof(L.want));
    L.gain = set.gain;
    uint32_t schema = 0;
    const int got = lap_save_read("passes", past, sizeof(past), &schema);
    npast = got > 0 && schema == 1 ? got / (int)sizeof(past[0]) : 0;
    for (int i = 0; i < npast; i++) past[i].t0 = -1e6f;         /* another run's clock */
    lap_rule_offer("nearest", "An Iridium satellite is nearest", LAP_RULE_SAYS);
    lap_rule_offer("pass", "An Iridium pass is over", LAP_RULE_SAYS);
}
static void leave(void) { lap_listen_off(&L); }

LAP_APP(.id = "iridium", .name = "IRIDIUM", .sub = "satellites going over", .version = "2.0.1",
        .author = "LakeShark", .icon = LAP_ICON_WAVE, .color = LAP_CYAN, .flags = LAP_CAP_RADIO_RX,
        .icon_art = { "  ##(o)## ", "  .  '  . ", " .   |  . ", ".    |   .", "_____Y____", " IRIDIUM  " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
