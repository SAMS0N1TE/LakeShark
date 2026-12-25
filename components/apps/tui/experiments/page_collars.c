/* DOG COLLARS: the field from above with every collar heard on it, and the
 * picked dog large: how far, which way, what it is doing. */
#include "exp_page.h"
#include "exp_views.h"
#include "atemos_decode.h"
#include "../ls_geo.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

static EXT_RAM_BSS_ATTR exp_dogs_view_t V;
static EXT_RAM_BSS_ATTR exp_dog_t D[EXP_DOGS];
static int s_n;
static xk_list_t s_list;
static tui_rect s_ch[6];

static const char *const DOING[4] = {"PARKED", "MOVING", "ON POINT", "TREED"};
static const uint8_t DOING_HUE[4] = {TUI_WHITE, TUI_GREEN, TUI_YELLOW, TUI_RED};
static const uint8_t DOG_HUE[EXP_DOGS] = {TUI_YELLOW, TUI_CYAN, TUI_MAGENTA, TUI_GREEN, TUI_RED, TUI_BLUE, TUI_WHITE, TUI_YELLOW};
static const char *const EVERY[5] = {"2.5 s", "5 s", "10 s", "30 s", "2 min"};

XP_PART look(void)
{
    exp_dogs_view(&V);
    s_n = exp_dogs(D, EXP_DOGS);
    if (s_list.sel >= s_n) s_list.sel = s_n ? s_n - 1 : 0;
}

static float speed(const exp_dog_t *d)
{
    /* Over the last ten seconds or more of its track. */
    for (int i = d->n - 2; i >= 0; i--) {
        const double dt = (double)(d->track[d->n - 1].us - d->track[i].us) / 1e6;
        if (dt < 10 && i) continue;
        double b, m;
        ls_geo_bearing_range(d->track[i].lat, d->track[i].lon, d->track[d->n - 1].lat, d->track[d->n - 1].lon, &b, &m);
        return dt > 0 ? (float)(m / dt) : NAN;
    }
    return NAN;
}

XP_PART headline(tui_surface *sf, tui_rect r, const exp_dog_t *d)
{
    char t[24], num[12], age[12];
    double la, lo, b = 0, m = 0;
    snprintf(t, sizeof(t), "COLLAR %02X", d->addr);
    const tui_rect in = xk_plate(sf, r, DOG_HUE[s_list.sel], t, DOING[d->behavior], DOING_HUE[d->behavior]);
    if (in.h < 4) return;
    const bool here = d->placed && xp_here(&la, &lo);
    int x = in.x;
    if (here) {
        ls_geo_bearing_range(la, lo, d->lat, d->lon, &b, &m);
        xk_dist(num, sizeof(num), m);
        char *unit = strchr(num, ' ');
        if (unit) *unit++ = 0;
        x = xk_big(sf, in, in.x, in.y, num, unit, DOG_HUE[s_list.sel]) + 3;
        xk_kv(sf, in, x, in.y, "GO", TUI_WHITE, "%s, %03.0f deg", ls_geo_compass(b), b);
    } else { xk_put(sf, in, in.x, in.y, XB(TUI_YELLOW), "Heard, not placed"); xk_put(sf, in, in.x, in.y + 1, LS_ATTR_DIM, "A GPS fix or HOME is needed first"); x = in.x + 36; }
    const float v = speed(d);
    if (isfinite(v)) xk_kv(sf, in, x, in.y + 1, "RUNS", DOING_HUE[1], "%.1f %s", xk_speed(v), xk_speed_u());
    xk_age(age, sizeof(age), esp_timer_get_time() - d->heard_us);
    xk_kv(sf, in, x, in.y + 2, "HEARD", TUI_GREEN, "%s ago", age);
    if (in.h > 4) xk_level(sf, in, in.x, in.y + 4, in.w, d->rssi, -130, -50, TUI_GREEN);
    if (in.h > 5) {
        const int y = in.y + 5;
        int k = xk_put(sf, in, in.x, y, LS_PLATE_LABEL, "BATTERY ");
        const int five = d->battery < 5 ? d->battery + 1 : 0;
        for (int i = 0; i < 5; i++) tui_put_char(sf, in, k + i, y, i < five ? '=' : '.', XB(five < 2 ? TUI_RED : five < 3 ? TUI_YELLOW : TUI_GREEN));
        k = xk_kv(sf, in, k + 7, y, "SENDS EVERY", TUI_WHITE, "%s", d->rate < 5 ? EVERY[d->rate] : "?") + 2;
        xk_kv(sf, in, k, y, "BURSTS", TUI_WHITE, "%lu", (unsigned long)d->count);
    }
}

XP_PART field(tui_surface *sf, tui_rect r)
{
    double la, lo, b, m, far = 0;
    const bool here = xp_here(&la, &lo);
    char name[8];
    if (!here) for (int i = 0; i < s_n; i++) if (D[i].placed) { la = D[i].lat; lo = D[i].lon; break; }
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "THE FIELD FROM ABOVE", here ? "YOU ARE AT +" : NULL, TUI_WHITE);
    if (in.h < 6) return;
    if (!here) { xk_put_c(sf, in, in.y + in.h / 2, LS_ATTR_DIM, "Needs a GPS fix or HOME to place them"); return; }
    for (int i = 0; i < s_n; i++) for (int k = 0; k < D[i].n; k++) {
        ls_geo_bearing_range(la, lo, D[i].track[k].lat, D[i].track[k].lon, &b, &m);
        if (m > far) far = m;
    }
    xk_scope_t s;
    xk_scope_begin(&s, in, xk_scope_range(far * 1.02 + 1), TUI_GREEN);
    for (int i = 0; i < s_n; i++) {
        double pb = 0, pm = 0;
        for (int k = 0; k < D[i].n; k++) {
            ls_geo_bearing_range(la, lo, D[i].track[k].lat, D[i].track[k].lon, &b, &m);
            if (k) xk_scope_line(&s, pb, pm, b, m, i == s_list.sel ? XB(DOG_HUE[i]) : XA(DOG_HUE[i]));
            pb = b; pm = m;
        }
    }
    xk_scope_end(sf, &s, TUI_GREEN);
    for (int j = 0; j < s_n; j++) {
        const int i = j < s_n - 1 ? (j < s_list.sel ? j : j + 1) : s_list.sel;
        if (!D[i].placed) continue;
        ls_geo_bearing_range(la, lo, D[i].lat, D[i].lon, &b, &m);
        snprintf(name, sizeof(name), "%02X", D[i].addr);
        xk_scope_mark(sf, &s, b, m, D[i].behavior == 3 ? 'T' : D[i].behavior == 2 ? '!' : '@', name, XB(DOG_HUE[i]));
    }
}

XP_PART pack(tui_surface *sf, tui_rect r)
{
    char t[24], age[12];
    double la, lo, b, m;
    snprintf(t, sizeof(t), "%d", s_n);
    const tui_rect in = xk_plate(sf, r, TUI_YELLOW, "COLLARS HEARD", t, TUI_YELLOW);
    xk_list_fit(sf, &s_list, in, s_n, 2, TUI_YELLOW);
    const bool here = xp_here(&la, &lo);
    for (int i = 0; i < s_n; i++) {
        tui_rect row;
        if (!xk_list_row(&s_list, i, &row)) continue;
        const exp_dog_t *d = &D[i];
        xk_put(sf, row, row.x, row.y, XB(DOG_HUE[i]), "@ COLLAR %02X", d->addr);
        xk_put(sf, row, row.x + 14, row.y, XB(DOING_HUE[d->behavior]), "%s", DOING[d->behavior]);
        xk_age(age, sizeof(age), esp_timer_get_time() - d->heard_us);
        xk_put_r(sf, row, row.x + row.w, row.y, LS_ATTR_DIM, "%s ago", age);
        if (here && d->placed) {
            ls_geo_bearing_range(la, lo, d->lat, d->lon, &b, &m);
            xk_dist(t, sizeof(t), m);
            xk_put(sf, row, row.x + 2, row.y + 1, XA(TUI_WHITE), "%s %s", t, ls_geo_compass(b));
        }
        xk_put_r(sf, row, row.x + row.w, row.y + 1, LS_ATTR_DIM, "channel %d, %.0f dBm", d->ch + 1, (double)d->rssi);
        xk_list_mark(sf, &s_list, i, DOG_HUE[i]);
    }
}

XP_PART traffic(tui_surface *sf, tui_rect r, bool running)
{
    static EXT_RAM_BSS_ATTR float v[EXP_RATE_N];
    char t[24];
    const float sum = exp_rate_read(&V.rate, esp_timer_get_time(), 10000000, v);
    snprintf(t, sizeof(t), "%.0f", (double)sum);
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, "BURSTS HEARD", sum > 0 ? t : NULL, TUI_CYAN);
    if (in.h > 1) xk_rate(sf, in, v, EXP_RATE_N, TUI_CYAN, "last 10 minutes", running ? "None in ten minutes" : "Not running");
}

XP_PART channels(tui_surface *sf, tui_rect r, bool running)
{
    char name[6][12];
    ls_btn_t b[6];
    uint8_t hue[6];
    const tui_rect in = xk_plate(sf, r, TUI_BLUE, "THE FIVE CHANNELS, MHz", V.pick ? "STAYS" : "TRIES ALL", TUI_CYAN);
    if (in.h < 4) return;
    for (int i = 0; i < 6; i++) {
        if (i < 5) snprintf(name[i], sizeof(name[i]), "%.4f", atemos_channels[i] / 1e6);
        else snprintf(name[i], sizeof(name[i]), "ALL FIVE");
        b[i] = (ls_btn_t){name[i], NULL, 0, i < 5 ? V.pick == i + 1 || (running && !V.pick && V.ch == i) : !V.pick, false};
        hue[i] = i < 5 ? TUI_CYAN : TUI_GREEN;
    }
    ls_plate_grid(sf, in, in, b, 6, 3, hue, s_ch, false);
}

XP_PART idle(tui_surface *sf, tui_rect a, bool running)
{
    const xk_sec_t sec[] = {{8, 0, 0}, {8, 1, 1}, {8, 3, 0}, {(uint8_t)(running ? 5 : 0), 1, 1}};
    tui_rect r[4];
    char t[24];
    xk_layout(a, sec, 4, r);
    tui_rect in = xk_plate(sf, r[0], TUI_GREEN, "GARMIN COLLARS", running ? "LISTENING" : "OFF", running ? TUI_GREEN : TUI_WHITE);
    if (in.h >= 4) {
        snprintf(t, sizeof(t), "%.4f", atemos_channels[V.pick ? V.pick - 1 : V.ch] / 1e6);
        const int x = xk_big(sf, in, in.x, in.y, t, "MHz", TUI_GREEN) + 3;
        if (running) { xp_listened(t, sizeof(t)); xk_kv(sf, in, x, in.y, "FOR", TUI_GREEN, "%s", t); }
        if (V.other) xk_kv(sf, in, x, in.y + 1, "OTHER", TUI_YELLOW, "%u", V.other);
        if (in.h > 4) xk_put(sf, in, in.x, in.y + 4, LS_ATTR_DIM, "%s", running ? "No collar heard yet" : "Nothing is listening");
        if (in.h > 5) xk_put(sf, in, in.x, in.y + 5, LS_ATTR_DIM, V.other ? "Other bursts are collars that send no place" : "K5 and KT 15 say where they are, unasked");
    }
    channels(sf, r[1], running);
    in = xk_plate(sf, r[2], TUI_YELLOW, "WHAT A COLLAR SAYS", NULL, 0);
    if (in.h >= 4) {
        const char *const W[4][2] = {{"@ its place", xk_us() ? "within about 8 feet" : "within about 2.5 m"}, {"! on point", "the dog stands still, nose out"},
                                            {"T treed", "barking up a tree"}, {"= battery", "in five steps"}};
        for (int i = 0; i < 4 && i < in.h; i++) {
            xk_put(sf, in, in.x, in.y + i * (in.h >= 9 ? 2 : 1), XB(DOG_HUE[i]), "%s", W[i][0]);
            xk_put(sf, in, in.x + 14, in.y + i * (in.h >= 9 ? 2 : 1), LS_ATTR_DIM, "%s", W[i][1]);
        }
        /* On point: nose out, a paw up, the collar's aerial over its neck. */
        static const char *const DOG[8] = {
            "                    |  ____",
            "~~-.________________#_/  o \\__",
            "    |               #     ____@",
            "    |     __________#____/",
            "    |    |         |  | \\__",
            "    |  | |         |  |",
            "    |  | |         |  |",
            "    |__|_|_        |__|_"};
        const int top = in.y + 8, room = in.y + in.h - top;
        if (room >= 9 && in.w >= 34) for (int k = 0; k < 8; k++) {
            const int y = top + (room - 8) / 2 + k, x0 = in.x + (in.w - 31) / 2;
            for (int x = 0; DOG[k][x]; x++) if (DOG[k][x] != ' ')
                tui_put_char(sf, in, x0 + x, y, DOG[k][x], x == 20 && k < 4 ? XB(TUI_GREEN) : DOG[k][x] == 'o' || DOG[k][x] == '@' ? XB(TUI_WHITE) : XA(TUI_YELLOW));
        }
    }
    if (r[3].h) traffic(sf, r[3], running);
}

static void draw(tui_surface *sf, tui_rect a, bool running)
{
    look();
    memset(s_ch, 0, sizeof(s_ch));
    s_list.hit = tui_rect_make(0, 0, 0, 0);
    if (!s_n) { idle(sf, a, running); return; }
    const int show = s_n < 4 ? s_n : 4;
    const xk_sec_t sec[] = {{8, 0, 0}, {14, 4, 1}, {(uint8_t)(2 * show + 2), 1, 0}, {5, 1, 0}, {8, 0, 0}};
    tui_rect r[5];
    xk_layout(a, sec, 5, r);
    headline(sf, r[0], &D[s_list.sel]);
    if (r[1].h) field(sf, r[1]);
    if (r[2].h) pack(sf, r[2]);
    if (r[3].h) traffic(sf, r[3], running);
    if (r[4].h) channels(sf, r[4], running);
}

static int keys(ls_btn_t *out, uint8_t *hues, int max)
{
    if (max < 2) return 0;
    const bool can = s_n && D[s_list.sel].placed;
    out[0] = (ls_btn_t){"MAP", "SHOW", 'm', false, !can};
    out[1] = (ls_btn_t){"COMPASS", "GO TO", 'g', false, !can};
    hues[0] = TUI_BLUE; hues[1] = TUI_YELLOW;
    return 2;
}
static void act(char k)
{
    char name[16];
    if (!s_n || !D[s_list.sel].placed) return;
    const exp_dog_t *d = &D[s_list.sel];
    snprintf(name, sizeof(name), "COLLAR %02X", d->addr);
    if (k == 'm') xp_map(d->lat, d->lon, name);
    if (k == 'g') xp_compass(d->lat, d->lon, name);
}
static bool key(ls_tk_t k, char ch) { (void)ch; return s_n && xk_list_move(&s_list, k); }
static bool touch(int x, int y)
{
    for (int i = 0; i < 6; i++) if (s_ch[i].w && tui_rect_contains(s_ch[i], x, y)) { exp_dogs_channel(i < 5 ? i + 1 : 0); return true; }
    return xk_list_touch(&s_list, x, y);
}
static void enter(void) { s_list = (xk_list_t){0}; }
static uint32_t finds(char *name, size_t n)
{
    exp_dogs_view(&V);
    snprintf(name, n, "%s", V.event);
    return V.events;
}
static int csv(FILE *f)
{
    int rows = 0;
    look();
    const int64_t now = esp_timer_get_time();
    fprintf(f, "collar,channel,age_s,lat,lon,doing\n");
    for (int i = 0; i < s_n; i++) for (int k = 0; k < D[i].n; k++, rows++)
        fprintf(f, "%02X,%d,%ld,%.6f,%.6f,%s\n", D[i].addr, D[i].ch + 1, (long)((now - D[i].track[k].us) / 1000000), D[i].track[k].lat, D[i].track[k].lon,
                k == D[i].n - 1 ? DOING[D[i].behavior] : "");
    return rows;
}

const exp_page_t exp_page_atemos = {
    .id = "atemos", .hue = TUI_GREEN, .enter = enter, .draw = draw, .keys = keys, .act = act, .key = key, .touch = touch,
    .finds = finds, .csv = csv,
};
