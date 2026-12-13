/* DRONES app on the OLED: LIST (aircraft broadcasting Remote ID, nearest or
 * loudest first; OK opens one), RADAR (north up around your GPS fix: the
 * aircraft where they say they are, and their operators as crosses) and an
 * aircraft's page. Data: LakeShark's Remote ID table (components/rid), fed
 * by node_drones.c. What an aircraft says about itself is shown as it said
 * it: nothing here verifies an identity or a position. */
#include "node_ui_int.h"
#include "ls_rid.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_timer.h"
static int64_t now_us(void) { return esp_timer_get_time(); }
#else
#define EXT_RAM_BSS_ATTR
int64_t ui_host_us(void);
static int64_t now_us(void) { return ui_host_us(); }
#endif

static EXT_RAM_BSS_ATTR ls_rid_drone_t view[LS_RID_MAX];
static int nview, order_[LS_RID_MAX];
static double range_m[LS_RID_MAX], brg_deg[LS_RID_MAX];
static int l_sel, l_top, r_sel;
static uint32_t open_serial;
static uint32_t seen_gen;
static int64_t snap_us;

static const char *const SORT[3] = {"NEAREST", "LOUDEST", "NEWEST"};
static const char *const STATUS[5] = {"UNDECLARED", "ON GROUND", "AIRBORNE", "EMERGENCY", "SYS FAILURE"};
static const char *const UA[16] = {"UA NOT SAID", "AEROPLANE", "MULTIROTOR", "GYROPLANE", "VTOL", "ORNITHOPTER",
                                   "GLIDER", "KITE", "FREE BALLOON", "CAPT BALLOON", "AIRSHIP", "PARACHUTE",
                                   "ROCKET", "TETHERED", "OBSTACLE", "OTHER UA"};

static bool pos_ok(const ls_rid_drone_t *d, int64_t now) { return d->position_valid && ls_rid_fresh(d, 1, now); }
static bool op_ok(const ls_rid_drone_t *d, int64_t now) { return d->operator_valid && ls_rid_fresh(d, 4, now); }

static bool before(int a, int b)
{
    const int s = CFG.dr_sort % 3;
    if(s == 0 && range_m[a] != range_m[b]) return range_m[a] < range_m[b];   /* no position: +inf, after the rest */
    if(s == 2 && view[a].last_us != view[b].last_us) return view[a].last_us > view[b].last_us;
    if(view[a].rssi != view[b].rssi) return view[a].rssi > view[b].rssi;
    return view[a].serial < view[b].serial;
}

static void refresh(void)
{
    const int64_t now = now_us();
    snap_us = now;
    nview = (int)ls_rid_snapshot(view, LS_RID_MAX, now);
    for(int i = 0; i < nview; i++) {
        order_[i] = i;
        range_m[i] = INFINITY;
        brg_deg[i] = 0;
        if(V.gps_fix && pos_ok(&view[i], now)) {
            range_m[i] = gps_dist_m(V.lat, V.lon, view[i].lat, view[i].lon);
            brg_deg[i] = gps_bearing(V.lat, V.lon, view[i].lat, view[i].lon);
        }
    }
    for(int i = 1; i < nview; i++) {   /* insertion sort: 32 at most */
        const int v = order_[i];
        int j = i;
        while(j > 0 && before(v, order_[j - 1])) { order_[j] = order_[j - 1]; j--; }
        order_[j] = v;
    }
    if(l_sel >= nview) l_sel = nview ? nview - 1 : 0;
    if(r_sel >= nview) r_sel = nview ? nview - 1 : 0;
}

static void id_tail(char *b, size_t n, const ls_rid_drone_t *d, size_t w)
{
    /* serial numbers share their maker's prefix; the end tells them apart */
    if(!d->uas_id[0]) { snprintf(b, n, "NO ID YET"); return; }
    const size_t l = strlen(d->uas_id);
    snprintf(b, n, "%s", d->uas_id + (l > w ? l - w : 0));
    for(char *c = b; *c; c++) if(*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
}

static void alt_str(char *b, size_t n, float m)
{
    if(!isfinite(m)) snprintf(b, n, "--");
    else if(CFG.gps_units) snprintf(b, n, "%.0fFT", m * 3.28084f);
    else snprintf(b, n, "%.0fM", m);
}

static void speed_str(char *b, size_t n, float mps)
{
    if(!isfinite(mps)) snprintf(b, n, "--");
    else if(CFG.gps_units) snprintf(b, n, "%.0fMPH", mps * 2.23694f);
    else snprintf(b, n, "%.1fM/S", mps);
}

/* ------------------------------------------------------------ rows */
void drui_row(int md, char *st, size_t sn, char *in, size_t inn)
{
    refresh();
    if(drones_on()) snprintf(st, sn, "ON");
    if(md == MD_DRLIST) {
        if(nview) snprintf(in, inn, "%d HEARD  %s FIRST", nview, SORT[CFG.dr_sort % 3]);
        else snprintf(in, inn, drones_on() ? "LISTENING: BLE%s" : "REMOTE ID: BLE, WI-FI", wd_on() ? " + WI-FI" : "");
    } else {
        int placed = 0;
        for(int i = 0; i < nview; i++) placed += isfinite(range_m[i]);
        if(!V.gps_fix) snprintf(in, inn, "NEEDS A GPS FIX");
        else snprintf(in, inn, "%d PLACED, NORTH UP", placed);
    }
}

bool drui_running(int md) { (void)md; return drones_on(); }

int drui_start(int md, uint32_t now)
{
    (void)md;
    if(!drones_on()) ui_job("drones on", now);
    return 0;
}

/* a new aircraft in the table: a toast wherever the screen is */
void drui_tick(uint32_t now)
{
    if(!CFG.dr_alert || !drones_on()) return;
    const uint32_t g = ls_rid_generation();
    if(g == seen_gen) return;
    const bool first = seen_gen == 0;
    seen_gen = g;
    if(first && g > 1) return;   /* the table as it was when listening began */
    refresh();
    for(int i = 0; i < nview; i++)
        if(view[i].serial == g) {
            char id[16], t[24];
            id_tail(id, sizeof(id), &view[i], 10);
            snprintf(t, sizeof(t), "DRONE %s", id);
            if(!toast_remaining(now)) toast_notice(t, now);
        }
}

/* ------------------------------------------------------------ LIST */
static void draw_list(uint32_t now)
{
    (void)now;
    refresh();
    char b[12];
    if(!nview) {
        clear();
        header("DRONES", drones_on() ? "ON" : NULL);
        if(drones_on()) empty_note("none heard", wd_on() ? "REMOTE ID ON BLE AND WI-FI" : "REMOTE ID ON BLE");
        else empty_note("not listening", "OK: LISTEN");
        return;
    }
    row_t r[LS_RID_MAX];
    memset(r, 0, sizeof(r));
    for(int k = 0; k < nview; k++) {
        const ls_rid_drone_t *d = &view[order_[k]];
        id_tail(r[k].label, sizeof(r[k].label), d, 10);
        if(isfinite(range_m[order_[k]])) dist_str(r[k].state, sizeof(r[k].state), range_m[order_[k]]);
        else snprintf(r[k].state, sizeof(r[k].state), "%d", d->rssi);
        char a[10], s[10], g[8];
        alt_str(a, sizeof(a), isfinite(d->height_m) ? d->height_m : d->geo_m);
        speed_str(s, sizeof(s), d->speed_mps);
        age_str(g, sizeof(g), (uint32_t)((snap_us - d->last_us) / 1000));
        snprintf(r[k].info, sizeof(r[k].info), "%.8s %.8s %.6s%s", a, s, g, d->address_type == LS_RID_ADDR_WIFI ? " WIFI" : "");
        r[k].ic = d->status == 3 || d->status == 4 ? &IC_STAR : pos_ok(d, snap_us) ? &IC_PIN : NULL;
    }
    snprintf(b, sizeof(b), "%d", nview);
    list_draw("DRONES", b, r, nview, &l_sel, &l_top);
}

static bool key_list(int key, uint32_t now)
{
    if(!nview) {
        if(key == UI_OK && !drones_on()) { ui_job("drones on", now); return true; }
        return key == UI_UP || key == UI_DOWN || key == UI_OK || key == UI_RIGHT;
    }
    if(key == UI_UP) { l_sel = (l_sel + nview - 1) % nview; return true; }
    if(key == UI_DOWN) { l_sel = (l_sel + 1) % nview; return true; }
    if(key == UI_OK || key == UI_RIGHT) {
        open_serial = view[order_[l_sel < nview ? l_sel : 0]].serial;
        ui_go_info(IK_DRONE, l_sel, now);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------ RADAR */
static const unsigned SCALE[] = {100, 250, 500, 1000, 2500, 5000, 10000, 25000};

static void plot(int cx, int cy, int r, double scale, double m, double brg, int *x, int *y)
{
    const double k = m / scale * r, a = brg * 0.017453292519943295;
    *x = cx + (int)lround(k * sin(a));
    *y = cy - (int)lround(k * cos(a));
}

static void draw_radar(uint32_t now)
{
    (void)now;
    refresh();
    clear();
    char t[32], b[12];
    if(!V.gps_fix) {
        header("RADAR", nview ? (snprintf(b, sizeof(b), "%d", nview), b) : NULL);
        empty_note("no gps fix", "RADAR NEEDS YOUR POSITION");
        return;
    }
    /* the range: the farthest aircraft or operator that has a fresh position */
    double far = 0;
    for(int i = 0; i < nview; i++) {
        if(isfinite(range_m[i]) && range_m[i] > far) far = range_m[i];
        if(op_ok(&view[i], snap_us)) {
            const double m = gps_dist_m(V.lat, V.lon, view[i].operator_lat, view[i].operator_lon);
            if(m > far) far = m;
        }
    }
    unsigned sc = SCALE[0];
    for(unsigned i = 0; i < sizeof(SCALE) / sizeof(SCALE[0]); i++) { sc = SCALE[i]; if(far <= SCALE[i]) break; }
    dist_str(b, sizeof(b), sc);
    header("RADAR", b);
    const int cx = 30, cy = 33, r = 21;
    circle(cx, cy, r, true);
    for(int a = 0; a < 360; a += 15)   /* half the range, dotted */
        px(cx + (int)lround(r / 2.0 * sin(a * 0.017453292519943295)), cy - (int)lround(r / 2.0 * cos(a * 0.017453292519943295)), true);
    px(cx, cy, true);
    fill(cx - 3, cy - r - 1, cx + 3, cy - r + 5, false);
    small(cx - 1, cy - r, "N", true);
    int sel = -1;
    if(nview) {
        if(r_sel >= nview) r_sel = 0;
        sel = order_[r_sel];
    }
    for(int k = 0; k < nview; k++) {
        const int i = order_[k];
        const ls_rid_drone_t *d = &view[i];
        int x, y;
        if(op_ok(d, snap_us)) {
            const double m = gps_dist_m(V.lat, V.lon, d->operator_lat, d->operator_lon);
            plot(cx, cy, r, sc, m, gps_bearing(V.lat, V.lon, d->operator_lat, d->operator_lon), &x, &y);
            line(x - 1, y - 1, x + 1, y + 1, true);
            line(x - 1, y + 1, x + 1, y - 1, true);
        }
        if(!isfinite(range_m[i])) continue;
        plot(cx, cy, r, sc, range_m[i], brg_deg[i], &x, &y);
        fill(x - 1, y - 1, x + 1, y + 1, true);
        if(i == sel) rframe(x - 3, y - 3, x + 3, y + 3, true);
    }
    /* the chosen aircraft, on the right */
    const int x0 = 62;
    if(sel < 0) {
        small(x0, 20, "NONE HEARD", true);
        small(x0, 28, drones_on() ? "LISTENING" : "OK: LISTEN", true);
        return;
    }
    const ls_rid_drone_t *d = &view[sel];
    id_tail(t, sizeof(t), d, 11);
    small(x0, 12, t, true);
    if(isfinite(range_m[sel])) {
        char m[10];
        dist_str(m, sizeof(m), range_m[sel]);
        snprintf(t, sizeof(t), "%s %03.0f", m, brg_deg[sel]);
    } else snprintf(t, sizeof(t), "NO POSITION");
    small(x0, 20, t, true);
    char a[10], s[10];
    alt_str(a, sizeof(a), isfinite(d->height_m) ? d->height_m : d->geo_m);
    snprintf(t, sizeof(t), "ALT %s", a);
    small(x0, 28, t, true);
    speed_str(s, sizeof(s), d->speed_mps);
    if(isfinite(d->track_deg)) snprintf(t, sizeof(t), "%s TRK %.0f", s, d->track_deg);
    else snprintf(t, sizeof(t), "%s", s);
    small(x0, 36, t, true);
    snprintf(t, sizeof(t), "%s", STATUS[d->status < 5 ? d->status : 0]);
    small(x0, 44, t, true);
    snprintf(t, sizeof(t), "%d/%d  %d DBM", r_sel + 1, nview, d->rssi);
    strip(t, NULL);
}

static bool key_radar(int key, uint32_t now)
{
    if(!nview) {
        if(key == UI_OK && !drones_on()) { ui_job("drones on", now); return true; }
        return key == UI_UP || key == UI_DOWN || key == UI_OK || key == UI_RIGHT;
    }
    if(key == UI_UP) { r_sel = (r_sel + nview - 1) % nview; return true; }
    if(key == UI_DOWN) { r_sel = (r_sel + 1) % nview; return true; }
    if(key == UI_OK || key == UI_RIGHT) {
        open_serial = view[order_[r_sel]].serial;
        ui_go_info(IK_DRONE, r_sel, now);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------ an aircraft */
void drui_info_open(int idx) { (void)idx; }

static int find_open(void)
{
    for(int k = 0; k < nview; k++) if(view[order_[k]].serial == open_serial) return k;
    return -1;
}

bool drui_info_draw(uint32_t now)
{
    (void)now;
    refresh();
    const int k = find_open();
    if(k < 0) return false;   /* gone from the table: back to the list */
    const ls_rid_drone_t *d = &view[order_[k]];
    const int i = order_[k];
    clear();
    char t[48], a[12], b[12];
    id_tail(t, sizeof(t), d, 10);
    header(t, d->address_type == LS_RID_ADDR_WIFI ? "WIFI" : "BLE");
    int y = 11;
#define LINE(...) do { snprintf(t, sizeof(t), __VA_ARGS__); small(0, y, t, true); y += 7; } while(0)
    age_str(a, sizeof(a), (uint32_t)((snap_us - d->last_us) / 1000));
    LINE("%s  %d DBM  %s AGO", STATUS[d->status < 5 ? d->status : 0], d->rssi, a);
    if(isfinite(range_m[i])) { dist_str(a, sizeof(a), range_m[i]); LINE("%s AT %03.0f DEG", a, brg_deg[i]); }
    else if(pos_ok(d, snap_us)) LINE("%.5f %.5f", d->lat, d->lon);
    else LINE("NO POSITION SAID");
    alt_str(a, sizeof(a), d->geo_m);
    alt_str(b, sizeof(b), d->height_m);
    LINE("ALT %s  HEIGHT %s %s", a, b, d->height_agl ? "AGL" : "TKOFF");
    speed_str(a, sizeof(a), d->speed_mps);
    if(isfinite(d->vertical_mps)) LINE("%s TRK %s V %+.1f", a, isfinite(d->track_deg) ? (snprintf(b, sizeof(b), "%.0f", d->track_deg), b) : "--", d->vertical_mps);
    else LINE("%s TRK %s", a, isfinite(d->track_deg) ? (snprintf(b, sizeof(b), "%.0f", d->track_deg), b) : "--");
    if(op_ok(d, snap_us) && V.gps_fix) {
        dist_str(a, sizeof(a), gps_dist_m(V.lat, V.lon, d->operator_lat, d->operator_lon));
        LINE("OPERATOR %s AT %03.0f", a, gps_bearing(V.lat, V.lon, d->operator_lat, d->operator_lon));
    } else if(op_ok(d, snap_us)) LINE("OPERATOR %.4f %.4f", d->operator_lat, d->operator_lon);
    else if(d->operator_id[0]) LINE("OP %.24s", upper(d->operator_id));
    if(d->self_id[0]) LINE("%.26s", upper(d->self_id));
    else LINE("%s%s", UA[d->ua_type & 15], (d->messages & 4) ? "  AUTH UNCHECKED" : "");
#undef LINE
    return true;
}

bool drui_info_key(int key, uint32_t now)
{
    (void)now;
    if(!nview) return false;
    int k = find_open();
    if(k < 0) return false;
    if(key == UI_UP) k = (k + nview - 1) % nview;
    else if(key == UI_DOWN) k = (k + 1) % nview;
    else return false;
    open_serial = view[order_[k]].serial;
    l_sel = r_sel = k;
    return true;
}

/* ------------------------------------------------------------ dispatch */
void drui_draw(int md, uint32_t now, bool quiet)
{
    (void)quiet;
    if(md == MD_DRLIST) draw_list(now);
    else draw_radar(now);
}

bool drui_key(int md, int key, uint32_t now)
{
    return md == MD_DRLIST ? key_list(key, now) : key_radar(key, now);
}

/* ------------------------------------------------------------ CONFIG */
int drui_cfg_rows(crow_t *r, int n)
{
#define ROW(lbl, kd, idv, hnt) do { r[n].label = (lbl); r[n].kind = (kd); r[n].id = (idv); r[n].hint = (hnt); r[n].val[0] = 0; r[n].pending = false; n++; } while(0)
#define VAL(...) snprintf(r[n - 1].val, sizeof(r[n - 1].val), __VA_ARGS__)
    ROW("LISTEN", RK_VAL, 0, "BLE OBSERVER FOR REMOTE ID"); VAL("%s", drones_on() ? "ON" : "OFF");
    ROW("SORT", RK_VAL, 1, "NEAREST NEEDS A GPS FIX"); VAL("%s", SORT[CFG.dr_sort % 3]);
    ROW("NEW DRONE", RK_VAL, 2, "A TOAST ON ANY SCREEN"); VAL("%s", CFG.dr_alert ? "TOAST" : "OFF");
    ROW("UNITS", RK_VAL, 3, "SHARED WITH GPS"); VAL("%s", CFG.gps_units ? "FT MPH" : "M M/S");
    ROW("CLEAR LIST", RK_ACT, 4, "FORGET EVERY AIRCRAFT");
#undef ROW
#undef VAL
    return n;
}

void drui_cfg_change(int id, int dir)
{
    if(id == 0) { char c[16]; snprintf(c, sizeof(c), "drones %s", drones_on() ? "off" : "on"); ui_job(c, 0); }
    else if(id == 1) CFG.dr_sort = (uint8_t)(((int)CFG.dr_sort % 3 + 3 + dir) % 3);
    else if(id == 2) CFG.dr_alert = !CFG.dr_alert;
    else if(id == 3) CFG.gps_units = !CFG.gps_units;
}

void drui_cfg_ok(int id, uint32_t now)
{
    if(id == 4) { ui_job("drones clear", now); toast("LIST CLEARED", now); }
}
