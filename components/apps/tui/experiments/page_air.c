/* UAT 978 and AVIATION PULSES: what flies around here. UAT aircraft say where
 * they are, so they get a scope, a side view and a list; the pulses only say
 * how busy the sky is, who answers and what kind of question it was. */
#include "exp_page.h"
#include "exp_views.h"
#include "aviation_decode.h"
#include "../ls_geo.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

/* ----------------------------------------------------------------- UAT -- */

static EXT_RAM_BSS_ATTR exp_uat_view_t U;
static EXT_RAM_BSS_ATTR exp_uat_plane_t P[EXP_UAT_MAX];
static int s_n;
static xk_list_t s_list;
static bool s_here;
static double s_la, s_lo;
static const uint8_t HUE[6] = {TUI_CYAN, TUI_YELLOW, TUI_MAGENTA, TUI_GREEN, TUI_RED, TUI_WHITE};
#define HUE_OF(i) HUE[P[i].address % 6]

static bool where(const exp_uat_plane_t *p, double *b, double *m)
{
    if (!s_here || !p->placed) return false;
    ls_geo_bearing_range(s_la, s_lo, p->lat, p->lon, b, m);
    return true;
}
static void call_of(const exp_uat_plane_t *p, char *out, size_t n)
{
    if (p->call[0]) snprintf(out, n, "%s", p->call);
    else snprintf(out, n, "%06lX", (unsigned long)p->address);
}
/* Nearest first; the picked aircraft stays picked as the others pass it. */
XP_PART look_uat(void)
{
    const uint32_t was = s_list.sel < s_n ? P[s_list.sel].address : 0;
    exp_uat_view(&U);
    s_n = exp_uat_planes(P, EXP_UAT_MAX);
    s_here = xp_here(&s_la, &s_lo);
    double d[EXP_UAT_MAX], b;
    for (int i = 0; i < s_n; i++) {
        static EXT_RAM_BSS_ATTR exp_uat_plane_t p;
        p = P[i];
        double m = 1e9;
        (void)where(&p, &b, &m);
        int at = i;
        for (; at > 0 && m < d[at - 1]; at--) { P[at] = P[at - 1]; d[at] = d[at - 1]; }
        P[at] = p;
        d[at] = m;
    }
    for (int i = 0; i < s_n; i++) if (P[i].address == was) s_list.sel = i;
    if (s_list.sel >= s_n) s_list.sel = s_n ? s_n - 1 : 0;
}

XP_PART uat_head(tui_surface *sf, tui_rect r, bool running)
{
    char t[24];
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, s_n ? "AIRCRAFT HEARD" : "UAT, 978 MHz", running ? "LISTENING" : U.started ? "STOPPED" : "OFF", running ? TUI_GREEN : TUI_WHITE);
    if (in.h < 4) return;
    int x;
    if (s_n) { snprintf(t, sizeof(t), "%d", s_n); x = xk_big(sf, in, in.x, in.y, t, NULL, TUI_CYAN) + 3; }
    else x = xk_big(sf, in, in.x, in.y, "978.000", "MHz", TUI_CYAN) + 3;
    if (running) { xp_listened(t, sizeof(t)); xk_kv(sf, in, x, in.y, "FOR", TUI_GREEN, "%s", t); }
    xk_num(t, sizeof(t), (long)(U.valid[0] + U.valid[1]));
    xk_kv(sf, in, x, in.y + 1, "FRAMES", TUI_WHITE, "%s", t);
    const uint32_t tried = U.valid[0] + U.valid[1] + U.bad;
    if (tried) x = xk_kv(sf, in, x, in.y + 2, "MENDED", TUI_YELLOW, "%lu", (unsigned long)U.corrected) + 2;
    if (tried) xk_kv(sf, in, x, in.y + 2, "SPOILT", U.bad * 4 > tried ? TUI_RED : TUI_WHITE, "%lu%%", (unsigned long)(U.bad * 100 / tried));
    if (in.h > 4) xk_level(sf, in, in.x, in.y + 4, in.w, s_n ? P[s_list.sel].rssi : U.have_peak ? U.peak : NAN, -110, -30, TUI_CYAN);
    if (in.h > 5) {
        if (U.both) xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, "%s", U.uplink ? "Now the ground stations' half second" : "Aircraft, with a look at the ground stations");
        else xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, "%s", running ? (s_n ? "Level of the picked aircraft" : "Nothing heard yet") : "Nothing is listening");
    }
}

XP_PART around(tui_surface *sf, tui_rect r)
{
    char name[16];
    double b, m, far = 0;
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "AROUND YOU", s_here ? "YOU ARE AT +" : NULL, TUI_WHITE);
    if (in.h < 6) return;
    if (!s_here) { xk_put_c(sf, in, in.y + in.h / 2, LS_ATTR_DIM, "Needs a GPS fix or HOME to place them"); return; }
    for (int i = 0; i < s_n; i++) if (where(&P[i], &b, &m) && m > far) far = m;
    xk_scope_t s;
    xk_scope_begin(&s, in, xk_scope_range(far * 1.05 + 1), TUI_GREEN);
    for (int i = 0; i < s_n; i++) {
        double pb = 0, pm = 0;
        for (int k = 0; k < P[i].n; k++) {
            ls_geo_bearing_range(s_la, s_lo, P[i].track[k].lat, P[i].track[k].lon, &b, &m);
            if (k) xk_scope_line(&s, pb, pm, b, m, i == s_list.sel ? XB(HUE_OF(i)) : XA(HUE_OF(i)));
            pb = b; pm = m;
        }
    }
    xk_scope_end(sf, &s, TUI_GREEN);
    for (int j = 0; j < s_n; j++) {
        const int i = j < s_n - 1 ? (j < s_list.sel ? j : j + 1) : s_list.sel;
        if (!where(&P[i], &b, &m)) continue;
        call_of(&P[i], name, sizeof(name));
        const char mark = !P[i].has_speed ? '*' : "^>>>v<<<"[(int)(P[i].course / 45 + 0.5f) & 7];
        xk_scope_mark(sf, &s, b, m, mark, name, XB(HUE_OF(i)));
    }
}

/* From the side: how far across, how high up. */
XP_PART side(tui_surface *sf, tui_rect r)
{
    char t[16];
    double b, m, far = 0;
    int top = 0;
    const tui_rect in = xk_plate(sf, r, TUI_MAGENTA, "FROM THE SIDE", "HEIGHT, FT", TUI_MAGENTA);
    if (in.h < 4) return;
    for (int i = 0; i < s_n; i++) if (where(&P[i], &b, &m)) { if (m > far) far = m; if (P[i].has_alt && P[i].alt_ft > top) top = P[i].alt_ft; }
    top = (top / 5000 + 1) * 5000;
    const double reach = xk_scope_range(far * 1.05 + 1);
    const tui_rect g = tui_rect_make(in.x + 7, in.y, in.w - 8, in.h - 2);
    for (int k = 0; k <= 2; k++) {
        const int y = g.y + (g.h - 1) * k / 2;
        if (k < 2) tui_hline(sf, g, g.x, y, g.w, '.', LS_ATTR_FAINT);
        xk_num(t, sizeof(t), top * (2 - k) / 2);
        xk_put_r(sf, in, g.x - 1, y, LS_ATTR_DIM, "%s", t);
    }
    tui_hline(sf, in, g.x, g.y + g.h, g.w, '_', XA(TUI_GREEN));
    xk_put(sf, in, g.x, g.y + g.h + 1, LS_ATTR_DIM, "here");
    xk_dist(t, sizeof(t), reach);
    xk_put_r(sf, in, g.x + g.w, g.y + g.h + 1, LS_ATTR_DIM, "%s", t);
    for (int i = s_n - 1; i >= 0; i--) {
        if (!where(&P[i], &b, &m) || !P[i].has_alt) continue;
        const int x = g.x + (int)(m / reach * (g.w - 1)), y = g.y + g.h - 1 - (int)((double)P[i].alt_ft / top * (g.h - 1) + 0.5);
        for (int yy = y + 1; yy < g.y + g.h; yy++) tui_put_char(sf, g, x, yy, ':', i == s_list.sel ? XA(HUE_OF(i)) : LS_ATTR_FAINT);
        tui_put_char(sf, g, x, y, P[i].fpm > 200 ? '/' : P[i].fpm < -200 ? '\\' : '=', XB(HUE_OF(i)));
        call_of(&P[i], t, sizeof(t));
        const int n = (int)strlen(t);
        tui_put_str(sf, g, x + 2 + n <= g.x + g.w ? x + 2 : x - 1 - n, y, t, i == s_list.sel ? XB(HUE_OF(i)) : XA(HUE_OF(i)));
    }
}

XP_PART planes(tui_surface *sf, tui_rect r)
{
    char t[20], d[16], a[12];
    double b, m;
    snprintf(t, sizeof(t), s_n == EXP_UAT_MAX ? "%d OR MORE" : "%d", s_n);
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, "NEAREST FIRST", t, TUI_YELLOW);
    if (in.h < 1) return;
    xk_list_fit(sf, &s_list, in, s_n, 2, TUI_YELLOW);
    for (int i = 0; i < s_n; i++) {
        tui_rect row;
        if (!xk_list_row(&s_list, i, &row)) continue;
        const exp_uat_plane_t *p = &P[i];
        call_of(p, t, sizeof(t));
        xk_put(sf, row, row.x, row.y, XB(HUE_OF(i)), "%s", t);
        if (p->has_alt) { xk_num(d, sizeof(d), p->alt_ft); xk_put(sf, row, row.x + 10, row.y, XB(TUI_WHITE), "%s ft %s", d, p->fpm > 200 ? "climbing" : p->fpm < -200 ? "sinking" : p->airground == 2 ? "on the ground" : "level"); }
        xk_age(a, sizeof(a), esp_timer_get_time() - p->heard_us);
        xk_put_r(sf, row, row.x + row.w, row.y, LS_ATTR_DIM, "%s ago", a);
        int x = row.x + 2;
        if (where(p, &b, &m)) { xk_dist(d, sizeof(d), m); x = xk_put(sf, row, x, row.y + 1, XA(TUI_WHITE), "%s %s", d, ls_geo_compass(b)) + 2; }
        if (p->has_speed) xk_put(sf, row, x, row.y + 1, LS_ATTR_DIM, "%.0f %s, heading %s", xk_speed((double)p->mph / 2.236936), xk_speed_u(), ls_geo_compass(p->course));
        xk_put_r(sf, row, row.x + row.w, row.y + 1, LS_ATTR_DIM, "%.0f dBm", (double)p->rssi);
        xk_list_mark(sf, &s_list, i, HUE_OF(i));
    }
}

XP_PART uat_rate(tui_surface *sf, tui_rect r, bool running)
{
    static EXT_RAM_BSS_ATTR float v[EXP_RATE_N];
    char t[24];
    const float sum = exp_rate_read(&U.rate, esp_timer_get_time(), 1000000, v);
    snprintf(t, sizeof(t), "%.0f IN A MINUTE", (double)sum);
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, "FRAMES HEARD", sum > 0 ? t : NULL, TUI_CYAN);
    if (in.h > 1) xk_rate(sf, in, v, EXP_RATE_N, TUI_CYAN, "last minute", running ? "None in a minute" : "Not running");
}

/* Who uses it, by height: the airspace it was made for. */
XP_PART who_uses(tui_surface *sf, tui_rect r)
{
    static const char *const JET[4] = {"        |", "        |", " ______(_)______", "    o  \" \"  o"}, *const PROP[3] = {"      __|__", " ------(_)------", "       \" \""};
    const tui_rect in = xk_plate(sf, r, TUI_BLUE, "WHO TALKS HERE", "US ONLY", TUI_BLUE);
    if (in.h < 6) return;
    const int ground = in.y + in.h - 1, cut = in.y + (in.h - 2) * 2 / 5, art = in.x + in.w - 17;
    const bool big = in.h >= 11 && in.w >= 44;
    xk_put(sf, in, in.x, in.y, XB(TUI_WHITE), "Airliners");
    xk_put(sf, in, in.x, in.y + 1, LS_ATTR_DIM, "on 1090 MHz, not here");
    if (big) for (int i = cut - in.y < 6; i < 4; i++) tui_put_str(sf, in, art, (in.y + cut) / 2 - 2 + i, JET[i], XB(TUI_WHITE));
    tui_hline(sf, in, in.x, cut, in.w, '-', XA(TUI_BLUE));
    xk_put(sf, in, in.x + 2, cut, XB(TUI_BLUE), " 18,000 ft ");
    xk_put(sf, in, in.x, cut + 1, XB(TUI_CYAN), "Small planes");
    xk_put(sf, in, in.x, cut + 2, LS_ATTR_DIM, "on 978 MHz, once a");
    if (cut + 3 < ground - 1) xk_put(sf, in, in.x, cut + 3, LS_ATTR_DIM, "second each");
    if (big) for (int i = 0; i < 3; i++) tui_put_str(sf, in, art, (cut + ground) / 2 - 1 + i, PROP[i], XB(TUI_CYAN));
    if (in.h >= 9) {
        xk_put(sf, in, in.x, ground - 1, XB(TUI_YELLOW), "Ground stations");
        xk_put(sf, in, in.x + 16, ground - 1, LS_ATTR_DIM, "send weather and traffic");
    }
    tui_hline(sf, in, in.x, ground, in.w, '_', XA(TUI_GREEN));
    for (int x = in.x + 6; x < in.x + in.w; x += 17) tui_put_char(sf, in, x, ground, 'A', XB(TUI_YELLOW));
}

XP_PART says(tui_surface *sf, tui_rect r)
{
    static const char *const W[4][2] = {{"> PLACE", "latitude and longitude, each second"}, {"^ HEIGHT", "in steps of 25 feet"},
                                        {"= SPEED", "and heading, climb or descent"}, {"# NAME", "call sign or tail number"}};
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, "WHAT A PLANE SAYS", NULL, 0);
    const int each = in.h >= 11 ? 3 : in.h >= 8 ? 2 : 1;
    for (int i = 0; i < 4 && i * each < in.h; i++) {
        xk_put(sf, in, in.x, in.y + i * each, XB(HUE[i]), "%s", W[i][0]);
        if (in.w >= 46) xk_put(sf, in, in.x + 10, in.y + i * each, LS_ATTR_DIM, "%s", W[i][1]);
        else xk_put(sf, in, in.x + 9, in.y + i * each, LS_ATTR_DIM, "%s", i ? W[i][1] : "where it is, each second");
    }
}

static void draw_uat(tui_surface *sf, tui_rect a, bool running)
{
    look_uat();
    s_list.hit = tui_rect_make(0, 0, 0, 0);
    tui_rect r[5];
    if (!s_n) {
        const xk_sec_t sec[] = {{8, 0, 0}, {11, 3, 1}, {(uint8_t)(U.started ? 6 : 0), 1, 0}, {(uint8_t)(U.started && !xk_wide(a) ? 0 : 6), 1, 0}};
        xk_layout(a, sec, 4, r);
        uat_head(sf, r[0], running);
        if (r[1].h) who_uses(sf, r[1]);
        if (r[2].h) uat_rate(sf, r[2], running);
        if (r[3].h) says(sf, r[3]);
        return;
    }
    const xk_sec_t sec[] = {{8, 0, 0}, {14, 4, 1}, {(uint8_t)(2 * (s_n < 4 ? s_n : 4) + 2), 1, 0}, {9, 1, 0}, {5, 0, 0}};
    xk_layout(a, sec, 5, r);
    if (r[0].h) uat_head(sf, r[0], running);
    if (r[1].h) around(sf, r[1]);
    if (r[2].h) planes(sf, r[2]);
    if (r[3].h) side(sf, r[3]);
    if (r[4].h) uat_rate(sf, r[4], running);
}
static int keys_uat(ls_btn_t *out, uint8_t *hues, int max)
{
    if (max < 1) return 0;
    out[0] = (ls_btn_t){"MAP", "SHOW", 'm', false, !(s_n && P[s_list.sel].placed)};
    hues[0] = TUI_BLUE;
    return 1;
}
static void act_uat(char k)
{
    char name[16];
    if (k != 'm' || !s_n || !P[s_list.sel].placed) return;
    call_of(&P[s_list.sel], name, sizeof(name));
    xp_map(P[s_list.sel].lat, P[s_list.sel].lon, name);
}
static bool key_uat(ls_tk_t k, char ch) { (void)ch; return s_n && xk_list_move(&s_list, k); }
static bool touch_uat(int x, int y) { return xk_list_touch(&s_list, x, y); }
static void enter(void) { s_list = (xk_list_t){0}; }
static uint32_t finds_uat(char *name, size_t n) { exp_uat_view(&U); snprintf(name, n, "%s heard", U.last); return U.met; }
static int csv_uat(FILE *f)
{
    char t[16];
    look_uat();
    const int64_t now = esp_timer_get_time();
    fprintf(f, "aircraft,address,lat,lon,altitude_ft,climb_fpm,speed_mph,course,frames,rssi_dbm,heard_s_ago\n");
    for (int i = 0; i < s_n; i++) {
        const exp_uat_plane_t *p = &P[i];
        call_of(p, t, sizeof(t));
        fprintf(f, "%s,%06lX,", t, (unsigned long)p->address);
        if (p->placed) fprintf(f, "%.5f,%.5f,", p->lat, p->lon); else fprintf(f, ",,");
        if (p->has_alt) fprintf(f, "%d,", p->alt_ft); else fprintf(f, ",");
        if (p->has_climb) fprintf(f, "%d,", p->fpm); else fprintf(f, ",");
        if (p->has_speed) fprintf(f, "%.0f,%.0f,", (double)p->mph, (double)p->course); else fprintf(f, ",,");
        fprintf(f, "%lu,%.0f,%ld\n", (unsigned long)p->count, (double)p->rssi, (long)((now - p->heard_us) / 1000000));
    }
    return s_n;
}

const exp_page_t exp_page_uat = {
    .id = "uat", .hue = TUI_CYAN, .enter = enter, .draw = draw_uat, .keys = keys_uat, .act = act_uat, .key = key_uat, .touch = touch_uat,
    .finds = finds_uat, .csv = csv_uat,
};

/* -------------------------------------------------------------- pulses -- */

static EXT_RAM_BSS_ATTR exp_av_view_t A;
static tui_rect s_band[3];
static const int BAND[3] = {1030, 1090, 0};

static uint32_t minute(void) { uint32_t n = 0; for (int i = 0; i < EXP_AV_CLASSES; i++) n += A.minute[i]; return n; }

XP_PART av_head(tui_surface *sf, tui_rect r, bool running)
{
    char t[24];
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, A.band == 1030 ? "RADARS ASKING" : A.band ? "AIRCRAFT ANSWERING" : "DISTANCE PULSES",
                                 running ? "LISTENING" : A.started ? "STOPPED" : "OFF", running ? TUI_GREEN : TUI_WHITE);
    if (in.h < 4) return;
    xk_num(t, sizeof(t), (long)minute());
    const int x = xk_big(sf, in, in.x, in.y, t, "a minute", TUI_YELLOW) + 3;
    xk_kv(sf, in, x, in.y, "ON", TUI_WHITE, "%.0f MHz", A.hz / 1e6);
    if (running) { xp_listened(t, sizeof(t)); xk_kv(sf, in, x, in.y + 1, "FOR", TUI_GREEN, "%s", t); }
    if (in.h > 4) xk_level(sf, in, in.x, in.y + 4, in.w, A.have_peak ? A.peak : NAN, -100, -20, TUI_YELLOW);
    if (in.h > 5) {
        if (!running) xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, "Nothing is listening");
        else if (A.band == 1090) xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, "%s", A.older ? "Now the older Mode A and C answers, 5 s" : "Now Mode S answers, 5 s");
        else xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, "%s", A.band ? "Every sweep of a radar asks again" : "A pair each way; the delay is the distance");
        if (A.errors) xk_put_r(sf, in, in.x + in.w, in.y + 5, XA(TUI_RED), "%lu refused", (unsigned long)A.errors);
    }
}

/* The three conversations of the sky, the one listened to bright: tap one. */
XP_PART bands(tui_surface *sf, tui_rect r)
{
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, "WHICH SIDE TO HEAR", NULL, 0);
    memset(s_band, 0, sizeof(s_band));
    if (in.h < 6) return;
    static const char *const FROM[3] = {"RADAR", "RADAR", "BEACON"};
    static const char *const SAY[3] = {"who is there?", "here, this high", "how far am I?"};
    static const char *const HZ[3] = {"1030 MHz", "1090 MHz", "DME"};
    static const uint8_t H[3] = {TUI_MAGENTA, TUI_YELLOW, TUI_GREEN};
    const int each = in.h / 3;
    for (int i = 0; i < 3; i++) {
        s_band[i] = tui_rect_make(in.x, in.y + i * each, in.w, each);
        const bool on = A.band == BAND[i];
        const uint8_t at = on ? XB(H[i]) : XA(H[i]);
        const int y = s_band[i].y + (each - 2) / 2, x0 = in.x + 11, x1 = in.x + in.w - 9;
        if (on) tui_fill(sf, s_band[i], ' ', TUI_ATTR(TUI_BLACK, H[i]));
        const uint8_t ink = on ? TUI_ATTR(TUI_BLACK, H[i]) : at;
        xk_put(sf, in, in.x + 1, y, ink, "%s", HZ[i]);
        xk_put(sf, in, x0, y, ink, "%s", FROM[i]);
        xk_put_r(sf, in, in.x + in.w - 1, y, ink, "PLANE");
        for (int x = x0 + 7; x < x1 + 1; x++) tui_put_char(sf, in, x, y, x == x0 + 7 && i ? '<' : x == x1 && i != 1 ? '>' : '-', ink);
        const int n = (int)strlen(SAY[i]);
        xk_put(sf, in, x0 + 7 + (x1 - x0 - 7 - n) / 2, y + 1, ink, "%s", SAY[i]);
    }
}

XP_PART av_rate(tui_surface *sf, tui_rect r, bool running)
{
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "SECOND BY SECOND", NULL, 0);
    if (in.h > 1) xk_rate(sf, in, A.second, 60, TUI_GREEN, "last minute", running ? "None in a minute" : "Not running");
}

static const char *class_name(int c)
{
    static const struct { uint8_t c; const char *n; } T[] = {
        {AV_UNKNOWN, "not clear"}, {AV_A, "Mode A, who"}, {AV_C, "Mode C, how high"}, {AV_S, "Mode S, by name"}, {AV_AC, "A or C answer"},
        {AV_X, "X pairs"}, {AV_Y, "Y pairs"}, {8, "collision watch"}, {12, "height"}, {13, "code"}, {19, "here I am"}, {24, "watch, long"},
        {25, "own report"}, {26, "place, relayed"}, {28, "height, long"}, {29, "code, long"}};
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) if (T[i].c == c) return T[i].n;
    return "other";
}
XP_PART kinds(tui_surface *sf, tui_rect r)
{
    const tui_rect in = xk_plate(sf, r, TUI_MAGENTA, "WHAT KIND", "LAST MINUTE", TUI_MAGENTA);
    if (in.h < 1) return;
    bool used[EXP_AV_CLASSES] = {false};
    uint32_t most = 0;
    static const uint8_t H[5] = {TUI_YELLOW, TUI_CYAN, TUI_GREEN, TUI_MAGENTA, TUI_BLUE};
    for (int k = 0; k < in.h; k++) {
        int best = -1;
        for (int c = 0; c < EXP_AV_CLASSES; c++) if (!used[c] && A.minute[c] && (best < 0 || A.minute[c] > A.minute[best])) best = c;
        if (best < 0) {
            /* What this side of the talk has, before any of it is heard. */
            static const uint8_t R[] = {AV_AC, 11, 17, 4, 5, 20, 21, 0, 16, 18}, Q[] = {AV_A, AV_C, AV_S}, D[] = {AV_X, AV_Y};
            const uint8_t *all = A.band == 1090 ? R : A.band == 1030 ? Q : D;
            const int n = A.band == 1090 ? 10 : A.band == 1030 ? 3 : 2, each = in.h >= n * 2 ? 2 : 1;
            for (int i = 0; !k && i < n && i * each < in.h; i++) {
                const int cl = i && A.band == 1090 ? 8 + all[i] : all[i], y = in.y + i * each;
                if (cl >= 8) xk_put(sf, in, in.x, y, LS_ATTR_DIM, "DF%d", cl - 8);
                xk_put(sf, in, cl >= 8 ? in.x + 5 : in.x, y, XA(H[i % 5]), "%s", class_name(cl));
                for (int x = in.x + 22; x < in.x + in.w - 6; x++) tui_put_char(sf, in, x, y, '.', LS_ATTR_FAINT);
                xk_put_r(sf, in, in.x + in.w, y, LS_ATTR_DIM, "0");
            }
            break;
        }
        used[best] = true;
        if (!most) most = A.minute[best];
        const int y = in.y + k, bx = in.x + 22, bw = in.w - 28;
        const uint8_t hue = best == AV_UNKNOWN ? TUI_WHITE : H[k % 5];
        if (best >= 8) xk_put(sf, in, in.x, y, LS_ATTR_DIM, "DF%d", best - 8);
        xk_put(sf, in, best >= 8 ? in.x + 5 : in.x, y, XB(hue), "%s", class_name(best));
        for (int x = 0; x < bw && x <= (int)((uint64_t)bw * A.minute[best] / most); x++) tui_put_char(sf, in, bx + x, y, '=', XA(hue));
        xk_put_r(sf, in, in.x + in.w, y, XB(TUI_WHITE), "%lu", (unsigned long)A.minute[best]);
    }
}

XP_PART answering(tui_surface *sf, tui_rect r)
{
    char t[16], a[12];
    snprintf(t, sizeof(t), A.n == EXP_AV_MAX ? "%d OR MORE" : "%d", A.n);
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, "WHO ANSWERED", A.n ? t : NULL, TUI_CYAN);
    if (in.h < 1) return;
    if (!A.n) { xk_wrap(sf, in, in.y, in.h, LS_ATTR_DIM, "Mode S answers carry the aircraft's own number; each one shows here once its checksum proves it."); return; }
    uint8_t o[EXP_AV_MAX];
    for (int i = 0; i < A.n; i++) { int at = i; for (; at > 0 && A.plane[i].count > A.plane[o[at - 1]].count; at--) o[at] = o[at - 1]; o[at] = (uint8_t)i; }
    for (int i = 0; i < A.n && i < in.h; i++) {
        const exp_av_plane_t *p = &A.plane[o[i]];
        const uint8_t hue = HUE[p->icao % 6];
        xk_put(sf, in, in.x, in.y + i, XB(hue), "%06lX", (unsigned long)p->icao);
        xk_put(sf, in, in.x + 8, in.y + i, LS_ATTR_DIM, "%.*s", in.w - 30, class_name(8 + p->df));
        xk_put_r(sf, in, in.x + in.w - 14, in.y + i, XA(TUI_WHITE), "%lu", (unsigned long)p->count);
        xk_put_r(sf, in, in.x + in.w - 6, in.y + i, XB(xk_heat((p->rssi + 100) / 60) & 7), "%.0f dBm", (double)p->rssi);
        xk_age(a, sizeof(a), esp_timer_get_time() - p->heard_us);
        xk_put_r(sf, in, in.x + in.w, in.y + i, LS_ATTR_DIM, "%s", a);
    }
}

static void draw_av(tui_surface *sf, tui_rect a, bool running)
{
    exp_av_view(&A);
    const xk_sec_t sec[] = {{8, 0, 0}, {(uint8_t)(xk_wide(a) ? 8 : 11), 0, 0}, {(uint8_t)(A.started ? 7 : 0), 1, 1}, {8, (uint8_t)(A.n ? 1 : 3), 1}, {(uint8_t)(A.band == 1090 ? 6 : 0), (uint8_t)(A.n ? 1 : 0), 0}};
    tui_rect r[5];
    xk_layout(a, sec, 5, r);
    memset(s_band, 0, sizeof(s_band));
    if (r[0].h) av_head(sf, r[0], running);
    if (r[1].h) bands(sf, r[1]);
    if (r[2].h) av_rate(sf, r[2], running);
    if (r[3].h) kinds(sf, r[3]);
    if (r[4].h) answering(sf, r[4]);
}
static int keys_av(ls_btn_t *out, uint8_t *hues, int max)
{
    if (max < 1) return 0;
    out[0] = (ls_btn_t){"HEAR", A.band == 1030 ? "RADARS" : A.band ? "PLANES" : "DME", 'h', false, false};
    hues[0] = TUI_MAGENTA;
    return 1;
}
static void act_av(char k) { if (k == 'h') exp_av_band(A.band == 1030 ? 1090 : A.band ? 0 : 1030); }
static bool touch_av(int x, int y)
{
    for (int i = 0; i < 3; i++) if (s_band[i].w && tui_rect_contains(s_band[i], x, y)) { if (A.band != BAND[i]) exp_av_band(BAND[i]); return true; }
    return false;
}
static uint32_t finds_av(char *name, size_t n)
{
    exp_av_view(&A);
    int64_t at = -1;
    for (int i = 0; i < A.n; i++) if (A.plane[i].heard_us > at && A.plane[i].count == 1) { at = A.plane[i].heard_us; snprintf(name, n, "Aircraft %06lX", (unsigned long)A.plane[i].icao); }
    return A.met;
}
static int csv_av(FILE *f)
{
    exp_av_view(&A);
    int rows = 0;
    fprintf(f, "kind,in_the_last_minute\n");
    for (int c = 0; c < EXP_AV_CLASSES; c++) if (A.minute[c]) { char t[8] = ""; if (c >= 8) snprintf(t, sizeof(t), "DF%d ", c - 8); fprintf(f, "\"%s%s\",%lu\n", t, class_name(c), (unsigned long)A.minute[c]); rows++; }
    fprintf(f, "aircraft,messages,rssi_dbm\n");
    for (int i = 0; i < A.n; i++, rows++) fprintf(f, "%06lX,%lu,%.0f\n", (unsigned long)A.plane[i].icao, (unsigned long)A.plane[i].count, (double)A.plane[i].rssi);
    return rows;
}

const exp_page_t exp_page_aviation = {
    .id = "aviation", .hue = TUI_YELLOW, .draw = draw_av, .keys = keys_av, .act = act_av, .touch = touch_av, .finds = finds_av, .csv = csv_av,
};
