/* LR433: the sensors, tires and meters around here as cards, the round of
 * bands it listens on, and a page for one sensor: its readings large and
 * what it has said over the days, with a name and an alert of your own. */
#include "exp_page.h"
#include "exp_views.h"
#include "lr433_history.h"
#include "../ls_keyboard.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

static EXT_RAM_BSS_ATTR exp_lr_view_t V;
static EXT_RAM_BSS_ATTR exp_lr_dev_t D[EXP_LR_DEVS];
static int s_n;
static EXT_RAM_BSS_ATTR sh_sensor_t H;        /* the picked one's history */
static int s_slot = -1;                       /* its place in the store, -1 none */
static int64_t s_looked_us;
static bool s_detail;
static int s_field;                           /* what the graph shows */
static xk_list_t s_list;
static tui_rect s_band[4], s_tile[5];
/* The one picked, kept by who it is: the list moves as things are heard. */
static struct { uint8_t proto; int8_t channel; char id[16]; bool set; } s_key;

static const uint8_t CLS_HUE[4] = {TUI_YELLOW, TUI_GREEN, TUI_CYAN, TUI_MAGENTA};
static const char *const CLS_NAME[4] = {"TIRE", "SENSOR", "METER", "PACKET"};
static const char *const CLS_ART[4] = {"(O)", "/o\\", "[#]", "<=>"};
static const char *const FIELD[5] = {"TEMP", "HUMID", "RAIN", "WIND", "PRESS"};

static bool same(const exp_lr_dev_t *d) { return s_key.set && d->proto == s_key.proto && d->channel == s_key.channel && !strcmp(d->id, s_key.id); }
static void pick(int i)
{
    if (i < 0 || i >= s_n) return;
    s_key.proto = D[i].proto; s_key.channel = D[i].channel; s_key.set = true;
    memcpy(s_key.id, D[i].id, sizeof(s_key.id));
    s_slot = -1;
    s_looked_us = 0;
}
static int picked(void)
{
    for (int i = 0; i < s_n; i++) if (same(&D[i])) return i;
    return s_detail || !s_n ? -1 : 0;
}

/* The history of the picked one. The store is big, so it is searched once a
   second at most, and one entry copied a frame after that. */
static void history(void)
{
    const int i = picked();
    const uint8_t proto = i >= 0 ? D[i].proto : s_key.proto;
    const int8_t channel = i >= 0 ? D[i].channel : s_key.channel;
    const char *id = i >= 0 ? D[i].id : s_key.id;
#define IS_IT() (H.proto == proto && H.channel == channel && !strcmp(H.id, id))
    if (s_slot >= 0 && lr433_history_copy(s_slot, &H) && IS_IT()) return;
    s_slot = -1;
    const int64_t now = esp_timer_get_time();
    if (s_looked_us && now - s_looked_us < 1000000) return;
    s_looked_us = now;
    uint8_t order[SH_SENSORS];
    const int n = lr433_history_list(order);
    for (int k = 0; k < n; k++) if (lr433_history_copy(order[k], &H) && IS_IT()) { s_slot = order[k]; return; }
#undef IS_IT
}

static bool f_units(void) { return lr433_history_fahrenheit(); }
static void temp_text(char *o, size_t n, float c, bool unit)
{
    if (!isfinite(c)) snprintf(o, n, "--");
    else snprintf(o, n, unit ? "%.1f %c" : "%.1f", (double)(f_units() ? xk_f(c) : c), f_units() ? 'F' : 'C');
}
static void press_text(char *o, size_t n, float kpa) { snprintf(o, n, f_units() ? "%.1f psi" : "%.0f kPa", (double)(f_units() ? kpa / 6.894757f : kpa)); }

/* "71.4 F  44%" and the like, the way each class says it. */
static void reading(char *o, size_t n, const exp_lr_dev_t *d)
{
    char t[16] = "", k[24];
    o[0] = 0;
    if (d->cls == EXP_LR_PACKET) { snprintf(o, n, "%s baud", d->packet); return; }
    if (d->cls == EXP_LR_METER) {
        xk_num(k, sizeof(k), (long)d->consumption);
        if (d->consumption >= 0) snprintf(o, n, "reads %s", k);
        return;
    }
    if (!d->owned) { snprintf(o, n, "not marked as yours"); return; }
    if (isfinite(d->temp_c)) temp_text(t, sizeof(t), d->temp_c, true);
    if (isfinite(d->kpa)) { press_text(k, sizeof(k), d->kpa); snprintf(o, n, "%s  %s", k, t); }
    else if (isfinite(d->humidity)) snprintf(o, n, "%s%s%.0f%% humid", t, t[0] ? "  " : "", (double)d->humidity);
    else snprintf(o, n, "%s", t[0] ? t : "wind and rain");
}

/* -------------------------------------------------------------- the round */

XP_PART headline(tui_surface *sf, tui_rect r)
{
    char t[24];
    unsigned long got = 0, unk = 0;
    for (int i = 0; i < EXP_LR_PLANS; i++) { got += V.plan[i].decoded; unk += V.plan[i].unknown; }
    const tui_rect in = xk_plate(sf, r, TUI_CYAN, V.running ? "LISTENING ON" : "WHERE THEY ARE", V.running ? "RECEIVE ONLY" : "OFF", V.running ? TUI_GREEN : TUI_WHITE);
    if (in.h < 4) return;
    if (V.cur >= 0) snprintf(t, sizeof(t), "%.3f", V.hz / 1e6);
    else snprintf(t, sizeof(t), "315-928");
    const int x = xk_big(sf, in, in.x, in.y, t, "MHz", TUI_CYAN) + 3;
    if (x + 14 < in.x + in.w) {
        xk_num(t, sizeof(t), (long)got); xk_kv(sf, in, x, in.y, "READ", TUI_GREEN, "%s", t);
        xk_num(t, sizeof(t), (long)unk); xk_kv(sf, in, x, in.y + 1, "UNKNOWN", TUI_YELLOW, "%s", t);
        if (V.running) { xp_listened(t, sizeof(t)); xk_kv(sf, in, x, in.y + 2, "FOR", TUI_WHITE, "%s", t); }
    }
    if (in.h < 5) return;
    if (V.cur >= 0) {
        xk_put(sf, in, in.x, in.y + in.h - 1, XB(TUI_WHITE), "%s", V.plan[V.cur].what);
        if (V.n_on > 1) xk_put_r(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, "%d s", (int)((V.left_us + 999999) / 1000000));
    } else xk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "%s", V.fail[0] ? V.fail : "Weather sensors, tires and utility meters");
}

XP_PART bands(tui_surface *sf, tui_rect r)
{
    char t[24];
    const tui_rect in = xk_plate(sf, r, TUI_BLUE, "THE ROUND", V.n_on > 1 ? "TAKES TURNS" : "STAYS", TUI_CYAN);
    if (in.h < 3) return;
    static const char *const NAME[4] = {"315", "433", "915", "METERS"};
    static const uint8_t MEMBER[4][3] = {{0, 1, 2}, {3, 4, 7}, {5, 8, 255}, {6, 255, 255}};
    static const uint8_t HUE[4] = {TUI_YELLOW, TUI_GREEN, TUI_CYAN, TUI_MAGENTA};
    ls_btn_t b[4];
    const int sel = exp_lr_bands();
    for (int i = 0; i < 4; i++) b[i] = (ls_btn_t){NAME[i], NULL, 0, sel == i + 1, false};
    const int kh = in.h >= 9 ? 3 : 2;
    ls_plate_grid(sf, in, tui_rect_make(in.x, in.y, in.w, kh), b, 4, 4, HUE, s_band, false);
    /* Each band's sessions under its key: what is on, what each has read. */
    const int cw = in.w / 4;
    for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) {
        const int p = MEMBER[i][k], y = in.y + kh + (in.h > kh + 3) + k;
        if (p > 8 || y >= in.y + in.h) continue;
        const bool now = p == V.cur;
        const char *kind = strchr(V.plan[p].name, ' ');
        const uint8_t at = now ? TUI_ATTR(TUI_BLACK, HUE[i] | TUI_BRIGHT) : V.plan[p].on ? XA(HUE[i]) : LS_ATTR_FAINT;
        snprintf(t, sizeof(t), "%-4s%4lu ", kind ? kind + 1 : "SCM", (unsigned long)V.plan[p].decoded);
        xk_put(sf, tui_rect_make(in.x + i * cw, y, cw - 1, 1), in.x + i * cw + 1, y, at, "%s", V.plan[p].refused ? "REFUSED" : t);
    }
    if (in.h > kh + 5) {
        int best = -1;
        for (int i = 0; i < EXP_LR_PLANS; i++) if (V.plan[i].unknown && (best < 0 || V.plan[i].unknown_us > V.plan[best].unknown_us)) best = i;
        if (best >= 0) {
            xk_age(t, sizeof(t), esp_timer_get_time() - V.plan[best].unknown_us);
            const int k = xk_put(sf, in, in.x + 1, in.y + in.h - 1, LS_ATTR_DIM, "Unread: %s, %s ago", V.plan[best].name, t);
            if (isfinite(V.plan[best].loudest)) xk_put(sf, in, k, in.y + in.h - 1, LS_ATTR_DIM, ", %.0f dBm", (double)V.plan[best].loudest);
        }
    }
}

XP_PART cards(tui_surface *sf, tui_rect r)
{
    char t[48], age[12];
    snprintf(t, sizeof(t), "%d", s_n);
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "HEARD NEARBY", s_n ? t : NULL, TUI_GREEN);
    s_list.hit = tui_rect_make(0, 0, 0, 0);
    if (in.h < 1) return;
    if (!s_n) {
        static const char *const W[4][3] = {
            {"/o\\ Weather sensors", "every 16 to 60 seconds", "Acurite, LaCrosse, Ambient, Ecowitt"},
            {"[#] Gas, water, electric", "every few minutes, all day", "Itron SCM, SCM+ and IDM, near 912.6 MHz"},
            {"(O) Tire sensors", "once a minute, while driven", "Schrader, GM, Ford, Toyota, Citroen"},
            {"<=> Other packets", "whenever they send", "CC1101, RFM69 and Si443x kits, 433 and 915"}};
        xk_put(sf, in, in.x, in.y, V.running ? XB(TUI_WHITE) : LS_ATTR_DIM, "%s", V.running ? "Nothing read yet. What sends, and how often:" : "What sends here, and how often:");
        const int step = in.h >= 18 ? 4 : in.h >= 14 ? 3 : in.h >= 10 ? 2 : 1;
        for (int i = 0; i < 4 && 2 + i * step < in.h; i++) {
            const uint8_t hue = i == 0 ? TUI_GREEN : i == 1 ? TUI_CYAN : i == 2 ? TUI_YELLOW : TUI_MAGENTA;
            xk_put(sf, in, in.x, in.y + 2 + i * step, XB(hue), "%s", W[i][0]);
            if (step > 1) xk_put(sf, in, in.x + 4, in.y + 3 + i * step, LS_ATTR_DIM, "%s", W[i][1]);
            else xk_put_r(sf, in, in.x + in.w, in.y + 2 + i * step, LS_ATTR_DIM, "%s", W[i][1]);
            if (step > 3) xk_put(sf, in, in.x + 4, in.y + 4 + i * step, XA(hue), "%s", W[i][2]);
        }
        /* The same three where they live: one on a post, one on the wall, four on a car. */
        static const char *const ART[8] = {
            "              ______________",
            "             /              \\",
            "  /o\\       /________________\\",
            "   |        |  __      __    |     _______",
            "   |        | |__|    |  |   |   _/   |   \\__",
            "   |        |         |  |[#]|  |  _  |  _   |",
            "   |        |_________|__|_|_|  '-(O)---(O)--'",
            "---'--------'----------------'----------------"};
        const int top = in.y + 18, room = in.y + in.h - top;
        if (step > 3 && room >= 9 && in.w >= 46) for (int k = 0; k < 8; k++) {
            const int y = top + (room - 8) / 2 + k, x0 = in.x + (in.w - 46) / 2;
            for (int x = 0; ART[k][x]; x++) {
                const char c = ART[k][x];
                const uint8_t at = x < 7 && k < 7 ? (k == 2 ? XB(TUI_GREEN) : XA(TUI_GREEN)) : c == '#' || (c == '[' || c == ']') ? XB(TUI_CYAN)
                                 : k == 7 ? LS_ATTR_FAINT : k == 6 && x > 32 && (c == '(' || c == 'O' || c == ')') ? XB(TUI_YELLOW) : x > 31 ? XA(TUI_YELLOW) : XA(TUI_WHITE);
                if (c != ' ') tui_put_char(sf, in, x0 + x, y, c, at);
            }
        }
        return;
    }
    s_list.sel = picked();
    const int rowh = in.h >= 3 * (s_n < 4 ? s_n : 4) ? 3 : 2;
    if (xk_list_fit(sf, &s_list, in, s_n, rowh, TUI_GREEN)) pick(s_list.sel);
    const int64_t now = esp_timer_get_time();
    for (int i = 0; i < s_n; i++) {
        tui_rect row;
        if (!xk_list_row(&s_list, i, &row)) continue;
        const exp_lr_dev_t *d = &D[i];
        const uint8_t h = CLS_HUE[d->cls];
        const int k = xk_put(sf, row, row.x, row.y, XB(h), "%s %s", CLS_ART[d->cls], d->name) + 1;
        if (d->channel >= 'A') xk_put(sf, row, k, row.y, LS_ATTR_DIM, "%s ch %c", d->id, d->channel);
        else if (d->channel >= 0) xk_put(sf, row, k, row.y, LS_ATTR_DIM, "%s ch %d", d->id, d->channel);
        else xk_put(sf, row, k, row.y, LS_ATTR_DIM, "%s", d->id);
        xk_age(age, sizeof(age), now - d->last_us);
        xk_put_r(sf, row, row.x + row.w, row.y, LS_ATTR_DIM, "%s ago", age);
        reading(t, sizeof(t), d);
        const int x = xk_put(sf, row, row.x + 4, row.y + 1, XB(TUI_WHITE), "%s", t) + 2;
        if (d->battery_ok == 0) xk_put(sf, row, x, row.y + 1, XB(TUI_RED), "BATTERY LOW");
        if (isfinite(d->rssi)) xk_put_r(sf, row, row.x + row.w, row.y + 1, LS_ATTR_DIM, "%.0f dBm", (double)d->rssi);
        xk_list_mark(sf, &s_list, i, h);
    }
}

/* ------------------------------------------------------------- one of them */

static float field_of(const sh_reading_t *r, int k)
{
    const float v = k == 0 ? r->temp_c : k == 1 ? r->humidity : k == 2 ? r->rain_mm : k == 3 ? r->wind_ms : r->kpa;
    if (!f_units()) return v;
    return k == 0 ? xk_f(v) : k == 2 ? v / 25.4f : k == 3 ? v * 2.236936f : k == 4 ? v / 6.894757f : v;
}
static const char *field_unit(int k)
{
    static const char *const US[5] = {"F", "%", "in", "mph", "psi"}, *const SI[5] = {"C", "%", "mm", "m/s", "kPa"};
    return (f_units() ? US : SI)[k];
}
static bool field_has(int k)
{
    if (s_slot < 0) return false;
    for (unsigned i = 0; i < H.count; i++) if (isfinite(field_of(sh_at(&H, i), k))) return true;
    return false;
}

XP_PART graph(tui_surface *sf, tui_rect r)
{
    static EXT_RAM_BSS_ATTR float v[SH_READINGS];
    char t[40];
    const tui_rect in = xk_plate(sf, r, TUI_GREEN, "WHAT IT HAS SAID", s_slot >= 0 && H.count ? "KEPT" : NULL, TUI_GREEN);
    if (in.h < 6) return;
    bool has[5];
    int first = -1;
    for (int k = 0; k < 5; k++) { has[k] = field_has(k); if (has[k] && first < 0) first = k; }
    if (!has[s_field] && first >= 0) s_field = first;
    ls_btn_t b[5];
    uint8_t hue[5];
    for (int k = 0; k < 5; k++) { b[k] = (ls_btn_t){FIELD[k], NULL, 0, first >= 0 && k == s_field, !has[k]}; hue[k] = TUI_GREEN; }
    const int kh = in.h >= 14 ? 3 : 2;
    ls_plate_grid(sf, in, tui_rect_make(in.x, in.y + in.h - kh, in.w, kh), b, 5, 5, hue, s_tile, false);
    if (first < 0) {
        xk_wrap(sf, in, in.y, in.h - kh, LS_ATTR_DIM, s_slot < 0 ? "Nothing kept for it. Weather sensors keep a history; a tire's starts once it is marked as yours in OPTIONS."
                                                               : "No readings kept yet.");
        return;
    }
    float lo = INFINITY, hi = -INFINITY, was = NAN, is = NAN;
    int n = 0;
    int64_t t0 = 0, t1 = 0;
    for (unsigned i = 0; i < H.count; i++) {
        const sh_reading_t *p = sh_at(&H, i);
        const float x = field_of(p, s_field);
        if (!isfinite(x)) continue;
        if (!n) { was = x; t0 = p->time; }
        is = x; t1 = p->time;
        v[n++] = x;
        if (x < lo) lo = x;
        if (x > hi) hi = x;
    }
    const float pad = hi - lo < 1 ? 1 : (hi - lo) * 0.15f;
    const tui_rect g = tui_rect_make(in.x + 6, in.y + 1, in.w - 6, in.h - kh - 3);
    xk_put_r(sf, in, g.x - 1, g.y, LS_ATTR_DIM, "%.1f", (double)(hi + pad));
    xk_put_r(sf, in, g.x - 1, g.y + g.h - 1, LS_ATTR_DIM, "%.1f", (double)(lo - pad));
    xk_ink_begin(g);
    const int dw = g.w * 2 - 1, dh = g.h * 4 - 1;
    for (int i = 0; i < n; i++) {
        const int x = n > 1 ? i * dw / (n - 1) : dw, y = dh - (int)((v[i] - lo + pad) / (hi - lo + 2 * pad) * (float)dh);
        if (i) xk_ink_line((i - 1) * dw / (n - 1), dh - (int)((v[i - 1] - lo + pad) / (hi - lo + 2 * pad) * (float)dh), x, y, XB(xk_heat((v[i] - lo + pad) / (hi - lo + 2 * pad)) & 7), 1);
        else xk_ink_dot(x, y, XB(TUI_GREEN));
    }
    xk_ink_end(sf);
    const int y = in.y + in.h - kh - 1;
    int k = xk_kv(sf, in, in.x, in.y, "LOW", TUI_CYAN, "%.1f", (double)lo) + 2;
    k = xk_kv(sf, in, k, in.y, "HIGH", TUI_RED, "%.1f", (double)hi) + 2;
    k = xk_kv(sf, in, k, in.y, "NOW", TUI_WHITE, "%.1f %s", (double)is, field_unit(s_field)) + 2;
    if (n > 1) xk_kv(sf, in, k, in.y, "MOVED", TUI_YELLOW, "%+.1f", (double)(is - was));
    xk_clock(t, sizeof(t), (t1 - t0) * 1000000);
    xk_put(sf, in, g.x, y, LS_ATTR_DIM, "%d readings over %s", n, t);
    xk_put_r(sf, in, in.x + in.w, y, LS_ATTR_DIM, "now");
}

XP_PART detail(tui_surface *sf, tui_rect a)
{
    static const xk_sec_t SEC[] = {{8, 0, 0}, {12, 4, 1}, {6, 1, 0}};
    const int i = picked();
    const exp_lr_dev_t *d = i >= 0 ? &D[i] : NULL;
    tui_rect r[3];
    char t[48], age[12];
    xk_layout(a, SEC, 3, r);
    if (!xk_wide(a)) { r[2].y = r[1].y; r[1].y = r[2].y + r[2].h; }
    const uint8_t h = CLS_HUE[d ? d->cls : EXP_LR_SENSOR];
    const char *name = s_slot >= 0 && H.name[0] ? H.name : d ? d->name : s_key.id;
    tui_rect in = xk_plate(sf, r[0], h, name, d ? CLS_NAME[d->cls] : NULL, h);
    if (in.h >= 4 && d) {
        const char *unit = f_units() ? "F" : "C";
        float big = d->temp_c;
        if (d->cls == EXP_LR_TYRE) { big = d->owned ? d->kpa : NAN; unit = f_units() ? "psi" : "kPa"; if (f_units()) big /= 6.894757f; }
        else if (f_units()) big = xk_f(big);
        if (d->cls == EXP_LR_METER) { snprintf(t, sizeof(t), "%lld", (long long)d->consumption); unit = NULL; }
        else snprintf(t, sizeof(t), isfinite(big) ? "%.1f" : "--", (double)big);
        const int x = xk_big(sf, in, in.x, in.y, t, unit, h) + 3;
        if (isfinite(d->humidity)) xk_kv(sf, in, x, in.y, "HUMIDITY", TUI_CYAN, "%.0f%%", (double)d->humidity);
        if (d->cls == EXP_LR_TYRE && d->owned && isfinite(d->temp_c)) { temp_text(t, sizeof(t), d->temp_c, true); xk_kv(sf, in, x, in.y, "INSIDE", TUI_YELLOW, "%s", t); }
        if (d->battery_ok >= 0) xk_kv(sf, in, x, in.y + 1, "BATTERY", d->battery_ok ? TUI_GREEN : TUI_RED, "%s", d->battery_ok ? "good" : "LOW");
        xk_age(age, sizeof(age), esp_timer_get_time() - d->last_us);
        xk_kv(sf, in, x, in.y + 2, "LAST", TUI_WHITE, "%s ago", age);
        if (in.h > 4) xk_level(sf, in, in.x, in.y + 4, in.w, d->rssi, -120, -40, h);
        if (in.h > 5) {
            const int k = xk_kv(sf, in, in.x, in.y + 5, "ID", TUI_WHITE, "%s", d->id) + 2;
            xk_kv(sf, in, k, in.y + 5, "MESSAGES", TUI_WHITE, "%lu", (unsigned long)d->count);
        }
    }
    in = xk_plate(sf, r[2], TUI_YELLOW, "ALERT", s_slot >= 0 && H.alert_on ? H.alarm ? "ABOVE NOW" : "ON" : "OFF", s_slot >= 0 && H.alarm ? TUI_RED : TUI_YELLOW);
    if (in.h >= 2) {
        if (s_slot < 0) xk_wrap(sf, in, in.y, in.h, LS_ATTR_DIM, "Once it has a history, an alert can be set on its temperature.");
        else {
            temp_text(t, sizeof(t), H.threshold_c, true);
            xk_put(sf, in, in.x, in.y, H.alert_on ? XB(TUI_WHITE) : LS_ATTR_DIM, H.alert_on ? "Buzzes when it reads over %s" : "Set for %s, not on", t);
            xk_put(sf, in, in.x, in.y + 1, LS_ATTR_DIM, "%s", lr433_history_status());
        }
    }
    if (r[1].h) graph(sf, r[1]);
}

/* ------------------------------------------------------------------- page */

static void draw(tui_surface *sf, tui_rect a, bool running)
{
    exp_lr_view(&V);
    s_n = exp_lr_devs(D, EXP_LR_DEVS);
    memset(s_band, 0, sizeof(s_band));
    memset(s_tile, 0, sizeof(s_tile));
    history();
    if (s_detail) { s_list.hit = tui_rect_make(0, 0, 0, 0); detail(sf, a); return; }
    tui_rect r[4];
    const xk_sec_t sec[] = {{8, 0, 0}, {14, 4, 1}, {8, 1, 0}, {(uint8_t)(running || s_n ? 5 : 0), 1, 0}};
    xk_layout(a, sec, 4, r);
    if (!xk_wide(a) && r[2].h) { r[2].y = r[0].y + r[0].h; r[3].y = r[2].y + r[2].h; r[1].y = r[3].y + r[3].h; }
    if (r[0].h) headline(sf, r[0]);
    if (r[1].h) cards(sf, r[1]);
    if (r[2].h) bands(sf, r[2]);
    if (r[3].h) {
        static EXT_RAM_BSS_ATTR float v[EXP_RATE_N];
        char t[24];
        const float sum = exp_rate_read(&V.rate, esp_timer_get_time(), 10000000, v);
        snprintf(t, sizeof(t), "%.0f", (double)sum);
        const tui_rect in = xk_plate(sf, r[3], TUI_GREEN, "MESSAGES READ", sum > 0 ? t : NULL, TUI_GREEN);
        if (in.h > 1) xk_rate(sf, in, v, EXP_RATE_N, TUI_GREEN, "last 10 minutes", V.running ? "None in ten minutes" : "Not running");
    }
}

static int keys(ls_btn_t *out, uint8_t *hues, int max)
{
    if (max < 2) return 0;
    const int i = picked();
    if (s_detail) {
        out[0] = (ls_btn_t){"NAME", "THIS ONE", 'm', false, s_slot < 0};
        hues[0] = TUI_CYAN;
        return 1;
    }
    out[0] = (ls_btn_t){"OPEN", i >= 0 ? CLS_NAME[D[i].cls] : "SENSOR", 'e', false, i < 0};
    out[1] = (ls_btn_t){"ALL", "BANDS", 'a', exp_lr_bands() == 0, false};
    hues[0] = TUI_GREEN; hues[1] = TUI_BLUE;
    return 2;
}
static void open_picked(void)
{
    const int i = picked();
    if (i < 0) return;
    if (!same(&D[i])) pick(i);
    s_detail = true;
}
static void act(char k)
{
    if (k == 'e') open_picked();
    if (k == 'a') exp_lr_set_bands(0);
    if (k == 'm' && s_slot >= 0) {
        lr433_history_options(s_slot);          /* the one a name goes to */
        ls_keyboard_open("NAME SENSOR", H.name, SH_NAME - 1, lr433_history_name);
    }
}
static const ls_opt_ctx_t *options(void) { return s_detail && s_slot >= 0 ? lr433_history_options(s_slot) : NULL; }
static bool back(void)
{
    if (!s_detail) return false;
    s_detail = false;
    return true;
}
static bool key(ls_tk_t k, char ch)
{
    (void)ch;
    if (s_detail) {
        if (k != LS_TK_LEFT && k != LS_TK_RIGHT) return false;
        for (int j = 0; j < 5; j++) { s_field = (s_field + (k == LS_TK_RIGHT ? 1 : 4)) % 5; if (field_has(s_field)) break; }
        return true;
    }
    if (k == LS_TK_ENTER && s_key.set && picked() >= 0) { open_picked(); return true; }
    s_list.sel = picked();
    if (!s_n || !xk_list_move(&s_list, k)) return false;
    pick(s_list.sel);
    return true;
}
static bool touch(int x, int y)
{
    for (int i = 0; i < 4; i++) if (s_band[i].w && tui_rect_contains(s_band[i], x, y)) { exp_lr_set_bands(exp_lr_bands() == i + 1 ? 0 : i + 1); return true; }
    for (int i = 0; i < 5; i++) if (s_tile[i].w && tui_rect_contains(s_tile[i], x, y)) { if (field_has(i)) s_field = i; return true; }
    if (s_detail) return false;
    if (ls_slide_pick_tap_is_lift(&s_list.slide)) return true;
    const int was = picked();
    s_list.sel = was;
    if (!xk_list_touch(&s_list, x, y)) return false;
    if (s_list.sel == was && s_key.set) open_picked();
    else pick(s_list.sel);
    return true;
}
static void enter(void) { s_detail = false; s_key.set = false; s_list = (xk_list_t){0}; s_slot = -1; }
static uint32_t finds(char *name, size_t n)
{
    static uint32_t most;
    s_n = exp_lr_devs(D, EXP_LR_DEVS);
    /* A one-off count is a sender not heard before. */
    for (int i = 0; i < s_n; i++) if (D[i].count == 1) { snprintf(name, n, "%s %s", D[i].name, D[i].id); break; }
    if ((uint32_t)s_n > most) most = (uint32_t)s_n;
    return most;
}
static int csv(FILE *f)
{
    if (s_detail && s_slot >= 0) {
        fprintf(f, "time,temp_c,humidity,rain_mm,wind_ms,kpa\n");
        for (unsigned i = 0; i < H.count; i++) {
            const sh_reading_t *r = sh_at(&H, i);
            const float v[5] = {r->temp_c, r->humidity, r->rain_mm, r->wind_ms, r->kpa};
            fprintf(f, "%lld", (long long)r->time);
            for (int k = 0; k < 5; k++) if (isfinite(v[k])) fprintf(f, ",%.2f", (double)v[k]); else fprintf(f, ",");
            fprintf(f, "\n");
        }
        return (int)H.count;
    }
    char t[48];
    s_n = exp_lr_devs(D, EXP_LR_DEVS);
    fprintf(f, "class,type,id,channel,reading,battery,dbm,messages,last_heard_s\n");
    for (int i = 0; i < s_n; i++) {
        const exp_lr_dev_t *d = &D[i];
        reading(t, sizeof(t), d);
        fprintf(f, "%s,%s,%s,%d,%s,%s,", CLS_NAME[d->cls], d->name, d->id, d->channel, t, d->battery_ok < 0 ? "" : d->battery_ok ? "good" : "low");
        if (isfinite(d->rssi)) fprintf(f, "%.0f", (double)d->rssi);
        fprintf(f, ",%lu,%ld\n", (unsigned long)d->count, (long)((esp_timer_get_time() - d->last_us) / 1000000));
    }
    return s_n;
}

const exp_page_t exp_page_lr433 = {
    .id = "lr433", .hue = TUI_GREEN, .enter = enter, .draw = draw, .keys = keys, .act = act, .key = key, .touch = touch,
    .back = back, .options = options, .finds = finds, .csv = csv,
};
