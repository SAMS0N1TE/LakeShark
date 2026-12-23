/* RS41 SONDES and RADIOSONDE: the balloons heard, on one page for both kinds.
 *
 * The picked one large: how high, which way, how far from here. Under it the
 * sky from above with every balloon's track, its climb against time with the
 * way down worked out, and where to go and look for it. With nothing heard
 * yet: the band, the channels balloons use, and when the next ones go up. */
#include "exp_page.h"
#include "exp_views.h"
#include "rs41_store.h"
#include "sonde_math.h"
#include "../ls_geo.h"
#include "../ls_motion.h"
#include "core/ls_time.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_gps.h"
#include <math.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define localtime_r(t, m) (localtime_s((m), (t)) ? NULL : (m))
#endif

static EXT_RAM_BSS_ATTR rs41_sonde_t S;            /* the picked one, whole */
static EXT_RAM_BSS_ATTR rs41_sonde_t H[RS41_SONDES]; /* the others: heads only, and tracks for the sky */
static sonde_math_t W;
static uint8_t s_slot[RS41_SONDES];
static int s_n;
static bool s_have;                                /* S and W hold something */
static xk_list_t s_list;
static tui_rect s_ch[8];
static bool s_dfm;                                 /* which of the two pages is up */

static const float CHAN[] = {400.5f, 401, 402, 403, 403.5f, 404, 405};
#define N_CHAN ((int)(sizeof(CHAN) / sizeof(CHAN[0])))

static uint8_t hue_of(int i)
{
    static const uint8_t H6[] = {TUI_YELLOW, TUI_GREEN, TUI_MAGENTA, TUI_CYAN, TUI_RED, TUI_BLUE};
    return H6[i % 6];
}

static float ground_m(void)
{
    static EXT_RAM_BSS_ATTR ls_gps_state_t g;
    ls_gps_get(&g);
    return g.fix && isfinite(g.alt_m) && g.alt_m > 0 ? g.alt_m : 0;
}

/* Every sonde on the board, by serial. */
XP_PART look(void)
{
    const int64_t now = esp_timer_get_time();
    s_n = 0;
    for (int i = 0; i < RS41_SONDES; i++) {
        if (!rs41_store_copy(i, &H[i], now)) continue;
        int at = s_n++;
        while (at && H[s_slot[at - 1]].report.serial[0] && strcmp(H[s_slot[at - 1]].report.serial, H[i].report.serial) > 0) {
            s_slot[at] = s_slot[at - 1];
            at--;
        }
        s_slot[at] = (uint8_t)i;
    }
    if (s_list.sel >= s_n) s_list.sel = s_n ? s_n - 1 : 0;
    s_have = s_n > 0;
    if (!s_have) return;
    S = H[s_slot[s_list.sel]];
    sonde_work(&S, ground_m(), &W);
}

static const char *phase_name(sonde_phase_t p)
{
    static const char *const N[] = {"NO FIX YET", "CLIMBING", "LEVEL", "FALLING", "DOWN"};
    return N[p];
}
static uint8_t phase_hue(sonde_phase_t p)
{
    static const uint8_t U[] = {TUI_WHITE, TUI_GREEN, TUI_CYAN, TUI_RED, TUI_YELLOW};
    return U[p];
}

/* ---------------------------------------------------------- the picked one */

XP_PART runs_on(tui_surface *sf, tui_rect in, int x, int y)
{
    int k = in.x;
    if (S.report.hz) k = xk_kv(sf, in, x, y, "ON", TUI_WHITE, "%.3f", S.report.hz / 1e6) + 2;
    if (S.report.battery > 0) xk_kv(sf, in, k, y, "BATTERY", TUI_WHITE, "%.1f V", (double)S.report.battery);
    if (y + 1 >= in.y + in.h || !S.fix_us) return;
    k = xk_kv(sf, in, in.x, y + 1, "GPS", TUI_WHITE, "%u satellites", S.report.sats) + 2;
    xk_kv(sf, in, k, y + 1, "FRAME", TUI_WHITE, "%u", S.report.frame);
}

XP_PART headline(tui_surface *sf, tui_rect r)
{
    const int64_t now = esp_timer_get_time();
    char t[48], age[12];
    snprintf(t, sizeof(t), "%s  %s", s_dfm || S.report.kind == RS41_KIND_DFM ? "DFM" : "RS41", S.report.serial);
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, t, phase_name(W.phase), phase_hue(W.phase));
    if (in.h < 5) return;
    if (S.fix_us) {
        snprintf(t, sizeof(t), "%ld", xk_alt(S.report.alt));
        xk_big(sf, in, in.x, in.y, t, xk_alt_u(), TUI_CYAN);
    } else xk_put(sf, in, in.x, in.y + 1, LS_PLATE_LABEL, "Heard, waiting for its GPS");
    const int x = in.x + 26;
    if (S.fix_us && x + 20 <= in.x + in.w) {
        const float c = S.report.climb;
        if (xk_us()) { char a[16]; xk_num(a, sizeof(a), labs(lround(c * 60 / 0.3048))); snprintf(t, sizeof(t), "%s ft/min", a); }
        else snprintf(t, sizeof(t), "%.1f m/s", (double)fabsf(c));
        xk_kv(sf, in, x, in.y, c < 0 ? "FALLS" : "CLIMBS", phase_hue(W.phase), "%s", t);
        if (W.moving) xk_kv(sf, in, x, in.y + 1, "MOVES", TUI_WHITE, "%.0f %s %s", xk_speed(W.mps), xk_speed_u(), ls_geo_compass(W.course));
        double lat, lon, brg, m;
        if (xp_here(&lat, &lon)) {
            ls_geo_bearing_range(lat, lon, S.report.lat, S.report.lon, &brg, &m);
            xk_dist(t, sizeof(t), m);
            xk_kv(sf, in, x, in.y + 2, "FROM HERE", TUI_YELLOW, "%s %s", t, ls_geo_compass(brg));
        } else xk_put(sf, in, x, in.y + 2, LS_ATTR_DIM, "No GPS or HOME here");
    }
    int y = in.y + 4;
    xk_age(age, sizeof(age), now - S.heard_us);
    if (S.fix_us && x + 20 > in.x + in.w) {
        /* A narrow page: where it goes, rather than what it runs on. */
        const float c = S.report.climb;
        double lat, lon, brg, m;
        if (xk_us()) { char a[16]; xk_num(a, sizeof(a), labs(lround(c * 60 / 0.3048))); snprintf(t, sizeof(t), "%s ft/min", a); }
        else snprintf(t, sizeof(t), "%.1f m/s", (double)fabsf(c));
        const int k = xk_kv(sf, in, in.x, y, c < 0 ? "FALLS" : "CLIMBS", phase_hue(W.phase), "%s", t) + 2;
        if (W.moving) xk_kv(sf, in, k, y, "MOVES", TUI_WHITE, "%.0f %s %s", xk_speed(W.mps), xk_speed_u(), ls_geo_compass(W.course));
        if (in.h < 6) return;
        int q = in.x;
        if (xp_here(&lat, &lon)) {
            ls_geo_bearing_range(lat, lon, S.report.lat, S.report.lon, &brg, &m);
            xk_dist(t, sizeof(t), m);
            q = xk_kv(sf, in, q, y + 1, "FROM HERE", TUI_YELLOW, "%s %s", t, ls_geo_compass(brg)) + 2;
        }
        xk_kv(sf, in, q, y + 1, "HEARD", TUI_GREEN, "%s ago", age);
        return;
    }
    int k = xk_kv(sf, in, in.x, y, "HEARD", TUI_GREEN, "%s ago", age) + 2;
    if (S.report.hz) k = xk_kv(sf, in, k, y, "ON", TUI_WHITE, "%.3f", S.report.hz / 1e6) + 2;
    if (S.report.battery > 0) k = xk_kv(sf, in, k, y, "BATTERY", TUI_WHITE, "%.1f V", (double)S.report.battery) + 2;
    if (S.report.have_temp) xk_kv(sf, in, k, y, "AIR", TUI_WHITE, "%.0f %c", (double)(xk_us() ? xk_f(S.report.temp_c) : S.report.temp_c), xk_us() ? 'F' : 'C');
    if (in.h > 5 && S.fix_us) {
        k = xk_kv(sf, in, in.x, y + 1, "GPS", TUI_WHITE, "%u satellites", S.report.sats) + 2;
        xk_kv(sf, in, k, y + 1, "FRAME", TUI_WHITE, "%u", S.report.frame);
    }
}

/* ----------------------------------------------------------------- the sky */

XP_PART sky(tui_surface *sf, tui_rect r)
{
    double lat0, lon0;
    const bool here = xp_here(&lat0, &lon0);
    if (!here && S.count) { lat0 = S.track[0].lat; lon0 = S.track[0].lon; }
    const tui_rect in = xk_plate(sf, r, TUI_BLUE, "THE SKY FROM ABOVE", here ? "YOU ARE AT +" : "FIRST FIX AT +", here ? TUI_WHITE : TUI_YELLOW);
    if (in.h < 6) return;
    if (!S.count) { xk_put_c(sf, in, in.y + in.h / 2, LS_ATTR_DIM, "No position from it yet"); return; }
    double far = 0, b, m;
    for (int i = 0; i < s_n; i++) {
        const rs41_sonde_t *s = &H[s_slot[i]];
        for (unsigned k = 0; k < s->count; k++) {
            ls_geo_bearing_range(lat0, lon0, s->track[k].lat, s->track[k].lon, &b, &m);
            /* One on the far side of the country does not shrink the rest. */
            if (m > far && (s == &H[s_slot[s_list.sel]] || m < 300000)) far = m;
        }
    }
    if (W.lands) { ls_geo_bearing_range(lat0, lon0, W.land_lat, W.land_lon, &b, &m); if (m > far) far = m; }
    xk_scope_t sc;
    xk_scope_begin(&sc, in, xk_scope_range(far * 1.05 + 1), TUI_GREEN);
    if (W.lands) {
        double b1, m1;
        ls_geo_bearing_range(lat0, lon0, S.report.lat, S.report.lon, &b1, &m1);
        int x0, y0, x1, y1;
        xk_scope_dot(&sc, b1, m1, &x0, &y0);
        xk_scope_dot(&sc, b, m, &x1, &y1);
        xk_ink_line(x0, y0, x1, y1, XB(TUI_RED), 3);
    }
    for (int j = 0; j < s_n; j++) {
        /* The picked one last, over the others. */
        const int i = j < s_n - 1 ? (j < s_list.sel ? j : j + 1) : s_list.sel;
        const rs41_sonde_t *s = &H[s_slot[i]];
        double pb = 0, pm = 0;
        for (unsigned k = 0; k < s->count; k++) {
            ls_geo_bearing_range(lat0, lon0, s->track[k].lat, s->track[k].lon, &b, &m);
            if (k && m < sc.range_m * 1.01 && pm < sc.range_m * 1.01) xk_scope_line(&sc, pb, pm, b, m, i == s_list.sel ? XB(hue_of(i)) : XA(hue_of(i)));
            pb = b; pm = m;
        }
    }
    xk_scope_end(sf, &sc, TUI_GREEN);
    for (int j = 0; j < s_n; j++) {
        const int i = j < s_n - 1 ? (j < s_list.sel ? j : j + 1) : s_list.sel;
        const rs41_sonde_t *s = &H[s_slot[i]];
        if (!s->fix_us) continue;
        ls_geo_bearing_range(lat0, lon0, s->report.lat, s->report.lon, &b, &m);
        if (m <= sc.range_m) xk_scope_mark(sf, &sc, b, m, 'O', i == s_list.sel ? s->report.serial : s->report.serial + (strlen(s->report.serial) > 3 ? strlen(s->report.serial) - 3 : 0), XB(hue_of(i)));
    }
    if (W.lands) {
        ls_geo_bearing_range(lat0, lon0, W.land_lat, W.land_lon, &b, &m);
        xk_scope_mark(sf, &sc, b, m, 'X', "LANDS", XB(TUI_RED));
    }
}

/* ----------------------------------------------------- height against time */

XP_PART profile(tui_surface *sf, tui_rect r)
{
    char t[32];
    long top = 0;
    for (unsigned i = 0; i < S.count; i++) if (xk_alt(S.track[i].alt) > top) top = xk_alt(S.track[i].alt);
    if (S.fix_us && xk_alt(S.report.alt) > top) top = xk_alt(S.report.alt);      /* newer than the last point kept */
    xk_num(t, sizeof(t), top);
    char chip[40];
    snprintf(chip, sizeof(chip), W.burst ? "BURST AT %s %s" : "TOP %s %s", t, xk_alt_u());
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "HEIGHT", S.count ? chip : NULL, W.burst ? TUI_RED : TUI_GREEN);
    if (in.h < 3 || in.w < 24) return;
    const bool told = in.h > 3;          /* the times under it, which WHERE IT COMES DOWN has too */
    if (S.count < 2) { xk_put_c(sf, in, in.y + in.h / 2, LS_ATTR_DIM, "The line starts with its second position"); return; }
    const int64_t t0 = S.track[0].us, t1 = S.track[S.count - 1].us, span = t1 - t0 + (W.lands ? (int64_t)(W.land_s * 1e6f) : 0);
    long scale = 1000;
    while (scale < top) scale += scale < 10000 ? 1000 : scale < 50000 ? 10000 : 20000;
    const tui_rect g = tui_rect_make(in.x + 5, in.y, in.w - 5, in.h - told);
    for (int q = 0; q <= 2; q++) {
        const int y = g.y + (g.h - 1) * q / 2;
        const long ft = scale - scale * q / 2;
        for (int x = 0; x < g.w; x += 2) tui_put_char(sf, g, g.x + x, y, '-', LS_ATTR_FAINT);
        if (ft >= 1000) xk_put_r(sf, in, g.x - 1, y, LS_ATTR_DIM, "%ldk", ft / 1000);
        else xk_put_r(sf, in, g.x - 1, y, LS_ATTR_DIM, "%ld", ft);
    }
    if (span <= 0) return;
    xk_ink_begin(g);
    const int dw = g.w * 2 - 1, dh = g.h * 4 - 1;
#define PX(us) ((int)((double)((us) - t0) * dw / (double)span))
#define PY(m)  (dh - (int)((double)xk_alt(m) * dh / (double)scale))
    for (unsigned i = 1; i < S.count; i++) {
        const rs41_point_t *a = &S.track[i - 1], *b = &S.track[i];
        xk_ink_line(PX(a->us), PY(a->alt), PX(b->us), PY(b->alt), b->alt >= a->alt ? XB(TUI_GREEN) : XB(TUI_RED), 1);
    }
    if (W.lands) xk_ink_line(PX(t1), PY(S.report.alt), dw, PY(ground_m()), XA(TUI_RED), 3);
    xk_ink_end(sf);
    if (W.burst) tui_put_char(sf, g, g.x + PX(W.burst_us) / 2, g.y + PY(W.burst_m) / 4, '*', XB(TUI_WHITE));
    tui_put_char(sf, g, g.x + PX(t1) / 2, g.y + PY(S.report.alt) / 4, 'O', XB(TUI_YELLOW));
#undef PX
#undef PY
    if (!told) return;
    const int foot = in.y + in.h - 1;
    xk_clock(t, sizeof(t), t1 - t0);
    xk_put(sf, in, g.x, foot, LS_ATTR_DIM, "tracked %s", t);
    if (W.lands) { xk_clock(t, sizeof(t), (int64_t)(W.land_s * 1e6f)); xk_put_r(sf, in, in.x + in.w, foot, XB(TUI_RED), "down in %s", t); }
    else xk_put_r(sf, in, in.x + in.w, foot, LS_ATTR_DIM, "last fix");
}

/* ------------------------------------------------------------ go and get it */

XP_PART recover(tui_surface *sf, tui_rect r)
{
    char t[24];
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, W.lands ? "WHERE IT COMES DOWN" : "WHERE IT WAS LAST", NULL, 0);
    if (in.h < 2) return;
    if (!S.fix_us) { xk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "No position from it yet"); return; }
    const double lat = W.lands ? W.land_lat : S.report.lat, lon = W.lands ? W.land_lon : S.report.lon;
    int y = in.y;
    double la, lo, b, m;
    xk_put(sf, in, in.x, y, XB(TUI_YELLOW), "%.5f %c  %.5f %c", fabs(lat), lat < 0 ? 'S' : 'N', fabs(lon), lon < 0 ? 'W' : 'E');
    if (xp_here(&la, &lo)) {
        ls_geo_bearing_range(la, lo, lat, lon, &b, &m);
        xk_dist(t, sizeof(t), m);
        xk_put_r(sf, in, in.x + in.w, y, XB(TUI_WHITE), "%s %s, %03.0f deg", t, ls_geo_compass(b), b);
    }
    y++;
    if (W.lands) {
        ls_geo_bearing_range(S.report.lat, S.report.lon, lat, lon, &b, &m);
        xk_dist(t, sizeof(t), m);
        char eta[16];
        xk_clock(eta, sizeof(eta), (int64_t)(W.land_s * 1e6f) - (esp_timer_get_time() - S.fix_us));
        xk_put(sf, in, in.x, y, LS_ATTR_DIM, "In about %s, %s %s of where it is now", eta, t, ls_geo_compass(b));
        if (in.h > 2) xk_put(sf, in, in.x, y + 1, LS_ATTR_DIM, "Worked out from its fall and the winds");
    } else {
        xk_age(t, sizeof(t), esp_timer_get_time() - S.fix_us);
        char up[16];
        xk_num(up, sizeof(up), xk_alt(S.report.alt));
        xk_put(sf, in, in.x, y, LS_ATTR_DIM, "%s ago, %s %s up", t, up, xk_alt_u());
        if (in.h > 2 && W.phase == SONDE_CLIMBING) xk_put(sf, in, in.x, y + 1, LS_ATTR_DIM, "The landing is worked out once it falls");
    }
    if (in.w < 46) {                           /* what the narrow headline had no room for */
        if (in.h > 4) runs_on(sf, in, in.x, in.y + 4);
        if (in.h > 6 && S.report.have_temp) xk_kv(sf, in, in.x, in.y + 6, "AIR", TUI_WHITE, "%.0f %c", (double)(xk_us() ? xk_f(S.report.temp_c) : S.report.temp_c), xk_us() ? 'F' : 'C');
    }
}

XP_PART others(tui_surface *sf, tui_rect r)
{
    char t[24], age[12];
    snprintf(t, sizeof(t), "%d", s_n);
    const tui_rect in = xk_plate(sf, r, TUI_MAGENTA, "HEARD", t, TUI_MAGENTA);
    xk_list_fit(sf, &s_list, in, s_n, 1, TUI_MAGENTA);
    const int64_t now = esp_timer_get_time();
    for (int i = 0; i < s_n; i++) {
        tui_rect row;
        if (!xk_list_row(&s_list, i, &row)) continue;
        const rs41_sonde_t *s = &H[s_slot[i]];
        sonde_math_t w;
        sonde_work(s, 0, &w);
        xk_put(sf, row, row.x, row.y, XB(hue_of(i)), "O %-9s", s->report.serial);
        if (s->fix_us) {
            xk_num(t, sizeof(t), xk_alt(s->report.alt));
            xk_put_r(sf, row, row.x + 24, row.y, XB(TUI_WHITE), "%s %s", t, xk_alt_u());
        }
        xk_put(sf, row, row.x + 26, row.y, XB(phase_hue(w.phase)), "%s", phase_name(w.phase));
        xk_age(age, sizeof(age), now - s->heard_us);
        xk_put_r(sf, row, row.x + row.w, row.y, LS_ATTR_DIM, "%s ago", age);
        xk_list_mark(sf, &s_list, i, hue_of(i));
    }
}

/* ------------------------------------------------------ nothing heard yet */

/* The next time balloons go up: all over the world at about 23:15 and 11:15
   UTC, for the midnight and noon soundings. */
static bool next_launch(char *in_text, size_t n, char *at, size_t m)
{
    if (!ls_time_is_synced()) return false;
    const time_t now = time(NULL);
    const long day = (long)(now % 86400), a = 11 * 3600 + 900, b = 23 * 3600 + 900;
    const long wait = day < a ? a - day : day < b ? b - day : a + 86400 - day;
    const time_t when = now + wait;
    struct tm tm;
    localtime_r(&when, &tm);
    strftime(at, m, "%H:%M", &tm);
    snprintf(in_text, n, "%ld h %02ld min", wait / 3600, wait / 60 % 60);
    return true;
}

XP_PART idle(tui_surface *sf, tui_rect a, bool running)
{
    static const xk_sec_t SEC[] = {{8, 0, 0}, {13, 2, 0}, {7, 0, 1}, {8, 2, 1}};
    static EXT_RAM_BSS_ATTR float row[EXP_DFM_BINS];
    tui_rect r[4];
    xk_layout(a, SEC, 4, r);
    static EXT_RAM_BSS_ATTR exp_rs41_view_t v;
    static EXT_RAM_BSS_ATTR exp_dfm_view_t d;
    if (s_dfm) exp_dfm_view(&d); else exp_rs41_view(&v);
    const uint32_t hz = s_dfm ? d.hz : v.hz;
    const bool sweep = s_dfm && d.autoscan && (d.scanning || !running);
    char t[48], clk[16];

    tui_rect in = xk_plate(sf, r[0], TUI_CYAN, s_dfm ? "GRAW DFM BALLOONS" : "VAISALA RS41 BALLOONS", running ? "LISTENING" : "OFF", running ? TUI_GREEN : TUI_WHITE);
    if (in.h >= 5) {
        if (sweep) snprintf(t, sizeof(t), "400-406");
        else snprintf(t, sizeof(t), "%.3f", hz / 1e6);
        int x = xk_big(sf, in, in.x, in.y, t, "MHz", TUI_CYAN) + 3;
        if (x + 14 < in.x + in.w) {
            xp_listened(clk, sizeof(clk));
            if (running) xk_kv(sf, in, x, in.y, "FOR", TUI_GREEN, "%s", clk);
            if (s_dfm) xk_kv(sf, in, x, in.y + 1, sweep ? "SWEEPS" : "FRAMES", TUI_WHITE, "%u", (unsigned)(sweep ? d.rows : d.heard));
            else xk_kv(sf, in, x, in.y + 1, "FRAMES", TUI_WHITE, "%u", v.good);
        }
        if (s_dfm && running && !d.scanning) xk_level(sf, in, in.x, in.y + 4, in.w, d.have_carrier ? d.carrier_dbm : NAN, -120, -40, TUI_GREEN);
        else if (s_dfm && d.have_row) xk_put(sf, in, in.x, in.y + 4, LS_ATTR_DIM, "Quiet level %.0f dBm, loudest %.0f at %.3f", (double)d.floor_dbm, (double)d.best_dbm, d.best_hz / 1e6);
        else xk_put(sf, in, in.x, in.y + 4, LS_ATTR_DIM, "%s", running ? "No balloon on this channel yet" : "No balloon heard yet");
        if (in.h > 5) xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, "%s", s_dfm ? "A 224 ms burst, over and over" : "One frame a second from launch to landing");
    }

    in = xk_plate(sf, r[1], TUI_BLUE, "THE BAND, MHz", s_dfm && d.have_row ? "SWEPT" : NULL, TUI_GREEN);
    memset(s_ch, 0, sizeof(s_ch));
    if (in.h >= 7) {
        const int kh = in.h >= 14 ? 3 : 2, keys = N_CHAN + (s_dfm ? 1 : 0), per = in.w >= 40 ? 4 : 3, kr = (keys + per - 1) / per;
        const tui_rect g = tui_rect_make(in.x, in.y, in.w, in.h - kr * kh - 2);
        const int bins = s_dfm ? exp_dfm_row(row, EXP_DFM_BINS) : 0;
        if (bins && g.h > 1) xk_hills(sf, g, row, NULL, bins, d.floor_dbm - 4, d.floor_dbm + 46, 0);
        const int ax = g.y + g.h;
        tui_hline(sf, in, in.x, ax, in.w, '-', LS_ATTR_FAINT);
        for (int m = 400; m <= 406; m++) {
            const int x = in.x + (m - 400) * (in.w - 1) / 6;
            tui_put_char(sf, in, x, ax, '+', XA(TUI_WHITE));
            snprintf(t, sizeof(t), "%d", m);
            tui_put_str(sf, in, x + 3 > in.x + in.w ? in.x + in.w - 3 : x - (m > 400), ax + 1, t, LS_ATTR_DIM);
        }
        if (!sweep) {
            const int x = in.x + (int)((hz / 1e6 - 400) * (in.w - 1) / 6 + 0.5);
            for (int y = g.y + 1; y < ax; y++) tui_put_char(sf, in, x, y, '|', XA(TUI_CYAN));
            xk_put(sf, in, x + 10 < in.x + in.w ? x + 1 : x - 9, g.y, XB(TUI_CYAN), "%.3f", hz / 1e6);
            tui_put_char(sf, in, x, ax, '^', XB(TUI_CYAN));
        }
        for (int i = 0; i < N_CHAN && !bins; i++) {
            const int x = in.x + (int)((CHAN[i] - 400) * (in.w - 1) / 6 + 0.5f);
            tui_put_char(sf, in, x, ax - 1, ':', XA(TUI_YELLOW));
        }
        ls_btn_t b[8];
        char name[8][10];
        uint8_t hue[8];
        for (int i = 0; i < keys; i++) {
            if (i < N_CHAN) snprintf(name[i], sizeof(name[i]), "%.1f", (double)CHAN[i]);
            else snprintf(name[i], sizeof(name[i]), "SWEEP");
            const bool on = i < N_CHAN ? !sweep && hz == (uint32_t)(CHAN[i] * 1e6f + 0.5f) : sweep;
            b[i] = (ls_btn_t){name[i], NULL, 0, on, false};
            hue[i] = i < N_CHAN ? TUI_CYAN : TUI_GREEN;
        }
        ls_plate_grid(sf, in, tui_rect_make(in.x, in.y + in.h - kr * kh, in.w, kr * kh), b, keys, per, hue, s_ch, false);
    }

    in = xk_plate(sf, r[2], TUI_YELLOW, "NEXT LAUNCH", "TWICE A DAY", TUI_YELLOW);
    if (in.h >= 4) {
        char at[8];
        if (next_launch(t, sizeof(t), at, sizeof(at))) {
            const int x = xk_big(sf, in, in.x, in.y, at, NULL, TUI_YELLOW) + 3;
            xk_put(sf, in, x, in.y, LS_ATTR_DIM, "in about");
            xk_put(sf, in, x, in.y + 1, XB(TUI_WHITE), "%s", t);
        } else {
            xk_put(sf, in, in.x, in.y, XB(TUI_WHITE), "About 11:15 and 23:15 UTC");
            xk_put(sf, in, in.x, in.y + 1, LS_ATTR_DIM, "This board's clock is not set yet");
        }
        xk_put(sf, in, in.x, in.y + 4, LS_ATTR_DIM, "Up two hours, heard %s off", xk_us() ? "200 miles" : "300 km");
    }

    in = xk_plate(sf, r[3], TUI_GREEN, "A USUAL FLIGHT", NULL, 0);
    if (in.h >= 5) {
        const int y1 = in.y + in.h - 2;
        xk_ink_begin(tui_rect_make(in.x, in.y, in.w, in.h - 1));
        const int w = in.w * 2 - 1, h = (in.h - 1) * 4 - 1;
        xk_ink_line(0, h, w * 6 / 10, 1, XB(TUI_GREEN), 1);
        xk_ink_line(w * 6 / 10, 1, w * 7 / 10, h * 5 / 10, XB(TUI_RED), 1);
        xk_ink_line(w * 7 / 10, h * 5 / 10, w * 9 / 10, h, XB(TUI_RED), 1);
        xk_ink_end(sf);
        xk_put(sf, in, in.x + in.w * 6 / 10 + 2, in.y, XB(TUI_WHITE), "* bursts");
        xk_put(sf, in, in.x + in.w * 6 / 10 + 4, in.y + 1, LS_ATTR_DIM, "%s", xk_us() ? "near 100,000 ft" : "near 30,000 m");
        xk_put(sf, in, in.x, y1 + 1, LS_ATTR_DIM, "%s", xk_us() ? "1,000 ft/min up" : "5 m/s up");
        xk_put_r(sf, in, in.x + in.w, y1 + 1, LS_ATTR_DIM, "parachute down");
    }
}

/* ---------------------------------------------------------------- the page */

static void draw(tui_surface *sf, tui_rect a, bool running)
{
    look();
    memset(s_ch, 0, sizeof(s_ch));
    s_list.hit = tui_rect_make(0, 0, 0, 0);
    if (!s_have) { idle(sf, a, running); return; }
    const int rows = s_n < 5 ? s_n : 5;
    const int list = s_n > 1 ? rows + 2 : 0;
    /* A row under the title bar must not cost the picture of the flight. */
    const int height = !xk_wide(a) ? 9 : a.h - 8 - list - 5 == 5 ? 5 : 6;
    const xk_sec_t sec[] = {{8, 0, 0}, {14, 3, 1}, {(uint8_t)list, 0, 0}, {5, 0, 0}, {(uint8_t)height, 2, 0}};
    tui_rect r[5];
    xk_layout(a, sec, 5, r);
    /* On the page from top to bottom: big figures, sky, height, landing, list. */
    if (!xk_wide(a)) {
        const int order[] = {0, 1, 4, 3, 2};
        int y = a.y;
        for (int i = 0; i < 5; i++) if (r[order[i]].h) { r[order[i]].y = y; y += r[order[i]].h; }
    }
    if (r[0].h) headline(sf, r[0]);
    if (r[1].h) sky(sf, r[1]);
    if (r[2].h) others(sf, r[2]);
    if (r[3].h) recover(sf, r[3]);
    if (r[4].h) profile(sf, r[4]);
}

static int keys(ls_btn_t *out, uint8_t *hues, int max)
{
    if (max < 2) return 0;
    const bool can = s_have && S.fix_us;
    out[0] = (ls_btn_t){"MAP", "SHOW", 'm', false, !can};
    out[1] = (ls_btn_t){"COMPASS", "GO TO", 'g', false, !can};
    hues[0] = TUI_BLUE;
    hues[1] = TUI_YELLOW;
    return 2;
}
static void act(char k)
{
    if (!s_have || !S.fix_us) return;
    if (k == 'm') xp_map(S.report.lat, S.report.lon, S.report.serial);
    /* A falling one is met where it lands, not where it hangs. */
    if (k == 'g') {
        char name[24];
        snprintf(name, sizeof(name), W.lands ? "%s LANDING" : "%s", S.report.serial);
        xp_compass(W.lands ? W.land_lat : S.report.lat, W.lands ? W.land_lon : S.report.lon, name);
    }
}
static bool key(ls_tk_t k, char ch) { (void)ch; return s_have && xk_list_move(&s_list, k); }
static bool touch(int x, int y)
{
    for (int i = 0; i < 8; i++) {
        if (!s_ch[i].w || !tui_rect_contains(s_ch[i], x, y)) continue;
        const double mhz = i < N_CHAN ? CHAN[i] : 0;
        if (s_dfm) exp_dfm_tune(mhz); else exp_rs41_tune(mhz);
        return true;
    }
    return xk_list_touch(&s_list, x, y);
}
static uint32_t finds(char *name, size_t n)
{
    char serial[9];
    const uint32_t c = rs41_store_seen(serial);
    snprintf(name, n, "Balloon %s", serial);
    return c;
}
static int csv(FILE *f)
{
    int rows = 0;
    fprintf(f, "serial,kind,age_s,lat,lon,alt_m,mhz\n");
    look();
    const int64_t now = esp_timer_get_time();
    for (int i = 0; i < s_n; i++) {
        const rs41_sonde_t *s = &H[s_slot[i]];
        for (unsigned k = 0; k < s->count; k++, rows++)
            fprintf(f, "%s,%s,%ld,%.6f,%.6f,%.0f,%.3f\n", s->report.serial, s->report.kind == RS41_KIND_DFM ? "DFM" : "RS41",
                    (long)((now - s->track[k].us) / 1000000), s->track[k].lat, s->track[k].lon, (double)s->track[k].alt, s->report.hz / 1e6);
    }
    return rows;
}
static void enter_rs41(void) { s_dfm = false; s_list.sel = 0; }
static void enter_dfm(void) { s_dfm = true; s_list.sel = 0; }

const exp_page_t exp_page_rs41 = {
    .id = "rs41", .hue = TUI_CYAN, .enter = enter_rs41, .draw = draw, .keys = keys, .act = act, .key = key, .touch = touch,
    .finds = finds, .csv = csv,
};
const exp_page_t exp_page_dfm17 = {
    .id = "dfm17", .hue = TUI_CYAN, .enter = enter_dfm, .draw = draw, .keys = keys, .act = act, .key = key, .touch = touch,
    .finds = finds, .csv = csv,
};
